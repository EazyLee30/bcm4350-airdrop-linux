#!/usr/bin/env bash
set -euo pipefail

# Installer for BCM4350C2 Monitor RX + Raw TX Injection Firmware & Patched brcmfmac DKMS Driver.
# Never overwrites stock /usr/lib/firmware/brcm/brcmfmac4350c2-pcie.bin*.

REPO_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KVER="${KVER:-$(uname -r)}"
KBASE="$(echo "$KVER" | grep -oE '^[0-9]+\.[0-9]+(\.[0-9]+)?')"
LINUX_TAG="${LINUX_TAG:-v${KBASE}}"
DKMS_NAME="brcmfmac-4350-mon"
DKMS_VER="1.0"
DKMS_DIR="/usr/src/${DKMS_NAME}-${DKMS_VER}"
FW_DEST="/usr/lib/firmware/omdrop-4350/brcm/brcmfmac4350c2-pcie.bin"

echo "=== [1/5] Checking dependencies ==="
for cmd in clang ld.lld llvm-nm llvm-objcopy python3 git patch dkms make; do
    if ! command -v "$cmd" >/dev/null 2>&1; then
        echo "ERROR: Missing '$cmd'. On Arch/Omarchy run:" >&2
        echo "  sudo pacman -S --needed clang lld llvm python git dkms linux-headers base-devel zstd" >&2
        exit 1
    fi
done

if [ ! -d "/lib/modules/${KVER}/build" ]; then
    echo "ERROR: Kernel headers not found at /lib/modules/${KVER}/build" >&2
    exit 1
fi

echo "=== [2/5] Building patched BCM4350C2 firmware from local stock image ==="
TMP_DIR="$(mktemp -d)"
trap 'rm -rf "$TMP_DIR"' EXIT

python3 "$REPO_DIR/firmware/build.py" --output "$TMP_DIR/brcmfmac4350c2-pcie.bin"
sudo install -D -m 644 "$TMP_DIR/brcmfmac4350c2-pcie.bin" "$FW_DEST"
sudo install -D -m 644 "$REPO_DIR/config/brcmfmac-4350-airdrop.conf" /etc/modprobe.d/brcmfmac-4350-airdrop.conf

echo "=== [3/5] Fetching Linux ${LINUX_TAG} brcmfmac source and applying patch ==="
git clone --depth 1 --filter=blob:none --sparse --branch "$LINUX_TAG" \
    https://github.com/gregkh/linux.git "$TMP_DIR/linux"
git -C "$TMP_DIR/linux" sparse-checkout set drivers/net/wireless/broadcom/brcm80211
patch -d "$TMP_DIR/linux" -p1 < "$REPO_DIR/kernel/brcmfmac-bcm4350-mon.patch"

echo "=== [4/5] Installing DKMS module (${DKMS_NAME}/${DKMS_VER}) for ${KVER} ==="
sudo dkms remove "${DKMS_NAME}/${DKMS_VER}" --all 2>/dev/null || true
sudo rm -rf "$DKMS_DIR"
sudo mkdir -p "$DKMS_DIR"
sudo cp -a "$TMP_DIR/linux/drivers/net/wireless/broadcom/brcm80211/include" "$DKMS_DIR/include"
sudo cp -a "$TMP_DIR/linux/drivers/net/wireless/broadcom/brcm80211/brcmfmac" "$DKMS_DIR/brcmfmac"
sudo install -m 644 "$REPO_DIR/kernel/dkms.conf" "$DKMS_DIR/dkms.conf"

sudo dkms add "${DKMS_NAME}/${DKMS_VER}"
sudo dkms build "${DKMS_NAME}/${DKMS_VER}" -k "$KVER"
sudo dkms install --force "${DKMS_NAME}/${DKMS_VER}" -k "$KVER"

echo "=== [5/5] Installing Owly quirks & reloading brcmfmac ==="
if [ ! -f /etc/owly/drivers.toml ]; then
    sudo install -D -m 644 "$REPO_DIR/config/owly-drivers.toml" /etc/owly/drivers.toml
else
    echo "Keeping existing /etc/owly/drivers.toml (see config/owly-drivers.toml for reference)."
fi

sudo modprobe -r brcmfmac_wcc brcmfmac 2>/dev/null || true
sudo modprobe brcmfmac

sleep 2
echo "=== Verification (dmesg) ==="
sudo dmesg | grep -iE "brcmfmac|BCM4350-MON" | tail -n 10
echo ""
echo "Done! Next steps:"
echo "  1. Allow AirDrop on awdl0 if using UFW:"
echo "       sudo ufw allow in on awdl0 from fe80::/10 to any port 8771 proto tcp"
echo "       sudo ufw allow in on awdl0 from fe80::/10 to any port 5353 proto udp"
echo "  2. Install Owly (and optionally Omdrop on Omarchy) and run: owly doctor"
