/* Run in the disposable VM created by run_pf_probe_qemu.sh, not on the host. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <unistd.h>

struct scalar_req { unsigned long addr; uint32_t flag; };
struct vector_req { uint64_t addr[256], flag[256], addr_cnt; };
#define SCALAR _IOWR('T', 1, unsigned long)
#define VECTOR _IOWR('T', 5, unsigned long)
#define PARAM "/sys/module/vmapk_driver/parameters/pf_probe_no_mark_accessed"
#define TRACE "/sys/kernel/tracing/"
#define REQUIRE(x) do { if (!(x)) { \
    fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #x, errno); \
    exit(1); } } while (0)

static void write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_TRUNC);
    REQUIRE(fd >= 0);
    size_t offset = 0, length = strlen(text);
    while (offset < length) {
        ssize_t count = write(fd, text + offset, length - offset);
        if (count <= 0) {
            fprintf(stderr, "write failed: %s offset=%zu count=%zd errno=%d\n",
                    path, offset, count, errno);
            REQUIRE(count > 0);
        }
        offset += (size_t)count;
    }
    REQUIRE(close(fd) == 0);
}

static uint64_t read_u64(int fd, uint64_t offset)
{
    uint64_t v;
    REQUIRE(pread(fd, &v, sizeof(v), (off_t)offset) == (ssize_t)sizeof(v));
    return v;
}

static uint32_t scalar(int dev, void *addr)
{
    struct scalar_req req = { .addr = (unsigned long)addr, .flag = 99 };
    REQUIRE(ioctl(dev, SCALAR, &req) == 0);
    return req.flag;
}

static int resident(void *p, size_t page_size)
{
    unsigned char bit = 0;
    REQUIRE(mincore(p, page_size, &bit) == 0);
    return bit & 1;
}

static void trace_start(void)
{
    char pid[32];
    snprintf(pid, sizeof(pid), "%d", getpid());
    write_text(TRACE "tracing_on", "0");
    write_text(TRACE "current_tracer", "nop");
    write_text(TRACE "set_ftrace_pid", pid);
    write_text(TRACE "set_ftrace_filter",
               "get_user_pages_remote*\nget_user_pages_fast_only\n"
               "follow_page_pte*\n__pte_offset_map_lock*\n"
               "folio_mark_accessed\nhandle_mm_fault\n");
    write_text(TRACE "trace", "");
    write_text(TRACE "current_tracer", "function");
    write_text(TRACE "tracing_on", "1");
}

static void trace_check(int no_mark)
{
    char line[1024];
    unsigned old = 0, new_api = 0, fast = 0, pte = 0, lock = 0, mark = 0, fault = 0;
    write_text(TRACE "tracing_on", "0");
    FILE *fp = fopen(TRACE "trace", "r");
    REQUIRE(fp != NULL);
    while (fgets(line, sizeof(line), fp)) {
        if (line[0] == '#') continue;
        char *arrow = strstr(line, " <-");
        if (arrow) *arrow = '\0'; /* Count callee, never its caller. */
        new_api += strstr(line, "get_user_pages_remote_nofault_no_mark") != NULL;
        old += strstr(line, "get_user_pages_remote ") != NULL;
        /* A function tracer line may end immediately after the symbol. */
        if (!strstr(line, "get_user_pages_remote_nofault_no_mark") &&
            !strstr(line, "get_user_pages_remote_common") &&
            strstr(line, "get_user_pages_remote") && !strstr(line, "get_user_pages_remote ")) old++;
        fast += strstr(line, "get_user_pages_fast_only") != NULL;
        pte += strstr(line, "follow_page_pte") != NULL;
        lock += strstr(line, "__pte_offset_map_lock") != NULL;
        mark += strstr(line, "folio_mark_accessed") != NULL;
        fault += strstr(line, "handle_mm_fault") != NULL;
    }
    fclose(fp);
    printf("TRACE no_mark=%d old=%u new=%u fast=%u follow_pte=%u pte_lock=%u mark=%u fault=%u\n",
           no_mark, old, new_api, fast, pte, lock, mark, fault);
    REQUIRE(fast == 0 && fault == 0 && pte > 0 && lock > 0);
    REQUIRE(no_mark ? (new_api > 0 && old == 0 && mark == 0)
                    : (old > 0 && new_api == 0 && mark > 0));
}

static void run_mode(int dev, int no_mark, void *hot, void *cold, void *denied,
                     int flags_fd, uint64_t pfn, size_t page_size)
{
    struct vector_req v = {0};
    struct rusage before, after;
    unsigned expected_ref = no_mark ? 0 : 1;
    write_text(PARAM, no_mark ? "1" : "0");
    REQUIRE(scalar(dev, hot) == 0);
    REQUIRE(scalar(dev, cold) == 1);
    REQUIRE(scalar(dev, denied) == 1);
    /* Preserve the driver's existing scalar invalid-address ABI. */
    REQUIRE(scalar(dev, (void *)~0UL) == 0);
    v.addr_cnt = 4;
    v.addr[0] = (uintptr_t)hot;
    v.addr[1] = (uintptr_t)cold;
    v.addr[2] = (uintptr_t)denied;
    v.addr[3] = ~0ULL;
    REQUIRE(ioctl(dev, VECTOR, &v) == 0);
    REQUIRE(v.flag[0] == 0 && v.flag[1] == 1 && v.flag[2] == 1 && v.flag[3] == 1);

    write_text("/proc/self/clear_refs", "1");
    REQUIRE(((read_u64(flags_fd, pfn * 8) >> 2) & 1) == 0);
    REQUIRE(scalar(dev, hot) == 0);
    REQUIRE(((read_u64(flags_fd, pfn * 8) >> 2) & 1) == expected_ref);

    write_text("/proc/self/clear_refs", "1");
    REQUIRE(((read_u64(flags_fd, pfn * 8) >> 2) & 1) == 0);
    REQUIRE(ioctl(dev, VECTOR, &v) == 0);
    REQUIRE(((read_u64(flags_fd, pfn * 8) >> 2) & 1) == expected_ref);
    printf("REFERENCED no_mark=%d scalar_and_vector_after=%u\n", no_mark, expected_ref);

    /* Exercise the full ABI capacity, including the last address/flag slot. */
    v.addr_cnt = 256;
    for (unsigned i = 0; i < 256; i++) v.addr[i] = (uintptr_t)(i & 1 ? cold : hot);
    REQUIRE(ioctl(dev, VECTOR, &v) == 0);
    for (unsigned i = 0; i < 256; i++) REQUIRE(v.flag[i] == (i & 1));
    v.addr_cnt = 0;
    REQUIRE(ioctl(dev, VECTOR, &v) == 0);

    /* Warm code/request buffers, without accessing the cold target mapping. */
    for (unsigned i = 0; i < 1000; i++) REQUIRE(scalar(dev, cold) == 1);
    REQUIRE(resident(cold, page_size) == 0);
    REQUIRE(getrusage(RUSAGE_SELF, &before) == 0);
    REQUIRE(getrusage(RUSAGE_SELF, &after) == 0);
    REQUIRE(getrusage(RUSAGE_SELF, &before) == 0);
    for (unsigned i = 0; i < 10000; i++) REQUIRE(scalar(dev, cold) == 1);
    REQUIRE(getrusage(RUSAGE_SELF, &after) == 0);
    REQUIRE(resident(cold, page_size) == 0);
    printf("NOFAULT no_mark=%d minflt_delta=%ld majflt_delta=%ld resident=0\n",
           no_mark, after.ru_minflt - before.ru_minflt, after.ru_majflt - before.ru_majflt);
    REQUIRE(after.ru_minflt == before.ru_minflt && after.ru_majflt == before.ru_majflt);

    v.addr_cnt = 2;
    v.addr[0] = (uintptr_t)hot;
    v.addr[1] = (uintptr_t)cold;
    trace_start();
    REQUIRE(scalar(dev, hot) == 0);
    REQUIRE(scalar(dev, cold) == 1);
    REQUIRE(ioctl(dev, VECTOR, &v) == 0);
    trace_check(no_mark);
    printf("MODE_PASS no_mark=%d\n", no_mark);
}

int main(void)
{
    REQUIRE(access("/.vmap-probe-isolated-vm", F_OK) == 0);
    size_t page_size = (size_t)sysconf(_SC_PAGESIZE);
    int dev = open("/dev/mybdev", O_RDWR);
    REQUIRE(dev >= 0);
    char version[80] = {0};
    int version_fd = open("/sys/module/vmapk_driver/version", O_RDONLY);
    REQUIRE(version_fd >= 0 && read(version_fd, version, sizeof(version)-1) > 0);
    REQUIRE(strstr(version, "remote-gup-no-touch-v2-checked") != NULL);
    close(version_fd);
    char *buf = calloc(1, page_size);
    REQUIRE(buf != NULL);
    int hotfd = open("/data/hot.bin", O_RDWR | O_CREAT | O_TRUNC, 0600);
    int coldfd = open("/data/cold.bin", O_RDWR | O_CREAT | O_TRUNC, 0600);
    REQUIRE(hotfd >= 0 && coldfd >= 0);
    REQUIRE(write(hotfd, buf, page_size) == (ssize_t)page_size);
    REQUIRE(write(coldfd, buf, page_size) == (ssize_t)page_size);
    REQUIRE(fsync(hotfd) == 0 && fsync(coldfd) == 0);
    REQUIRE(posix_fadvise(coldfd, 0, page_size, POSIX_FADV_DONTNEED) == 0);
    void *hot = mmap(NULL, page_size, PROT_READ, MAP_SHARED, hotfd, 0);
    void *cold = mmap(NULL, page_size, PROT_READ, MAP_SHARED, coldfd, 0);
    void *denied = mmap(NULL, page_size, PROT_NONE, MAP_SHARED, hotfd, 0);
    REQUIRE(hot != MAP_FAILED && cold != MAP_FAILED && denied != MAP_FAILED);
    REQUIRE(madvise(hot, page_size, MADV_NOHUGEPAGE) == 0);
    REQUIRE(madvise(cold, page_size, MADV_NOHUGEPAGE) == 0);
    REQUIRE(*(volatile char *)hot == 0);
    REQUIRE(resident(cold, page_size) == 0);
    int pm = open("/proc/self/pagemap", O_RDONLY);
    int kf = open("/proc/kpageflags", O_RDONLY);
    REQUIRE(pm >= 0 && kf >= 0);
    uint64_t entry = read_u64(pm, ((uintptr_t)hot / page_size) * 8);
    REQUIRE(entry & (1ULL << 63));
    uint64_t pfn = entry & ((1ULL << 55) - 1);
    REQUIRE(pfn != 0);
    /* Start with no-mark, then the original marking mode, then switch back. */
    run_mode(dev, 1, hot, cold, denied, kf, pfn, page_size);
    run_mode(dev, 0, hot, cold, denied, kf, pfn, page_size);
    run_mode(dev, 1, hot, cold, denied, kf, pfn, page_size);
    write_text(PARAM, "0");
    puts("PF_PROBE_SELFTEST_PASS");
    return 0;
}
