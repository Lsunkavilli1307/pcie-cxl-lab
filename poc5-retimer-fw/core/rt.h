/*
 * rt.h - retimer management firmware core (platform independent).
 *
 * The core is plain C99 with no OS and no libc beyond <stdint.h>/<stdbool.h>
 * /<stddef.h>/<string.h>. A platform (platform/stm32f091 or platform/sim)
 * provides the HAL below and calls:
 *      rt_init()               once after boot
 *      rt_tick_1ms()           every millisecond (from SysTick / the simulator)
 *      rt_background()         from the main loop (slow work such as flash)
 *      i2c_proto_*()           from the I2C target interrupt
 */
#ifndef RT_H
#define RT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include "rt_regs.h"

/* ------------------------------------------------------------- HAL */
int  hal_flash_erase(uint32_t addr, uint32_t len);              /* page aligned */
int  hal_flash_write(uint32_t addr, const void *src, uint32_t len);  /* 2-byte aligned */
const uint8_t *hal_flash_ptr(uint32_t addr);                    /* memory-mapped read */
void hal_alert_pin(bool asserted);                              /* ALERT# to the BMC */
void hal_link_led(bool on);
void hal_reboot(void);                                          /* never returns on MCU */
void hal_puts(const char *s);                                   /* debug console */
uint32_t hal_irq_save(void);                                    /* critical sections */
void hal_irq_restore(uint32_t flags);

/* ------------------------------------------------------------- flash layout
 * Identical on the MCU and in the simulator (STM32F091RC: 256 KiB, 2 KiB pages). */
#define FLASH_BASE_ADDR     0x08000000u
#define FLASH_PAGE_SIZE     2048u
#define BOOT_ADDR           0x08000000u     /* 16 KiB bootloader */
#define SLOT_A_ADDR         0x08004000u     /* 112 KiB */
#define SLOT_B_ADDR         0x08020000u     /* 112 KiB */
#define SLOT_SIZE           0x0001C000u
#define BOOTCFG_ADDR        0x0803C000u     /* 4 KiB: append-only boot records */
#define BOOTCFG_SIZE        0x00001000u
#define FLASH_TOTAL         0x00040000u

static inline uint32_t slot_addr(int s) { return s ? SLOT_B_ADDR : SLOT_A_ADDR; }

/* ------------------------------------------------------------- image header */
#define IMG_MAGIC           0x57465452u     /* "RTFW" */
#define IMG_HDR_SIZE        256u
#define IMG_FLAG_SIM_SELFTEST_FAIL  (1u << 0)   /* simulator: image "crashes" after boot */

struct img_hdr {
	uint32_t magic;
	uint32_t hdr_size;
	uint32_t fw_version;        /* major<<16 | minor<<8 | patch */
	uint32_t payload_size;
	uint32_t payload_crc;
	uint32_t flags;
	uint32_t load_addr;         /* the slot it was linked for (not position independent) */
	uint32_t hdr_crc;           /* crc32 of the 28 bytes above */
};

int img_check(uint32_t slot_base, const struct img_hdr **out);  /* 0 or RT_FWUPD_ERR_* */

/* ------------------------------------------------------------- boot config */
#define BOOT_NO_SLOT        0xffu
#define BOOT_MAX_TRIALS     3

struct boot_rec {
	uint32_t magic;             /* "BCFG" */
	uint32_t seq;
	uint8_t  active;            /* confirmed-good slot */
	uint8_t  pending;           /* slot on trial, or BOOT_NO_SLOT */
	uint8_t  trial;             /* boots attempted for `pending` */
	uint8_t  flags;             /* BOOT_F_* about the last selection */
	uint32_t boot_count;
	uint32_t booted;            /* slot chosen by the bootloader this time */
	uint32_t rsvd[2];
	uint32_t crc;
};
#define BOOT_F_ROLLED_BACK  (1u << 0)

int  bootcfg_read(struct boot_rec *r);          /* latest valid record (defaults if none) */
int  bootcfg_write(struct boot_rec *r);         /* append a new record (seq++) */
int  boot_select(struct boot_rec *r);           /* bootloader policy; returns slot or -1 */
int  boot_confirm(void);                        /* running trial image is good */

/* ------------------------------------------------------------- device state */
struct rt_lane {
	bool     detected, locked;
	uint8_t  preset;            /* Tx preset chosen by equalization (P0..P10) */
	uint16_t eye_mv, eye_mui;
	uint32_t errs;
	uint16_t extra_loss_ddb;    /* injected degradation, tenths of dB */
	bool     killed;
};

struct rt_state {
	/* link */
	uint32_t ctrl;
	uint8_t  ltssm, gen, width, target_gen, eq_gen;
	uint32_t state_ticks;
	bool     link_up, speed_degraded, width_degraded, thermal_shutdown;
	uint8_t  max_ok_gen;        /* highest rate that passed EQ since last full retrain */
	struct rt_lane lane[RT_NUM_PORTS][RT_NUM_LANES];
	uint16_t base_loss_ddb;
	uint32_t err_window_start, err_window_count;

	/* telemetry */
	uint32_t uptime_ms, temp_mc, temp_max_mc, vdd_mv, temp_alarm_mc;
	int32_t  temp_offset_c;
	uint32_t retrain_count, corr_errs, link_up_count;

	/* alerts */
	uint32_t alert_status, alert_mask;

	/* firmware identity */
	uint32_t fw_version, build_flags, boot_info;
	bool     fw_unconfirmed;
	int      running_slot;

	/* prng for the channel/noise model */
	uint32_t rng;
};

extern struct rt_state rt;

void rt_init(int running_slot, const struct boot_rec *boot);
void rt_tick_1ms(void);
void rt_background(void);
void rt_alert(uint32_t bits);
uint32_t rt_rand(void);

/* link model (link.c) */
void link_reset(void);
void link_step(void);
void link_retrain(void);
const char *ltssm_name(unsigned s);

/* register file (regmap.c) */
uint32_t reg_read(uint16_t addr);
void reg_write(uint16_t addr, uint32_t val);

/* event log (evlog.c) */
void evlog_add(uint8_t code, uint32_t arg);
uint32_t evlog_count(void);
bool evlog_get(uint32_t seq, uint32_t *time, uint32_t *event);

/* firmware update (fwupd.c) */
void fwupd_reset(void);
void fwupd_cmd(uint32_t cmd);                   /* from register write (IRQ context) */
void fwupd_background(void);                    /* flash work, main loop */
uint32_t fwupd_status(void);
uint32_t *fwupd_reg(uint16_t addr);             /* SIZE/OFFSET/LEN/DATA registers */

/* I2C target byte protocol (i2c_proto.c), called from the I2C ISR */
void i2c_proto_start(bool read);
void i2c_proto_rx(uint8_t b);
uint8_t i2c_proto_tx(void);
void i2c_proto_stop(void);

/* utilities */
uint32_t crc32_update(uint32_t crc, const void *p, size_t n);
static inline uint32_t crc32_buf(const void *p, size_t n) { return crc32_update(0, p, n); }
void rt_printf(const char *fmt, ...);

#endif
