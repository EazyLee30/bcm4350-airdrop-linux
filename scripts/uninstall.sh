#!/usr/bin/env bash
set -euo pipefail

# Clean rollback to stock brcmfmac kernel module and stock BCM4350C2 firmware.

echo "=== Removing brcmfmac-4350-mon DKMS module ==="
sudo dkms remove brcmfmac-4350-mon/1.0 --all 2>/dev/null || true
sudo rm -rf /usr/src/brcmfmac-4350-mon-1.0

echo "=== Removing modprobe override and patched firmware ==="
sudo rm -f /etc/modprobe.d/brcmfmac-4350-airdrop.conf
sudo rm -rf /usr/lib/firmware/omdrop-4350

echo "=== Reloading stock brcmfmac ==="
sudo modprobe -r brcmfmac_wcc brcmfmac 2>/dev/null || true
sudo modprobe brcmfmac

sleep 2
sudo dmesg | grep -i brcmfmac | tail -n 8
echo "Rolled back to stock brcmfmac + stock firmware cleanly."
