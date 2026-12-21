#!/usr/bin/env bash
set -euo pipefail

source_dir=$(cd -- "$(dirname -- "$0")" && pwd)
linux=${1:?Specify the Linux v6.3 device-tree checkout}
qcom="$linux/arch/arm64/boot/dts/qcom"
kernel=${2:?Specify the Linux v6.1-rc4 kernel checkout}
msd=${3:?Specify the Linux Simple Mass Storage source checkout}
kernel_revision=0ef022703adb7298af703d4bd7908faec63f2da9
out="$source_dir/out"
kernel_out="$out/kernel"
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}

if [[ ! -f "$qcom/sm8250-xiaomi-elish.dts" ]]; then
    echo "Missing upstream elish DTS in $linux (set ELISH_LINUX_DTS_DIR)." >&2
    exit 1
fi

if [[ $(git -C "$kernel" rev-parse HEAD 2>/dev/null) != "$kernel_revision" ]]; then
    echo "Expected Anya1014CN/linux commit $kernel_revision in $kernel (set ELISH_MSD_KERNEL_DIR)." >&2
    echo "Clone https://github.com/Anya1014CN/linux.git, branch elish-msd-bot, and check out that commit." >&2
    exit 1
fi
if [[ $(git -C "$msd" rev-parse HEAD) != d8a7102b31211b675c1997161f11b56eb7b5a84f ]]; then
    echo "Expected Linux Simple Mass Storage snapshot d8a7102 in $msd (set ELISH_MSD_SOURCE_DIR)." >&2
    exit 1
fi

mkdir -p "$out/root/dev" "$out/root/sys"
cpp -nostdinc -I "$linux/include" -I "$linux/include/uapi/linux" -I "$qcom" -undef -D__DTS__ -x assembler-with-cpp \
    "$source_dir/elish.dts" | dtc -q -I dts -O dtb -o "$out/elish.dtb"

"${cross}gcc" -std=c11 -Os -Wall -Wextra -Werror -static -s \
    -ffunction-sections -fdata-sections -Wl,--gc-sections \
    -o "$out/root/init" "$source_dir/init.c"
(
    cd "$out/root"
    printf '%s\n' dev sys init | cpio --quiet -o -H newc --owner=0:0 > "$out/initramfs.cpio"
)

# Build the pinned kernel checkout as-is. The external CPIO supplies /init.
mkdir -p "$kernel_out"
(
    cd "$kernel_out"
    sh "$kernel/scripts/kconfig/merge_config.sh" -m -O "$kernel_out" \
        "$msd/configs/sdm845-debug-screen.config" "$source_dir/kernel.config"
)
make_args=(-C "$kernel" O="$kernel_out" ARCH=arm64 CROSS_COMPILE="$cross")
make "${make_args[@]}" olddefconfig

config="$kernel_out/.config"
if grep -q '^CONFIG_INITRAMFS_FORCE=y$' "$config" ||
   ! grep -qx 'CONFIG_INITRAMFS_SOURCE=""' "$config"; then
    echo "Kernel configuration would ignore or replace the external initramfs." >&2
    exit 1
fi
for symbol in EFI_STUB BLK_DEV_INITRD BINFMT_ELF FB_EFI FRAMEBUFFER_CONSOLE \
    SM_GCC_8250 PINCTRL_SM8250 INTERCONNECT_QCOM_SM8250 SCSI_UFS_QCOM \
    PHY_QCOM_QMP PHY_QCOM_USB_SNPS_FEMTO_V2 USB_DWC3_QCOM USB_DWC3_GADGET \
    USB_CONFIGFS_MASS_STORAGE TARGET_CORE TCM_IBLOCK USB_CONFIGFS_F_TCM USB_F_TCM; do
    if ! grep -qx "CONFIG_$symbol=y" "$config"; then
        echo "Missing built-in option: CONFIG_$symbol" >&2
        exit 1
    fi
done

make "${make_args[@]}" -j"$(nproc)" Image
image="$kernel_out/arch/arm64/boot/Image"
python3 - "$image" <<'CHECK'
from pathlib import Path
import struct
import sys

image = Path(sys.argv[1]).read_bytes()
pe, = struct.unpack_from("<I", image, 60)
if (image[:2] != b"MZ" or image[pe:pe+6] != b"PE\0\0\x64\xaa"
        or struct.unpack_from("<H", image, pe + 92)[0] != 10
        or b"-elish-usb" not in image):
    sys.exit("Mass Storage kernel is missing its AArch64 EFI application header or version marker")
CHECK
install -m 0644 "$image" "$out/LinuxSimpleMassStorage.efi"
