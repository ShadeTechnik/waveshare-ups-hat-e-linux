#!/usr/bin/env bash
# DKMS and Raspberry Pi firmware installer. Review the overlay before rebooting.
set -euo pipefail

project_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
if (( EUID != 0 )); then
    echo "Run as root: sudo scripts/install.sh" >&2
    exit 1
fi
for command in make dkms dtc; do
    command -v "$command" >/dev/null || {
        echo "Missing $command (install make, DKMS and a device tree compiler)." >&2
        exit 1
    }
done
if [[ ! -d /lib/modules/$(uname -r)/build ]]; then
    echo "Kernel headers are missing for $(uname -r)." >&2
    exit 1
fi

cd "$project_dir"
make dkms_install
make dtbo

if [[ -f /boot/config.txt && -d /boot/overlays ]]; then
    boot_dir=/boot
elif [[ -f /boot/firmware/config.txt && -d /boot/firmware/overlays ]]; then
    boot_dir=/boot/firmware
else
    echo "DKMS installed. Overlay not installed: no Raspberry Pi config.txt and overlays directory found." >&2
    exit 0
fi

install -m 644 overlay/ups-hat.dtbo "$boot_dir/overlays/ups-hat.dtbo"
if ! grep -qE '^[[:space:]]*dtoverlay=ups-hat([,[:space:]]|$)' "$boot_dir/config.txt"; then
    printf '\n# Waveshare UPS HAT (E)\ndtoverlay=ups-hat\n' >> "$boot_dir/config.txt"
fi
echo "Installed for $(uname -r). Reboot, then check /sys/class/power_supply/ups_battery and ups_ac."
