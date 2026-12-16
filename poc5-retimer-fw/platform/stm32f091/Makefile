# STM32F091RC (Nucleo-F091RC) build: bootloader + application for slot A and B.
#
#   make                -> $(OUT)/rt-boot.bin, rt-app-A.img, rt-app-B.img, rt-factory.bin
#   make flash          program rt-factory.bin with st-flash (ST-LINK on the Nucleo)
#
# rt-factory.bin = bootloader + slot A image, written once at 0x08000000.
# Later updates go over I2C from the BeagleBone (host/rtctl.py fwupdate).
OUT     ?= ../../../out/poc5/stm32
VERSION ?= 1.0.0
CROSS   ?= arm-none-eabi-
CC      := $(CROSS)gcc
OBJCOPY := $(CROSS)objcopy
SIZE    := $(CROSS)size
TOP     := ../..
CFLAGS  := -mcpu=cortex-m0 -mthumb -Os -g -Wall -Wextra -Wno-unused-parameter \
           -ffreestanding -ffunction-sections -fdata-sections -fno-common \
           -I$(TOP)/include -I$(TOP)/core -I.
LDFLAGS := -nostartfiles -Wl,--gc-sections -specs=nano.specs -specs=nosys.specs -lgcc
CORE    := $(TOP)/core/crc32.c $(TOP)/core/rt_core.c $(TOP)/core/link.c \
           $(TOP)/core/i2c_proto.c $(TOP)/core/boot.c $(TOP)/core/fwupd.c
VER_HEX := $(shell echo $(VERSION) | awk -F. '{printf "0x%02x%02x%02x", $$1, $$2, $$3}')

.PHONY: all flash clean
.SECONDARY:          # keep the .elf/.bin intermediates for debugging
all: $(OUT)/rt-boot.bin $(OUT)/rt-app-A.img $(OUT)/rt-app-B.img $(OUT)/rt-factory.bin

$(OUT)/boot.ld: link.ld.in
	mkdir -p $(OUT)
	sed 's/@FLASH_ORIGIN@/0x08000000/;s/@FLASH_LEN@/0x4000/;s/@RAM_ORIGIN@/0x20000000/' $< > $@
$(OUT)/app-%.ld: link.ld.in
	mkdir -p $(OUT)
	sed 's/@FLASH_ORIGIN@/$(if $(filter A,$*),0x08004100,0x08020100)/;s/@FLASH_LEN@/0x1BF00/;s/@RAM_ORIGIN@/0x200000C0/' $< > $@

$(OUT)/rt-boot.elf: boot_main.c startup.c hal_stm32.c $(OUT)/boot.ld
	$(CC) $(CFLAGS) -T $(OUT)/boot.ld -o $@ boot_main.c startup.c hal_stm32.c \
	      $(TOP)/core/crc32.c $(TOP)/core/boot.c $(TOP)/core/rt_core.c $(TOP)/core/link.c \
	      $(TOP)/core/fwupd.c $(TOP)/core/i2c_proto.c $(LDFLAGS)
	$(SIZE) $@

$(OUT)/rt-app-%.elf: app_main.c startup.c hal_stm32.c $(CORE) $(OUT)/app-%.ld
	$(CC) $(CFLAGS) -DAPP_SLOT=$(if $(filter A,$*),0,1) -T $(OUT)/app-$*.ld -o $@ \
	      app_main.c startup.c hal_stm32.c $(CORE) $(LDFLAGS)
	$(SIZE) $@

$(OUT)/%.bin: $(OUT)/%.elf
	$(OBJCOPY) -O binary $< $@

$(OUT)/rt-app-%.img: $(OUT)/rt-app-%.bin
	python3 $(TOP)/host/mkimage.py --in $< --out $@ --version $(VERSION) --slot $*

# bootloader padded to 16 KiB, then the slot A image
$(OUT)/rt-factory.bin: $(OUT)/rt-boot.bin $(OUT)/rt-app-A.img
	python3 -c "import sys; b=open('$(OUT)/rt-boot.bin','rb').read(); a=open('$(OUT)/rt-app-A.img','rb').read(); \
	assert len(b) <= 0x4000, 'bootloader too big'; open('$@','wb').write(b.ljust(0x4000, b'\xff') + a)"
	@echo "factory image: $@"

flash: $(OUT)/rt-factory.bin
	st-flash --reset write $< 0x08000000

clean:
	rm -rf $(OUT)
