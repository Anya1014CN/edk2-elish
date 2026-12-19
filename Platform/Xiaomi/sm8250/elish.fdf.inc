INF Platform/Xiaomi/sm8250/Drivers/ElishUsbDxe/ElishUsbDxe.inf
INF Platform/Xiaomi/sm8250/Drivers/ElishOtgDxe/ElishOtgDxe.inf
INF Platform/Xiaomi/sm8250/Drivers/ElishClockDxe/ElishClockDxe.inf
INF Platform/Xiaomi/sm8250/Drivers/ElishPcieDxe/ElishPcieDxe.inf

// per-device BSP DXEs
FILE DRIVER = 5bd181db-0487-4f1a-ae73-820e165611b3 {
    SECTION DXE_DEPEX = Platform/EFI_Binaries/Drivers/sm8250/ButtonsDxe/ButtonsDxe.depex
    SECTION PE32 = Platform/EFI_Binaries/Drivers/Devices/elish/ButtonsDxe/ButtonsDxe.efi
    SECTION UI = "ButtonsDxe"
}

// ACPI Tables
FILE FREEFORM = 7E374E25-8E01-4FEE-87F2-390C23C606CD {
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/KonaDsdt.aml
  SECTION RAW = Silicon/Qualcomm/sm8250/AcpiTables/Madt.aml
  SECTION RAW = Silicon/Qualcomm/sm8250/AcpiTables/Facp.aml
  SECTION RAW = Silicon/Qualcomm/sm8250/AcpiTables/Gtdt.aml
  SECTION RAW = Silicon/Qualcomm/sm8250/AcpiTables/bgrt.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/IORT.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/DBG2.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/PPTT.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/Common.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/elish-audio.aml
  SECTION RAW = Platform/Xiaomi/sm8250/AcpiTables/elish/elish-sensors.aml
  SECTION UI = "AcpiTables"
}



// Mainline device tree blob
FILE FREEFORM = 25462CDA-221F-47DF-AC1D-259CFAA4E326 {
  SECTION RAW = Platform/Xiaomi/sm8250/FdtBlob_compat/elish.dtb
}

!if $(FD_SIZE) == 0x02000000
// The Simple Init Mass Storage entry resolves this firmware file GUID.
FILE APPLICATION = 2A24787E-E09C-43CE-B5CF-D03066F6092F {
  SECTION PE32 = tools/elish-mass-storage/out/ElishMassStorage.efi
  SECTION UI = "LinuxSimpleMassStorage"
}
!endif
