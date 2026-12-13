#!/usr/bin/env bash
# Temporary live probe. Requires a confirmed HAT at i2c-1/0x2d.
set -euo pipefail

if (( EUID != 0 )); then
    echo "Run with sudo." >&2
    exit 1
fi
project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$project_dir"

id="$(i2cget -y 1 0x2d 0x00)"
if [[ "$id" != 0x0a ]]; then
    echo "Unexpected UPS ID $id (expected 0x0a); leaving device unchanged." >&2
    exit 1
fi
if [[ -d /sys/bus/i2c/devices/1-002d ]]; then
    echo "I2C device 1-002d already exists; inspect it before probing." >&2
    exit 1
fi
if [[ -d /sys/module/ups_hat_battery ]]; then
    echo "UPS module is already loaded; inspect it before probing." >&2
    exit 1
fi

insmod src/ups_hat_battery.ko
printf 'ups_hat_e 0x2d\n' > /sys/bus/i2c/devices/i2c-1/new_device
sleep 13

for supply in ups_battery ups_ac; do
    path="/sys/class/power_supply/$supply"
    echo "[$supply]"
    if [[ ! -d "$path" ]]; then
        echo "Missing power supply device"
        continue
    fi
    for property in status online capacity voltage_now current_now power_now \
                    charge_now charge_full energy_now energy_full \
                    time_to_empty_now time_to_full_now \
                    cell_voltage_1 cell_voltage_2 cell_voltage_3 cell_voltage_4; do
        if [[ -f "$path/$property" ]]; then
            printf '%s=' "$property"
            cat "$path/$property" || true
        fi
    done
done
echo "Live probe complete. This binding lasts until reboot."
