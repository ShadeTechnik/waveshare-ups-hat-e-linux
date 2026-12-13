MODULE_NAME := ups_hat_battery
KERNELRELEASE ?= $(shell uname -r)
KERNEL_DIR ?= /lib/modules/$(KERNELRELEASE)/build
MODULE_DIR := $(CURDIR)
obj-m := src/$(MODULE_NAME).o

.PHONY: all module clean dtbo dkms_install dkms_remove
all: module
module:
	$(MAKE) -C $(KERNEL_DIR) M=$(MODULE_DIR) modules
clean:
	$(MAKE) -C $(KERNEL_DIR) M=$(MODULE_DIR) clean
dtbo:
	dtc -@ -I dts -O dtb -o overlay/ups-hat.dtbo overlay/ups-hat.dts

DKMS_NAME := ups-hat-battery
DKMS_VER := 2.0
dkms_install:
	@if dkms status -m $(DKMS_NAME) -v $(DKMS_VER) | grep -q '$(DKMS_NAME)/$(DKMS_VER)'; then \
		dkms remove -m $(DKMS_NAME) -v $(DKMS_VER) --all; \
	fi
	install -d /usr/src/$(DKMS_NAME)-$(DKMS_VER)
	install -m 644 Makefile dkms.conf /usr/src/$(DKMS_NAME)-$(DKMS_VER)/
	install -d /usr/src/$(DKMS_NAME)-$(DKMS_VER)/src
	install -m 644 src/$(MODULE_NAME).c /usr/src/$(DKMS_NAME)-$(DKMS_VER)/src/
	dkms add -m $(DKMS_NAME) -v $(DKMS_VER)
	dkms build -m $(DKMS_NAME) -v $(DKMS_VER)
	@if dkms status -m $(DKMS_NAME) -v 1.0 | grep -q '$(DKMS_NAME)/1.0'; then \
		dkms remove -m $(DKMS_NAME) -v 1.0 --all; \
	fi
	dkms install -m $(DKMS_NAME) -v $(DKMS_VER)
dkms_remove:
	dkms remove -m $(DKMS_NAME) -v $(DKMS_VER) --all
