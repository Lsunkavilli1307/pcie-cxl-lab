# POC 5: Retimer management firmware (Nucleo-F091RC + BeagleBone Black)

**Lessons:** 8. **Time:** 2-3 weeks. The strongest match to Kandou AI's firmware job
descriptions (retimer firmware, link training/EQ, telemetry, power states, firmware update,
RISC-V/ARM MCU bare-metal + RTOS, BMC interaction).

```
  BeagleBone Black (the "BMC")                  Nucleo-F091RC (the retimer's management MCU)
  ---------------------------                   -------------------------------------------
  host/rtctl.py  ── I2C2 (P9_19/P9_20) ──────▶  I2C1 target @0x21 (PB8/PB9)  -> i2c_proto.c -> registers
                 ◀── ALERT# (P8_11, gpio45) ──  PA8 open-drain
                                                core/link.c   LTSSM + equalization + lane monitor
                                                core/fwupd.c  in-band firmware update
                                                core/boot.c   A/B slots, trial boot, rollback
                                                bootloader @0x08000000, app in slot A or B
```
The **same core code** runs on the STM32 and in a PC simulator. The simulator carries real
I2C transactions over a Unix socket into the same byte-level protocol code, so the host
tool, the tests and the firmware logic are exercised without hardware, and then the same
`rtctl.py` drives the real board.

## What is real and what is modelled
| Real firmware engineering | Modelled |
|---|---|
| state machines (LTSSM sequencing, EQ phases, fallback, error-burst handling) | the analog channel and eye heights (a small formula, lesson 8 §3) |
| I2C target protocol, register map, alert pin, event log | SerDes hardware |
| flash driver, A/B boot, trial counter, rollback, watchdog | – |
| STM32F0 bring-up: clocks, UART, I2C target IRQ, flash, IWDG, vector relocation | – |

Say exactly this in interviews: *"the SerDes is modelled; the management firmware is real
and runs on a Cortex-M0."*

## Build and test on the PC
```sh
make test     # simulator + 28 system checks (deterministic simulated time)
make stm32    # bootloader + slot A/B images + rt-factory.bin for the Nucleo
```
System tests (abridged):
```
[PASS] link L0 Gen5 x4
[PASS] equalization done at 8, 16 and 32 GT/s (3 EQ_DONE events)
[PASS] re-equalization at 32 GT/s failed for the bad lane
[PASS] link kept alive at Gen4 (speed degraded)
[PASS] retrained at x2 (width degraded)
[PASS] thermal shutdown, link disabled (max 115.0 C)
[PASS] rebooted into 1.1.0 slot B (trial 1)
[PASS] corrupted image rejected at VERIFY with CRC error
[PASS] after 3 failed trial boots the bootloader rolled back to 1.1.0 slot B
POC5 ALL TESTS PASSED
```
Interactive simulator (real time):
```sh
../out/poc5/rt-sim --socket /tmp/rt.sock --flash /tmp/rt-flash.bin --factory ../out/poc5/stm32/rt-app-A.img &
host/rtctl.py --sim /tmp/rt.sock status
host/rtctl.py --sim /tmp/rt.sock lanes
host/rtctl.py --sim /tmp/rt.sock inject degrade B 1
host/rtctl.py --sim /tmp/rt.sock monitor          # BMC loop: alerts + new events
```

## Hardware bring-up (when you have time with the boards)
1. Flash the Nucleo through its ST-LINK: `make -C platform/stm32f091 flash`
   (or drag `rt-factory.bin` to the NUCLEO USB drive; it is a full image from 0x08000000).
   Open the ST-LINK virtual COM port at 115200 to see the boot log.
2. Wire it (both 3.3 V):
   | BeagleBone | Nucleo | Signal |
   |---|---|---|
   | P9_19 | D15 / PB8 | I2C SCL |
   | P9_20 | D14 / PB9 | I2C SDA |
   | P8_11 | D7 / PA8 | ALERT# (open-drain, active low) |
   | P9_1 | GND | ground |
3. On the BeagleBone: copy `host/` and `include/rt_regs.h`, run `host/bbb-setup.sh`
   (`i2cdetect` must show `21`), then `host/rtctl.py --bus /dev/i2c-2 status`.
4. Update firmware over I2C: `make -C platform/stm32f091 VERSION=1.1.0`, copy `rt-app-B.img`,
   `rtctl.py fwupdate rt-app-B.img`, check `info`, then `rtctl.py confirm`.
5. Watch alerts with the wire: `rtctl.py monitor --alert-gpio 45`.

The STM32 code compiles cleanly and its images are checked (vector tables at slot+0x100,
header CRCs). It has **not yet been run on your board**: expect normal bring-up work
(I2C timing, pin mux on the BeagleBone). Doing that bring-up yourself and writing down what
you fixed is valuable experience to talk about.

## Code tour
1. `include/rt_regs.h`: register map (also parsed by `rtctl.py`).
2. `core/link.c`: `link_step()` state machine, `equalize()`, `l0_monitor()`.
3. `core/i2c_proto.c` + `platform/stm32f091/app_main.c: I2C1_IRQHandler`: bytes → registers.
4. `core/fwupd.c` + `core/boot.c`: update state machine and boot policy.
5. `platform/stm32f091/`: `startup.c`, `hal_stm32.c` (clock, UART, flash, IWDG), `boot_main.c`
   (jump to app), `app_main.c` (vector relocation, I2C target, SysTick).
6. `platform/sim/sim_main.c`: how hardware is replaced for testing.
7. `tests/test_system.py`: every feature, through the register interface only.

## Extensions
1. **Zephyr port:** I2C target API + `settings`/flash map + MCUboot (replace `boot.c`); run on `nucleo_f091rc`.
2. **MCTP over SMBus + PLDM firmware update** on top of `i2c_proto.c` (the data-center standard).
3. **Signed images:** ECDSA P-256 verification in the bootloader (e.g. micro-ecc), anti-rollback counter.
4. **Lane margining:** a command that sweeps a modelled sampling offset and returns a margin map.
5. **Fixed-point model:** replace floats in `link.c` (soft-float on Cortex-M0 costs ~ms per EQ); measure with a GPIO + logic analyzer.
6. **RISC-V:** build the core for a RISC-V MCU (e.g. QEMU `sifive_e`) - Kandou posts mention RISC-V firmware.
