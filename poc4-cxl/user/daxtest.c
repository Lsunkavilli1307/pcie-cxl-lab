// SPDX-License-Identifier: MIT
/*
 * daxtest - map a CXL region through device-DAX and test it like memory.
 *
 *   daxtest /dev/dax0.0 [MiB]
 *
 * device-DAX gives user space a direct load/store mapping of the region:
 * every access goes CPU -> host bridge HDM decoder -> switch -> one of the
 * Type-3 devices, chosen by the interleave math (lesson 07).
 */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	size_t mib = argc > 2 ? strtoul(argv[2], NULL, 0) : 64;
	size_t len = mib << 20;
	int fd, errors = 0;

	if (argc < 2) {
		fprintf(stderr, "usage: %s /dev/daxX.Y [MiB]\n", argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDWR);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	uint64_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	size_t n = len / 8;
	double t0 = now();
	for (size_t i = 0; i < n; i++)
		p[i] = i * 0x9e3779b97f4a7c15ull ^ (uintptr_t)&p[i];
	double t1 = now();
	for (size_t i = 0; i < n; i++)
		if (p[i] != (i * 0x9e3779b97f4a7c15ull ^ (uintptr_t)&p[i]))
			errors++;
	double t2 = now();
	printf("daxtest: %zu MiB on %s: write %.0f MiB/s, read+verify %.0f MiB/s, %d errors\n",
	       mib, argv[1], mib / (t1 - t0), mib / (t2 - t1), errors);
	printf("%s\n", errors ? "DAXTEST FAILED" : "DAXTEST PASSED");
	munmap(p, len);
	close(fd);
	return errors ? 1 : 0;
}
