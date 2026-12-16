/* rt_core.c - init, 1 ms tick, alerts, event log, registers, small utilities */
#include <stdarg.h>
#include <string.h>
#include "rt.h"

struct rt_state rt;
void rt_telemetry_step(void);

/* ------------------------------------------------------------- utilities */
uint32_t rt_rand(void)          /* xorshift32: deterministic, tiny */
{
	uint32_t x = rt.rng;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	return rt.rng = x;
}

/* minimal printf for the debug console: %s %u %d %x %c */
void rt_printf(const char *fmt, ...)
{
	char buf[128], *o = buf;
	va_list ap;

	va_start(ap, fmt);
	for (; *fmt && o < buf + sizeof(buf) - 12; fmt++) {
		if (*fmt != '%') {
			*o++ = *fmt;
			continue;
		}
		fmt++;
		if (*fmt == 's') {
			for (const char *s = va_arg(ap, const char *); *s && o < buf + sizeof(buf) - 12;)
				*o++ = *s++;
		} else if (*fmt == 'c') {
			*o++ = (char)va_arg(ap, int);
		} else if (*fmt == 'u' || *fmt == 'd' || *fmt == 'x') {
			uint32_t v = va_arg(ap, uint32_t), base = *fmt == 'x' ? 16 : 10;
			char t[12];
			int n = 0;
			if (*fmt == 'd' && (int32_t)v < 0) {
				*o++ = '-';
				v = -v;
			}
			do {
				t[n++] = "0123456789abcdef"[v % base];
				v /= base;
			} while (v);
			while (n)
				*o++ = t[--n];
		}
	}
	*o = 0;
	va_end(ap);
	hal_puts(buf);
}

/* ------------------------------------------------------------- event log */
static struct { uint32_t time, event; } evlog[RT_LOG_DEPTH];
static uint32_t ev_total;

void evlog_add(uint8_t code, uint32_t arg)
{
	uint32_t f = hal_irq_save();
	evlog[ev_total % RT_LOG_DEPTH].time = rt.uptime_ms;
	evlog[ev_total % RT_LOG_DEPTH].event = (uint32_t)code << 24 | (arg & 0xffffff);
	ev_total++;
	hal_irq_restore(f);
}

uint32_t evlog_count(void) { return ev_total; }

bool evlog_get(uint32_t seq, uint32_t *time, uint32_t *event)
{
	if (seq >= ev_total || ev_total - seq > RT_LOG_DEPTH)
		return false;           /* not logged yet, or already overwritten */
	*time = evlog[seq % RT_LOG_DEPTH].time;
	*event = evlog[seq % RT_LOG_DEPTH].event;
	return true;
}

/* ------------------------------------------------------------- alerts */
static void update_alert_pin(void)
{
	hal_alert_pin((rt.alert_status & rt.alert_mask) != 0);
}

void rt_alert(uint32_t bits)
{
	rt.alert_status |= bits;
	update_alert_pin();
}

/* ------------------------------------------------------------- init / tick */
void rt_init(int running_slot, const struct boot_rec *boot)
{
	const struct img_hdr *h = NULL;

	memset(&rt, 0, sizeof(rt));
	memset(evlog, 0, sizeof(evlog));
	ev_total = 0;
	rt.rng = 0x2545f491u;
	rt.base_loss_ddb = 280;                 /* 28 dB at 16 GHz: a long Gen5 channel */
	rt.temp_mc = 30000;
	rt.temp_alarm_mc = 95000;
	rt.vdd_mv = 900;
	rt.alert_mask = RT_ALERT_LINK_DOWN | RT_ALERT_TEMP_HIGH | RT_ALERT_ERR_BURST |
			RT_ALERT_FWUPD_DONE;
	rt.ctrl = RT_CTRL_LINK_EN | 5u << RT_CTRL_TARGET_GEN_SHIFT;   /* train to Gen5 at power-up */
	rt.running_slot = running_slot;
	if (running_slot >= 0 && img_check(slot_addr(running_slot), &h) == 0) {
		rt.fw_version = h->fw_version;
		rt.build_flags = h->flags;
	}
	if (boot) {
		rt.fw_unconfirmed = boot->pending == running_slot;
		rt.boot_info = (uint32_t)running_slot | (uint32_t)boot->trial << 8 |
			       (boot->boot_count & 0xffff) << 16;
	}
	link_reset();
	fwupd_reset();
	evlog_add(RT_EV_BOOT, (uint32_t)running_slot << 8 | (boot ? boot->trial : 0));
	if (boot && (boot->flags & BOOT_F_ROLLED_BACK))
		evlog_add(RT_EV_FW_ROLLBACK, boot->pending == BOOT_NO_SLOT ? (uint32_t)!running_slot : 0);
	rt_printf("rt: fw %u.%u.%u slot %c%s, boot #%u\r\n", rt.fw_version >> 16,
		  (rt.fw_version >> 8) & 0xff, rt.fw_version & 0xff, 'A' + (running_slot & 1),
		  rt.fw_unconfirmed ? " (TRIAL)" : "", boot ? boot->boot_count : 0);
}

void rt_tick_1ms(void)
{
	rt.uptime_ms++;
	link_step();
	rt_telemetry_step();
}

void rt_background(void)
{
	fwupd_background();
}

/* ------------------------------------------------------------- registers */
static uint32_t log_index, inject_arg;

uint32_t reg_read(uint16_t a)
{
	uint32_t t, e;

	if (a >= RT_REG_LANE_BASE && a < RT_REG_LANE_BASE + RT_NUM_PORTS * 0x100) {
		unsigned port = (a - RT_REG_LANE_BASE) / 0x100, lane = (a & 0xff) / 0x10;
		if (lane >= RT_NUM_LANES)
			return 0;
		struct rt_lane *l = &rt.lane[port][lane];
		switch (a & 0xf) {
		case RT_LANE_STATUS:  return l->detected | l->locked << 1 | (uint32_t)l->preset << 8;
		case RT_LANE_EYE_MV:  return l->eye_mv;
		case RT_LANE_EYE_MUI: return l->eye_mui;
		case RT_LANE_ERRS:    return l->errs;
		}
		return 0;
	}
	if (a >= RT_REG_FWUPD_SIZE && a < RT_REG_FWUPD_DATA + RT_FWUPD_CHUNK) {
		uint32_t *r = fwupd_reg(a);
		return r ? *r : 0;
	}
	switch (a) {
	case RT_REG_ID:            return RT_ID_VALUE;
	case RT_REG_FW_VERSION:    return rt.fw_version;
	case RT_REG_BOOT_INFO:     return rt.boot_info;
	case RT_REG_BUILD_FLAGS:   return rt.build_flags;
	case RT_REG_CTRL:          return rt.ctrl;
	case RT_REG_STATUS:
		return rt.ltssm | (uint32_t)rt.gen << RT_ST_GEN_SHIFT |
		       (uint32_t)rt.width << RT_ST_WIDTH_SHIFT |
		       (rt.link_up && rt.ltssm == RT_LTSSM_L0 ? RT_ST_LINK_UP : 0) |
		       (rt.speed_degraded ? RT_ST_SPEED_DEGRADED : 0) |
		       (rt.width_degraded ? RT_ST_WIDTH_DEGRADED : 0) |
		       (rt.thermal_shutdown ? RT_ST_THERMAL_SHUTDOWN : 0) |
		       (rt.fw_unconfirmed ? RT_ST_FW_UNCONFIRMED : 0);
	case RT_REG_ALERT_STATUS:  return rt.alert_status;
	case RT_REG_ALERT_MASK:    return rt.alert_mask;
	case RT_REG_TEMP_MC:       return rt.temp_mc;
	case RT_REG_VDD_MV:        return rt.vdd_mv;
	case RT_REG_UPTIME_MS:     return rt.uptime_ms;
	case RT_REG_RETRAIN_COUNT: return rt.retrain_count;
	case RT_REG_CORR_ERRS:     return rt.corr_errs;
	case RT_REG_LINK_UP_COUNT: return rt.link_up_count;
	case RT_REG_TEMP_ALARM_MC: return rt.temp_alarm_mc;
	case RT_REG_TEMP_MAX_MC:   return rt.temp_max_mc;
	case RT_REG_LOG_COUNT:     return evlog_count();
	case RT_REG_LOG_INDEX:     return log_index;
	case RT_REG_LOG_TIME:      return evlog_get(log_index, &t, &e) ? t : 0;
	case RT_REG_LOG_EVENT:     return evlog_get(log_index, &t, &e) ? e : 0;
	case RT_REG_INJECT_ARG:    return inject_arg;
	case RT_REG_CHANNEL_LOSS:  return rt.base_loss_ddb;
	case RT_REG_FWUPD_STATUS:  return fwupd_status();
	}
	return 0xdeadbeef;          /* unmapped: easy to spot on the bus */
}

static void do_inject(uint32_t code, uint32_t arg)
{
	unsigned port = (arg >> 8) & 1, lane = arg & 3;

	evlog_add(RT_EV_INJECT, code << 8 | (arg & 0xff));
	switch (code) {
	case RT_INJ_CLEAR:
		for (int p = 0; p < RT_NUM_PORTS; p++)
			for (int l = 0; l < RT_NUM_LANES; l++)
				rt.lane[p][l].extra_loss_ddb = 0, rt.lane[p][l].killed = false;
		rt.temp_offset_c = 0;
		break;
	case RT_INJ_LANE_DEGRADE:
		rt.lane[port][lane].extra_loss_ddb += 120;
		break;
	case RT_INJ_LANE_KILL:
		rt.lane[port][lane].killed = true;
		if (lane < rt.width)            /* a lane in use vanished: the link drops */
			link_retrain();
		break;
	case RT_INJ_TEMP_OFFSET:
		rt.temp_offset_c = (int32_t)arg;
		break;
	}
}

void reg_write(uint16_t a, uint32_t v)
{
	if (a >= RT_REG_FWUPD_SIZE && a < RT_REG_FWUPD_DATA + RT_FWUPD_CHUNK) {
		uint32_t *r = fwupd_reg(a);
		if (r)
			*r = v;
		return;
	}
	switch (a) {
	case RT_REG_CTRL:
		if (v & RT_CTRL_SOFT_RESET) {
			hal_reboot();
			return;
		}
		if ((v & RT_CTRL_RETRAIN) || ((v ^ rt.ctrl) & RT_CTRL_TARGET_GEN_MASK)) {
			rt.ctrl = v & ~RT_CTRL_RETRAIN;
			link_retrain();
			return;
		}
		/* re-enabling the link clears a thermal shutdown once it has cooled down */
		if (rt.thermal_shutdown && (v & RT_CTRL_LINK_EN) && !(rt.ctrl & RT_CTRL_LINK_EN) &&
		    rt.temp_mc < rt.temp_alarm_mc)
			rt.thermal_shutdown = false;
		rt.ctrl = v & ~RT_CTRL_RETRAIN;
		break;
	case RT_REG_ALERT_STATUS:
		rt.alert_status &= ~v;
		update_alert_pin();
		break;
	case RT_REG_ALERT_MASK:
		rt.alert_mask = v;
		update_alert_pin();
		break;
	case RT_REG_TEMP_ALARM_MC:
		rt.temp_alarm_mc = v;
		break;
	case RT_REG_LOG_INDEX:
		log_index = v;
		break;
	case RT_REG_INJECT_ARG:
		inject_arg = v;
		break;
	case RT_REG_INJECT:
		do_inject(v, inject_arg);
		break;
	case RT_REG_CHANNEL_LOSS:
		rt.base_loss_ddb = (uint16_t)v;
		break;
	case RT_REG_FWUPD_CMD:
		fwupd_cmd(v);
		break;
	}
}
