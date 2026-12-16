// SPDX-License-Identifier: MIT
/* edu_test - exercises /dev/edu and prints PASS/FAIL per check */
#include <stdio.h>
#include <stdint.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include "../driver/edu_uapi.h"

static int fails;
#define CHECK(cond, fmt, ...) do { \
	int ok_ = (cond); fails += !ok_; \
	printf("[%s] " fmt "\n", ok_ ? "PASS" : "FAIL", ##__VA_ARGS__); } while (0)

static uint32_t fact(uint32_t n) { uint32_t r = 1; while (n > 1) r *= n--; return r; }

int main(void)
{
	struct edu_info info;
	int fd = open("/dev/edu", O_RDWR);

	if (fd < 0) { perror("open /dev/edu"); return 1; }

	CHECK(ioctl(fd, EDU_IOC_INFO, &info) == 0, "info ioctl");
	CHECK((info.id & 0xff) == 0xed, "id register 0x%08x ends in 0xed", info.id);
	CHECK(info.liveness == ~0x12345678u, "liveness: wrote 0x12345678, read 0x%08x", info.liveness);
	printf("       interrupt mode: %s\n", info.msi ? "MSI" : "INTx");

	for (uint32_t n = 0; n <= 12; n += 3) {
		struct edu_fact f = { .n = n };
		int r = ioctl(fd, EDU_IOC_FACTORIAL, &f);
		CHECK(r == 0 && f.result == fact(n), "factorial(%u) = %u (expect %u)", n, f.result, fact(n));
	}

	uint32_t lens[] = { 1, 64, 1000, 4096 };
	for (unsigned i = 0; i < sizeof(lens) / sizeof(lens[0]); i++) {
		struct edu_dma_test d = { .len = lens[i] };
		int r = ioctl(fd, EDU_IOC_DMA_TEST, &d);
		CHECK(r == 0 && d.mismatches == 0, "DMA round trip %u bytes, %u mismatches", lens[i], d.mismatches);
	}
	struct edu_dma_test bad = { .len = 5000 };
	CHECK(ioctl(fd, EDU_IOC_DMA_TEST, &bad) < 0, "DMA of 5000 bytes rejected (device buffer is 4 KiB)");

	ioctl(fd, EDU_IOC_INFO, &info);
	CHECK(info.irq_count >= 13, "interrupts handled: %u", info.irq_count);

	close(fd);
	printf("%s: %d failure(s)\n", fails ? "EDU TEST FAILED" : "EDU TEST PASSED", fails);
	return fails ? 1 : 0;
}
