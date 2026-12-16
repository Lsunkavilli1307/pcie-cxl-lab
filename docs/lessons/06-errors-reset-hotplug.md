# Lesson 6: Errors, resets and hot-plug (RAS)

**Read before:** lessons 1-5. **Hands-on:** POC 3 (`guest-test.sh`, `run_test.py`) and the
error-handling half of `poc1-vaccel/driver/vaccel_drv.c`.

RAS = Reliability, Availability, Serviceability. In data centers a GPU or SSD must survive
link errors, hangs and hot swaps without taking the server down. Drivers that handle this
well are a big part of what "production quality" means.

---

## 1. Error classes in PCIe

| Class | Meaning | Who fixes it | Example |
|---|---|---|---|
| **Correctable** | hardware already fixed it | nobody; just counted | Bad TLP (LCRC error, replayed), Bad DLLP, Receiver Error |
| **Uncorrectable non-fatal** | one transaction lost, link fine | the driver | Completer Abort, Unsupported Request, Completion Timeout, Poisoned TLP |
| **Uncorrectable fatal** | link/device unreliable | link reset needed | Malformed TLP, Data Link Protocol Error, Surprise Down |

Which uncorrectable errors are fatal is set by the **severity register** in the AER
capability (`0x00462030` in POC 1's dump: bit 4 DLP, 5 SURPDN, 13 FCP, 17 RXOVER,
18 MALF, 22 UNCIE are fatal).

## 2. AER: Advanced Error Reporting

An extended capability (ID 0x0001) with status / mask / severity registers for both
classes, plus a header log of the failing TLP. When a device detects an error it sends an
**ERR_COR / ERR_NONFATAL / ERR_FATAL message** upstream; the **root port** collects it and
raises an interrupt; Linux's AER driver (`pcieport`) reads the logs and runs recovery.

POC 3 makes the device report each class itself (`ERR_INJECT` register → QEMU
`pcie_aer_inject_error()`), and checks Linux's view:
```
pcieport 0000:00:03.0: AER: Correctable error message received from 0000:01:00.0
vaccel 0000:01:00.0: PCIe Bus Error: severity=Correctable, type=Data Link Layer, (Receiver ID)
vaccel 0000:01:00.0:    [ 6] BadTLP
```
Counters appear in sysfs: `aer_dev_correctable`, `aer_dev_nonfatal`, `aer_dev_fatal`.
(Host-side injection also works: `tools/qmp.py SOCK hmp "pcie_aer_inject_error acc0 COMP_ABORT"`.)

## 3. The Linux recovery protocol (`struct pci_error_handlers`)

```
error_detected(state)  ->  "what do you need?"
   normal  (non-fatal) : return CAN_RECOVER   -> mmio_enabled() -> resume()
   frozen  (fatal)     : stop touching HW, return NEED_RESET
                         -> core resets the link (secondary bus reset by the root port)
                         -> slot_reset(): restore config space, return RECOVERED
                         -> resume(): re-initialise the device, restart work
   perm_failure        : return DISCONNECT (device is dead; behave like removal)
```
POC 3 output for a fatal error:
```
AER: Uncorrectable (Fatal) error message received from 0000:01:00.0
vaccel 0000:01:00.0: AER error_detected, channel state 2      <- frozen
pcieport 0000:00:03.0: AER: Root Port link has been reset (0)
vaccel 0000:01:00.0: AER slot reset done                       <- pci_restore_state
vaccel 0000:01:00.0: AER recovery complete, device back in service
```
Key driver rules:
- In `error_detected(frozen)`: no MMIO, no new DMA; wake waiters with an error.
- Save config space at probe (`pci_save_state`) so `slot_reset` can restore BARs, MSI-X, etc.
- `resume`: re-program everything the device lost (ring base, fence address, masks).
  vaccel puts all of that in one function, `vaccel_hw_init()`, reused by probe, timeout
  recovery, AER resume and FLR. One init path = fewer bugs.

## 4. Timeouts and hangs

Not every failure is reported. A hung engine just stops completing work. The driver must
notice (timeout) and recover:
```
injected fault 1
vaccel 0000:01:00.0: job timeout (status 0x5, head 1 tail 2, fence 1/1): resetting engine
[PASS] driver performed 1 recovery
```
GPU drivers call this "TDR" (Timeout Detection and Recovery) or "GPU reset". Note what the
log prints: state needed to debug the hang later (status, head/tail, fence). Always log
enough to debug a field failure.

## 5. Reset types

| Reset | Scope | How |
|---|---|---|
| **FLR** (Function Level Reset) | one function | Device Control register bit 15; device must advertise it (DevCap bit 28) |
| **Hot reset / secondary bus reset** | everything below a bridge | Bridge Control bit 6 on the parent port |
| **Link disable/retrain** | the link | Link Control register on the port |
| **Fundamental (cold/warm)** | whole device | PERST# signal / power |

Linux: `echo 1 > /sys/bus/pci/devices/.../reset` uses the best method in `reset_method`
(`flr bus` for vaccel). The driver's `reset_prepare()` / `reset_done()` hooks quiesce and
re-initialise around it. In virtualization, FLR is how a VF/GPU is cleaned between VMs.

## 6. Hot-plug

**Native PCIe hot-plug** is implemented by the downstream port (root/switch port) via the
Slot Capabilities/Control/Status registers: presence detect, attention button, power
controller, "data link layer state changed" events. Linux's `pciehp` driver handles them.

- **Orderly removal** (attention button / `device_del` in QEMU): `pciehp` calls the driver's
  `remove()`, powers the slot off.
- **Surprise removal** (cable pulled): the link goes down first; reads return all ones;
  the driver's `remove()` runs *after* the hardware is already gone. Drivers must check
  `pci_device_is_present()` and never wait forever for hardware.

The hardest part is software lifetime: a process may still have the device open. vaccel
uses a **kref**: `remove()` marks the device dead, wakes waiters, unregisters the char
device and frees hardware resources; the structure itself lives until the last file is
closed. POC 3 tests exactly that:
```
hold: device open and mapped, sleeping 12 s
vaccel 0000:01:00.0: vaccel0 removed (recoveries 3, aer events 2)
hold: submit after sleep -> No such device
[PASS] open file gets -ENODEV, kernel did not crash
```
Then a new device is hot-added: the kernel assigns BARs from the root port's window and
the driver probes it, fully automatic.

## 7. Check yourself
1. Is "Bad TLP" correctable or not, and why?
2. What may a driver do inside `error_detected(pci_channel_io_frozen)`?
3. Why is `pci_save_state()` called in probe?
4. Difference between FLR and secondary bus reset? Which one resets a whole switch subtree?
5. What makes surprise removal harder than orderly removal?
6. Why use a kref instead of freeing everything in `remove()`?

## 8. Read next
- https://docs.kernel.org/PCI/pci-error-recovery.html
- https://docs.kernel.org/PCI/pcieaer-howto.html
- Linux `drivers/pci/hotplug/pciehp_ctrl.c`
