#!/usr/bin/env python3
"""
POC 3 host-side runner.

Boots the guest with a QMP socket, streams the serial console, and when the
guest prints a "LAB:" marker it performs the matching QMP action:

    LAB:REQUEST_UNPLUG  ->  device_del acc0            (attention button -> pciehp)
    LAB:REQUEST_PLUG    ->  device_add vaccel,bus=rp1  (presence detect -> pciehp)

QMP (QEMU Machine Protocol) is JSON over a socket; this is how management
software like libvirt drives QEMU, and how lab automation scripts would
drive a real hot-plug test fixture.

    ./run_test.py INITRAMFS [--log out.log]
"""
import argparse, json, os, socket, subprocess, sys, time

LAB = os.path.abspath(os.path.join(os.path.dirname(__file__), ".."))


class QMP:
    def __init__(self, path, timeout=20):
        end = time.time() + timeout
        while True:
            try:
                self.s = socket.socket(socket.AF_UNIX)
                self.s.connect(path)
                break
            except OSError:
                if time.time() > end:
                    raise
                time.sleep(0.2)
        self.f = self.s.makefile("rw")
        json.loads(self.f.readline())               # greeting
        self.cmd("qmp_capabilities")

    def cmd(self, name, **args):
        self.f.write(json.dumps({"execute": name, "arguments": args}) + "\n")
        self.f.flush()
        while True:
            msg = json.loads(self.f.readline())
            if "event" in msg:                        # skip async events
                print(f"   [qmp event] {msg['event']}", flush=True)
                continue
            return msg


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("initramfs")
    ap.add_argument("--log", default=None)
    a = ap.parse_args()

    sock = f"/tmp/lab-qmp-{os.getpid()}.sock"
    qdev = ["-device", "pcie-root-port,id=rp1,chassis=1,slot=1",
            "-device", "vaccel,id=acc0,bus=rp1"]
    cmd = [f"{LAB}/tools/run-guest.sh", "-i", a.initramfs, "-r", "/lab/guest-test.sh",
           "-q", sock, "--"] + qdev
    p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, bufsize=1)
    qmp = None
    log = open(a.log, "w") if a.log else None
    ok = False
    for line in p.stdout:
        sys.stdout.write(line)
        if log:
            log.write(line)
        if qmp is None and os.path.exists(sock):
            qmp = QMP(sock)
        if "LAB:REQUEST_UNPLUG" in line:
            print(f"   [runner] device_del acc0 -> {qmp.cmd('device_del', id='acc0')}", flush=True)
        elif "LAB:REQUEST_PLUG" in line:
            r = qmp.cmd("device_add", driver="vaccel", id="acc1", bus="rp1")
            print(f"   [runner] device_add vaccel -> {r}", flush=True)
        if "POC3 ALL TESTS PASSED" in line:
            ok = True
    p.wait()
    if os.path.exists(sock):
        os.unlink(sock)
    print("RUNNER RESULT:", "PASS" if ok else "FAIL")
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main()
