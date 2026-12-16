#!/bin/sh
# Run on the BeagleBone Black (Debian image) once the Nucleo is wired up.
#
# Wiring (both boards are 3.3 V, no level shifter needed):
#   BBB P9_19 (I2C2_SCL) -> Nucleo D15 / PB8
#   BBB P9_20 (I2C2_SDA) -> Nucleo D14 / PB9
#   BBB P8_11 (GPIO1_13 = gpio45) <- Nucleo D7 / PA8  (ALERT#, open-drain, active low)
#   BBB P9_1  (GND)      -> Nucleo GND
# I2C2 already has pull-up resistors on the BeagleBone (it hosts the cape EEPROMs).
set -e
echo "--- I2C buses ---"; ls /dev/i2c-*
echo "--- scanning bus 2: expect a device at 0x21 ---"
i2cdetect -y -r 2
# ALERT# input with pull-up (P8_11 pinmux: gpio_pu)
config-pin P8_11 gpio_pu 2>/dev/null || echo "(config-pin not available: set the pinmux via device tree overlay)"
[ -e /sys/class/gpio/gpio45 ] || echo 45 > /sys/class/gpio/export
echo in > /sys/class/gpio/gpio45/direction
echo "ALERT# level now: $(cat /sys/class/gpio/gpio45/value) (1 = idle)"
python3 "$(dirname "$0")/rtctl.py" --bus /dev/i2c-2 info
