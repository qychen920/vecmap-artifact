#pragma once

#include <iostream>
#include <unordered_set>
#include <cstdint>
#include <sys/ioctl.h>
#include <chrono>
#include <string>
#include <unordered_map>
#include <type_traits>
#include <iterator>


/* ioctl command data structure */
#define TAG_IOCTL_MAGIC 'T'
#define IOCTL_VMAPK_LOOKUP _IOWR(TAG_IOCTL_MAGIC, 1, unsigned long)
#define IOCTL_VMAPK_BATCHPF _IOW(TAG_IOCTL_MAGIC, 2, unsigned long)
#define IOCTL_VMAPK_INIT  _IO(TAG_IOCTL_MAGIC, 3)
#define IOCTL_VMAPK_PRINT_PROFILER  _IO(TAG_IOCTL_MAGIC, 4)
#define IOCTL_VMAPK_VECTOR_LOOKUP _IOWR(TAG_IOCTL_MAGIC, 5, unsigned long)

#define MAX_PFPA_ADDR_NUM 256
#define MAX_PFPA_ADDR_NUM_PER_BATCH 256
#define ITER_THRESHOLD 512
#define PAGE_SIZE (1ULL << 12)
#define PAGE_MASK	(~(PAGE_SIZE - 1))

#define VMAPUL_VPF_RETURN_THRESHOLD_INIT 64ULL
#define VMAPUL_VPF_RETURN_THRESHOLD_MIN 8ULL
#define VMAPUL_VPF_RETURN_THRESHOLD_MAX 512ULL
#define VMAPUL_VPF_HIT_CNT_SHRINK_THRESHOLD 96ULL
#define VMAPUL_VPF_USEFUL_CREDIT_MIN 16ULL
#define VMAPUL_VPF_USEFUL_CREDIT_MAX 1024ULL
#define VMAPUL_VPF_USEFUL_CREDIT_SCALE 16ULL
#define VMAPUL_VPF_USEFUL_CREDIT_HIT_THRESHOLD 8ULL

enum vmapul_mode : uint32_t {
    VMAPUL_MODE_SELECTIVE_BATCH = 1u << 1,
    VMAPUL_MODE_LOOKUP_IOCTL = 1u << 2,
    VMAPUL_MODE_ALL = VMAPUL_MODE_SELECTIVE_BATCH | VMAPUL_MODE_LOOKUP_IOCTL
};

struct vmapul_selective_batch_window {
    uint64_t page_table_hit_cnt;
    uint64_t page_table_miss_cnt;
    double page_table_hit_ratio;
    double page_table_hit_ratio_threshold;
    uint64_t page_table_lookup_cnt;
    uint64_t page_table_lookup_cnt_threshold;
    uint64_t skip_lookup_cnt;
    uint64_t skip_lookup_cnt_threshold;
    // Whether the previous completed page-table window selected disable_vmap.
    // Used to determine if skip_lookup_cnt_threshold should exponentially grow.
    bool last_disable_vmap_trigger;
};

struct vmapul_context {
    uint64_t ioctl_fd;
    uint32_t mode;
    uint64_t batchpf_exec_cnt;
    uint64_t pfpa_addrs[MAX_PFPA_ADDR_NUM];
    uint32_t pfpa_cnt;
    int has_pfpa;
    int iter_threshold;
    bool disable_vmap;
    // for vector-lookup adaptive gating
    struct {
        bool adaptive_has_triggered;
        bool disable_new_vmap;
        uint64_t disable_skip_return_cnt;
        uint64_t return_threshold;
        uint64_t return_threshold_min;
        uint64_t return_threshold_max;
        uint64_t hit_cnt_shrink_threshold;
        uint64_t disable_round;
        uint64_t skip_return_total;
        uint64_t all_hit_probe_total;
        uint64_t miss_probe_total;
        uint64_t disable_total;
        uint64_t probe_total;
        uint64_t useful_credit;
        uint64_t useful_credit_max;
        uint64_t useful_probe_total;
        uint64_t useful_page_total;
        uint64_t skip_blocked_by_credit_total;
        uint64_t small_useful_probe_total;
        uint64_t small_useful_page_total;
        uint64_t all_hit_streak;
    } vpf_ctrl;
};

struct vmapk_lookup_req {
    unsigned long addr;  // 用户态虚拟地址
    uint32_t flag;       // 输出：1=该地址当前无需缺页即可被 pin/get；0=否则
};

struct vmapk_vector_lookup_req {
    uint64_t addr[MAX_PFPA_ADDR_NUM];  // 用户态虚拟地址
    uint64_t flag[MAX_PFPA_ADDR_NUM];       // 输出：1=该地址当前无需缺页即可被 pin/get；0=否则
    uint64_t addr_cnt;                     // 地址数量
};

struct vmapk_batch_pf_req {
	uint64_t pfpa_addrs[MAX_PFPA_ADDR_NUM];
	uint64_t pfpa_cnt;
};
/* ioctl command data structure */

/* time helper class & function */
class Profiler {
public:
    // ---- 计时统计 ----
    struct TimeStat {
        uint64_t count = 0;
        long double total_ms = 0.0L;
    };

    void begin(const std::string& name) {
        start_points[name] = std::chrono::steady_clock::now();
    }

    void end(const std::string& name) {
        auto now = std::chrono::steady_clock::now();
        auto it = start_points.find(name);
        if (it == start_points.end()) return; // 或者抛异常/打印警告

        long double elapsed_ms =
            std::chrono::duration<long double, std::milli>(now - it->second).count();
        auto& stat = time_stats[name];
        stat.count++;
        stat.total_ms += elapsed_ms;
    }

    // ---- 数值统计（次数 + 总和 -> 平均值）----
    struct ValueStat {
        uint64_t count = 0;
        long double sum = 0.0L;
    };

    template <typename T>
    typename std::enable_if<std::is_arithmetic<T>::value, void>::type
    record(const std::string& name, T value) {
        auto& s = value_stats[name];
        s.count++;
        s.sum += static_cast<long double>(value);
    }

    // 可选：一次性记录多个值
    template <typename Iter>
    typename std::enable_if<std::is_arithmetic<typename std::iterator_traits<Iter>::value_type>::value, void>::type
    record_many(const std::string& name, Iter begin, Iter end_) {
        auto& s = value_stats[name];
        for (auto it = begin; it != end_; ++it) {
            s.count++;
            s.sum += static_cast<long double>(*it);
        }
    }

    void clear() {
        start_points.clear();
        time_stats.clear();
        value_stats.clear();
    }

    // —— 声明：与定义分离 ——
    void report() const;

private:
    // 计时用
    std::unordered_map<std::string, std::chrono::steady_clock::time_point> start_points;
    std::unordered_map<std::string, TimeStat> time_stats;

    // 数值统计用
    std::unordered_map<std::string, ValueStat> value_stats;
};
/* time helper class & function */

struct vmapul_helper {
    Profiler *profiler;
    struct vmapul_selective_batch_window w;
};

/* VMAPul helper function */
void init_vmapul_selective_batch_window(struct vmapul_selective_batch_window *w);
void init_vmapul_helper(struct vmapul_helper *helper);
void destroy_vmapul_helper(struct vmapul_helper *helper);
void vmapul_report_profiler(struct vmapul_helper *helper);
/* VMAPul helper function */

/* VMAPul API */
void init_vmapul_ctx(struct vmapul_context *ctx,
                     uint64_t ioctl_fd,
                     bool disable_vmap = false,
                     uint32_t mode = VMAPUL_MODE_ALL);
bool vmapul_handle_pfpa(struct vmapul_context *ctx, uint64_t req_addr, struct vmapul_helper *helper);
void vmapul_batch_pf(struct vmapul_context *ctx, struct vmapul_helper *helper);
bool vmapul_vector_lookup(uint64_t *addr_vector,
                         uint64_t *flag_vector,
                         uint64_t addr_cnt,
                         struct vmapul_context *ctx,
                         struct vmapul_helper *helper,
                         uint64_t *hit_cnt_out = nullptr);
void vmapul_vpf(uint64_t *addr_vector, uint64_t addr_cnt, struct vmapul_context *ctx, struct vmapul_helper *helper);

/* VMAPul API */

/* VMAPk API */
void vmapk_lookup_pfpa(struct vmapul_context *ctx, uint64_t req_addr, struct vmapul_helper *helper);
void vmapk_batch_pf(struct vmapul_context *ctx, struct vmapul_helper *helper);
/* VMAPk API */
