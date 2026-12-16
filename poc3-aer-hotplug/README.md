# POC 3: Error recovery, resets and hot-plug

**Lessons:** 6. **Time:** 1 week. Uses the POC 1 device and driver.

Production drivers are judged by what happens when things break. This POC breaks the
device in every standard way and checks that Linux and the driver recover, automatically,
in one test run:

| # | Fault | How it is caused | Expected recovery |
|---|---|---|---|
| 1 | engine hang | `ERR_INJECT=1` | driver timeout → engine reset → work continues |
| 2 | correctable (Bad TLP) | `ERR_INJECT=2` → AER ERR_COR | counted in `aer_dev_correctable`, no driver action |
| 3 | non-fatal (Completer Abort) | `ERR_INJECT=3` → AER ERR_NONFATAL | `error_detected(normal)` → `mmio_enabled` → `resume` |
| 4 | fatal (Malformed TLP) | `ERR_INJECT=4` → AER ERR_FATAL | `error_detected(frozen)` → link reset → `slot_reset` → `resume` |
| 5 | FLR | `echo 1 > .../reset` | `reset_prepare` → FLR → `reset_done` re-init |
| 6 | hot-unplug with an open file | QMP `device_del` → pciehp | `remove()`; open fd gets `-ENODEV`; no crash, no leak |
| 7 | hot-plug | QMP `device_add` | BARs assigned, driver probes, selftest passes |

The device raises AER messages itself (QEMU's `pcie_aer_inject_error()` from the device
model), so the whole flow, device → root port → Linux AER → driver callbacks, is exercised.

## Run
```sh
make test
```
`run_test.py` boots the guest with a **QMP** socket, watches the console for
`LAB:REQUEST_UNPLUG` / `LAB:REQUEST_PLUG` and performs `device_del` / `device_add` at the
right moment: the same way a lab automation rig or libvirt drives hot-plug.

Manual experiments (guest running with `-q /tmp/q.sock`):
```sh
../tools/qmp.py /tmp/q.sock hmp "pcie_aer_inject_error acc0 COMP_ABORT"   # host-side injection
../tools/qmp.py /tmp/q.sock hmp "pcie_aer_inject_error acc0 BAD_TLP"
../tools/qmp.py /tmp/q.sock cmd device_del id=acc0
```

Expected (abridged):
```
vaccel 0000:01:00.0: job timeout (status 0x5, head 1 tail 2, fence 1/1): resetting engine
[PASS] aer_dev_correctable counts BadTLP=1
pcieport 0000:00:03.0: AER: Root Port link has been reset (0)
vaccel 0000:01:00.0: AER recovery complete, device back in service
[PASS] reset_prepare/reset_done re-initialised the device
hold: submit after sleep -> No such device
[PASS] selftest on hot-plugged device
POC3 ALL TESTS PASSED
```

## Where the logic lives
`poc1-vaccel/driver/vaccel_drv.c`: `vaccel_recover_locked`, `vaccel_error_detected`,
`vaccel_mmio_enabled`, `vaccel_slot_reset`, `vaccel_resume`, `vaccel_reset_prepare/done`,
`vaccel_remove` + `kref` lifetime. One function, `vaccel_hw_init()`, re-programs the device
in every recovery path.

## Extensions
1. **Surprise removal during DMA:** make the device keep a job running for 1 s, unplug in the middle, check no use-after-free (enable KASAN in a custom kernel).
2. **DPC** (Downstream Port Containment): add `-device pcie-root-port,...` with DPC and study `drivers/pci/pcie/dpc.c`.
3. **Error statistics** in debugfs: per-type counters, last error timestamp.
4. **Completion Timeout**: make the device stop answering MMIO reads; what does the CPU see?
5. **Poisoned TLP** for a DMA write and handling it in the driver.
