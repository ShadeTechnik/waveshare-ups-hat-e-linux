#!/usr/bin/env bash
# Replace the temporary v2 binding and refresh UPower's initial battery info.
set -euo pipefail

if (( EUID != 0 )); then
    echo "Run with sudo." >&2
    exit 1
fi
if [[ "$(cat /sys/bus/i2c/devices/1-002d/name 2>/dev/null)" != ups_hat_e ||
      "$(cat /sys/module/ups_hat_battery/version 2>/dev/null)" != 2.0 ]]; then
    echo "Expected temporary v2 UPS binding is not present; no changes made." >&2
    exit 1
fi

printf '0x2d\n' > /sys/bus/i2c/devices/i2c-1/delete_device
rmmod ups_hat_battery
"$(dirname "${BASH_SOURCE[0]}")/live_probe.sh"
systemctl restart upower.service
sleep 2
upower -i /org/freedesktop/UPower/devices/battery_ups_battery |
    sed -n '1,30p'
