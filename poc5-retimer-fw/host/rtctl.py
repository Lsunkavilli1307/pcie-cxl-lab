#!/usr/bin/env python3
"""
rtctl.py - BMC-side management tool for the RT-4 retimer.

Runs on the BeagleBone Black (talking I2C through Linux i2c-dev) or on a PC
against the simulator (Unix socket). Pure Python 3 standard library.

    rtctl.py [--bus /dev/i2c-2 | --sim /tmp/rt-sim.sock] <command> ...

    info                      identity, firmware, boot slot
    status                    LTSSM state, rate, width, flags
    lanes                     per-lane preset / eye / errors for both pseudo-ports
    telemetry [--watch N]     temperature, voltage, counters (N s refresh)
    log                       event log
    train [--gen G]           full retrain, optionally to a new target rate
    inject degrade|kill PORT LANE | temp DEGC | clear
    alerts [--clear]
    fwupdate IMAGE [--no-activate]
    confirm                   accept the firmware running on trial
    reset                     reboot the retimer MCU
    monitor [--alert-gpio N]  BMC loop: wait for ALERT#, report, clear (Ctrl-C to stop)
    advance MS                simulator only: move simulated time forward

Register names come from include/rt_regs.h, parsed at start-up, so firmware
and tool always agree on the register map.
"""
import argparse, ctypes, fcntl, os, re, socket, struct, sys, time

# ---------------------------------------------------------------- register map
def load_regs():
    here = os.path.dirname(os.path.abspath(__file__))
    for p in (os.path.join(here, "..", "include", "rt_regs.h"), os.path.join(here, "rt_regs.h")):
        if os.path.exists(p):
            src = open(p).read()
            break
    else:
        sys.exit("rt_regs.h not found next to rtctl.py or in ../include")
    regs = {}
    for name, val in re.findall(r"#define\s+(RT_\w+)\s+(\(?[0-9xXa-fA-FuU<> ]+\)?)\s*(?:/\*.*)?$", src, re.M):
        try:
            regs[name] = int(eval(val.replace("u", "").replace("U", "")))
        except Exception:
            pass
    # enums: LTSSM state names and event codes, in declaration order
    def enum(tag):
        body = re.search(r"enum %s \{(.*?)\};" % tag, src, re.S).group(1)
        out, nxt = {}, 0
        for line in body.splitlines():
            m = re.match(r"\s*(RT_\w+)(?:\s*=\s*(\d+))?,", line)
            if m:
                nxt = int(m.group(2)) if m.group(2) else nxt
                out[nxt] = m.group(1)
                nxt += 1
        return out
    return regs, enum("rt_ltssm"), enum("rt_event")


R, LTSSM, EVENTS = load_regs()
LTSSM_TEXT = {"RT_LTSSM_DISABLED": "Disabled", "RT_LTSSM_DETECT": "Detect", "RT_LTSSM_POLLING": "Polling",
              "RT_LTSSM_CONFIG": "Configuration", "RT_LTSSM_L0": "L0", "RT_LTSSM_RECOVERY_LOCK": "Recovery.RcvrLock",
              "RT_LTSSM_RECOVERY_SPEED": "Recovery.Speed", "RT_LTSSM_RECOVERY_EQ0": "Recovery.Eq.Ph0",
              "RT_LTSSM_RECOVERY_EQ1": "Recovery.Eq.Ph1", "RT_LTSSM_RECOVERY_EQ2": "Recovery.Eq.Ph2",
              "RT_LTSSM_RECOVERY_EQ3": "Recovery.Eq.Ph3", "RT_LTSSM_HOT_RESET": "Hot Reset"}
GT_S = {0: "-", 1: "2.5 GT/s", 2: "5 GT/s", 3: "8 GT/s", 4: "16 GT/s", 5: "32 GT/s"}


# ---------------------------------------------------------------- transports
class I2CDevBus:
    """Linux i2c-dev: one I2C_RDWR ioctl = one transaction with repeated START."""
    I2C_RDWR, I2C_M_RD = 0x0707, 0x0001

    class Msg(ctypes.Structure):
        _fields_ = [("addr", ctypes.c_uint16), ("flags", ctypes.c_uint16),
                    ("len", ctypes.c_uint16), ("buf", ctypes.POINTER(ctypes.c_uint8))]

    class RdwrData(ctypes.Structure):
        pass

    RdwrData._fields_ = [("msgs", ctypes.POINTER(Msg)), ("nmsgs", ctypes.c_uint32)]

    def __init__(self, path, addr):
        self.fd = os.open(path, os.O_RDWR)
        self.addr = addr

    def _xfer(self, parts):
        msgs = (self.Msg * len(parts))()
        bufs = []
        for i, (flags, data) in enumerate(parts):
            b = (ctypes.c_uint8 * len(data))(*data)
            bufs.append(b)
            msgs[i] = self.Msg(self.addr, flags, len(data), ctypes.cast(b, ctypes.POINTER(ctypes.c_uint8)))
        fcntl.ioctl(self.fd, self.I2C_RDWR, self.RdwrData(msgs, len(parts)))
        return bufs

    def write(self, data: bytes):
        self._xfer([(0, data)])

    def write_read(self, data: bytes, n: int) -> bytes:
        bufs = self._xfer([(0, data), (self.I2C_M_RD, bytes(n))])
        return bytes(bufs[1])


class SimBus:
    """Same transactions, carried over the simulator's Unix socket."""
    def __init__(self, path):
        self.s = socket.socket(socket.AF_UNIX)
        self.s.connect(path)

    def _recv(self, n):
        b = b""
        while len(b) < n:
            k = self.s.recv(n - len(b))
            if not k:
                raise IOError("simulator closed the connection")
            b += k
        return b

    def write(self, data: bytes):
        self.s.sendall(struct.pack("<BH", 0, len(data)) + data)
        self._recv(1)

    def write_read(self, data: bytes, n: int) -> bytes:
        p = struct.pack("<H", n) + data
        self.s.sendall(struct.pack("<BH", 1, len(p)) + p)
        return self._recv(n)


# ---------------------------------------------------------------- device
class Retimer:
    def __init__(self, bus):
        self.bus = bus

    def rd(self, reg, n=1):
        raw = self.bus.write_read(struct.pack(">H", reg), 4 * n)
        v = struct.unpack("<%dI" % n, raw)
        return v[0] if n == 1 else list(v)

    def wr(self, reg, *vals):
        self.bus.write(struct.pack(">H", reg) + struct.pack("<%dI" % len(vals), *vals))

    def advance(self, ms):                      # simulator only
        self.wr(R["RT_REG_SIM_ADVANCE_MS"], ms)

    def status(self):
        s = self.rd(R["RT_REG_STATUS"])
        return {"ltssm": LTSSM_TEXT.get(LTSSM.get(s & 0xff, ""), "?"), "gen": (s >> 8) & 0xf,
                "width": (s >> 12) & 0xf, "link_up": bool(s & R["RT_ST_LINK_UP"]),
                "speed_degraded": bool(s & R["RT_ST_SPEED_DEGRADED"]),
                "width_degraded": bool(s & R["RT_ST_WIDTH_DEGRADED"]),
                "thermal_shutdown": bool(s & R["RT_ST_THERMAL_SHUTDOWN"]),
                "fw_unconfirmed": bool(s & R["RT_ST_FW_UNCONFIRMED"])}

    def info(self):
        v = self.rd(R["RT_REG_FW_VERSION"])
        b = self.rd(R["RT_REG_BOOT_INFO"])
        return {"id": self.rd(R["RT_REG_ID"]), "version": f"{v >> 16}.{(v >> 8) & 0xff}.{v & 0xff}",
                "slot": "AB"[b & 1], "trial": (b >> 8) & 0xff, "boot_count": b >> 16,
                "flags": self.rd(R["RT_REG_BUILD_FLAGS"])}

    def lanes(self):
        out = []
        for port in range(R["RT_NUM_PORTS"]):
            for lane in range(R["RT_NUM_LANES"]):
                st, eye, mui, errs = self.rd(R["RT_REG_LANE_BASE"] + port * 0x100 + lane * 0x10, 4)
                out.append({"port": "AB"[port], "lane": lane, "detected": bool(st & 1),
                            "locked": bool(st & 2), "preset": (st >> 8) & 0xf,
                            "eye_mv": eye, "eye_mui": mui, "errs": errs})
        return out

    def telemetry(self):
        t = self.rd(R["RT_REG_TEMP_MC"], 8)
        return {"temp_c": t[0] / 1000, "vdd_mv": t[1], "uptime_ms": t[2], "retrains": t[3],
                "corr_errs": t[4], "link_ups": t[5], "alarm_c": t[6] / 1000, "temp_max_c": t[7] / 1000}

    def log(self):
        total = self.rd(R["RT_REG_LOG_COUNT"])
        out = []
        for seq in range(max(0, total - R["RT_LOG_DEPTH"]), total):
            self.wr(R["RT_REG_LOG_INDEX"], seq)
            t, e = self.rd(R["RT_REG_LOG_TIME"], 2)
            out.append((seq, t, EVENTS.get(e >> 24, "?").replace("RT_EV_", ""), e & 0xffffff))
        return out

    def inject(self, code, arg=0):
        self.wr(R["RT_REG_INJECT_ARG"], arg)
        self.wr(R["RT_REG_INJECT"], code)

    def train(self, gen=None):
        ctrl = self.rd(R["RT_REG_CTRL"])
        if gen:
            ctrl = (ctrl & ~R["RT_CTRL_TARGET_GEN_MASK"]) | gen << R["RT_CTRL_TARGET_GEN_SHIFT"]
        self.wr(R["RT_REG_CTRL"], ctrl | R["RT_CTRL_RETRAIN"] | R["RT_CTRL_LINK_EN"])

    # ---- firmware update -------------------------------------------------
    def fw_status(self):
        s = self.rd(R["RT_REG_FWUPD_STATUS"])
        return s & 0xff, (s >> 8) & 0xff, bool(s >> 16 & 1)

    def fw_cmd(self, cmd, sim=False, timeout=5.0):
        self.wr(R["RT_REG_FWUPD_CMD"], cmd)
        end = time.time() + timeout
        while True:
            if sim:
                self.advance(1)                 # the MCU main loop runs in simulated time
            st, err, busy = self.fw_status()
            if not busy:
                return st, err
            if time.time() > end:
                raise TimeoutError("firmware update command timed out")
            time.sleep(0.002)

    def fwupdate(self, image: bytes, activate=True, sim=False, progress=True):
        CH = R["RT_FWUPD_CHUNK"]
        self.fw_cmd(R["RT_FWUPD_ABORT"], sim)
        self.wr(R["RT_REG_FWUPD_SIZE"], len(image))
        st, err = self.fw_cmd(R["RT_FWUPD_START"], sim)
        if st != R["RT_FWUPD_ST_RECEIVING"]:
            raise RuntimeError(f"START failed (state {st}, error {err})")
        for off in range(0, len(image), CH):
            chunk = image[off:off + CH]
            padded = chunk.ljust((len(chunk) + 3) & ~3, b"\xff")
            self.wr(R["RT_REG_FWUPD_DATA"], *struct.unpack("<%dI" % (len(padded) // 4), padded))
            self.wr(R["RT_REG_FWUPD_OFFSET"], off, len(chunk))     # OFFSET then LEN (auto-increment)
            st, err = self.fw_cmd(R["RT_FWUPD_WRITE"], sim)
            if err:
                raise RuntimeError(f"WRITE at {off} failed: error {err}")
            if progress and (off // CH) % 64 == 0:
                print(f"  {off + len(chunk):6d}/{len(image)} bytes", flush=True)
        st, err = self.fw_cmd(R["RT_FWUPD_VERIFY"], sim)
        if st != R["RT_FWUPD_ST_VERIFIED"]:
            raise RuntimeError(f"VERIFY failed: error {err}")
        if activate:
            self.fw_cmd(R["RT_FWUPD_ACTIVATE"], sim)
        return True


# ---------------------------------------------------------------- CLI
def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--bus", default="/dev/i2c-2", help="i2c-dev node (BeagleBone: /dev/i2c-2)")
    ap.add_argument("--addr", type=lambda x: int(x, 0), default=R["RT_I2C_ADDR"])
    ap.add_argument("--sim", help="simulator socket instead of real I2C")
    ap.add_argument("cmd")
    ap.add_argument("args", nargs="*")
    ap.add_argument("--gen", type=int)
    ap.add_argument("--watch", type=float)
    ap.add_argument("--clear", action="store_true")
    ap.add_argument("--no-activate", action="store_true")
    ap.add_argument("--alert-gpio", type=int, help="sysfs GPIO number wired to ALERT# (BeagleBone P8_11 = 45)")
    a = ap.parse_args()

    rt = Retimer(SimBus(a.sim) if a.sim else I2CDevBus(a.bus, a.addr))
    if rt.rd(R["RT_REG_ID"]) != R["RT_ID_VALUE"]:
        sys.exit("no RT-4 retimer answering (wrong bus/address?)")

    if a.cmd == "info":
        for k, v in rt.info().items():
            print(f"{k:12s} {hex(v) if k == 'id' else v}")
    elif a.cmd == "status":
        s = rt.status()
        print(f"LTSSM {s['ltssm']}, {GT_S[s['gen']]} (Gen{s['gen']}) x{s['width']}, link {'UP' if s['link_up'] else 'down'}")
        flags = [k for k in ("speed_degraded", "width_degraded", "thermal_shutdown", "fw_unconfirmed") if s[k]]
        print("flags:", ", ".join(flags) or "none")
    elif a.cmd == "lanes":
        print("port lane det lock preset  eye(mV) eye(mUI)  errors")
        for l in rt.lanes():
            print(f"  {l['port']}   {l['lane']}   {'y' if l['detected'] else 'n'}   {'y' if l['locked'] else 'n'}   "
                  f"P{l['preset']:<4d} {l['eye_mv']:7d} {l['eye_mui']:8d} {l['errs']:7d}")
    elif a.cmd == "telemetry":
        while True:
            t = rt.telemetry()
            print(f"T {t['temp_c']:.1f} C (max {t['temp_max_c']:.1f}, alarm {t['alarm_c']:.0f})  VDD {t['vdd_mv']} mV  "
                  f"up {t['uptime_ms'] / 1000:.1f} s  retrains {t['retrains']}  corr.errs {t['corr_errs']}  link-ups {t['link_ups']}")
            if not a.watch:
                break
            time.sleep(a.watch)
    elif a.cmd == "log":
        for seq, t, ev, arg in rt.log():
            print(f"#{seq:<4d} {t / 1000:9.3f} s  {ev:18s} 0x{arg:06x}")
    elif a.cmd == "train":
        rt.train(a.gen)
        print("retrain requested")
    elif a.cmd == "inject":
        kind = a.args[0]
        if kind == "clear":
            rt.inject(R["RT_INJ_CLEAR"])
        elif kind in ("degrade", "kill"):
            port = "AB".index(a.args[1].upper())
            rt.inject(R["RT_INJ_LANE_DEGRADE" if kind == "degrade" else "RT_INJ_LANE_KILL"], port << 8 | int(a.args[2]))
        elif kind == "temp":
            rt.inject(R["RT_INJ_TEMP_OFFSET"], int(a.args[1]))
        print("injected", " ".join(a.args))
    elif a.cmd == "alerts":
        st = rt.rd(R["RT_REG_ALERT_STATUS"])
        names = [n[9:] for n, v in R.items() if n.startswith("RT_ALERT_") and st & v]
        print(f"alert status 0x{st:x}: {', '.join(names) or 'none'}")
        if a.clear:
            rt.wr(R["RT_REG_ALERT_STATUS"], st)
    elif a.cmd == "fwupdate":
        img = open(a.args[0], "rb").read()
        rt.fwupdate(img, activate=not a.no_activate, sim=bool(a.sim))
        print("image verified" + ("; activated, retimer is rebooting into it (trial)" if not a.no_activate else ""))
    elif a.cmd == "confirm":
        st, err = rt.fw_cmd(R["RT_FWUPD_CONFIRM"], sim=bool(a.sim))
        print("confirmed" if not err else f"confirm failed: error {err}")
    elif a.cmd == "reset":
        rt.wr(R["RT_REG_CTRL"], rt.rd(R["RT_REG_CTRL"]) | R["RT_CTRL_SOFT_RESET"])
    elif a.cmd == "monitor":
        # What a BMC daemon does: sleep until the device pulls ALERT# low (or poll
        # once a second without the wire), then find out why and acknowledge.
        gpio = f"/sys/class/gpio/gpio{a.alert_gpio}/value" if a.alert_gpio is not None else None
        if gpio and not os.path.exists(gpio):
            open("/sys/class/gpio/export", "w").write(str(a.alert_gpio))
        last_seq = rt.rd(R["RT_REG_LOG_COUNT"])
        print("monitoring; ALERT# via", gpio or "polling")
        while True:
            asserted = (open(gpio).read().strip() == "0") if gpio else rt.rd(R["RT_REG_ALERT_STATUS"]) & rt.rd(R["RT_REG_ALERT_MASK"])
            if asserted:
                st = rt.rd(R["RT_REG_ALERT_STATUS"])
                names = [n[9:] for n, v in R.items() if n.startswith("RT_ALERT_") and st & v]
                s = rt.status()
                print(f"{time.strftime('%H:%M:%S')} ALERT {', '.join(names)} | link {'UP' if s['link_up'] else 'down'} "
                      f"Gen{s['gen']} x{s['width']} | {rt.telemetry()['temp_c']:.1f} C")
                for seq, t, ev, arg in rt.log():
                    if seq >= last_seq:
                        print(f"    event #{seq} {ev} 0x{arg:06x}")
                last_seq = rt.rd(R["RT_REG_LOG_COUNT"])
                rt.wr(R["RT_REG_ALERT_STATUS"], st)
            time.sleep(0.2 if gpio else 1.0)
    elif a.cmd == "advance":
        rt.advance(int(a.args[0]))
    else:
        sys.exit(f"unknown command {a.cmd}")


if __name__ == "__main__":
    main()
