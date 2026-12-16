// SPDX-License-Identifier: MIT
/*
 * vaccel_tool - user-space client for /dev/vaccelN
 *
 *   vaccel_tool [-d /dev/vaccel0] info
 *   vaccel_tool [-d ...] selftest          functional tests, PASS/FAIL per check
 *   vaccel_tool [-d ...] bench             latency + DMA throughput numbers
 *   vaccel_tool [-d ...] inject <1..4>     fault injection (see vaccel_hw.h)
 *   vaccel_tool [-d ...] submit-nop        one NOP job, prints result (used by POC 3)
 *   vaccel_tool [-d ...] reset
 *   vaccel_tool [-d ...] hold <sec>        keep device open (hot-unplug test)
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include "vaccel_hw.h"
#include "vaccel_uapi.h"

static int fd = -1;
static uint8_t *host;           /* mmap of our DMA host buffer */
static volatile uint8_t *dev;   /* mmap of BAR2 device memory */
static size_t devsz;
static int fails;

#define CHECK(cond, fmt, ...) do { \
	int ok_ = !!(cond); fails += !ok_; \
	printf("[%s] " fmt "\n", ok_ ? "PASS" : "FAIL", ##__VA_ARGS__); } while (0)

/* ---------------------------------------------------------------- helpers */

static uint32_t crc32_sw(const uint8_t *p, size_t n)
{
	static uint32_t t[256];
	uint32_t c = 0xffffffffu;

	if (!t[1])
		for (uint32_t i = 0; i < 256; i++) {
			uint32_t v = i;
			for (int k = 0; k < 8; k++)
				v = (v & 1) ? 0xedb88320u ^ (v >> 1) : v >> 1;
			t[i] = v;
		}
	while (n--)
		c = t[(c ^ *p++) & 0xff] ^ (c >> 8);
	return c ^ 0xffffffffu;
}

static double now_ns(void)
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec * 1e9 + ts.tv_nsec;
}

static int submit(struct vaccel_job *jobs, unsigned n, uint64_t *elapsed)
{
	struct vaccel_submit s = { .jobs = (uintptr_t)jobs, .count = n };
	int r = ioctl(fd, VACCEL_IOC_SUBMIT, &s);

	if (elapsed)
		*elapsed = s.elapsed_ns;
	return r < 0 ? -errno : 0;
}

static int run1(uint32_t op, uint32_t flags, uint64_t src, uint64_t dst,
		uint32_t len, uint32_t arg, struct vaccel_job *out)
{
	struct vaccel_job j = { .opcode = op, .flags = flags, .src = src,
				.dst = dst, .len = len, .arg = arg };
	int r = submit(&j, 1, NULL);

	if (out)
		*out = j;
	return r ? r : (j.status == VACCEL_ST_OK ? 0 : -1000 - (int)j.status);
}

static void map_buffers(void)
{
	struct vaccel_info in;

	ioctl(fd, VACCEL_IOC_INFO, &in);
	devsz = (size_t)in.devmem_mb << 20;
	host = mmap(NULL, VACCEL_HOSTBUF_SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    VACCEL_MMAP_HOSTBUF);
	dev = mmap(NULL, devsz, PROT_READ | PROT_WRITE, MAP_SHARED, fd, VACCEL_MMAP_DEVMEM);
	if (host == MAP_FAILED || dev == MAP_FAILED) {
		perror("mmap");
		exit(1);
	}
}

/* ---------------------------------------------------------------- commands */

static int cmd_info(void)
{
	struct vaccel_info in;

	if (ioctl(fd, VACCEL_IOC_INFO, &in) < 0) {
		perror("VACCEL_IOC_INFO");
		return 1;
	}
	printf("id          0x%08x (%.4s)\n", in.id, (char *)&in.id);
	printf("version     %u.%u\n", in.version >> 16, in.version & 0xffff);
	printf("caps        0x%x%s%s%s%s\n", in.caps,
	       in.caps & VACCEL_CAPS_MSIX ? " MSIX" : "", in.caps & VACCEL_CAPS_AER ? " AER" : "",
	       in.caps & VACCEL_CAPS_FLR ? " FLR" : "", in.caps & VACCEL_CAPS_DMA64 ? " DMA64" : "");
	printf("devmem      %u MiB\n", in.devmem_mb);
	printf("ring        %u descriptors\n", in.ring_size);
	printf("interrupts  %s (done %u, error %u)\n", in.irq_mode ? "MSI-X" : "INTx",
	       in.irqs_done, in.irqs_error);
	printf("completed   %u\n", in.completed);
	printf("temperature %u.%03u C\n", in.temp_mc / 1000, in.temp_mc % 1000);
	printf("recoveries  %u, AER events %u\n", in.recoveries, in.aer_events);
	return 0;
}

static int cmd_selftest(void)
{
	struct vaccel_info in;
	struct vaccel_job j;
	const uint32_t N = 1 << 20;     /* 1 MiB test size */
	int r;

	CHECK(ioctl(fd, VACCEL_IOC_INFO, &in) == 0 && in.id == VACCEL_ID_VALUE,
	      "device ID reads 'VACC'");
	map_buffers();
	CHECK(devsz >= 2 * N, "device memory is %zu MiB", devsz >> 20);

	/* NOP: the simplest round trip through ring, doorbell, fence, IRQ */
	CHECK(run1(VACCEL_OP_NOP, 0, 0, 0, 0, 0, NULL) == 0, "NOP completes");

	/* FILL host memory, check from the CPU */
	memset(host, 0, N);
	r = run1(VACCEL_OP_FILL, 0, 0, 0, N, 0xA5A5C3C3, NULL);
	int ok = r == 0;
	for (uint32_t i = 0; ok && i < N; i += 4)
		ok = *(uint32_t *)(host + i) == 0xA5A5C3C3;
	CHECK(ok, "FILL 1 MiB of host memory (device writes RAM)");

	/* H2D copy, verified by reading BAR2 directly from the CPU */
	for (uint32_t i = 0; i < N; i++)
		host[i] = (uint8_t)(i * 31 + 7);
	r = run1(VACCEL_OP_COPY, VACCEL_JOB_DST_DEV, 0, 0, N, 0, NULL);
	ok = r == 0;
	for (uint32_t i = 0; ok && i < N; i++)
		ok = dev[i] == (uint8_t)(i * 31 + 7);
	CHECK(ok, "COPY host->device 1 MiB, verified through BAR2 mmap");

	/* D2D then D2H, compare with the original */
	r = run1(VACCEL_OP_COPY, VACCEL_JOB_SRC_DEV | VACCEL_JOB_DST_DEV, 0, N, N, 0, NULL);
	CHECK(r == 0, "COPY device->device 1 MiB");
	memset(host + N, 0, N);
	r = run1(VACCEL_OP_COPY, VACCEL_JOB_SRC_DEV, N, N, N, 0, NULL);
	CHECK(r == 0 && memcmp(host, host + N, N) == 0, "COPY device->host 1 MiB matches original");

	/* CRC32 computed by the device vs by the CPU */
	r = run1(VACCEL_OP_CRC32, 0, 0, 0, N, 0, &j);
	uint32_t want = crc32_sw(host, N);
	CHECK(r == 0 && j.result == want, "CRC32 of host data: device 0x%08x cpu 0x%08x", j.result, want);

	/* CPU writes BAR2 directly, device checksums it */
	for (uint32_t i = 0; i < 4096; i++)
		dev[0x10000 + i] = (uint8_t)(i ^ 0x5a);
	for (uint32_t i = 0; i < 4096; i++)
		host[i] = (uint8_t)(i ^ 0x5a);
	r = run1(VACCEL_OP_CRC32, VACCEL_JOB_SRC_DEV, 0x10000, 0, 4096, 0, &j);
	CHECK(r == 0 && j.result == crc32_sw(host, 4096), "CRC32 of data the CPU wrote into BAR2");

	/* SCALE "compute kernel" on u32 elements */
	uint32_t *v = (uint32_t *)host;
	for (uint32_t i = 0; i < 1024; i++)
		v[i] = i;
	r = run1(VACCEL_OP_SCALE, 0, 0, 8192, 4096, 3, NULL);
	ok = r == 0;
	for (uint32_t i = 0; ok && i < 1024; i++)
		ok = v[2048 + i] == i * 3;
	CHECK(ok, "SCALE x3 on 1024 u32 elements");

	/* batch: 64 descriptors, one doorbell, one interrupt */
	struct vaccel_info before, after;
	struct vaccel_job b[VACCEL_MAX_BATCH];
	ioctl(fd, VACCEL_IOC_INFO, &before);
	for (int i = 0; i < VACCEL_MAX_BATCH; i++)
		b[i] = (struct vaccel_job){ .opcode = VACCEL_OP_FILL, .dst = i * 4096,
					    .len = 4096, .arg = 0x1000u + i };
	r = submit(b, VACCEL_MAX_BATCH, NULL);
	ioctl(fd, VACCEL_IOC_INFO, &after);
	ok = r == 0;
	for (int i = 0; ok && i < VACCEL_MAX_BATCH; i++)
		ok = b[i].status == VACCEL_ST_OK && *(uint32_t *)(host + i * 4096 + 100) == 0x1000u + i;
	CHECK(ok, "batch of 64 FILL jobs with one doorbell");
	CHECK(after.irqs_done - before.irqs_done == 1, "batch raised exactly %u completion interrupt(s)",
	      after.irqs_done - before.irqs_done);

	/* many batches: ring wrap-around (ring has 256 slots) */
	ok = 1;
	for (int k = 0; ok && k < 10; k++)
		ok = submit(b, VACCEL_MAX_BATCH, NULL) == 0;
	CHECK(ok, "640 more descriptors: ring wraps around correctly");

	/* driver must reject anything outside the caller's buffers */
	CHECK(run1(VACCEL_OP_COPY, 0, VACCEL_HOSTBUF_SIZE - 16, 0, 64, 0, NULL) == -EINVAL,
	      "out-of-bounds host offset rejected by driver (-EINVAL)");
	CHECK(run1(VACCEL_OP_COPY, VACCEL_JOB_DST_DEV, 0, devsz, 4, 0, NULL) == -EINVAL,
	      "out-of-bounds device offset rejected by driver (-EINVAL)");
	CHECK(run1(77, 0, 0, 0, 0, 0, NULL) == -EINVAL, "unknown opcode rejected (-EINVAL)");
	CHECK(run1(VACCEL_OP_FILL, 0, 0, 0, 6, 0, NULL) == -1000 - VACCEL_ST_BAD_LEN,
	      "unaligned FILL length reported by the device as BAD_LEN");

	ioctl(fd, VACCEL_IOC_INFO, &in);
	CHECK(in.irqs_error >= 1, "device error interrupt was delivered (%u)", in.irqs_error);
	printf("%s: %d failure(s), interrupts via %s\n", fails ? "VACCEL SELFTEST FAILED" :
	       "VACCEL SELFTEST PASSED", fails, in.irq_mode ? "MSI-X" : "INTx");
	return fails ? 1 : 0;
}

static int cmd_bench(void)
{
	const int iters = 200;
	uint64_t el, sum = 0, mn = ~0ull;
	struct vaccel_job j;

	map_buffers();
	for (int i = 0; i < iters; i++) {
		j = (struct vaccel_job){ .opcode = VACCEL_OP_NOP };
		if (submit(&j, 1, &el))
			return 1;
		sum += el;
		mn = el < mn ? el : mn;
	}
	printf("NOP round trip (doorbell -> IRQ -> wake): avg %.1f us, min %.1f us over %d\n",
	       sum / 1e3 / iters, mn / 1e3, iters);

	const uint32_t len = VACCEL_HOSTBUF_SIZE;
	for (int dir = 0; dir < 2; dir++) {
		double t0 = now_ns();
		for (int i = 0; i < 20; i++) {
			j = (struct vaccel_job){ .opcode = VACCEL_OP_COPY, .len = len,
				.flags = dir ? VACCEL_JOB_SRC_DEV : VACCEL_JOB_DST_DEV };
			if (submit(&j, 1, NULL) || j.status != VACCEL_ST_OK)
				return 1;
		}
		double s = (now_ns() - t0) / 1e9;
		printf("COPY %s: %.1f MiB/s (20 x 4 MiB; emulated, so this measures QEMU, not PCIe)\n",
		       dir ? "device->host" : "host->device", 20 * 4 / s);
	}
	return 0;
}

int main(int argc, char **argv)
{
	const char *path = "/dev/vaccel0";
	int a = 1;

	if (argc > 2 && !strcmp(argv[1], "-d")) {
		path = argv[2];
		a = 3;
	}
	if (a >= argc) {
		fprintf(stderr, "usage: %s [-d dev] info|selftest|bench|inject N|submit-nop|reset\n", argv[0]);
		return 2;
	}
	fd = open(path, O_RDWR);
	if (fd < 0) {
		perror(path);
		return 1;
	}
	const char *c = argv[a];
	if (!strcmp(c, "info"))
		return cmd_info();
	if (!strcmp(c, "selftest"))
		return cmd_selftest();
	if (!strcmp(c, "bench"))
		return cmd_bench();
	if (!strcmp(c, "inject") && a + 1 < argc) {
		uint32_t w = strtoul(argv[a + 1], NULL, 0);
		if (ioctl(fd, VACCEL_IOC_INJECT, &w) < 0) {
			perror("inject");
			return 1;
		}
		printf("injected fault %u\n", w);
		return 0;
	}
	if (!strcmp(c, "submit-nop")) {
		struct vaccel_job j = { .opcode = VACCEL_OP_NOP };
		uint64_t el;
		int r = submit(&j, 1, &el);
		printf("submit-nop: %s (%s), %.1f us\n", r ? "error" : "ok",
		       r ? strerror(-r) : "status OK", el / 1e3);
		return r ? 1 : 0;
	}
	if (!strcmp(c, "hold") && a + 1 < argc) {
		/* keep the device open and mapped across a hot-unplug, then try to use it */
		map_buffers();
		printf("hold: device open and mapped, sleeping %s s\n", argv[a + 1]);
		fflush(stdout);
		sleep(atoi(argv[a + 1]));
		struct vaccel_job j = { .opcode = VACCEL_OP_NOP };
		int r = submit(&j, 1, NULL);
		printf("hold: submit after sleep -> %s\n", r ? strerror(-r) : "ok");
		return 0;
	}
	if (!strcmp(c, "reset"))
		return ioctl(fd, VACCEL_IOC_RESET) < 0 ? 1 : 0;
	fprintf(stderr, "unknown command %s\n", c);
	return 2;
}
