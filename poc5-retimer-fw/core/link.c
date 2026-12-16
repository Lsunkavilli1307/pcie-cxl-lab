/*
 * link.c - behavioural model of a PCIe retimer's link training (LTSSM),
 * equalization and per-lane signal quality.
 *
 * A real retimer has SerDes hardware with adaptive CTLE/DFE receivers; its
 * firmware sequences training, runs the preset search during Recovery.
 * Equalization, monitors margins/errors and decides when to fall back. This
 * file keeps the firmware-side logic real and replaces the analog parts
 * with a simple, deterministic channel model:
 *
 *   loss(gen)   = base_loss * f_scale[gen] + injected loss         [dB]
 *   residual    = loss - (RX_EQ_DB + preset_boost[p])   (if > 0)   [dB]
 *   overshoot   = (RX_EQ_DB + preset_boost[p]) - loss   (if > 0)   [dB]
 *   eye_mv      = eye_max[gen] * (1 - 0.12*residual - 0.02*overshoot) - noise
 *
 * Equalization picks, per lane, the preset with the biggest eye. A lane
 * whose best eye is below the receiver's minimum fails EQ at that rate and
 * the link falls back one generation. A lane that is not detected reduces
 * the link width. In L0, low margin produces correctable errors; a burst of
 * them triggers Recovery with re-equalization.
 */
#include "rt.h"

#define RX_EQ_DB        24.0f
static const float preset_boost_db[11] = {
	6.0f, 3.5f, 4.4f, 2.5f, 0.0f, 1.9f, 2.5f, 9.5f, 7.0f, 3.5f, 9.5f };
static const float f_scale[6]       = { 0, 0.20f, 0.35f, 0.50f, 0.75f, 1.00f };
static const uint16_t eye_max_mv[6] = { 0, 120, 110, 90, 70, 50 };
static const uint16_t eye_min_mv[6] = { 0, 40, 40, 25, 15, 15 };
static const uint16_t lane_mw[6]    = { 0, 40, 60, 100, 150, 200 };

/* dwell time of each state in ms, roughly the order of the spec timeouts */
#define T_DETECT    12
#define T_POLLING   24
#define T_CONFIG    4
#define T_REC_LOCK  1
#define T_REC_SPEED 2
#define T_EQ_SHORT  1
#define T_EQ_SEARCH 8

static uint8_t next_gen;

const char *ltssm_name(unsigned s)
{
	static const char *n[] = { "Disabled", "Detect", "Polling", "Configuration", "L0",
		"Recovery.RcvrLock", "Recovery.Speed", "Recovery.Eq.Phase0", "Recovery.Eq.Phase1",
		"Recovery.Eq.Phase2", "Recovery.Eq.Phase3", "Hot Reset" };
	return s < sizeof(n) / sizeof(n[0]) ? n[s] : "?";
}

static float lane_loss_db(int port, int lane, int gen)
{
	return rt.base_loss_ddb / 10.0f * f_scale[gen] + rt.lane[port][lane].extra_loss_ddb / 10.0f;
}

/* eye height in mV for a lane at a data rate with a given Tx preset */
static uint16_t eye_mv(int port, int lane, int gen, int preset)
{
	float loss = lane_loss_db(port, lane, gen);
	float eq = RX_EQ_DB + preset_boost_db[preset];
	float residual = loss > eq ? loss - eq : 0;
	float over = eq > loss ? eq - loss : 0;
	float q = 1.0f - 0.12f * residual - 0.02f * over;
	float mv = eye_max_mv[gen] * q - (float)(rt_rand() % 3);
	return mv > 0 ? (uint16_t)mv : 0;
}

static void set_state(uint8_t s)
{
	rt.ltssm = s;
	rt.state_ticks = 0;
}

static void link_down(uint32_t reason)
{
	if (rt.link_up) {
		rt.link_up = false;
		evlog_add(RT_EV_LINK_DOWN, reason);
		rt_alert(RT_ALERT_LINK_DOWN);
	}
	hal_link_led(false);
}

void link_reset(void)
{
	link_down(0);
	for (int p = 0; p < RT_NUM_PORTS; p++)
		for (int l = 0; l < RT_NUM_LANES; l++) {
			rt.lane[p][l].detected = rt.lane[p][l].locked = false;
			rt.lane[p][l].preset = 4;
			rt.lane[p][l].eye_mv = rt.lane[p][l].eye_mui = 0;
		}
	rt.gen = rt.width = 0;
	rt.max_ok_gen = 5;
	rt.speed_degraded = rt.width_degraded = false;
	set_state(RT_LTSSM_DISABLED);
}

/* full retrain requested by the host: back to Detect */
void link_retrain(void)
{
	link_reset();
	rt.retrain_count++;
}

/* Gen1/2 have no preset search: fixed -3.5 dB de-emphasis (preset P1-like) */
static bool check_lanes_fixed(int gen)
{
	bool ok = true;
	for (int p = 0; p < RT_NUM_PORTS; p++)
		for (int l = 0; l < rt.width; l++) {
			struct rt_lane *ln = &rt.lane[p][l];
			ln->preset = 1;
			ln->eye_mv = eye_mv(p, l, gen, 1);
			ln->eye_mui = (uint16_t)(600u * ln->eye_mv / eye_max_mv[gen]);
			ln->locked = ln->eye_mv >= eye_min_mv[gen];
			ok &= ln->locked;
		}
	return ok;
}

/*
 * Equalization phases 2/3: for every lane on both pseudo-ports, try all
 * 11 presets, keep the best. Returns the worst lane's eye; *bad_lane is set
 * if some lane cannot reach the minimum eye at this rate.
 */
static uint16_t equalize(int gen, int *bad_lane)
{
	uint16_t worst = 0xffff;
	*bad_lane = -1;
	for (int p = 0; p < RT_NUM_PORTS; p++)
		for (int l = 0; l < rt.width; l++) {
			struct rt_lane *ln = &rt.lane[p][l];
			uint16_t best = 0;
			uint8_t best_p = 4;
			for (int pr = 0; pr <= 10; pr++) {
				uint16_t e = eye_mv(p, l, gen, pr);
				if (e > best)
					best = e, best_p = (uint8_t)pr;
			}
			ln->preset = best_p;
			ln->eye_mv = best;
			ln->eye_mui = (uint16_t)(600u * best / eye_max_mv[gen]);
			ln->locked = best >= eye_min_mv[gen];
			if (!ln->locked && *bad_lane < 0)
				*bad_lane = p * 16 + l;
			if (best < worst)
				worst = best;
		}
	return worst;
}

/* L0: margin-dependent error injection + burst detection */
static void l0_monitor(void)
{
	bool any_low = false;

	for (int p = 0; p < RT_NUM_PORTS; p++)
		for (int l = 0; l < rt.width; l++) {
			struct rt_lane *ln = &rt.lane[p][l];
			/* re-measure every 16 ms: conditions may change while in L0 */
			if ((rt.uptime_ms & 15) == 0) {
				ln->eye_mv = eye_mv(p, l, rt.gen, ln->preset);
				ln->eye_mui = (uint16_t)(600u * ln->eye_mv / eye_max_mv[rt.gen]);
			}
			int margin = (int)ln->eye_mv - eye_min_mv[rt.gen];
			uint32_t one_in = margin < 3 ? 4 : margin < 6 ? 40 : margin < 10 ? 2000 : 0;
			if (margin < 6)
				any_low = true;
			if (one_in && rt_rand() % one_in == 0) {
				ln->errs++;
				rt.corr_errs++;
				rt.err_window_count++;
			}
		}
	if (any_low && !(rt.alert_status & RT_ALERT_MARGIN_LOW))
		rt_alert(RT_ALERT_MARGIN_LOW);

	/* burst: >= 20 errors within 100 ms -> Recovery with re-equalization */
	if (rt.uptime_ms - rt.err_window_start >= 100) {
		rt.err_window_start = rt.uptime_ms;
		rt.err_window_count = 0;
	} else if (rt.err_window_count >= 20) {
		evlog_add(RT_EV_ERR_BURST, rt.gen);
		rt_alert(RT_ALERT_ERR_BURST);
		rt.err_window_count = 0;
		rt.retrain_count++;
		next_gen = rt.gen;
		rt.eq_gen = rt.gen;
		set_state(RT_LTSSM_RECOVERY_LOCK);
	}
}

void link_step(void)
{
	bool enabled = (rt.ctrl & RT_CTRL_LINK_EN) && !rt.thermal_shutdown;

	rt.state_ticks++;
	if (!enabled) {
		if (rt.ltssm != RT_LTSSM_DISABLED)
			link_reset();
		return;
	}
	rt.target_gen = (rt.ctrl & RT_CTRL_TARGET_GEN_MASK) >> RT_CTRL_TARGET_GEN_SHIFT;
	if (rt.target_gen < 1 || rt.target_gen > 5)
		rt.target_gen = 5;

	switch (rt.ltssm) {
	case RT_LTSSM_DISABLED:
		set_state(RT_LTSSM_DETECT);
		break;

	case RT_LTSSM_DETECT:           /* receiver detection on each lane */
		if (rt.state_ticks < T_DETECT)
			break;
		{
			int n = 0;
			for (int l = 0; l < RT_NUM_LANES; l++) {
				bool d = !rt.lane[0][l].killed && !rt.lane[1][l].killed;
				rt.lane[0][l].detected = rt.lane[1][l].detected = d;
			}
			/* usable width: contiguous detected lanes from lane 0, power of two */
			while (n < RT_NUM_LANES && rt.lane[0][n].detected)
				n++;
			rt.width = n >= 4 ? 4 : n >= 2 ? 2 : n;
			if (!rt.width) {
				rt.state_ticks = 0;     /* nobody there: keep detecting */
				break;
			}
			if (rt.width < RT_NUM_LANES && !rt.width_degraded) {
				rt.width_degraded = true;
				evlog_add(RT_EV_WIDTH_DOWNGRADE, rt.width);
			}
			rt.gen = 1;
			set_state(RT_LTSSM_POLLING);
		}
		break;

	case RT_LTSSM_POLLING:          /* TS1/TS2 exchange at 2.5 GT/s, bit/symbol lock */
		if (rt.state_ticks >= T_POLLING) {
			if (!check_lanes_fixed(1)) {
				set_state(RT_LTSSM_DETECT);
				break;
			}
			set_state(RT_LTSSM_CONFIG);
		}
		break;

	case RT_LTSSM_CONFIG:           /* link width + lane numbering agreed */
		if (rt.state_ticks >= T_CONFIG) {
			set_state(RT_LTSSM_L0);
			rt.link_up = true;
			rt.link_up_count++;
			hal_link_led(true);
			evlog_add(RT_EV_LINK_UP, 1u << 8 | rt.width);
			rt_alert(RT_ALERT_LINK_UP);
		}
		break;

	case RT_LTSSM_L0: {
		uint8_t limit = rt.target_gen < rt.max_ok_gen ? rt.target_gen : rt.max_ok_gen;
		if (rt.gen < limit && rt.state_ticks >= 2) {
			/* speed change: go one step up via Recovery */
			next_gen = rt.gen + 1;
			set_state(RT_LTSSM_RECOVERY_LOCK);
			break;
		}
		rt.speed_degraded = rt.gen < rt.target_gen;
		l0_monitor();
		break;
	}

	case RT_LTSSM_RECOVERY_LOCK:
		if (rt.state_ticks >= T_REC_LOCK)
			set_state(RT_LTSSM_RECOVERY_SPEED);
		break;

	case RT_LTSSM_RECOVERY_SPEED:   /* electrical idle, PLL switches rate */
		if (rt.state_ticks < T_REC_SPEED)
			break;
		if (next_gen != rt.gen) {
			evlog_add(RT_EV_SPEED_CHANGE, (uint32_t)rt.gen << 8 | next_gen);
			rt.gen = next_gen;
		}
		if (rt.gen >= 3) {
			set_state(RT_LTSSM_RECOVERY_EQ0);
		} else {
			check_lanes_fixed(rt.gen);
			set_state(RT_LTSSM_L0);
		}
		break;

	case RT_LTSSM_RECOVERY_EQ0:     /* presets / hints exchanged in TS1s */
		if (rt.state_ticks >= T_EQ_SHORT)
			set_state(RT_LTSSM_RECOVERY_EQ1);
		break;
	case RT_LTSSM_RECOVERY_EQ1:     /* both sides lock with the initial preset */
		if (rt.state_ticks >= T_EQ_SHORT)
			set_state(RT_LTSSM_RECOVERY_EQ2);
		break;
	case RT_LTSSM_RECOVERY_EQ2:     /* upstream side tunes downstream transmitter */
		if (rt.state_ticks >= T_EQ_SEARCH)
			set_state(RT_LTSSM_RECOVERY_EQ3);
		break;
	case RT_LTSSM_RECOVERY_EQ3: {   /* downstream side tunes upstream transmitter */
		if (rt.state_ticks < T_EQ_SEARCH)
			break;
		int bad;
		uint16_t worst = equalize(rt.gen, &bad);
		if (bad < 0) {
			evlog_add(RT_EV_EQ_DONE, (uint32_t)rt.gen << 8 | (worst > 255 ? 255 : worst));
			if (rt.gen > rt.max_ok_gen)
				rt.max_ok_gen = rt.gen;
			set_state(RT_LTSSM_L0);
		} else {
			/* this rate does not work on this channel: fall back one generation */
			evlog_add(RT_EV_EQ_FAIL, (uint32_t)rt.gen << 8 | (uint32_t)bad);
			rt.max_ok_gen = rt.gen - 1;
			rt.speed_degraded = true;
			next_gen = rt.gen - 1;
			set_state(RT_LTSSM_RECOVERY_SPEED);
		}
		break;
	}

	default:
		set_state(RT_LTSSM_DETECT);
		break;
	}
}

/* ------------------------------------------------------------- telemetry */
void rt_telemetry_step(void)
{
	uint32_t power_mw = 150;
	if (rt.ltssm != RT_LTSSM_DISABLED && rt.gen)
		power_mw += (uint32_t)rt.width * lane_mw[rt.gen] * RT_NUM_PORTS / 2;
	/* theta-JA ~60 C/W; first-order thermal lag, tau ~ 256 ms */
	int32_t target_mc = 30000 + (int32_t)power_mw * 60 + rt.temp_offset_c * 1000;
	rt.temp_mc = (uint32_t)((int32_t)rt.temp_mc + (target_mc - (int32_t)rt.temp_mc) / 256);
	if (rt.temp_mc > rt.temp_max_mc)
		rt.temp_max_mc = rt.temp_mc;
	rt.vdd_mv = 900 - power_mw / 50;

	if (rt.temp_mc >= rt.temp_alarm_mc && !(rt.alert_status & RT_ALERT_TEMP_HIGH)) {
		evlog_add(RT_EV_TEMP_HIGH, rt.temp_mc / 1000);
		rt_alert(RT_ALERT_TEMP_HIGH);
	}
	if (rt.temp_mc >= 115000 && !rt.thermal_shutdown) {
		/* protect the silicon: drop the link, keep management alive */
		rt.thermal_shutdown = true;
		evlog_add(RT_EV_THERMAL_SHUTDOWN, rt.temp_mc / 1000);
		link_reset();
	}
}
