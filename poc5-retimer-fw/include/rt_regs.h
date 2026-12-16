/*
 * rt_regs.h - management register map of the "RT-4" retimer model.
 *
 * Host interface: I2C/SMBus target at 7-bit address RT_I2C_ADDR.
 *   write:  [S addr+W] [reg_hi] [reg_lo] [d0 d1 d2 d3]* [P]     (32-bit LE values)
 *   read:   [S addr+W] [reg_hi] [reg_lo] [Sr addr+R] [d0 d1 d2 d3]* [P]
 * Multi-word transfers auto-increment the register address by 4.
 *
 * The same header is used by the firmware (core + STM32 + simulator) and
 * parsed by host/rtctl.py, so the two sides cannot drift apart.
 */
#ifndef RT_REGS_H
#define RT_REGS_H

#define RT_I2C_ADDR             0x21
#define RT_NUM_LANES            4
#define RT_NUM_PORTS            2           /* pseudo-port A (to root port), B (to endpoint) */

/* ---- identity ---- */
#define RT_REG_ID               0x0000      /* RO 0x52540004 ("RT", 4 lanes) */
#define RT_REG_FW_VERSION       0x0004      /* RO major<<16 | minor<<8 | patch */
#define RT_REG_BOOT_INFO        0x0008      /* RO slot<<0 | trial<<8 | boot_count<<16 */
#define RT_REG_BUILD_FLAGS      0x000C      /* RO image flags (from image header) */

/* ---- link control / status ---- */
#define RT_REG_CTRL             0x0010
#define   RT_CTRL_LINK_EN           (1u << 0)
#define   RT_CTRL_RETRAIN           (1u << 1)   /* self-clearing */
#define   RT_CTRL_SOFT_RESET        (1u << 2)   /* firmware reboot */
#define   RT_CTRL_TARGET_GEN_SHIFT  8           /* 1..5 */
#define   RT_CTRL_TARGET_GEN_MASK   (0x7u << 8)
#define RT_REG_STATUS           0x0014      /* RO */
#define   RT_ST_LTSSM_MASK          0xffu       /* enum rt_ltssm */
#define   RT_ST_GEN_SHIFT           8           /* current data rate generation */
#define   RT_ST_WIDTH_SHIFT         12          /* current width (lanes) */
#define   RT_ST_LINK_UP             (1u << 16)
#define   RT_ST_SPEED_DEGRADED      (1u << 17)  /* trained below target */
#define   RT_ST_WIDTH_DEGRADED      (1u << 18)
#define   RT_ST_THERMAL_SHUTDOWN    (1u << 19)
#define   RT_ST_FW_UNCONFIRMED      (1u << 20)  /* trial boot not yet confirmed */
#define RT_REG_ALERT_STATUS     0x0018      /* RW1C; ALERT# pin asserted while (status & mask) */
#define RT_REG_ALERT_MASK       0x001C
#define   RT_ALERT_LINK_DOWN        (1u << 0)
#define   RT_ALERT_LINK_UP          (1u << 1)
#define   RT_ALERT_TEMP_HIGH        (1u << 2)
#define   RT_ALERT_MARGIN_LOW       (1u << 3)
#define   RT_ALERT_ERR_BURST        (1u << 4)
#define   RT_ALERT_FWUPD_DONE       (1u << 5)

/* ---- telemetry ---- */
#define RT_REG_TEMP_MC          0x0020      /* die temperature, milli-degC */
#define RT_REG_VDD_MV           0x0024
#define RT_REG_UPTIME_MS        0x0028
#define RT_REG_RETRAIN_COUNT    0x002C
#define RT_REG_CORR_ERRS        0x0030      /* total correctable errors (all lanes) */
#define RT_REG_LINK_UP_COUNT    0x0034
#define RT_REG_TEMP_ALARM_MC    0x0038      /* RW alarm threshold */
#define RT_REG_TEMP_MAX_MC      0x003C      /* RO highest temperature seen */

/* per lane, per pseudo-port: base + port*0x100 + lane*0x10 */
#define RT_REG_LANE_BASE        0x0100
#define RT_LANE(port, lane)     (RT_REG_LANE_BASE + (port) * 0x100 + (lane) * 0x10)
#define   RT_LANE_STATUS            0x0       /* bit0 detected, bit1 locked, [11:8] preset */
#define   RT_LANE_EYE_MV            0x4       /* eye height after EQ, mV */
#define   RT_LANE_EYE_MUI           0x8       /* eye width, milli-UI */
#define   RT_LANE_ERRS              0xC       /* correctable errors on this lane */

/* ---- event log (ring of RT_LOG_DEPTH entries) ---- */
#define RT_REG_LOG_COUNT        0x0300      /* RO total events ever logged */
#define RT_REG_LOG_INDEX        0x0304      /* RW sequence number to read */
#define RT_REG_LOG_TIME         0x0308      /* RO time (ms) of entry LOG_INDEX */
#define RT_REG_LOG_EVENT        0x030C      /* RO code<<24 | arg */
#define RT_LOG_DEPTH            32

/* ---- test / bring-up hooks (would be fused off in production) ---- */
#define RT_REG_INJECT           0x0400      /* WO see RT_INJ_* */
#define   RT_INJ_CLEAR              0
#define   RT_INJ_LANE_DEGRADE       1       /* arg: port<<8 | lane, adds 12 dB loss */
#define   RT_INJ_LANE_KILL          2       /* arg: port<<8 | lane, lane not detected */
#define   RT_INJ_TEMP_OFFSET        3       /* arg: +degC */
#define RT_REG_INJECT_ARG       0x0404      /* argument, write BEFORE RT_REG_INJECT */
#define RT_REG_CHANNEL_LOSS     0x0410      /* RW base channel loss, tenths of dB at Nyquist */

/* ---- firmware update ---- */
#define RT_REG_FWUPD_CMD        0x0500      /* WO, see RT_FWUPD_* */
#define   RT_FWUPD_START            1       /* erase inactive slot; uses SIZE */
#define   RT_FWUPD_WRITE            2       /* program DATA window at OFFSET, LEN bytes */
#define   RT_FWUPD_VERIFY           3       /* check header + CRC of the whole image */
#define   RT_FWUPD_ACTIVATE         4       /* mark slot pending (trial) and reboot */
#define   RT_FWUPD_CONFIRM          5       /* host says new firmware is good */
#define   RT_FWUPD_ABORT            6
#define RT_REG_FWUPD_STATUS     0x0504      /* RO state<<0 | error<<8 | busy<<16 */
#define   RT_FWUPD_ST_IDLE          0
#define   RT_FWUPD_ST_RECEIVING     1
#define   RT_FWUPD_ST_VERIFIED      2
#define   RT_FWUPD_ST_ERROR         3
#define   RT_FWUPD_ERR_NONE         0
#define   RT_FWUPD_ERR_SIZE         1
#define   RT_FWUPD_ERR_SEQ          2       /* command not valid in this state */
#define   RT_FWUPD_ERR_FLASH        3
#define   RT_FWUPD_ERR_MAGIC        4
#define   RT_FWUPD_ERR_CRC          5
#define   RT_FWUPD_ERR_OFFSET       6
#define RT_REG_FWUPD_SIZE       0x0508      /* RW total image size (header + payload) */
#define RT_REG_FWUPD_OFFSET     0x050C      /* RW offset of the DATA window */
#define RT_REG_FWUPD_LEN        0x0510      /* RW bytes valid in DATA window */
#define RT_REG_FWUPD_DATA       0x0580      /* RW 128-byte data window */
#define RT_FWUPD_CHUNK          128

/* ---- simulator only: advance simulated time ---- */
#define RT_REG_SIM_ADVANCE_MS   0x0F00

#define RT_ID_VALUE             0x52540004u

/* LTSSM states reported in STATUS[7:0] */
enum rt_ltssm {
	RT_LTSSM_DISABLED = 0,
	RT_LTSSM_DETECT,
	RT_LTSSM_POLLING,
	RT_LTSSM_CONFIG,
	RT_LTSSM_L0,
	RT_LTSSM_RECOVERY_LOCK,
	RT_LTSSM_RECOVERY_SPEED,
	RT_LTSSM_RECOVERY_EQ0,
	RT_LTSSM_RECOVERY_EQ1,
	RT_LTSSM_RECOVERY_EQ2,
	RT_LTSSM_RECOVERY_EQ3,
	RT_LTSSM_HOT_RESET,
};

/* event log codes */
enum rt_event {
	RT_EV_BOOT = 1,             /* arg: slot<<8 | trial */
	RT_EV_LINK_UP,              /* arg: gen<<8 | width */
	RT_EV_LINK_DOWN,            /* arg: reason */
	RT_EV_SPEED_CHANGE,         /* arg: from<<8 | to */
	RT_EV_EQ_DONE,              /* arg: gen<<8 | worst eye mV */
	RT_EV_EQ_FAIL,              /* arg: gen<<8 | lane */
	RT_EV_WIDTH_DOWNGRADE,      /* arg: width */
	RT_EV_ERR_BURST,            /* arg: lane */
	RT_EV_TEMP_HIGH,            /* arg: degC */
	RT_EV_THERMAL_SHUTDOWN,     /* arg: degC */
	RT_EV_FWUPD_VERIFIED,       /* arg: slot */
	RT_EV_FWUPD_ACTIVATE,       /* arg: slot */
	RT_EV_FW_CONFIRMED,         /* arg: slot */
	RT_EV_FW_ROLLBACK,          /* arg: bad slot */
	RT_EV_INJECT,               /* arg: inject code<<8 | low byte of arg */
};

#endif
