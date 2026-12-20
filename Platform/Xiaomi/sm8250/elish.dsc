[Defines]
  DEFINE ELISH_LEGACY_MASS_STORAGE = TRUE
  # The Qualcomm reset driver consumes Simple Init's RESET_PARAM data.
  DEFINE USE_QCOM_RESET_RUNTIME  = TRUE
  DEFINE USE_SETTABLE_RTC        = TRUE
  VENDOR_NAME                    = Xiaomi
  PLATFORM_NAME                  = elish
  PLATFORM_GUID                  = 28f1a3bf-193a-47e3-a7b9-5a435eaab2ee
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010019
  OUTPUT_DIRECTORY               = Build/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = DEBUG|RELEASE
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = Platform/Qualcomm/sm8250/sm8250.fdf
  DEVICE_DXE_FV_COMPONENTS       = Platform/Xiaomi/sm8250/elish.fdf.inc

!include Platform/Qualcomm/sm8250/sm8250.dsc

[Components.common]
  Platform/Xiaomi/sm8250/Applications/ElishMassStorage/ElishMassStorage.inf
  Platform/Xiaomi/sm8250/Drivers/ElishUsbDxe/ElishUsbDxe.inf
  Platform/Xiaomi/sm8250/Drivers/ElishOtgDxe/ElishOtgDxe.inf
  Platform/Xiaomi/sm8250/Drivers/ElishClockDxe/ElishClockDxe.inf
  Platform/Xiaomi/sm8250/Drivers/ElishPcieDxe/ElishPcieDxe.inf
  Platform/Xiaomi/sm8250/Drivers/ElishTouchDxe/ElishTouchDxe.inf

[BuildOptions.common]
  GCC:*_*_AARCH64_CC_FLAGS = -DENABLE_SIMPLE_INIT -DENABLE_LINUX_SIMPLE_MASS_STORAGE

[PcdsFixedAtBuild.common]
  gsm8250PkgTokenSpaceGuid.PcdEnableUfsIoc|TRUE

  gQcomTokenSpaceGuid.PcdMipiFrameBufferWidth|1600
  gQcomTokenSpaceGuid.PcdMipiFrameBufferHeight|2560

  # Simple Init
  gSimpleInitTokenSpaceGuid.PcdGuiDefaultDPI|320

  gRenegadePkgTokenSpaceGuid.PcdDeviceVendor|"Xiaomi"
  gRenegadePkgTokenSpaceGuid.PcdDeviceProduct|"Mi Pad 5 Pro"
  gRenegadePkgTokenSpaceGuid.PcdDeviceCodeName|"elish"
