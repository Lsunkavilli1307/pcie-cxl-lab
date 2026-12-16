#!/usr/bin/env python3
"""
Minimal QMP client for manual experiments.

  tools/qmp.py SOCK cmd device_del id=acc0
  tools/qmp.py SOCK cmd device_add driver=vaccel id=acc1 bus=rp1
  tools/qmp.py SOCK hmp "pcie_aer_inject_error acc0 COMP_ABORT"      # host-side AER injection
  tools/qmp.py SOCK hmp "pcie_aer_inject_error acc0 BAD_TLP"       # a correctable error name
  tools/qmp.py SOCK hmp "info pci"
  tools/qmp.py SOCK cmd cxl-inject-poison path=/machine/peripheral/cxl-mem0 start=2048 length=256

Start the guest with `tools/run-guest.sh -q SOCK ...` to get the socket.
"""
import json, socket, sys


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        sys.exit(2)
    sock, kind = sys.argv[1], sys.argv[2]
    s = socket.socket(socket.AF_UNIX)
    s.connect(sock)
    f = s.makefile("rw")
    json.loads(f.readline())

    def send(name, args=None):
        f.write(json.dumps({"execute": name, "arguments": args or {}}) + "\n")
        f.flush()
        while True:
            m = json.loads(f.readline())
            if "event" not in m:
                return m

    send("qmp_capabilities")
    if kind == "hmp":
        r = send("human-monitor-command", {"command-line": " ".join(sys.argv[3:])})
        print(r.get("return", r))
    else:
        args = {}
        for kv in sys.argv[4:]:
            k, v = kv.split("=", 1)
            args[k] = int(v) if v.isdigit() else v
        print(json.dumps(send(sys.argv[3], args), indent=1))


if __name__ == "__main__":
    main()
