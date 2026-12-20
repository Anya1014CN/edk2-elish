function elish_prepare_touch(){
    local touch_dir="${ROOTDIR}/tools/elish-touch"
    local firmware_source="${ELISH_TOUCH_FW_IHEX:-${ROOTDIR}/../android_kernel_xiaomi_sm8250/firmware/novatek_nt36523_k81a_fw01.bin.ihex}"
    local overlay="${WORKSPACE}/elish-simple-init"
    local touch_source="src/gui/drivers/uefi_touch.c"

    if [ ! -f "${firmware_source}" ]; then
        echo "Missing elish NT36523 firmware: ${firmware_source}. Set ELISH_TOUCH_FW_IHEX to the corresponding Android firmware file." >&2
        return 1
    fi

    mkdir -p "${touch_dir}/out" "${overlay}" || return "$?"
    objcopy -I ihex -O binary "${firmware_source}" "${touch_dir}/out/nt36523.bin" || return "$?"
    if [ "$(tail -c 3 "${touch_dir}/out/nt36523.bin")" != NVT ]; then
        echo "Invalid elish NT36523 firmware: expected an NVT image." >&2
        return 1
    fi

    # Stage the device-specific input patch without modifying the Simple Init checkout.
    cp -as --remove-destination "${_SIMPLE_INIT}/." "${overlay}" || return "$?"
    cp --remove-destination "${_SIMPLE_INIT}/${touch_source}" "${overlay}/${touch_source}" || return "$?"
    patch --batch --forward --fuzz=0 -d "${overlay}" -p1 < "${touch_dir}/simple-init.patch" || return "$?"
    export PACKAGES_PATH="${overlay}:${PACKAGES_PATH}"
}

function platform_pre_build(){
    [ "${DEVICE}" = elish ] || return 0
    elish_prepare_touch || return "$?"
    "${ROOTDIR}/tools/elish-legacy-msd/prepare.sh" \
        "${ELISH_LINUX_DTS_DIR:-${ROOTDIR}/../linux-v6.3-dts}" \
        "${ELISH_MSD_KERNEL_DIR:-${ROOTDIR}/../linux-v6.1-rc4-msd}" \
        "${ELISH_MSD_SOURCE_DIR:-${ROOTDIR}/../linux-simple-mass-storage}"
}
