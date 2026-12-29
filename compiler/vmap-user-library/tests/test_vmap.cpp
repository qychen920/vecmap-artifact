// Tests vmap_vpf against a stand-in for the kernel module. Runs on any kernel.
#include "vmap/vmap.h"
#include "vmap.hpp"

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <set>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

#define CHECK(x) \
    do { if (!(x)) { std::fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); std::exit(1); } } while (0)

static thread_local std::set<uint64_t> resident;
static thread_local unsigned lookups, batches;

extern "C" int ioctl(int, unsigned long request, ...) noexcept
{
    va_list ap;
    va_start(ap, request);
    void *arg = va_arg(ap, void *);
    va_end(ap);
    if (request == IOCTL_VMAPK_VECTOR_LOOKUP) {
        auto *r = static_cast<vmapk_vector_lookup_req *>(arg);
        ++lookups;
        CHECK(r->addr_cnt >= 1 && r->addr_cnt <= MAX_PFPA_ADDR_NUM);
        CHECK(std::set<uint64_t>(r->addr, r->addr + r->addr_cnt).size() == r->addr_cnt);
        for (uint64_t i = 0; i < r->addr_cnt; ++i) {
            CHECK(r->addr[i] % 4096 == 0);
            r->flag[i] = !resident.count(r->addr[i]);
        }
    } else if (request == IOCTL_VMAPK_BATCHPF) {
        auto *r = static_cast<vmapk_batch_pf_req *>(arg);
        ++batches;
        for (uint64_t i = 0; i < r->pfpa_cnt; ++i)
            CHECK(resident.insert(r->pfpa_addrs[i]).second);
    } else {
        CHECK(!"unexpected ioctl");
    }
    return 0;
}

template <typename T>
static void values(size_t lanes, size_t stride)
{
    std::vector<T> data(lanes * stride + 1), out(lanes + 1, T(99));
    std::vector<const void *> addresses(lanes);
    for (size_t i = 0; i < data.size(); ++i)
        data[i] = T(i * 7 + 3);
    for (size_t i = 0; i < lanes; ++i)
        addresses[i] = &data[(lanes - 1 - i) * stride];
    CHECK(vmap_vpf(addresses.data(), out.data(), lanes, sizeof(T)) == 0);
    for (size_t i = 0; i < lanes; ++i)
        CHECK(out[i] == data[(lanes - 1 - i) * stride]);
    CHECK(out[lanes] == T(99));  // nothing is written past the active lanes
}

int main()
{
    const std::string stats_file = "/tmp/test_vmap." + std::to_string(getpid());
    const char *policy = std::getenv("VMAP_POLICY");
    const bool always = policy && std::string(policy) == "always";
    setenv("VMAP_DEVICE", "/dev/null", 1);
    setenv("VMAP_STATS_FILE", stats_file.c_str(), 1);

    for (size_t lanes : {1, 2, 63, 127, 128, 256})
        for (size_t stride : {1, 5, 600}) {
            values<uint8_t>(lanes, stride);
            values<uint16_t>(lanes, stride);
            values<uint32_t>(lanes, stride);
            values<uint64_t>(lanes, stride);
            values<float>(lanes, stride);
            values<double>(lanes, stride);
        }
    CHECK(lookups > 0 && batches > 0);

    char c = 1, o = 0;
    std::vector<const void *> a(257, &c);
    CHECK(vmap_vpf(a.data(), &o, 1, 3) != 0);
    CHECK(vmap_vpf(a.data(), &o, 257, 1) != 0);
    CHECK(vmap_vpf(a.data(), &o, 0, 1) == 0 && o == 0);

    // Resident pages: the adaptive policy stops looking them up.
    std::thread([&] {
        for (int i = 0; i < 20000; ++i)
            CHECK(vmap_vpf(a.data(), &o, 1, 1) == 0 && o == 1);
        vmap_vpf_stats s;
        vmap_vpf_thread_stats(&s);
        CHECK(s.calls == 20000 && s.lanes == 20000 && s.lookups == lookups);
        CHECK(s.skipped + s.lookups == s.calls && s.batches == batches && s.pages == 1);
        CHECK(always ? s.skipped == 0 : s.skipped > 18000);
    }).join();

    std::vector<vmap_vpf_stats> file(4096);
    std::FILE *f = std::fopen(stats_file.c_str(), "rb");
    CHECK(f && std::fread(file.data(), sizeof(file[0]), file.size(), f) == file.size());
    CHECK(file[0].calls > 0 && file[1].calls == 20000 && file[2].calls == 0);
    std::fclose(f);
    unlink(stats_file.c_str());
    std::puts("ok");
}
