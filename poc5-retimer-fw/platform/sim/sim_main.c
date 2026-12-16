/*
 * sim_main.c - run the retimer firmware core on a PC.
 *
 * The simulator replaces three pieces of hardware:
 *   flash   -> a 256 KiB file (persists across "reboots" and runs)
 *   I2C     -> a Unix socket carrying I2C transactions; every byte still goes
 *              through core/i2c_proto.c exactly like on the MCU
 *   time    -> wall clock (default) or --manual: time only moves when the host
 *              writes RT_REG_SIM_ADVANCE_MS, which makes tests deterministic
 * and runs the real bootloader policy (core/boot.c) on every (re)boot.
 *
 *   rt-sim --socket /tmp/rt.sock --flash rt-flash.bin [--manual] [--factory image.bin]
 *
 * Socket frame: [type u8][len u16 LE][payload]
 *   type 0: I2C write          payload = bytes after the address byte
 *   type 1: I2C write-then-read payload = [rlen u16][wbytes...]; reply = rlen bytes
 */
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "rt.h"

static uint8_t flash[FLASH_TOTAL];
static const char *flash_path;
static bool manual_time, reboot_requested, alert_state;
static uint64_t ticks_done;

/* ------------------------------------------------------------- HAL */
static void flash_save(void)
{
	FILE *f = fopen(flash_path, "wb");
	if (f) {
		fwrite(flash, 1, sizeof(flash), f);
		fclose(f);
	}
}

int hal_flash_erase(uint32_t addr, uint32_t len)
{
	if (addr < FLASH_BASE_ADDR || addr + len > FLASH_BASE_ADDR + FLASH_TOTAL ||
	    (addr | len) % FLASH_PAGE_SIZE)
		return -1;
	memset(flash + (addr - FLASH_BASE_ADDR), 0xff, len);
	flash_save();
	return 0;
}

int hal_flash_write(uint32_t addr, const void *src, uint32_t len)
{
	const uint8_t *s = src;
	if (addr < FLASH_BASE_ADDR || addr + len > FLASH_BASE_ADDR + FLASH_TOTAL || (addr | len) & 1)
		return -1;
	for (uint32_t i = 0; i < len; i += 2) {
		uint8_t *d = flash + (addr - FLASH_BASE_ADDR) + i;
		/* NOR flash rule: a half-word can only be programmed if it is erased */
		if (d[0] != 0xff || d[1] != 0xff) {
			fprintf(stderr, "sim: flash write to non-erased half-word 0x%08x\n", addr + i);
			return -1;
		}
		d[0] = s[i];
		d[1] = s[i + 1];
	}
	flash_save();
	return 0;
}

const uint8_t *hal_flash_ptr(uint32_t addr) { return flash + (addr - FLASH_BASE_ADDR); }

void hal_alert_pin(bool a)
{
	if (a != alert_state)
		printf("sim: ALERT# %s\n", a ? "asserted (low)" : "released");
	alert_state = a;
}

void hal_link_led(bool on) { (void)on; }
void hal_reboot(void) { reboot_requested = true; }
void hal_puts(const char *s) { fputs(s, stdout); fflush(stdout); }
uint32_t hal_irq_save(void) { return 0; }
void hal_irq_restore(uint32_t f) { (void)f; }

/* ------------------------------------------------------------- boot */
static void boot(void)
{
	struct boot_rec b;
	int slot = boot_select(&b);

	if (slot < 0) {
		fprintf(stderr, "sim: bootloader found no valid image - program one with --factory\n");
		exit(1);
	}
	reboot_requested = false;
	printf("sim: bootloader -> slot %c (pending %d trial %u boot #%u)\n", 'A' + slot,
	       b.pending == BOOT_NO_SLOT ? -1 : b.pending, b.trial, b.boot_count);
	rt_init(slot, &b);
}

/* one millisecond of device life */
static void tick(void)
{
	rt_tick_1ms();
	rt_background();
	ticks_done++;
	/* an image flagged "selftest fail" models broken firmware: it hangs
	 * after 300 ms, the watchdog fires and the MCU resets */
	if ((rt.build_flags & IMG_FLAG_SIM_SELFTEST_FAIL) && rt.uptime_ms == 300) {
		printf("sim: firmware hung -> watchdog reset\n");
		reboot_requested = true;
	}
	if (reboot_requested)
		boot();
}

/* ------------------------------------------------------------- I2C transport */
static void i2c_write(const uint8_t *b, int n)
{
	/* SIM_ADVANCE_MS is handled here: it controls the simulator, not the device */
	if (n == 6 && ((b[0] << 8) | b[1]) == RT_REG_SIM_ADVANCE_MS) {
		uint32_t ms = b[2] | b[3] << 8 | b[4] << 16 | (uint32_t)b[5] << 24;
		while (ms--)
			tick();
		return;
	}
	i2c_proto_start(false);
	for (int i = 0; i < n; i++)
		i2c_proto_rx(b[i]);
	i2c_proto_stop();
	rt_background();            /* MCU main loop would run right after the IRQ */
	if (reboot_requested)
		boot();
}

static void i2c_write_read(const uint8_t *w, int wn, uint8_t *r, int rn)
{
	i2c_proto_start(false);
	for (int i = 0; i < wn; i++)
		i2c_proto_rx(w[i]);
	i2c_proto_start(true);      /* repeated START, direction = read */
	for (int i = 0; i < rn; i++)
		r[i] = i2c_proto_tx();
	i2c_proto_stop();
}

static int read_full(int fd, void *buf, size_t n)
{
	uint8_t *p = buf;
	while (n) {
		ssize_t k = read(fd, p, n);
		if (k <= 0)
			return -1;
		p += k;
		n -= k;
	}
	return 0;
}

/* handle one frame from the host; -1 when the connection is closed */
static int handle_frame(int c)
{
	static uint8_t buf[4096], out[4096];
	uint8_t hdr[3];

	if (read_full(c, hdr, 3))
		return -1;
	uint16_t len = hdr[1] | hdr[2] << 8;
	if (len > sizeof(buf) || read_full(c, buf, len))
		return -1;
	if (hdr[0] == 0) {
		i2c_write(buf, len);
		return write(c, "", 1) == 1 ? 0 : -1;       /* 1-byte ACK: transaction done */
	}
	uint16_t rn = buf[0] | buf[1] << 8;
	if (rn > sizeof(out) || len < 2)
		return -1;
	i2c_write_read(buf + 2, len - 2, out, rn);
	return write(c, out, rn) == rn ? 0 : -1;
}

/* real-time mode: run as many 1 ms ticks as wall-clock time has passed */
static struct timespec last;
static void catch_up(void)
{
	struct timespec now;

	if (manual_time)
		return;
	clock_gettime(CLOCK_MONOTONIC, &now);
	long el = (now.tv_sec - last.tv_sec) * 1000 + (now.tv_nsec - last.tv_nsec) / 1000000;
	for (; el > 0; el--) {
		tick();
		last.tv_nsec += 1000000;
		if (last.tv_nsec >= 1000000000) {
			last.tv_nsec -= 1000000000;
			last.tv_sec++;
		}
	}
}

int main(int argc, char **argv)
{
	const char *sock_path = "/tmp/rt-sim.sock", *factory = NULL;

	flash_path = "rt-flash.bin";
	for (int i = 1; i < argc; i++) {
		if (!strcmp(argv[i], "--socket") && i + 1 < argc)       sock_path = argv[++i];
		else if (!strcmp(argv[i], "--flash") && i + 1 < argc)   flash_path = argv[++i];
		else if (!strcmp(argv[i], "--factory") && i + 1 < argc) factory = argv[++i];
		else if (!strcmp(argv[i], "--manual"))                  manual_time = true;
		else {
			fprintf(stderr, "usage: %s [--socket P] [--flash F] [--manual] [--factory image]\n", argv[0]);
			return 2;
		}
	}
	setvbuf(stdout, NULL, _IOLBF, 0);
	signal(SIGPIPE, SIG_IGN);

	memset(flash, 0xff, sizeof(flash));
	FILE *f = fopen(flash_path, "rb");
	if (f) {
		if (fread(flash, 1, sizeof(flash), f) != sizeof(flash))
			memset(flash, 0xff, sizeof(flash));
		fclose(f);
	}
	if (factory) {
		/* production programming: erase everything, image into slot A */
		FILE *im = fopen(factory, "rb");
		if (!im) {
			perror(factory);
			return 1;
		}
		memset(flash, 0xff, sizeof(flash));
		size_t n = fread(flash + (SLOT_A_ADDR - FLASH_BASE_ADDR), 1, SLOT_SIZE, im);
		fclose(im);
		flash_save();
		printf("sim: factory-programmed %zu bytes into slot A\n", n);
	}
	boot();

	int s = socket(AF_UNIX, SOCK_STREAM, 0);
	struct sockaddr_un a = { .sun_family = AF_UNIX };
	strncpy(a.sun_path, sock_path, sizeof(a.sun_path) - 1);
	unlink(sock_path);
	if (bind(s, (struct sockaddr *)&a, sizeof(a)) || listen(s, 1)) {
		perror("socket");
		return 1;
	}
	printf("sim: listening on %s (%s time)\n", sock_path, manual_time ? "manual" : "real");

	clock_gettime(CLOCK_MONOTONIC, &last);
	for (;;) {
		struct pollfd p = { .fd = s, .events = POLLIN };
		if (poll(&p, 1, manual_time ? -1 : 1) > 0) {
			int c = accept(s, NULL, NULL);
			struct pollfd pc = { .fd = c, .events = POLLIN };
			while (c >= 0) {                /* one client at a time, like one bus master */
				if (poll(&pc, 1, manual_time ? -1 : 1) > 0 && handle_frame(c))
					break;
				catch_up();
			}
			if (c >= 0)
				close(c);
		}
		catch_up();
	}
}
