#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

if (( $# != 2 )); then
    echo "Usage: $0 PATH_TO_CNB_KERNEL PATH_TO_STATIC_ARM64_BUSYBOX" >&2
    exit 2
fi

source_dir=$(cd -- "$(dirname -- "$0")" && pwd)
if [[ ! -d "$1" ]]; then
    echo "Kernel checkout missing: $1 (set ELISH_KERNEL_DIR or clone cnb beside edk2-elish)." >&2
    exit 1
fi
if [[ ! -s "$2" ]]; then
    echo "Static ARM64 BusyBox missing: $2 (set ELISH_BUSYBOX_ARM64)." >&2
    exit 1
fi
kernel=$(realpath -e -- "$1")
busybox=$(realpath -e -- "$2")
base=78694ac46c711bdb13e8b587afb4527d6ca9ae4c
if ! git -C "$kernel" merge-base --is-ancestor "$base" HEAD; then
    echo "The kernel must descend from cnb commit $base." >&2
    exit 1
fi

cross=${CROSS_COMPILE:-aarch64-linux-gnu-}
for dependency in make clang ld.lld flex bison bc cpio python3 "${cross}readelf"; do
    command -v "$dependency" >/dev/null || {
        echo "Missing build dependency: $dependency" >&2
        exit 1
    }
done

if ! "${cross}readelf" -h "$busybox" | grep -E 'Machine:[[:space:]]+AArch64' >/dev/null ||
   "${cross}readelf" -l "$busybox" | grep 'INTERP' >/dev/null ||
   "${cross}readelf" -d "$busybox" | grep '(NEEDED)' >/dev/null; then
    echo 'Provide a statically linked AArch64 BusyBox.' >&2
    exit 1
fi

out="$source_dir/out"
mkdir -p "$out/root/bin" "$out/root/dev" "$out/root/proc" "$out/root/sys"
install -m 0755 "$busybox" "$out/root/bin/busybox"
install -m 0755 "$source_dir/init" "$out/root/init"
(
    cd "$out/root"
    find . -print0 | LC_ALL=C sort -z | cpio --null --create --format=newc --owner=0:0 --quiet > "$out/initramfs.cpio"
)

cfg="$kernel/arch/arm64/configs/vendor"
cd "$out"
sh "$kernel/scripts/kconfig/merge_config.sh" -m -O "$out" \
    "$cfg/kona-perf_defconfig" "$cfg/xiaomi/sm8250-common.config" \
    "$cfg/xiaomi/elish.config" "$source_dir/kernel.config"
"$kernel/scripts/config" --file "$out/.config" --set-str INITRAMFS_SOURCE "$out/initramfs.cpio"

make_args=(-C "$kernel" O="$out" ARCH=arm64 CC=clang LD=ld.lld CROSS_COMPILE="$cross")
make "${make_args[@]}" olddefconfig
for option in EFI EFI_STUB BLK_DEV_INITRD DEVTMPFS CONFIGFS_FS VT_CONSOLE FB_EFI \
    FRAMEBUFFER_CONSOLE SCSI_UFS_QCOM USB_DWC3_MSM USB_DWC3_DUAL_ROLE USB_CONFIGFS_MASS_STORAGE; do
    grep -qx "CONFIG_${option}=y" "$out/.config" || {
        echo "Required built-in config missing: CONFIG_$option" >&2
        exit 1
    }
done
make "${make_args[@]}" -j"$(nproc)" Image

python3 - "$out/arch/arm64/boot/Image" <<'PY'
import struct
import sys
from pathlib import Path

data = Path(sys.argv[1]).read_bytes()
assert b'-elish-msd' in data, 'Missing elish Mass Storage kernel version marker'
assert data.startswith(b'MZ') and data[56:60] == b'ARM\x64', 'Missing ARM64 EFI stub'
pe, = struct.unpack_from('<I', data, 60)
assert data[pe:pe + 6] == b'PE\0\0\x64\xaa', 'Missing AArch64 PE header'
assert struct.unpack_from('<H', data, pe + 24 + 68)[0] == 10, 'Not an EFI application'
PY
install -m 0644 "$out/arch/arm64/boot/Image" "$out/ElishMassStorage.efi"
printf 'EFI payload: %s\n' "$out/ElishMassStorage.efi"
