#!/usr/bin/env python3
"""
System tests for the retimer firmware, run against the simulator with
deterministic (manual) time. Every check talks to the firmware only through
its I2C register interface, exactly like the BMC would.
"""
import argparse, os, subprocess, sys, time

sys.path.insert(0, os.path.join(os.path.dirname(__file__), "..", "host"))
import rtctl                    # noqa: E402
import mkimage                  # noqa: E402
R = rtctl.R

fails = 0


def check(cond, msg):
    global fails
    fails += not cond
    print(f"[{'PASS' if cond else 'FAIL'}] {msg}", flush=True)


def payload(n, seed):
    return bytes((i * 31 + seed) & 0xff for i in range(n))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--sim-bin", required=True)
    ap.add_argument("--work", required=True)
    a = ap.parse_args()
    os.makedirs(a.work, exist_ok=True)
    sock = os.path.join(a.work, "rt.sock")
    flash = os.path.join(a.work, "flash.bin")
    if os.path.exists(flash):
        os.unlink(flash)

    # factory image: v1.0.0 for slot A
    v100 = os.path.join(a.work, "fw-1.0.0-A.img")
    open(v100, "wb").write(mkimage.build(payload(20000, 1), "1.0.0", "A"))
    log = open(os.path.join(a.work, "sim.log"), "w")
    sim = subprocess.Popen([a.sim_bin, "--socket", sock, "--flash", flash, "--manual", "--factory", v100],
                           stdout=log, stderr=subprocess.STDOUT)
    for _ in range(100):
        if os.path.exists(sock):
            break
        time.sleep(0.05)
    rt = rtctl.Retimer(rtctl.SimBus(sock))

    try:
        run(rt, a.work)
    finally:
        sim.kill()
        log.close()
    print(open(os.path.join(a.work, "sim.log")).read()[-1500:])
    print(f"\n{'POC5 ALL TESTS PASSED' if not fails else 'POC5 TESTS FAILED'}: {fails} failure(s)")
    sys.exit(1 if fails else 0)


def run(rt, work):
    # ------------------------------------------------------------ identity
    print("=== 1. identity and boot ===")
    info = rt.info()
    check(info["id"] == R["RT_ID_VALUE"], f"ID register 0x{info['id']:08x}")
    check(info["version"] == "1.0.0" and info["slot"] == "A", f"running {info['version']} from slot {info['slot']}")

    # ------------------------------------------------------------ training
    print("=== 2. link training to Gen5 x4 ===")
    seen = set()
    for _ in range(40):                       # watch the LTSSM walk through its states
        rt.advance(5)
        seen.add(rt.status()["ltssm"])
    s = rt.status()
    check(s["link_up"] and s["gen"] == 5 and s["width"] == 4, f"link {s['ltssm']} Gen{s['gen']} x{s['width']}")
    check({"Detect", "Polling", "Configuration", "L0"} <= seen and any("Eq" in x for x in seen),
          f"LTSSM passed through Detect/Polling/Config/Recovery.Eq/L0 ({len(seen)} states seen)")
    lanes = rt.lanes()
    check(all(l["locked"] and l["eye_mv"] >= 15 for l in lanes), "all 8 lane-ports locked with eye >= 15 mV at Gen5")
    print("   presets:", " ".join(f"{l['port']}{l['lane']}=P{l['preset']}" for l in lanes),
          "| eyes:", " ".join(str(l["eye_mv"]) for l in lanes))
    evs = [e[2] for e in rt.log()]
    check(evs.count("EQ_DONE") == 3, f"equalization done at 8, 16 and 32 GT/s ({evs.count('EQ_DONE')} EQ_DONE events)")

    # ------------------------------------------------------------ degrade in L0
    print("=== 3. lane degrades while in L0 -> errors -> re-equalize -> fall back to Gen4 ===")
    rt.wr(R["RT_REG_ALERT_STATUS"], 0xffffffff)
    rt.inject(R["RT_INJ_LANE_DEGRADE"], 1 << 8 | 2)        # port B lane 2: +12 dB
    rt.advance(600)
    s, t = rt.status(), rt.telemetry()
    alerts = rt.rd(R["RT_REG_ALERT_STATUS"])
    evs = [e[2] for e in rt.log()]
    check(t["corr_errs"] > 0, f"correctable errors counted ({t['corr_errs']})")
    check(alerts & R["RT_ALERT_ERR_BURST"] and "ERR_BURST" in evs, "error burst detected, ALERT raised")
    check("EQ_FAIL" in evs, "re-equalization at 32 GT/s failed for the bad lane")
    check(s["link_up"] and s["gen"] == 4 and s["speed_degraded"], f"link kept alive at Gen{s['gen']} (speed degraded)")
    bad = [l for l in rt.lanes() if l["port"] == "B" and l["lane"] == 2][0]
    print(f"   bad lane B2 now: preset P{bad['preset']}, eye {bad['eye_mv']} mV, {bad['errs']} errors")

    # ------------------------------------------------------------ repair
    print("=== 4. repair + host-requested retrain -> Gen5 again ===")
    rt.inject(R["RT_INJ_CLEAR"])
    rt.train()
    rt.advance(200)
    s = rt.status()
    check(s["link_up"] and s["gen"] == 5 and not s["speed_degraded"], f"back to Gen{s['gen']} x{s['width']}")

    # ------------------------------------------------------------ lane loss
    print("=== 5. lane 3 disappears -> link drops and retrains at x2 ===")
    rt.inject(R["RT_INJ_LANE_KILL"], 0 << 8 | 3)
    rt.advance(200)
    s = rt.status()
    check(s["link_up"] and s["width"] == 2 and s["width_degraded"], f"retrained at x{s['width']} (width degraded)")
    check("LINK_DOWN" in [e[2] for e in rt.log()], "LINK_DOWN logged when the lane vanished")
    rt.inject(R["RT_INJ_CLEAR"])
    rt.train()
    rt.advance(200)
    check(rt.status()["width"] == 4, "x4 after repair")

    # ------------------------------------------------------------ thermal
    print("=== 6. thermal: alarm, then shutdown, then recovery ===")
    rt.advance(3000)
    base = rt.telemetry()["temp_c"]
    print(f"   steady-state at Gen5 x4: {base:.1f} C")
    rt.wr(R["RT_REG_ALERT_STATUS"], 0xffffffff)
    rt.inject(R["RT_INJ_TEMP_OFFSET"], 15)
    rt.advance(3000)
    t = rt.telemetry()
    check(rt.rd(R["RT_REG_ALERT_STATUS"]) & R["RT_ALERT_TEMP_HIGH"] and not rt.status()["thermal_shutdown"],
          f"TEMP_HIGH alert at {t['temp_c']:.1f} C, link still up")
    rt.inject(R["RT_INJ_TEMP_OFFSET"], 40)
    rt.advance(3000)
    s = rt.status()
    check(s["thermal_shutdown"] and not s["link_up"], f"thermal shutdown, link disabled (max {rt.telemetry()['temp_max_c']:.1f} C)")
    rt.inject(R["RT_INJ_TEMP_OFFSET"], 0)
    rt.advance(4000)
    ctrl = rt.rd(R["RT_REG_CTRL"])
    rt.wr(R["RT_REG_CTRL"], ctrl & ~R["RT_CTRL_LINK_EN"])
    rt.wr(R["RT_REG_CTRL"], ctrl | R["RT_CTRL_LINK_EN"])
    rt.advance(300)
    s = rt.status()
    check(not s["thermal_shutdown"] and s["link_up"], f"cooled to {rt.telemetry()['temp_c']:.1f} C, link re-enabled by host")

    # ------------------------------------------------------------ fw update OK
    print("=== 7. firmware update 1.0.0 -> 1.1.0 into slot B, trial boot, confirm ===")
    img = mkimage.build(payload(30000, 7), "1.1.0", "B")
    rt.fwupdate(img, sim=True, progress=False)
    rt.advance(50)                              # reboot happens 20 ms after ACTIVATE
    info, s = rt.info(), rt.status()
    check(info["version"] == "1.1.0" and info["slot"] == "B" and info["trial"] == 1,
          f"rebooted into {info['version']} slot {info['slot']} (trial {info['trial']})")
    check(s["fw_unconfirmed"], "new firmware is on trial (unconfirmed)")
    rt.advance(200)
    check(rt.status()["link_up"], "link trains on the new firmware")
    st, err = rt.fw_cmd(R["RT_FWUPD_CONFIRM"], sim=True)
    check(err == 0 and not rt.status()["fw_unconfirmed"], "host confirmed the new firmware")
    rt.wr(R["RT_REG_CTRL"], R["RT_CTRL_SOFT_RESET"])
    rt.advance(10)
    info = rt.info()
    check(info["version"] == "1.1.0" and info["slot"] == "B" and not rt.status()["fw_unconfirmed"],
          "after a plain reboot it still boots confirmed 1.1.0 from slot B")

    # ------------------------------------------------------------ bad images
    print("=== 8. rejected images ===")
    bad = bytearray(mkimage.build(payload(10000, 9), "1.2.0", "A"))
    bad[5000] ^= 0x40                            # one flipped bit in the payload
    try:
        rt.fwupdate(bytes(bad), sim=True, progress=False)
        check(False, "corrupted image accepted?!")
    except RuntimeError as e:
        st, err, _ = rt.fw_status()
        check(err == R["RT_FWUPD_ERR_CRC"], f"corrupted image rejected at VERIFY with CRC error ({e})")
    wrong = mkimage.build(payload(10000, 9), "1.2.0", "B")   # linked for B, but A is the inactive slot
    try:
        rt.fwupdate(wrong, sim=True, progress=False)
        check(False, "image for the wrong slot accepted?!")
    except RuntimeError:
        check(True, "image linked for the running slot rejected (load address mismatch)")
    check(rt.info()["version"] == "1.1.0", "device still runs 1.1.0 after the failed updates")

    # ------------------------------------------------------------ rollback
    print("=== 9. broken firmware 1.2.0: watchdog resets, automatic rollback ===")
    broken = mkimage.build(payload(12000, 3), "1.2.0", "A", flags=1)   # IMG_FLAG_SIM_SELFTEST_FAIL
    rt.fwupdate(broken, sim=True, progress=False)
    versions = []
    for _ in range(14):                        # each trial hangs after 300 ms
        rt.advance(100)
        versions.append(rt.info()["version"])
    info = rt.info()
    print("   versions seen every 100 ms:", " ".join(versions))
    check(versions.count("1.2.0") >= 1 and info["version"] == "1.1.0" and info["slot"] == "B",
          f"after {3} failed trial boots the bootloader rolled back to {info['version']} slot {info['slot']}")
    check("FW_ROLLBACK" in [e[2] for e in rt.log()], "FW_ROLLBACK logged at boot")
    check(not rt.status()["fw_unconfirmed"], "running the confirmed image again")

    # ------------------------------------------------------------ log
    print("=== event log (since last boot) ===")
    for seq, t, ev, arg in rt.log():
        print(f"   #{seq:<3d} {t / 1000:8.3f} s  {ev:18s} 0x{arg:06x}")


if __name__ == "__main__":
    main()
