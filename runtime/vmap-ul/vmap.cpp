#include "vmap.hpp"
#include <cstring>
#include <cstdlib>
#include <cstdint>
#include <thread>
#include <cstdio>
#include <cinttypes>

// 日志等级：0 关闭、1 INFO、2 DEBUG（DEBUG ⊇ INFO）
#ifndef VMAP_LOG_LEVEL
#define VMAP_LOG_LEVEL 1   // 默认开到 DEBUG；可在编译命令或代码里自行设置
#endif

// 共用的底层打印宏（不要直接用）
#define _LOG_BASE(tag, fmt, ...) \
    do { \
        std::fprintf(stdout, "[%s] [TID %zu | Line %d | Func %s] " fmt "\n", \
                     tag, \
                     std::hash<std::thread::id>{}(std::this_thread::get_id()), \
                     __LINE__, __func__, ##__VA_ARGS__); \
    } while (0)

#if VMAP_LOG_LEVEL >= 1
  #define VMAP_LOG_STATISTIC(fmt, ...) _LOG_BASE("STATISTIC", fmt, ##__VA_ARGS__)
#else
  #define VMAP_LOG_STATISTIC(fmt, ...) do {} while (0)
#endif

// INFO 级别
#if VMAP_LOG_LEVEL >= 2
  #define VMAP_LOG_INFO(fmt, ...) _LOG_BASE("INFO ", fmt, ##__VA_ARGS__)
#else
  #define VMAP_LOG_INFO(fmt, ...) do {} while (0)
#endif

// DEBUG 级别（包含 INFO）
#if VMAP_LOG_LEVEL >= 3
  #define VMAP_LOG_DEBUG(fmt, ...) _LOG_BASE("DEBUG", fmt, ##__VA_ARGS__)
#else
  #define VMAP_LOG_DEBUG(fmt, ...) do {} while (0)
#endif

#if VMAP_LOG_LEVEL >= 1
  #define VMAP_LOG_ERROR(fmt, ...) _LOG_BASE("ERROR", fmt, ##__VA_ARGS__)
#else
  #define VMAP_LOG_ERROR(fmt, ...) do {} while (0)
#endif

/* time helper class & function */
void Profiler::report() const {
  VMAP_LOG_STATISTIC("=== Profiling Report [TID %zu] ===", std::hash<std::thread::id>{}(std::this_thread::get_id()));
  if (!time_stats.empty()) {
      VMAP_LOG_STATISTIC("[Timing]");
      for (const auto& kv : time_stats) {
          const auto& name = kv.first;
          const auto& s    = kv.second;
          long double avg  = s.count ? (s.total_ms / s.count) : 0.0L;
          VMAP_LOG_STATISTIC(
              " - %s | count=%" PRIu64 " | total=%.3f ms | avg=%.3f ms",
              name.c_str(),
              static_cast<std::uint64_t>(s.count),
              static_cast<double>(s.total_ms),
              static_cast<double>(avg)
          );
      }
  }

  if (!value_stats.empty()) {
      VMAP_LOG_STATISTIC("[Values]");
      for (const auto& kv : value_stats) {
          const auto& name = kv.first;
          const auto& s    = kv.second;
          long double avg  = s.count ? (s.sum / s.count) : 0.0L;
          VMAP_LOG_STATISTIC(
              " - %s | count=%" PRIu64 " | sum=%.3f | avg=%.3f",
              name.c_str(),
              static_cast<std::uint64_t>(s.count),
              static_cast<double>(s.sum),
              static_cast<double>(avg)
          );
      }
  }
  std::cout << "=== Finish Profiling Report ===" << std::endl;
}
/* time helper class & function */

/* VMAPul helper function */
void init_vmapul_selective_batch_window(struct vmapul_selective_batch_window *w){
  w->page_table_hit_cnt = 0;
  w->page_table_miss_cnt = 0;
  w->page_table_hit_ratio = 0;
  w->page_table_hit_ratio_threshold = 0.92;
  w->page_table_lookup_cnt = 0;
  w->page_table_lookup_cnt_threshold = 10000;
  w->skip_lookup_cnt = 0;
  // Start skip window size from the page-table probe window size.
  w->skip_lookup_cnt_threshold = w->page_table_lookup_cnt_threshold;
  w->last_disable_vmap_trigger = false;
}

// Reset only the page-table probe counters; keep dynamic skip thresholds.
static void reset_vmapul_selective_batch_window_page_counters(struct vmapul_selective_batch_window *w){
  w->page_table_hit_cnt = 0;
  w->page_table_miss_cnt = 0;
  w->page_table_hit_ratio = 0;
  w->page_table_lookup_cnt = 0;
  w->skip_lookup_cnt = 0;
}

void init_vmapul_helper(struct vmapul_helper *helper){
  helper->profiler = new Profiler();
  init_vmapul_selective_batch_window(&helper->w);
}

void destroy_vmapul_helper(struct vmapul_helper *helper){
  delete helper->profiler;
}

void vmapul_report_profiler(struct vmapul_helper *helper){
  helper->profiler->report();
  helper->profiler->clear();
}
/* VMAPul helper function */

static void vmapul_record_vpf_ctrl(struct vmapul_context *ctx, struct vmapul_helper *helper){
  if(!helper->profiler){
    return;
  }
  helper->profiler->record("vpf-adaptive-skip-total", ctx->vpf_ctrl.skip_return_total);
  helper->profiler->record("vpf-adaptive-all-hit-probe-total", ctx->vpf_ctrl.all_hit_probe_total);
  helper->profiler->record("vpf-adaptive-miss-probe-total", ctx->vpf_ctrl.miss_probe_total);
  helper->profiler->record("vpf-adaptive-disable-total", ctx->vpf_ctrl.disable_total);
  helper->profiler->record("vpf-adaptive-probe-total", ctx->vpf_ctrl.probe_total);
  helper->profiler->record("vpf-adaptive-return-threshold", ctx->vpf_ctrl.return_threshold);
  helper->profiler->record("vpf-adaptive-disable-active", ctx->vpf_ctrl.disable_new_vmap ? 1 : 0);
  helper->profiler->record("vpf-adaptive-useful-credit", ctx->vpf_ctrl.useful_credit);
  helper->profiler->record("vpf-adaptive-useful-credit-max", ctx->vpf_ctrl.useful_credit_max);
  helper->profiler->record("vpf-adaptive-useful-probe-total", ctx->vpf_ctrl.useful_probe_total);
  helper->profiler->record("vpf-adaptive-useful-page-total", ctx->vpf_ctrl.useful_page_total);
  helper->profiler->record("vpf-adaptive-skip-blocked-by-credit-total", ctx->vpf_ctrl.skip_blocked_by_credit_total);
  helper->profiler->record("vpf-adaptive-small-useful-probe-total", ctx->vpf_ctrl.small_useful_probe_total);
  helper->profiler->record("vpf-adaptive-small-useful-page-total", ctx->vpf_ctrl.small_useful_page_total);
  helper->profiler->record("vpf-adaptive-useful-credit-hit-threshold", VMAPUL_VPF_USEFUL_CREDIT_HIT_THRESHOLD);
  helper->profiler->record("vpf-adaptive-all-hit-streak", ctx->vpf_ctrl.all_hit_streak);
}

/* VMAPul API */
void init_vmapul_ctx(struct vmapul_context *ctx,
                     uint64_t ioctl_fd,
                     bool disable_vmap,
                     uint32_t mode){
    ctx->batchpf_exec_cnt = 0;
    ctx->pfpa_cnt = 0;
    ctx->has_pfpa = 0;
    ctx->iter_threshold = ITER_THRESHOLD;
    ctx->ioctl_fd = ioctl_fd;
    ctx->mode = mode;
    ctx->disable_vmap = disable_vmap;
    ctx->vpf_ctrl.adaptive_has_triggered = false;
    ctx->vpf_ctrl.disable_new_vmap = false;
    ctx->vpf_ctrl.disable_skip_return_cnt = 0;
    ctx->vpf_ctrl.return_threshold = 16ULL;
    ctx->vpf_ctrl.return_threshold_min = 16ULL;
    ctx->vpf_ctrl.return_threshold_max = VMAPUL_VPF_RETURN_THRESHOLD_MAX;
    ctx->vpf_ctrl.hit_cnt_shrink_threshold = 2ULL;
    ctx->vpf_ctrl.disable_round = 0;
    ctx->vpf_ctrl.skip_return_total = 0;
    ctx->vpf_ctrl.all_hit_probe_total = 0;
    ctx->vpf_ctrl.miss_probe_total = 0;
    ctx->vpf_ctrl.disable_total = 0;
    ctx->vpf_ctrl.probe_total = 0;
    ctx->vpf_ctrl.useful_credit = 0;
    ctx->vpf_ctrl.useful_credit_max = VMAPUL_VPF_USEFUL_CREDIT_MAX;
    ctx->vpf_ctrl.useful_probe_total = 0;
    ctx->vpf_ctrl.useful_page_total = 0;
    ctx->vpf_ctrl.skip_blocked_by_credit_total = 0;
    ctx->vpf_ctrl.small_useful_probe_total = 0;
    ctx->vpf_ctrl.small_useful_page_total = 0;
    ctx->vpf_ctrl.all_hit_streak = 0;
}

int __vmapul_batch_pf(struct vmapul_context *ctx, struct vmapul_helper *helper) {
    struct vmapk_batch_pf_req req;
    VMAP_LOG_INFO(" pfpa_cnt = %d", ctx->pfpa_cnt);
    req.pfpa_cnt = ctx->pfpa_cnt;
    for (int i = 0; i < ctx->pfpa_cnt; i++) {
        req.pfpa_addrs[i] = ctx->pfpa_addrs[i];
        VMAP_LOG_DEBUG("pfpa_addr = %lx", req.pfpa_addrs[i]);
    }
    if(helper->profiler){
      helper->profiler->record("batch I/O size", ctx->pfpa_cnt);
    }
    if(helper->profiler){
      helper->profiler->begin("batch I/O");
    }
    ioctl(ctx->ioctl_fd, IOCTL_VMAPK_BATCHPF, &req);
    if(helper->profiler){
      helper->profiler->end("batch I/O");
    }
    ctx->pfpa_cnt = 0;
    return 0;
}

bool __is_the_same_page(uint64_t addr1, uint64_t addr2){
  VMAP_LOG_DEBUG("PAGE_MASK = %llx, addr1 & PAGE_MASK = %llx, addr2 & PAGE_MASK = %llx", PAGE_MASK, addr1 & PAGE_MASK, addr2 & PAGE_MASK);
  return (addr1 & PAGE_MASK) == (addr2 & PAGE_MASK); 
}

static bool is_mode_enabled(const struct vmapul_context *ctx, uint32_t mode_bit){
  return (ctx->mode & mode_bit) != 0;
}

static uint64_t clamp_u64(uint64_t value, uint64_t min_value, uint64_t max_value){
  if (value < min_value) {
    return min_value;
  }
  if (value > max_value) {
    return max_value;
  }
  return value;
}

bool vmapul_handle_pfpa(struct vmapul_context *ctx, uint64_t addr_raw, struct vmapul_helper *helper) {
    struct vmapk_lookup_req req;
    uint64_t addr = addr_raw & PAGE_MASK;

    VMAP_LOG_INFO("vmapul_handle_pfpa ctx->pfpa_cnt = %d, addr = %lx", ctx->pfpa_cnt, addr_raw);

    helper->profiler->record("handle-pfpa", 1);
    if(is_mode_enabled(ctx, VMAPUL_MODE_SELECTIVE_BATCH) &&
       ctx->disable_vmap &&
       helper->w.skip_lookup_cnt < helper->w.skip_lookup_cnt_threshold){
      helper->w.skip_lookup_cnt++;
      return true;
    }

    if(is_mode_enabled(ctx, VMAPUL_MODE_SELECTIVE_BATCH)){
      helper->w.page_table_hit_ratio = (double)helper->w.page_table_hit_cnt / (double)helper->w.page_table_lookup_cnt;
    }
    if(is_mode_enabled(ctx, VMAPUL_MODE_SELECTIVE_BATCH) &&
       helper->w.page_table_lookup_cnt == helper->w.page_table_lookup_cnt_threshold){
      const bool disable_trigger = helper->w.page_table_hit_ratio > helper->w.page_table_hit_ratio_threshold;
      if(disable_trigger){
        helper->profiler->record("disable_vmap", 1);
        // Consecutive triggers: exponentially increase skip threshold (x2 each time).
        if(helper->w.last_disable_vmap_trigger){
          if(helper->w.skip_lookup_cnt_threshold <= UINT64_MAX / 2){
            helper->w.skip_lookup_cnt_threshold *= 2;
          }
        } else {
          // Not consecutive: restore to probe window size.
          helper->w.skip_lookup_cnt_threshold = helper->w.page_table_lookup_cnt_threshold;
        }
        ctx->disable_vmap = true;
        helper->w.last_disable_vmap_trigger = true;
      } else {
        helper->profiler->record("disable_vmap", 0);
        ctx->disable_vmap = false;
        helper->w.skip_lookup_cnt_threshold = helper->w.page_table_lookup_cnt_threshold;
        helper->w.last_disable_vmap_trigger = false;
      }

      helper->profiler->record("skip_lookup_cnt_threshold", helper->w.skip_lookup_cnt_threshold);
      helper->profiler->record("page_table_hit_cnt", helper->w.page_table_hit_cnt);
      helper->profiler->record("page_table_lookup_cnt", helper->w.page_table_lookup_cnt);
      helper->profiler->record("lookup-ratio", helper->w.page_table_hit_ratio);
      // Start next probe window; keep dynamic skip threshold and trigger state.
      reset_vmapul_selective_batch_window_page_counters(&helper->w);
    }

    if(is_mode_enabled(ctx, VMAPUL_MODE_LOOKUP_IOCTL)){
      req.addr = addr;
      helper->profiler->begin("lookup");
      ioctl(ctx->ioctl_fd, IOCTL_VMAPK_LOOKUP, &req);
      helper->profiler->end("lookup");
      if(!req.flag){  // 如果已经缓存了，直接返回true
        helper->w.page_table_hit_cnt++;
        helper->w.page_table_lookup_cnt++;
        return true;
      } else {
        helper->w.page_table_miss_cnt++;
        helper->w.page_table_lookup_cnt++;
      }
    }
    
    ctx->has_pfpa = 1;
	for (size_t i = 0; i < ctx->pfpa_cnt; i++) {
		if (__is_the_same_page(ctx->pfpa_addrs[i], addr)) {
    	    VMAP_LOG_DEBUG("has the same page in vmapul_ctx->pfpa_cnt = %d, addr = %lx", ctx->pfpa_cnt, addr);
			return false;
		}
	}

    ctx->pfpa_addrs[ctx->pfpa_cnt] = addr;
    ctx->pfpa_cnt++;
    if (ctx->pfpa_cnt == MAX_PFPA_ADDR_NUM_PER_BATCH) {
        __vmapul_batch_pf(ctx, helper);
        return true;
    } else {
        return false;
    }
}

void vmapul_batch_pf(struct vmapul_context *ctx, struct vmapul_helper *helper){
    VMAP_LOG_INFO("begin ctx_submit_cached_pages pfpa_cnt = %d", ctx->pfpa_cnt);
    if (ctx->pfpa_cnt > 0) {
        __vmapul_batch_pf(ctx, helper);
        ctx->pfpa_cnt = 0;
        ctx->batchpf_exec_cnt++;
        if (ctx->batchpf_exec_cnt >= 10000) {
          vmapul_record_vpf_ctrl(ctx, helper);
          vmapul_report_profiler(helper);
          ctx->batchpf_exec_cnt = 0;
        }
    }
    return;
}


bool vmapul_vector_lookup(uint64_t *addr_vector,
                          uint64_t *flag_vector,
                          uint64_t addr_cnt,
                          struct vmapul_context *ctx,
                          struct vmapul_helper *helper,
                          uint64_t *hit_cnt_out){
	struct vmapk_vector_lookup_req vreq;
  uint64_t hit_cnt = 0;
  bool all_lookup_hit = true;
  vreq.addr_cnt = addr_cnt;
	for (uint64_t i = 0; i < addr_cnt; i++) {
		vreq.addr[i] = addr_vector[i];
	}
	helper->profiler->begin("vector-lookup");
	ioctl(ctx->ioctl_fd, IOCTL_VMAPK_VECTOR_LOOKUP, &vreq);
	helper->profiler->end("vector-lookup");
	helper->profiler->record("addr-cnt", addr_cnt);
	for (uint64_t i = 0; i < addr_cnt; i++) {
		flag_vector[i] = vreq.flag[i];
    all_lookup_hit &= (!flag_vector[i]);
    hit_cnt += flag_vector[i];
	}
  if (hit_cnt_out) {
    *hit_cnt_out = hit_cnt;
  }
  helper->profiler->record("hit_cnt", hit_cnt);
  return all_lookup_hit;
}

void vmapul_vpf(uint64_t *addr_vector, uint64_t addr_cnt, struct vmapul_context *ctx, struct vmapul_helper *helper){
	uint64_t flag_vector[MAX_PFPA_ADDR_NUM];
  uint64_t hit_cnt = 0;
  bool all_lookup_hit = false;
  auto *ctrl = &ctx->vpf_ctrl;

  // VMAP_POLICY=always turns the adaptive policy off (Figure 14).
  static const bool always_vectorize = [] {
    const char *policy = std::getenv("VMAP_POLICY");
    return policy && std::strcmp(policy, "always") == 0;
  }();
  if (always_vectorize) {
    ctrl->disable_new_vmap = false;
  }

  if (ctrl->disable_new_vmap) {
    ctrl->disable_skip_return_cnt++;
    ctrl->skip_return_total++;
    if (ctrl->disable_skip_return_cnt < ctrl->return_threshold) {
      return;
    }
    // Re-enable one vector probe after skipping enough returns.
    ctrl->disable_new_vmap = false;
    ctrl->disable_skip_return_cnt = 0;
  }
  ctrl->probe_total++;

  if(addr_cnt > MAX_PFPA_ADDR_NUM){
		VMAP_LOG_ERROR("addr_cnt > MAX_PFPA_ADDR_NUM");
		return;
	}
  
	all_lookup_hit = vmapul_vector_lookup(addr_vector, flag_vector, addr_cnt, ctx, helper, &hit_cnt);
	if(all_lookup_hit){
    ctrl->all_hit_probe_total++;
    ctrl->all_hit_streak++;
    if (ctrl->useful_credit > 0) {
      ctrl->useful_credit--;
      ctrl->skip_blocked_by_credit_total++;
      ctrl->adaptive_has_triggered = false;
      return;
    }

		// adaptive vector
    if (!ctrl->adaptive_has_triggered) {
      ctrl->adaptive_has_triggered = true;
    } else {
      ctrl->disable_new_vmap = true;
      ctrl->disable_skip_return_cnt = 0;
      ctrl->adaptive_has_triggered = true;
      ctrl->disable_total++;
      if(ctrl->disable_round <= 2){
        ctrl->disable_round++;
      }

      if (ctrl->disable_round > 1) {
        if (ctrl->return_threshold <= ctrl->return_threshold_max / 2) {
          ctrl->return_threshold *= 2;
        } else {
          ctrl->return_threshold = ctrl->return_threshold_max;
        }
      }
    }
    return;
	} else {
		 ctrl->adaptive_has_triggered = false;
    ctrl->all_hit_streak = 0;
    ctrl->miss_probe_total++;
    ctrl->useful_probe_total++;
    ctrl->useful_page_total += hit_cnt;
    if (hit_cnt >= VMAPUL_VPF_USEFUL_CREDIT_HIT_THRESHOLD) {
      uint64_t new_credit = clamp_u64(hit_cnt * VMAPUL_VPF_USEFUL_CREDIT_SCALE,
                                      VMAPUL_VPF_USEFUL_CREDIT_MIN,
                                      ctrl->useful_credit_max);
      ctrl->useful_credit = clamp_u64(ctrl->useful_credit + new_credit,
                                      0,
                                      ctrl->useful_credit_max);
    } else {
      ctrl->small_useful_probe_total++;
      ctrl->small_useful_page_total += hit_cnt;
    }
    ctrl->disable_new_vmap = false;
    ctrl->disable_skip_return_cnt = 0;
    ctrl->disable_round = 0;
    if (hit_cnt >= ctrl->hit_cnt_shrink_threshold) {
      ctrl->return_threshold = ctrl->return_threshold_min;
    }
	}
		for (uint64_t i = 0; i < addr_cnt; i++) {
			if (flag_vector[i] == 1) {
				uint64_t addr = addr_vector[i] & PAGE_MASK;
				bool has_same_page = false;
				for (size_t j = 0; j < ctx->pfpa_cnt; j++) {
					if (ctx->pfpa_addrs[j] == addr) {
						has_same_page = true;
						break;
					}
				}
				if (!has_same_page) {
					ctx->pfpa_addrs[ctx->pfpa_cnt] = addr;
	    			ctx->pfpa_cnt++;
				}
			}
		}
	vmapul_batch_pf(ctx, helper);
}

/* VMAPul API */
