# Resume lines and interview preparation

## 1. How to present this work honestly

These are **projects**, not employment. Put them under a "Projects" section (or
"Independent R&D projects") with the GitHub link, and say "QEMU-based" or "virtual
platform". Pre-silicon teams build exactly this kind of virtual platform before chips
exist, so it is respected when presented accurately. Interviewers *will* ask detailed
questions; the ownership checklist in `00-study-guide.md` is what makes the lines below safe
to use.

## 2. Resume bullets (adapt to what you actually extended)

**PCIe accelerator: virtual platform + Linux driver (C, QEMU, Linux kernel)**
- Modelled a PCIe accelerator in QEMU: BAR-mapped registers, 16 MiB prefetchable device
  memory, descriptor-ring DMA engine, fence write-back, MSI-X/INTx, AER and FLR.
- Wrote its Linux driver: command submission with doorbell batching and memory barriers,
  interrupt-driven completion, validated user offsets (no raw DMA addresses), mmap of
  DMA buffers and device memory, sysfs telemetry.
- Implemented RAS: hang detection and engine reset, AER recovery (non-fatal and fatal with
  link reset), FLR, and safe hot-unplug with open file handles; automated hot-plug tests over QMP.

**Bare-metal PCIe host stack (AArch64 assembly/C)**
- Wrote ECAM-based enumeration for QEMU virt: depth-first bus numbering, BAR sizing and
  allocation, bridge window programming through a multi-level switch, capability parsing.
- Drove the accelerator without an OS: polled DMA and MSI-X interrupts through GICv2m,
  custom exception vectors, semihosting-based pass/fail for CI.

**CXL 2.0 memory bring-up (Linux, QEMU)**
- Brought up a switched CXL Type-3 topology; created a 2-way interleaved region by
  programming HDM decoders via sysfs; validated DPA↔HPA translation through poison injection.
- Built a CXL mailbox utility (Identify, partition, Command Effects Log) and exercised
  CXL memory as a CPU-less NUMA tier (mbind/move_pages) and through device-DAX.

**Retimer management firmware (C, STM32F091 Cortex-M0, BeagleBone Black)**
- Developed management firmware for a modelled PCIe Gen5 x4 retimer: LTSSM sequencing,
  per-lane preset search during equalization, error-burst detection, speed/width fallback,
  thermal protection, event log and I2C register interface with ALERT#.
- Implemented A/B in-band firmware update with CRC-verified images, trial boot, watchdog
  and automatic rollback; bare-metal bootloader with Cortex-M0 vector relocation.
- Built a PC simulator running the same firmware core and a Python BMC tool (Linux i2c-dev)
  with 28 automated system tests.

Pick the 2-3 bullets that fit the role: NVIDIA (GPU driver/firmware) → POC 1, 3, 2.
Kandou AI → POC 5, 2, 4. Memory companies → POC 4, 5 (update/RAS), 1.

## 3. Likely interview questions (answer them out loud)

**PCIe fundamentals**
- Walk me through what happens on the link when a driver calls `readl()`.
- Posted vs non-posted: examples, and why does it matter for drivers?
- How does BAR sizing work? Why must BARs be naturally aligned?
- What does a switch do with a config request vs a memory request?
- What is MSI-X, and why is it better than INTx? Where does the table live?
- What are the LTSSM states? What happens in Recovery? Why does Gen3+ need equalization?

**Drivers / DMA (NVIDIA-style)**
- Design a command submission interface for a GPU-like device. Where are the barriers?
- How does the driver know a job finished? Why a fence and not a register read?
- Coherent vs streaming DMA. What changes on a non-coherent SoC?
- How do you stop user space from making the device DMA anywhere? (validation, IOMMU)
- The GPU hangs. What does your driver do? What do you log?
- A fatal AER error happens during a job. Walk through the recovery callbacks.
- Device is hot-removed while a process has it mmapped. What can go wrong?

**Firmware (Kandou-style)**
- How do you structure firmware so the same logic runs on the MCU and in a simulator?
- Why should the I2C ISR not erase flash? What does the host see while flash is busy?
- Design a fail-safe firmware update. What if power fails at each step?
- Cortex-M0 has no VTOR: how does an application at 0x08004100 handle interrupts?
- A link trains at Gen4 x2 instead of Gen5 x4. How do you debug it from telemetry?
- What is the difference between a redriver and a retimer?

**CXL / memory**
- CXL.io vs CXL.mem vs CXL.cache. Type 1/2/3 devices.
- Walk an HPA through the HDM decoders down to a DPA. Compute it for 2-way, 4 KiB interleave.
- How does CXL memory appear to applications? (NUMA node, device-DAX)
- What is poison and how is it reported? What does the mailbox do?

## 4. Talking about limits (prepare this answer)
"QEMU models the transaction-level behaviour (config space, BARs, DMA, MSI-X, AER,
CXL decoders and mailbox), which is what drivers and most firmware see. It does not model
the data link and physical layers, so for link training and equalization I wrote the
firmware against a behavioural channel model, and I'm bringing that firmware up on a real
Cortex-M0 board with a BeagleBone acting as the BMC." Then explain one bug you found and fixed.
