# Waveshare UPS HAT (E) Linux power supply driver

Out of tree I²C driver for the four cell series Waveshare UPS HAT (E). It exposes separate `ups_battery` and `ups_ac` devices through the Linux power supply subsystem. The board's I²C address is `0x2d`.

The driver follows [Waveshare's register map](https://www.waveshare.com/wiki/UPS_HAT_%28E%29_Register). Status register bit 5 means VBUS is powered, not discharge. Signed battery current indicates charging or discharge; signed Type-C current distinguishes input from output. The MCU's charge times are minutes; Linux receives seconds.

Based on the original driver https://github.com/Steven-ZYC/raspi-ups-driver-ubuntu with bugfixes and repackaging done mostly via Codex.

## Requirements

Install a C toolchain, `make`, `dkms`, a device tree compiler (`dtc`), and headers for the running kernel. Check that `/lib/modules/$(uname -r)/build` exists. The host must expose the HAT on an I²C bus and support SMBus byte and I²C block reads.

The included device tree overlay targets `i2c_arm` on Raspberry Pi firmware. Enable that bus and confirm that the HAT is at `0x2d` before installing the overlay. Some carrier boards route the HAT to a different bus; change the target in `overlay/ups-hat.dts` if needed. On other device tree systems, describe the device with compatible string `waveshare,ups-hat-e`, address `0x2d`, and optional `charge-full-design-milliamp-hours` property.

## Build and install

```sh
make module
make dtbo
sudo scripts/install.sh
```

`make module` builds against the running kernel by default. Override `KERNELRELEASE` or `KERNEL_DIR` when building for another kernel. `make dtbo` builds the Raspberry Pi overlay.

The installer registers DKMS v2.0, builds the overlay, and, when it finds a Raspberry Pi firmware layout, copies the overlay and adds `dtoverlay=ups-hat` to `config.txt`. It also replaces a registered v1.0 module after v2.0 builds successfully. Review `overlay/ups-hat.dts` and `scripts/install.sh` for your board and boot layout before running it. On systems with another bootloader, install the module with `sudo make dkms_install` and enable the device through that bootloader's device tree mechanism. Do not instantiate a second `0x2d` I²C device if one already exists.

For a one-time test on a system where the HAT is on `i2c-1`, install `i2c-tools` and run `sudo scripts/live_probe.sh` after building the module. This binds the module only until reboot and prints the power supply values. The helper refuses to run if an I²C device or UPS module is already bound. `scripts/reprobe_upower.sh` is a development helper for refreshing UPower after a live probe; it also assumes `i2c-1`.

After installation, reboot and check:

```sh
cat /sys/class/power_supply/ups_battery/status
cat /sys/class/power_supply/ups_battery/power_now
cat /sys/class/power_supply/ups_ac/online
dkms status
```

If your system has no device tree description for the HAT, a manual temporary binding uses `echo ups_hat_e 0x2d | sudo tee /sys/bus/i2c/devices/i2c-1/new_device` only when bus 1 is correct and `1-002d` does not exist.

## Pack capacity and reported values

Set `charge-full-design-milliamp-hours` in the overlay to the actual **one cell** capacity of the four series cells. The default is 5000 mAh. For a manually instantiated device, the `design_capacity_mah` module parameter sets the same value. For example, four 3000 mAh 18650 cells in series have a 3000 mAh, nominal 14.8 V pack, about 44.4 Wh.

The driver converts the fuel gauge's remaining mAh to µAh and estimates remaining and design energy with nominal 14.8 V. If remaining mAh reads zero while charge percentage is above zero, it estimates remaining charge from the configured design capacity and percentage. `charge_full` and `energy_full` use the configured design capacity; the HAT register map does not expose a learned full capacity. `power_now` is pack voltage multiplied by signed pack current. A negative value means discharge. The MCU's runtime estimate is used when valid; otherwise, runtime is estimated from remaining charge and current. These estimates depend on fuel gauge calibration and current load. Cell voltage attributes `cell_voltage_1` through `cell_voltage_4` are in µV. The design voltage range is 12.0–16.8 V, using 3.0 V per cell as the lower design bound.

Any failed or implausible poll makes measured properties unavailable until a complete successful poll. The AC `online` property keeps its last confirmed state during a temporary read failure to avoid false plug events. The driver never substitutes zero or publishes a partial sample. It retries after five seconds. The first poll occurs ten seconds after device creation so an unready MCU does not block boot probe.

## Power management

The driver reports battery and external power state through the Linux power supply subsystem. The operating system's power policy (for example, UPower or a desktop power manager) decides when to warn and shut down on low battery. Configure that policy with enough reserve for a clean shutdown. The driver only cancels I²C polling during shutdown, reboot, removal, and suspend.

The HAT's battery protection is a last resort if the host remains on until the cells are depleted; it cannot perform a clean Linux shutdown. Waveshare does not specify a Linux shutdown threshold for its protection circuit. The driver does **not** write `0x55` to register `0x01`: [Waveshare documents](https://docs.waveshare.com/UPS-HAT-E-Tutorials-Raspberry-Pi) that as a one-time command to cut output after about 30 seconds and wait for input power before restarting. Issuing it from the kernel shutdown callback would also affect a normal reboot.

## License

GPL-2.0-only. See [LICENSE](LICENSE).
