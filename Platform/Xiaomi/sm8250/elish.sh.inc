function platform_pre_build(){
    [ "${DEVICE}" = elish ] || return 0
    "${ROOTDIR}/tools/elish-legacy-msd/prepare.sh" \
        "${ELISH_LINUX_DTS_DIR:-${ROOTDIR}/../linux-v6.3-dts}" \
        "${ELISH_MSD_KERNEL_DIR:-${ROOTDIR}/../linux-v6.1-rc4-msd}" \
        "${ELISH_MSD_SOURCE_DIR:-${ROOTDIR}/../linux-simple-mass-storage}"
}
