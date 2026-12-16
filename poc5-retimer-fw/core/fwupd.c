/*
 * fwupd.c - in-band firmware update over the management (I2C) interface.
 *
 * Register writes arrive in interrupt context and only *request* work;
 * the slow flash operations (page erase ~20 ms, programming) run from the
 * main loop in fwupd_background(). The host polls FWUPD_STATUS.busy.
 * This split keeps the I2C target responsive and the 1 ms tick on time.
 */
#include <string.h>
#include "rt.h"

static struct {
	uint32_t size, offset, len;
	uint32_t data[RT_FWUPD_CHUNK / 4];
	uint8_t  state, err;
	volatile uint8_t pending_cmd;   /* set in IRQ context, consumed in background */
	volatile bool busy;
	uint32_t expect;                /* next offset we accept (sequential writes) */
	int      slot;                  /* slot being written */
	uint32_t reboot_at;
} u;

void fwupd_reset(void)
{
	memset(&u, 0, sizeof(u));
	u.state = RT_FWUPD_ST_IDLE;
}

uint32_t fwupd_status(void)
{
	return u.state | (uint32_t)u.err << 8 | (uint32_t)u.busy << 16;
}

uint32_t *fwupd_reg(uint16_t a)
{
	if (a == RT_REG_FWUPD_SIZE)   return &u.size;
	if (a == RT_REG_FWUPD_OFFSET) return &u.offset;
	if (a == RT_REG_FWUPD_LEN)    return &u.len;
	if (a >= RT_REG_FWUPD_DATA && a < RT_REG_FWUPD_DATA + RT_FWUPD_CHUNK)
		return &u.data[(a - RT_REG_FWUPD_DATA) / 4];
	return NULL;
}

static void fail(uint8_t err)
{
	u.state = RT_FWUPD_ST_ERROR;
	u.err = err;
}

void fwupd_cmd(uint32_t cmd)
{
	if (u.busy)
		return;                 /* host must wait for busy == 0 */
	if (cmd == RT_FWUPD_ABORT) {
		u.state = RT_FWUPD_ST_IDLE;
		u.err = 0;
		return;
	}
	u.err = RT_FWUPD_ERR_NONE;
	u.pending_cmd = (uint8_t)cmd;
	u.busy = true;
}

void fwupd_background(void)
{
	uint8_t cmd = u.pending_cmd;
	int r;

	if (u.reboot_at && rt.uptime_ms >= u.reboot_at)
		hal_reboot();
	if (!cmd)
		return;
	u.pending_cmd = 0;

	switch (cmd) {
	case RT_FWUPD_START:
		if (u.size < IMG_HDR_SIZE || u.size > SLOT_SIZE) {
			fail(RT_FWUPD_ERR_SIZE);
			break;
		}
		u.slot = rt.running_slot == 1 ? 0 : 1;          /* always the inactive slot */
		rt_printf("fwupd: erasing slot %c (%u bytes)\r\n", 'A' + u.slot, u.size);
		if (hal_flash_erase(slot_addr(u.slot), SLOT_SIZE)) {
			fail(RT_FWUPD_ERR_FLASH);
			break;
		}
		u.expect = 0;
		u.state = RT_FWUPD_ST_RECEIVING;
		break;

	case RT_FWUPD_WRITE:
		if (u.state != RT_FWUPD_ST_RECEIVING) {
			fail(RT_FWUPD_ERR_SEQ);
			break;
		}
		if (u.offset != u.expect || u.len == 0 || u.len > RT_FWUPD_CHUNK ||
		    u.offset + u.len > u.size) {
			fail(RT_FWUPD_ERR_OFFSET);
			break;
		}
		/* flash programs half-words: pad an odd tail with the erased value */
		if (u.len & 1)
			((uint8_t *)u.data)[u.len] = 0xff;
		if (hal_flash_write(slot_addr(u.slot) + u.offset, u.data, (u.len + 1) & ~1u)) {
			fail(RT_FWUPD_ERR_FLASH);
			break;
		}
		u.expect += u.len;
		break;

	case RT_FWUPD_VERIFY:
		if (u.state != RT_FWUPD_ST_RECEIVING || u.expect != u.size) {
			fail(RT_FWUPD_ERR_SEQ);
			break;
		}
		r = img_check(slot_addr(u.slot), NULL);
		if (r) {
			fail((uint8_t)r);
			break;
		}
		u.state = RT_FWUPD_ST_VERIFIED;
		evlog_add(RT_EV_FWUPD_VERIFIED, (uint32_t)u.slot);
		break;

	case RT_FWUPD_ACTIVATE: {
		struct boot_rec b;
		if (u.state != RT_FWUPD_ST_VERIFIED) {
			fail(RT_FWUPD_ERR_SEQ);
			break;
		}
		bootcfg_read(&b);
		b.pending = (uint8_t)u.slot;
		b.trial = 0;
		if (bootcfg_write(&b)) {
			fail(RT_FWUPD_ERR_FLASH);
			break;
		}
		evlog_add(RT_EV_FWUPD_ACTIVATE, (uint32_t)u.slot);
		rt_alert(RT_ALERT_FWUPD_DONE);
		u.reboot_at = rt.uptime_ms + 20;    /* let the host finish its transaction */
		break;
	}

	case RT_FWUPD_CONFIRM:
		if (!rt.fw_unconfirmed) {
			fail(RT_FWUPD_ERR_SEQ);
			break;
		}
		if (boot_confirm()) {
			fail(RT_FWUPD_ERR_FLASH);
			break;
		}
		rt.fw_unconfirmed = false;
		evlog_add(RT_EV_FW_CONFIRMED, (uint32_t)rt.running_slot);
		break;

	default:
		fail(RT_FWUPD_ERR_SEQ);
		break;
	}
	u.busy = false;
}
