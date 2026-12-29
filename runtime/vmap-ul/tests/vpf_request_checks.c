/*
 * Checks how vmapk_driver treats bad and unusual requests from an unprivileged
 * process. Run in the disposable VM created by run_pf_probe_qemu.sh, not on
 * the host: with a driver that lacks the checks, this test crashes the kernel.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_ADDRS 256
#define FILE_PAGES 1024
#define PG 4096UL
#define UNPRIVILEGED_ID 65534
#define THREADS 8
#define THREAD_ROUNDS 200

struct lookup_req { unsigned long addr; uint32_t flag; };
struct vector_req { uint64_t addr[MAX_ADDRS], flag[MAX_ADDRS], addr_cnt; };
struct batch_req { uint64_t addr[MAX_ADDRS], cnt; };
#define LOOKUP _IOWR('T', 1, unsigned long)
#define BATCHPF _IOW('T', 2, unsigned long)
#define INIT _IO('T', 3)
#define PRINT_PROFILER _IO('T', 4)
#define VECTOR_LOOKUP _IOWR('T', 5, unsigned long)

#define REQUIRE(x) do { if (!(x)) { \
	fprintf(stderr, "FAIL line %d: %s (errno=%d)\n", __LINE__, #x, errno); \
	exit(1); } } while (0)
#define REQUIRE_ERRNO(call, expected) do { errno = 0; \
	REQUIRE((call) == -1); REQUIRE(errno == (expected)); } while (0)

static int dev;

struct test_file { int fd; unsigned char *map; unsigned tag; };

/* First word of every page identifies the file and the page. */
static uint64_t page_word(unsigned tag, uint64_t page)
{
	return ((uint64_t)tag << 32) | page;
}

static struct test_file make_file(const char *path, unsigned tag, size_t map_pages)
{
	struct test_file f = { .tag = tag };
	static unsigned char buf[PG];

	f.fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	REQUIRE(f.fd >= 0);
	for (uint64_t p = 0; p < FILE_PAGES; p++) {
		uint64_t w = page_word(tag, p);
		memcpy(buf, &w, sizeof(w));
		REQUIRE(write(f.fd, buf, PG) == (ssize_t)PG);
	}
	REQUIRE(fsync(f.fd) == 0);
	f.map = mmap(NULL, map_pages * PG, PROT_READ, MAP_SHARED, f.fd, 0);
	REQUIRE(f.map != MAP_FAILED);
	REQUIRE(madvise(f.map, map_pages * PG, MADV_RANDOM) == 0);
	return f;
}

static void evict(struct test_file *f)
{
	REQUIRE(madvise(f->map, FILE_PAGES * PG, MADV_DONTNEED) == 0);
	REQUIRE(posix_fadvise(f->fd, 0, 0, POSIX_FADV_DONTNEED) == 0);
}

static uint64_t page_addr(const struct test_file *f, uint64_t page)
{
	return (uint64_t)(uintptr_t)f->map + page * PG;
}

static int would_fault(uint64_t addr)
{
	struct lookup_req r = { .addr = addr, .flag = 99 };
	REQUIRE(ioctl(dev, LOOKUP, &r) == 0);
	REQUIRE(r.flag <= 1);
	return (int)r.flag;
}

static void check_page(const struct test_file *f, uint64_t page)
{
	uint64_t w;
	memcpy(&w, f->map + page * PG, sizeof(w));
	REQUIRE(w == page_word(f->tag, page));
}

static void test_rejected_requests(void)
{
	static struct vector_req v;
	static struct batch_req b;
	uint64_t bad[] = { MAX_ADDRS + 1, 100000, 1ULL << 40, UINT64_MAX };

	for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		v.addr_cnt = b.cnt = bad[i];
		REQUIRE_ERRNO(ioctl(dev, VECTOR_LOOKUP, &v), EINVAL);
		REQUIRE_ERRNO(ioctl(dev, BATCHPF, &b), EINVAL);
	}
	REQUIRE_ERRNO(ioctl(dev, VECTOR_LOOKUP, NULL), EFAULT);
	REQUIRE_ERRNO(ioctl(dev, BATCHPF, NULL), EFAULT);
	REQUIRE_ERRNO(ioctl(dev, LOOKUP, NULL), EFAULT);
	REQUIRE_ERRNO(ioctl(dev, PRINT_PROFILER), EPERM);
	REQUIRE_ERRNO(ioctl(dev, _IO('T', 99)), ENOTTY);
	b.cnt = 0;
	REQUIRE(ioctl(dev, BATCHPF, &b) == 0);
	puts("PASS rejected_requests");
}

static void test_full_batch(struct test_file *f)
{
	static struct batch_req b;

	evict(f);
	b.cnt = MAX_ADDRS;
	for (uint64_t i = 0; i < MAX_ADDRS; i++) {
		b.addr[i] = page_addr(f, i * 4 + 1);
		REQUIRE(would_fault(b.addr[i]) == 1);
	}
	REQUIRE(ioctl(dev, BATCHPF, &b) == 0);
	for (uint64_t i = 0; i < MAX_ADDRS; i++) {
		REQUIRE(would_fault(b.addr[i]) == 0);
		check_page(f, i * 4 + 1);
	}
	/* Pages that were not requested stay out. */
	REQUIRE(would_fault(page_addr(f, 3)) == 1);
	puts("PASS full_batch");
}

/* Valid pages of two files among addresses that cannot be served. */
static void test_mixed_batch(struct test_file *a, struct test_file *b_file)
{
	static struct batch_req b;
	void *hole = mmap(NULL, PG, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	void *anon = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	void *none = mmap(NULL, PG, PROT_NONE, MAP_SHARED, a->fd, 0);

	REQUIRE(hole != MAP_FAILED && anon != MAP_FAILED && none != MAP_FAILED);
	REQUIRE(munmap(hole, PG) == 0);
	uint64_t unusable[] = {
		(uintptr_t)hole, 0, (uintptr_t)anon, (uintptr_t)none,
		page_addr(a, FILE_PAGES + 2),	/* mapped, beyond end of file */
		0xffff888000000000ULL, UINT64_MAX,
	};
	size_t n_unusable = sizeof(unusable) / sizeof(unusable[0]);

	/* Put every kind of unusable address first once. */
	for (size_t first = 0; first < n_unusable; first++) {
		evict(a);
		evict(b_file);
		b.cnt = 0;
		b.addr[b.cnt++] = unusable[first];
		for (uint64_t p = 0; p < 60; p++) {
			b.addr[b.cnt++] = page_addr(a, p * 8);
			b.addr[b.cnt++] = page_addr(b_file, p * 8 + 5);
			b.addr[b.cnt++] = unusable[p % n_unusable];
		}
		b.addr[b.cnt++] = page_addr(a, 0);	/* duplicate */
		REQUIRE(ioctl(dev, BATCHPF, &b) == 0);
		for (uint64_t p = 0; p < 60; p++) {
			REQUIRE(would_fault(page_addr(a, p * 8)) == 0);
			REQUIRE(would_fault(page_addr(b_file, p * 8 + 5)) == 0);
			check_page(a, p * 8);
			check_page(b_file, p * 8 + 5);
		}
	}
	b.cnt = n_unusable;
	memcpy(b.addr, unusable, sizeof(unusable));
	REQUIRE(ioctl(dev, BATCHPF, &b) == 0);
	puts("PASS mixed_batch");
}

struct worker { pthread_t thread; struct test_file *f; unsigned seed; };

static void *worker_main(void *arg)
{
	struct worker *w = arg;
	struct batch_req b;

	/* Half of the threads rely on BATCHPF to create the controller. */
	if (w->seed & 1)
		REQUIRE(ioctl(dev, INIT) == 0);
	for (int round = 0; round < THREAD_ROUNDS; round++) {
		uint64_t pages[MAX_ADDRS];
		b.cnt = 1 + rand_r(&w->seed) % MAX_ADDRS;
		for (uint64_t i = 0; i < b.cnt; i++) {
			pages[i] = rand_r(&w->seed) % FILE_PAGES;
			b.addr[i] = page_addr(w->f, pages[i]);
		}
		REQUIRE(ioctl(dev, BATCHPF, &b) == 0);
		for (uint64_t i = 0; i < b.cnt; i++)
			check_page(w->f, pages[i]);
		if (round % 8 == 0)
			evict(w->f);
	}
	return NULL;
}

/* Threads created after INIT inherit the parent's controller pointer. */
static void test_threads(struct test_file *f)
{
	struct worker w[THREADS];

	REQUIRE(ioctl(dev, INIT) == 0);
	for (unsigned i = 0; i < THREADS; i++) {
		w[i].f = f;
		w[i].seed = i + 1;
		REQUIRE(pthread_create(&w[i].thread, NULL, worker_main, &w[i]) == 0);
	}
	for (unsigned i = 0; i < THREADS; i++)
		REQUIRE(pthread_join(w[i].thread, NULL) == 0);
	puts("PASS threads");
}

static void test_fork(struct test_file *f)
{
	int status;
	REQUIRE(ioctl(dev, INIT) == 0);
	pid_t pid = fork();
	REQUIRE(pid >= 0);
	if (pid == 0) {
		test_full_batch(f);
		exit(0);
	}
	REQUIRE(waitpid(pid, &status, 0) == pid);
	REQUIRE(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	test_full_batch(f);
	puts("PASS fork");
}

static long unreclaimable_slab_kb(void)
{
	char line[128];
	long kb = -1;
	FILE *fp = fopen("/proc/meminfo", "r");
	REQUIRE(fp != NULL);
	while (fgets(line, sizeof(line), fp))
		if (sscanf(line, "SUnreclaim: %ld", &kb) == 1)
			break;
	fclose(fp);
	REQUIRE(kb >= 0);
	return kb;
}

/* A second INIT used to leak 256 allocations. */
static void test_repeated_init(void)
{
	REQUIRE(ioctl(dev, INIT) == 0);
	long before = unreclaimable_slab_kb();
	for (int i = 0; i < 2000; i++)
		REQUIRE(ioctl(dev, INIT) == 0);
	long growth = unreclaimable_slab_kb() - before;
	printf("INIT x2000 slab_growth_kb=%ld\n", growth);
	REQUIRE(growth < 8192);
	puts("PASS repeated_init");
}

int main(void)
{
	REQUIRE(access("/.vmap-probe-isolated-vm", F_OK) == 0);
	/* Without this, a page left locked by the driver hangs the test. */
	alarm(90);
	REQUIRE(setgroups(0, NULL) == 0);
	REQUIRE(setresgid(UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID) == 0);
	REQUIRE(setresuid(UNPRIVILEGED_ID, UNPRIVILEGED_ID, UNPRIVILEGED_ID) == 0);
	dev = open("/dev/mybdev", O_RDWR);
	REQUIRE(dev >= 0);

	/* File a is mapped past its end, file b is not. */
	struct test_file a = make_file("/data/user/a.bin", 0xa, FILE_PAGES + 8);
	struct test_file b = make_file("/data/user/b.bin", 0xb, FILE_PAGES);

	test_rejected_requests();
	test_full_batch(&a);
	test_mixed_batch(&a, &b);
	test_threads(&b);
	test_fork(&a);
	test_repeated_init();

	/* Truncation needs every page lock and reference to be released. */
	REQUIRE(ftruncate(a.fd, 0) == 0 && ftruncate(b.fd, 0) == 0);
	puts("PASS truncate");
	puts("VPF_REQUEST_CHECKS_PASS");
	return 0;
}
