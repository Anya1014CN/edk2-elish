#!/usr/bin/env bash
set -euo pipefail

source_dir=$(cd -- "$(dirname -- "$0")" && pwd)
linux=${1:?Specify the Linux v6.3 device-tree checkout}
qcom="$linux/arch/arm64/boot/dts/qcom"
out="$source_dir/out"
cross=${CROSS_COMPILE:-aarch64-linux-gnu-}

if [[ ! -f "$qcom/sm8250-xiaomi-elish.dts" ]]; then
    echo "Missing upstream elish DTS in $linux (set ELISH_LINUX_DTS_DIR)." >&2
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
