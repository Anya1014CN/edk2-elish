function platform_pre_build(){
    [ "${DEVICE}" = elish ] || return 0
    local kernel_dir="${ELISH_KERNEL_DIR:-${ROOTDIR}/../android_kernel_xiaomi_sm8250}"
    local busybox="${ELISH_BUSYBOX_ARM64:-${HOME}/.local/share/elish-mass-storage/busybox-arm64}"

    printf 'Building elish Mass Storage EFI from %s\n' "$kernel_dir"
    "${ROOTDIR}/tools/elish-mass-storage/build.sh" "$kernel_dir" "$busybox"
}
