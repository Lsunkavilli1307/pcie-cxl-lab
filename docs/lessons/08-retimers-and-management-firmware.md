# Lesson 8: Retimers, link training, equalization, and management firmware

**Read before:** lesson 1 (physical layer part). **Hands-on:** POC 5 (`core/link.c`,
`core/fwupd.c`, `core/boot.c`, `platform/stm32f091/`, `host/rtctl.py`).

Electrical topics are kept in plain words and analogies here; the firmware is where we go deep.

---

## 1. Why retimers exist

Every PCIe generation doubles the bit rate. Faster bits lose more strength travelling
through copper: the loss grows with frequency. A Gen5 signal (32 GT/s, 16 GHz "Nyquist"
frequency) crossing a long server motherboard, a connector and a riser card can lose more
than the receiver can recover. The spec gives a **loss budget** for the whole channel, and
long AI-server topologies (CPU → switch → many GPUs) blow through it.

Two fixes:
- **Redriver:** an analog amplifier with some equalization. Like shouting louder: it boosts
  noise too, and it does not understand the protocol. Cheap, low latency, limited.
- **Retimer:** fully receives the bits (recovers the clock, decides each 0/1), then sends a
  **brand-new, clean signal**. Like a relay runner: the second half of the tunnel starts
  fresh. The channel is split into two independent halves, each with its own budget.

Because a retimer recreates the signal, it must **take part in the protocol**: it is
"protocol aware". The PCIe spec defines it as an *extension device* with two
**pseudo-ports** (upstream-facing toward the root port, downstream-facing toward the
endpoint), and allows up to two retimers in a link. It participates in link training and
equalization on both sides, and it forwards everything else with a few nanoseconds of delay.
It never appears in the enumeration tree.

## 2. Link training, with a retimer in the middle

LTSSM (Link Training and Status State Machine) main states, as modelled in `core/link.c`:

```
Disabled -> Detect -> Polling -> Configuration -> L0
                                                   |  speed change / errors
                                                   v
                     Recovery.RcvrLock -> Recovery.Speed -> Recovery.Equalization (Ph0..Ph3) -> L0
```
- **Detect:** each transmitter checks whether a receiver is connected on each lane (an
  electrical trick: it measures how a small voltage step charges the line). Lanes without
  a partner are left out → the link may come up narrower (x2 instead of x4).
- **Polling:** both sides send training sequences (TS1/TS2) at 2.5 GT/s and lock onto the
  bit stream.
- **Configuration:** agree link width and lane numbers (including lane reversal).
- **L0:** normal operation. The data link layer is up; TLPs flow.
- **Recovery:** used to change speed, re-equalize, or recover from errors. Every speed
  change goes through Recovery.Speed (the transmitters go quiet while the PLLs switch rate).

The link always starts at Gen1 and climbs. At 8 GT/s and above, every new rate needs
**equalization** first. POC 5's log shows the climb:
```
LINK_UP        0x000104   Gen1 x4
SPEED_CHANGE   0x000102   1 -> 2
SPEED_CHANGE   0x000203   2 -> 3
EQ_DONE        0x000346   Gen3, worst eye 0x46 = 70 mV
SPEED_CHANGE   0x000304   3 -> 4
EQ_DONE        0x00043f   Gen4, worst eye 63 mV
SPEED_CHANGE   0x000405   4 -> 5
EQ_DONE        0x00052f   Gen5, worst eye 47 mV
```

## 3. Equalization in plain words

Picture the "eye diagram": overlay millions of bits on an oscilloscope. A clean signal shows
a wide open eye shape between the 0 and 1 levels; a smeared signal has a nearly closed eye.
- **Eye height** (mV): how much voltage room separates a 0 from a 1.
- **Eye width** (UI, unit interval = one bit time): how much timing room there is.
- **Margin**: how far the eye is above what the receiver needs.

Two knobs fix a smeared signal:
1. **Transmitter presets (P0-P10):** the transmitter pre-distorts its own output (boosts the
   edges, "de-emphasis/preshoot") to cancel what the channel will do. Like speaking slower
   and over-pronouncing consonants into a bad phone line.
2. **Receiver equalization (CTLE/DFE):** adaptive filters in the receiver.

Phases:
- **Phase 0:** the downstream port tells the upstream port which preset to start with.
- **Phase 1:** both lock with those settings (a low bar: just good enough to talk).
- **Phase 2:** the upstream side tries settings for the *downstream* transmitter and keeps the best.
- **Phase 3:** the downstream side does the same for the *upstream* transmitter.

With a retimer, each pseudo-port runs these phases with its neighbour, so a retimer's
firmware runs two equalizations per rate.

**The model in POC 5 (honest description):** `link.c` replaces the analog world with a
small deterministic formula: loss grows with data rate, each preset adds a fixed "boost",
the eye shrinks with the mismatch between loss and total equalization, plus a little noise.
It is a toy, but the *firmware decisions* on top of it are the real ones: search presets
per lane, compare with the receiver minimum, fail EQ, fall back one rate, reduce width,
count errors, detect bursts, retrain.

## 4. What happens when things go wrong (all tested in POC 5)

| Event | Real cause | Firmware behaviour |
|---|---|---|
| Lane degrades in L0 | connector wear, temperature drift, crosstalk | margin drops → correctable errors → **burst** (≥20 in 100 ms) → Recovery with re-EQ → EQ fails at 32 GT/s → **fall back to Gen4**, flag `speed_degraded`, ALERT the BMC |
| Lane dies | broken trace, bent pin | Detect finds 3 lanes → train **x2** (widths must be 1/2/4/8/16), flag `width_degraded` |
| Overheating | fan failure | TEMP_HIGH alert at the threshold; **thermal shutdown** of the link at 115 °C; host re-enables after cooling |

A link that silently runs at Gen4 x2 instead of Gen5 x4 has 1/4 of the bandwidth: GPUs
train slowly and nobody knows why. Detecting, logging and reporting this is a real
retimer-firmware responsibility, and in data centers it feeds fleet telemetry.

PCIe 4.0+ also defines **Lane Margining at the Receiver**: software can ask a receiver
(including a retimer) to step its sampling point and report how far it can move before
errors, a standard way to measure real margins in the field.

## 5. Management firmware: what runs on the retimer's microcontroller

Product briefs of retimers mention an embedded microcontroller "for debug and firmware
upgrades". Its jobs, mapped to POC 5 files:

| Responsibility | POC 5 |
|---|---|
| boot, self-test, select firmware image | `core/boot.c`, `platform/stm32f091/boot_main.c` |
| sequence link training, run EQ, fall back | `core/link.c` |
| per-lane telemetry: eye, preset, errors; temperature, voltage | `core/link.c`, `core/rt_core.c` |
| management interface to the BMC (SMBus/I2C, I3C) | `core/i2c_proto.c`, `app_main.c` I2C target ISR, `include/rt_regs.h` |
| alerts (ALERT# pin) | `rt_alert()`, `hal_alert_pin()` |
| event log for field debug | `evlog_*` |
| in-field firmware update, A/B slots, rollback | `core/fwupd.c`, `core/boot.c` |
| watchdog | `iwdg_start_2s()` |

### The management interface
The BMC (board management controller: a small SoC on the server board, often running
OpenBMC) talks to devices over SMBus/I2C. POC 5 uses a simple protocol: 16-bit register
address, 32-bit little-endian values, auto-increment. Two design details worth explaining:
- Reads latch a 32-bit value at its first byte, writes commit after the fourth byte, so a
  value is never torn by the 1 ms tick running between bytes.
- The I2C interrupt only *requests* slow work (flash erase); the main loop does it. While
  the flash is busy the I2C target stretches the clock; the host simply sees a slow
  transaction.

In real data centers the standard stack on top of SMBus/I3C is **MCTP** (transport) with
**PLDM** (monitoring, firmware update) or **SPDM** (security/attestation). Implementing
MCTP-over-SMBus framing on top of `i2c_proto.c` is a good extension exercise.

### Firmware update, done safely
```
host: START(size)      -> MCU erases the INACTIVE slot
host: WRITE chunks     -> MCU programs 128-byte chunks (sequential offsets enforced)
host: VERIFY           -> MCU checks magic, header CRC, payload CRC, load address
host: ACTIVATE         -> boot record {pending = new slot, trial = 0}; reboot
bootloader             -> pending? trial++ (written to flash BEFORE jumping), boot it
new firmware           -> runs "on trial"; host checks the link and sends CONFIRM
                          -> {active = new, pending = none}
broken firmware        -> hangs -> watchdog reset -> trial++ ... after 3 -> bootloader
                          rolls back to the old slot and logs FW_ROLLBACK
```
Why each piece exists:
- **Two slots:** the running image is never erased; a power cut during the update cannot brick the part.
- **Append-only boot records:** updating the boot decision never erases the previous one.
- **Trial counter written before the jump:** a crash cannot hide; it is counted.
- **Load-address check:** the firmware is not position independent; an image linked for
  slot B must not run from slot A.
- **Watchdog:** turns "hang" into "reset" so the counter can act.
- **What production adds:** cryptographic signatures (ECDSA) instead of a CRC, anti-rollback
  version counters, secure boot from ROM.

### Cortex-M0 detail worth knowing
The STM32F0 (Cortex-M0) has **no VTOR register**, so an application that does not live at
address 0 cannot point the CPU at its own vector table. The standard trick, used in
`app_main.c`: copy the vector table to the start of SRAM and remap SRAM to address 0
(`SYSCFG_CFGR1.MEM_MODE = 3`). Cortex-M0+/M3/M4 parts just write VTOR.

## 6. Check yourself
1. Redriver vs retimer: which one recovers the clock and why does that matter?
2. Why does a retimer not appear in `lspci`?
3. Why does every new rate from Gen3 up need equalization?
4. A link trains at Gen4 although both ends support Gen5. List three causes and what you would read to tell them apart.
5. Why must the trial counter be written to flash before jumping to the new image?
6. What does the bootloader do if both slots are invalid?

## 7. Read next
- MindShare *PCI Express Technology 3.0*, chapters on Physical Layer and Link Initialization & Training (LTSSM)
- PCI-SIG: "PCIe 5.0 / 6.0 retimer" presentations (PCI-SIG Developers Conference slides are public)
- DMTF DSP0236 (MCTP base), DSP0267 (PLDM for firmware update): the real-world management stack
- RM0091 (STM32F0 reference manual): FLASH, I2C (target mode), IWDG, SYSCFG chapters
