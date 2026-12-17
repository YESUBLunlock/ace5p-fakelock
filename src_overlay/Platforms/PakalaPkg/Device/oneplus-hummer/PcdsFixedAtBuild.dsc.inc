[PcdsFixedAtBuild.common]
  gArmTokenSpaceGuid.PcdSystemMemorySize|0x300000000        # 12GB Size (SM8750)

  # OnePlus Ace 5 Pro (hummer / CPH2649) 1264x2780 DSI Display
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferWidth|1264
  gAndromedaPkgTokenSpaceGuid.PcdMipiFrameBufferHeight|2780

  # SMBIOS Info (OnePlus Ace 5 Pro / hummer / 24811)
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemBrand|"OnePlus"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"CPH2649"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"OnePlus Ace 5 Pro (hummer)"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosSystemModel|"CPH2649"
  gAndromedaPkgTokenSpaceGuid.PcdSmbiosBoardModel|"hummer"

  gAndromedaPkgTokenSpaceGuid.PcdABLProduct|"hummer"

[PcdsDynamicDefault.common]
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoHorizontalResolution|1264
  gEfiMdeModulePkgTokenSpaceGuid.PcdVideoVerticalResolution|2780
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoHorizontalResolution|1264
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupVideoVerticalResolution|2780
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutColumn|158  # 1264 / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdSetupConOutRow|146     # 2780 / 19
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutColumn|158       # 1264 / 8
  gEfiMdeModulePkgTokenSpaceGuid.PcdConOutRow|146          # 2780 / 19
