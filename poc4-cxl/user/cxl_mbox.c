// SPDX-License-Identifier: MIT
/*
 * cxl_mbox - talk to a CXL memory device's mailbox from user space.
 *
 *   cxl_mbox /dev/cxl/mem0 query       commands the kernel lets user space send
 *   cxl_mbox /dev/cxl/mem0 identify    Identify Memory Device (opcode 0x4000)
 *   cxl_mbox /dev/cxl/mem0 health      Get Health Info        (opcode 0x4200)
 *   cxl_mbox /dev/cxl/mem0 partition   Get Partition Info     (opcode 0x4100)
 *   cxl_mbox /dev/cxl/mem0 logs        Get Supported Logs + Command Effects Log
 *   cxl_mbox /dev/cxl/mem0 timestamp   Get Timestamp          (opcode 0x0300)
 *   cxl_mbox /dev/cxl/mem0 all
 *
 * The mailbox is a register block in a CXL device's BAR (CXL spec 8.2.8.4):
 * the host writes an opcode + payload, rings a doorbell, and reads back a
 * return code + output payload. It is how firmware and the OS manage a CXL
 * memory device (capacity, health, poison, events, firmware update).
 * Linux owns the mailbox; user space goes through the CXL_MEM_SEND_COMMAND
 * ioctl, which only allows a safe set of commands unless the kernel was
 * built with CONFIG_CXL_MEM_RAW_COMMANDS.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
/* the 6.8 uapi header uses kernel-only BIT()/GENMASK() in its flag macros */
#define BIT(n) (1u << (n))
#define GENMASK(h, l) (((~0u) << (l)) & (~0u >> (31 - (h))))
#include <linux/cxl_mem.h>

static int fd;

/* is command `id` enabled for user space on this device? (queried once) */
static int cmd_enabled(uint32_t id)
{
	static struct cxl_mem_query_commands *q;

	if (!q) {
		struct cxl_mem_query_commands q0 = { 0 };
		if (ioctl(fd, CXL_MEM_QUERY_COMMANDS, &q0) < 0)
			return 0;
		q = calloc(1, sizeof(*q) + q0.n_commands * sizeof(q->commands[0]));
		q->n_commands = q0.n_commands;
		if (ioctl(fd, CXL_MEM_QUERY_COMMANDS, q) < 0)
			return 0;
	}
	for (unsigned i = 0; i < q->n_commands; i++)
		if (q->commands[i].id == id)
			return q->commands[i].flags & CXL_MEM_COMMAND_FLAG_ENABLED;
	return 0;
}

/* the uapi header provides the command names: cxl_command_names[id].name */
#define cmd_name(id) ((id) < CXL_MEM_COMMAND_ID_MAX ? cxl_command_names[id].name : "?")

static uint16_t le16(const uint8_t *p) { return p[0] | p[1] << 8; }
static uint32_t le32(const uint8_t *p) { return le16(p) | (uint32_t)le16(p + 2) << 16; }
static uint64_t le64(const uint8_t *p) { return le32(p) | (uint64_t)le32(p + 4) << 32; }

/* send one mailbox command; returns output size or -1 */
static int send_cmd(uint32_t id, const void *in, uint32_t in_sz, void *out, uint32_t out_sz)
{
	struct cxl_send_command c;

	memset(&c, 0, sizeof(c));
	c.id = id;
	c.in.size = in_sz;
	c.in.payload = (uintptr_t)in;
	c.out.size = out_sz;
	c.out.payload = (uintptr_t)out;
	if (ioctl(fd, CXL_MEM_SEND_COMMAND, &c) < 0) {
		fprintf(stderr, "  %s: ioctl failed: %s\n", cmd_name(id), strerror(errno));
		return -1;
	}
	if (c.retval) {
		fprintf(stderr, "  %s: device returned code %u\n", cmd_name(id), c.retval);
		return -1;
	}
	return c.out.size;
}

static int do_query(void)
{
	struct cxl_mem_query_commands q0 = { 0 }, *q;

	if (ioctl(fd, CXL_MEM_QUERY_COMMANDS, &q0) < 0) {
		perror("CXL_MEM_QUERY_COMMANDS");
		return 1;
	}
	q = calloc(1, sizeof(*q) + q0.n_commands * sizeof(q->commands[0]));
	q->n_commands = q0.n_commands;
	ioctl(fd, CXL_MEM_QUERY_COMMANDS, q);
	printf("== %u commands available to user space ==\n", q->n_commands);
	for (unsigned i = 0; i < q->n_commands; i++) {
		struct cxl_command_info *ci = &q->commands[i];
		printf("  %-28s in %-6d out %-6d %s%s\n",
		       cmd_name(ci->id),
		       (int)ci->size_in, (int)ci->size_out,
		       ci->flags & CXL_MEM_COMMAND_FLAG_ENABLED ? "enabled" : "not-enabled",
		       ci->flags & CXL_MEM_COMMAND_FLAG_EXCLUSIVE ? ", kernel-exclusive" : "");
	}
	free(q);
	return 0;
}

static int do_identify(void)
{
	uint8_t o[0x43] = { 0 };

	if (send_cmd(CXL_MEM_COMMAND_ID_IDENTIFY, NULL, 0, o, sizeof(o)) < 0)
		return 1;
	printf("== Identify Memory Device ==\n");
	printf("  firmware revision       %.16s\n", (char *)o);
	printf("  total capacity          %llu MiB\n", (unsigned long long)le64(o + 0x10) * 256);
	printf("  volatile-only capacity  %llu MiB\n", (unsigned long long)le64(o + 0x18) * 256);
	printf("  persistent-only cap.    %llu MiB\n", (unsigned long long)le64(o + 0x20) * 256);
	printf("  partition alignment     %llu MiB\n", (unsigned long long)le64(o + 0x28) * 256);
	printf("  event log sizes         info %u, warn %u, fail %u, fatal %u\n",
	       le16(o + 0x30), le16(o + 0x32), le16(o + 0x34), le16(o + 0x36));
	printf("  label storage area      %u bytes\n", le32(o + 0x38));
	printf("  poison list max records %u\n", o[0x3c] | o[0x3d] << 8 | o[0x3e] << 16);
	printf("  inject poison limit     %u\n", le16(o + 0x3f));
	return 0;
}

static int do_health(void)
{
	uint8_t o[0x12] = { 0 };

	if (!cmd_enabled(CXL_MEM_COMMAND_ID_GET_HEALTH_INFO)) {
		printf("== Health Info: not implemented by this device (absent from its CEL) ==\n");
		return 0;
	}
	if (send_cmd(CXL_MEM_COMMAND_ID_GET_HEALTH_INFO, NULL, 0, o, sizeof(o)) < 0)
		return 1;
	printf("== Health Info ==\n");
	printf("  health status           0x%02x%s\n", o[0], o[0] ? " (attention!)" : " (ok)");
	printf("  media status            0x%02x\n", o[1]);
	printf("  additional status       0x%02x\n", o[2]);
	printf("  life used               %u%%\n", o[3]);
	printf("  device temperature      %d C\n", (int16_t)le16(o + 4));
	printf("  dirty shutdown count    %u\n", le32(o + 6));
	printf("  corrected volatile err  %u\n", le32(o + 10));
	printf("  corrected persist. err  %u\n", le32(o + 14));
	return 0;
}

static int do_partition(void)
{
	uint8_t o[32] = { 0 };

	if (send_cmd(CXL_MEM_COMMAND_ID_GET_PARTITION_INFO, NULL, 0, o, sizeof(o)) < 0)
		return 1;
	printf("== Partition Info ==\n");
	printf("  active volatile   %llu MiB, active persistent %llu MiB\n",
	       (unsigned long long)le64(o) * 256, (unsigned long long)le64(o + 8) * 256);
	printf("  next volatile     %llu MiB, next persistent   %llu MiB\n",
	       (unsigned long long)le64(o + 16) * 256, (unsigned long long)le64(o + 24) * 256);
	return 0;
}

static const char *opcode_name(uint16_t op)
{
	switch (op) {
	case 0x0001: return "Identify (generic)";
	case 0x0100: return "Get Event Records";
	case 0x0101: return "Clear Event Records";
	case 0x0102: return "Get Event Interrupt Policy";
	case 0x0103: return "Set Event Interrupt Policy";
	case 0x0200: return "Get FW Info";
	case 0x0201: return "Transfer FW";
	case 0x0202: return "Activate FW";
	case 0x0300: return "Get Timestamp";
	case 0x0301: return "Set Timestamp";
	case 0x0400: return "Get Supported Logs";
	case 0x0401: return "Get Log";
	case 0x4000: return "Identify Memory Device";
	case 0x4100: return "Get Partition Info";
	case 0x4101: return "Set Partition Info";
	case 0x4102: return "Get LSA";
	case 0x4103: return "Set LSA";
	case 0x4200: return "Get Health Info";
	case 0x4300: return "Get Poison List";
	case 0x4301: return "Inject Poison";
	case 0x4302: return "Clear Poison";
	case 0x4303: return "Get Scan Media Capabilities";
	case 0x4304: return "Scan Media";
	case 0x4305: return "Get Scan Media Results";
	case 0x4400: return "Sanitize";
	case 0x4401: return "Secure Erase";
	case 0x4800: return "Get DC Config";
	case 0x4801: return "Get DC Extent List";
	case 0x4802: return "Add DC Response";
	case 0x4803: return "Release DC";
	default:     return "";
	}
}

static int do_logs(void)
{
	uint8_t o[8 + 20 * 8] = { 0 };
	static const uint8_t cel_uuid[16] = { 0x0d, 0xa9, 0xc0, 0xb5, 0xbf, 0x41, 0x4b, 0x78,
					      0x8f, 0x79, 0x96, 0xb1, 0x62, 0x3b, 0x3f, 0x17 };
	uint32_t cel_size = 0;

	if (send_cmd(CXL_MEM_COMMAND_ID_GET_SUPPORTED_LOGS, NULL, 0, o, sizeof(o)) < 0)
		return 1;
	unsigned n = le16(o);
	printf("== Supported Logs: %u ==\n", n);
	for (unsigned i = 0; i < n && i < 8; i++) {
		uint8_t *e = o + 8 + 20 * i;
		int is_cel = !memcmp(e, cel_uuid, 16);
		printf("  log %u: uuid ", i);
		for (int k = 0; k < 16; k++)
			printf("%02x%s", e[k], (k == 3 || k == 5 || k == 7 || k == 9) ? "-" : "");
		printf(" size %u%s\n", le32(e + 16), is_cel ? "  <- Command Effects Log" : "");
		if (is_cel)
			cel_size = le32(e + 16);
	}
	if (!cel_size)
		return 0;

	/* Get Log input: uuid, offset, length */
	uint8_t in[24];
	uint8_t *cel = calloc(1, cel_size);
	memcpy(in, cel_uuid, 16);
	memset(in + 16, 0, 4);
	in[20] = cel_size & 0xff; in[21] = cel_size >> 8; in[22] = cel_size >> 16; in[23] = cel_size >> 24;
	if (send_cmd(CXL_MEM_COMMAND_ID_GET_LOG, in, sizeof(in), cel, cel_size) < 0)
		return 1;
	printf("== Command Effects Log: the opcodes this device implements ==\n");
	for (uint32_t i = 0; i + 4 <= cel_size; i += 4)
		printf("  0x%04x  effects 0x%04x  %s\n", le16(cel + i), le16(cel + i + 2),
		       opcode_name(le16(cel + i)));
	free(cel);
	return 0;
}

static int do_timestamp(void)
{
	uint8_t o[8];

	if (send_cmd(CXL_MEM_COMMAND_ID_GET_TIMESTAMP, NULL, 0, o, sizeof(o)) < 0)
		return 1;
	printf("== Timestamp: %llu ns (set by the kernel at probe) ==\n", (unsigned long long)le64(o));
	return 0;
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: %s /dev/cxl/memN query|identify|health|partition|logs|timestamp|all\n",
			argv[0]);
		return 2;
	}
	fd = open(argv[1], O_RDWR);
	if (fd < 0) {
		perror(argv[1]);
		return 1;
	}
	const char *c = argv[2];
	if (!strcmp(c, "query"))     return do_query();
	if (!strcmp(c, "identify"))  return do_identify();
	if (!strcmp(c, "health"))    return do_health();
	if (!strcmp(c, "partition")) return do_partition();
	if (!strcmp(c, "logs"))      return do_logs();
	if (!strcmp(c, "timestamp")) return do_timestamp();
	if (!strcmp(c, "all"))
		return do_query() | do_identify() | do_health() | do_partition() | do_logs() |
		       do_timestamp();
	fprintf(stderr, "unknown command %s\n", c);
	return 2;
}
