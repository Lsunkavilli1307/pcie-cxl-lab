// SPDX-License-Identifier: MIT
/*
 * numatest - allocate memory on a given NUMA node (the CXL memory tier),
 * use it, and prove where the pages really live.
 *
 *   numatest <node> [MiB]
 *
 * Uses the raw mbind() and move_pages() system calls, the same ones libnuma
 * (numactl) and memory-tiering software use underneath.
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define MPOL_BIND       2
#define MPOL_MF_STRICT  (1 << 0)

static double now(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: %s <node> [MiB]\n", argv[0]);
		return 2;
	}
	int node = atoi(argv[1]);
	size_t mib = argc > 2 ? strtoul(argv[2], NULL, 0) : 64;
	size_t len = mib << 20, page = sysconf(_SC_PAGESIZE);
	unsigned long mask = 1ul << node;

	uint8_t *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	/* policy: pages of this range may ONLY come from `node` */
	if (syscall(SYS_mbind, p, len, MPOL_BIND, &mask, sizeof(mask) * 8, MPOL_MF_STRICT)) {
		perror("mbind");
		return 1;
	}
	double t0 = now();
	for (size_t i = 0; i < len; i += 8)
		*(uint64_t *)(p + i) = i ^ 0x5a5a5a5a5a5a5a5aull;   /* first touch allocates */
	double t1 = now();
	int errors = 0;
	for (size_t i = 0; i < len; i += 8)
		errors += *(uint64_t *)(p + i) != (i ^ 0x5a5a5a5a5a5a5a5aull);
	double t2 = now();

	/* move_pages with nodes == NULL only *reports* the node of each page */
	size_t npages = len / page, on_node = 0;
	void **pages = malloc(npages * sizeof(void *));
	int *status = malloc(npages * sizeof(int));
	for (size_t i = 0; i < npages; i++)
		pages[i] = p + i * page;
	if (syscall(SYS_move_pages, 0, npages, pages, NULL, status, 0)) {
		perror("move_pages");
		return 1;
	}
	for (size_t i = 0; i < npages; i++)
		on_node += status[i] == node;

	printf("numatest: %zu MiB bound to node %d: write %.0f MiB/s, verify %.0f MiB/s, "
	       "%zu/%zu pages on node %d, %d errors\n", mib, node, mib / (t1 - t0), mib / (t2 - t1),
	       on_node, npages, node, errors);
	int ok = !errors && on_node == npages;
	printf("%s\n", ok ? "NUMATEST PASSED" : "NUMATEST FAILED");
	return ok ? 0 : 1;
}
