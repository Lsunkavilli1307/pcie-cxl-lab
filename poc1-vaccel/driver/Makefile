obj-m := vaccel_drv.o
ccflags-y := -I$(src)/../include
KVER ?= $(shell ls /lib/modules | sort -V | tail -1)
KDIR ?= /lib/modules/$(KVER)/build

all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
