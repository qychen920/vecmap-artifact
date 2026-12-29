#include "vmap/vmap.h"

#include "vmap.hpp"  // runtime/vmap-ul: vmapul_vpf and the driver interface

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

static_assert(VMAP_VPF_MAX_LANES == MAX_PFPA_ADDR_NUM, "batch size of the kernel module");
static_assert(sizeof(vmap_vpf_stats) == 64, "one cache line per thread");

namespace {

constexpr size_t kStatsThreads = 4096;

struct Process {
    int fd = -1;
    bool always = false;
    vmap_vpf_stats *stats = nullptr;
    std::atomic<size_t> threads{0};

    Process()
    {
        const char *policy = std::getenv("VMAP_POLICY");
        if (policy && !std::strcmp(policy, "always"))
            always = true;
        else if (policy && *policy && std::strcmp(policy, "adaptive") && std::strcmp(policy, "off"))
            std::fprintf(stderr, "vmap: unknown VMAP_POLICY '%s', using adaptive\n", policy);

        if (!policy || std::strcmp(policy, "off")) {
            const char *device = std::getenv("VMAP_DEVICE");
            if (!device || !*device)
                device = "/dev/mybdev";
            fd = ::open(device, O_RDWR | O_CLOEXEC);
            if (fd < 0)
                std::fprintf(stderr, "vmap: cannot open %s (%s), vector page faults are off\n", device,
                             std::strerror(errno));
        }

        const char *file = std::getenv("VMAP_STATS_FILE");
        if (file && *file)
            map_stats(file);
    }

    void map_stats(const char *file)
    {
        const size_t size = kStatsThreads * sizeof(vmap_vpf_stats);
        int stats_fd = ::open(file, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
        if (stats_fd >= 0 && ::ftruncate(stats_fd, size) == 0) {
            void *map = ::mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, stats_fd, 0);
            if (map != MAP_FAILED)
                stats = static_cast<vmap_vpf_stats *>(map);
        }
        if (!stats)
            std::fprintf(stderr, "vmap: cannot write VMAP_STATS_FILE %s (%s)\n", file, std::strerror(errno));
        if (stats_fd >= 0)
            ::close(stats_fd);
    }
};

Process &process()
{
    static Process *p = new Process;  // never destroyed: threads may outlive main
    return *p;
}

struct Thread {
    Process &p = process();
    bool active = p.fd >= 0;
    vmapul_context context;
    vmapul_helper helper;
    vmap_vpf_stats local{};
    vmap_vpf_stats *stats = &local;

    Thread()
    {
        if (p.stats) {
            size_t slot = p.threads.fetch_add(1, std::memory_order_relaxed);
            if (slot < kStatsThreads)
                stats = &p.stats[slot];
        }
        if (active) {
            init_vmapul_ctx(&context, p.fd);
            init_vmapul_helper(&helper);
        }
    }

    ~Thread()
    {
        if (active)
            destroy_vmapul_helper(&helper);
    }

    void fault(const void *const *addresses, size_t lanes)
    {
        auto &ctrl = context.vpf_ctrl;
        if (p.always)
            ctrl.disable_new_vmap = false;

        uint64_t pages[VMAP_VPF_MAX_LANES];
        size_t count = 0;
        // A call that the policy skips does not read the addresses.
        if (!ctrl.disable_new_vmap || ctrl.disable_skip_return_cnt + 1 >= ctrl.return_threshold)
            count = distinct_pages(addresses, lanes, pages);

        const uint64_t skipped = ctrl.skip_return_total, lookups = ctrl.probe_total;
        const uint64_t batches = ctrl.useful_probe_total, absent = ctrl.useful_page_total;
        vmapul_vpf(pages, count, &context, &helper);
        const uint64_t looked_up = ctrl.probe_total - lookups;
        stats->skipped += ctrl.skip_return_total - skipped - (looked_up && ctrl.skip_return_total != skipped);
        stats->lookups += looked_up;
        stats->batches += ctrl.useful_probe_total - batches;
        stats->pages += ctrl.useful_page_total - absent;
    }

    static size_t distinct_pages(const void *const *addresses, size_t lanes, uint64_t *pages)
    {
        constexpr size_t kSlots = 512;  // at most half full
        uint16_t slot[kSlots] = {};     // index in pages, plus one
        size_t count = 0;
        for (size_t i = 0; i < lanes; ++i) {
            const uint64_t page = reinterpret_cast<uint64_t>(addresses[i]) & PAGE_MASK;
            size_t h = (page >> 12) * 0x9E3779B97F4A7C15ULL >> 55;
            while (slot[h] && pages[slot[h] - 1] != page)
                h = (h + 1) % kSlots;
            if (!slot[h]) {
                pages[count++] = page;
                slot[h] = static_cast<uint16_t>(count);
            }
        }
        return count;
    }
};

template <size_t Size>
void load(const void *const *addresses, void *values, size_t lanes)
{
    char *out = static_cast<char *>(values);
    for (size_t i = 0; i < lanes; ++i)
        std::memcpy(out + i * Size, addresses[i], Size);
}

Thread &current_thread()
{
    thread_local Thread thread;
    return thread;
}

}  // namespace

extern "C" int vmap_vpf(const void *const *addresses, void *values, size_t lanes, size_t element_size)
{
    void (*load_values)(const void *const *, void *, size_t);
    switch (element_size) {
    case 1: load_values = load<1>; break;
    case 2: load_values = load<2>; break;
    case 4: load_values = load<4>; break;
    case 8: load_values = load<8>; break;
    case 16: load_values = load<16>; break;
    default: return -1;
    }
    if (lanes > VMAP_VPF_MAX_LANES)
        return -1;
    if (lanes == 0)
        return 0;

    Thread &thread = current_thread();
    thread.stats->calls++;
    thread.stats->lanes += lanes;
    if (thread.active) {
        const int saved_errno = errno;
        thread.fault(addresses, lanes);
        errno = saved_errno;
    }
    load_values(addresses, values, lanes);
    return 0;
}

extern "C" void vmap_vpf_thread_stats(vmap_vpf_stats *out)
{
    *out = *current_thread().stats;
}
