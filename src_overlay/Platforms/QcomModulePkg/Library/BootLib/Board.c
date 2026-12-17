/* Copyright (c) 2015-2018, 2020-2021, The Linux Foundation. All rights
 * reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are
 * met:
 * * Redistributions of source code must retain the above copyright
 *  notice, this list of conditions and the following disclaimer.
 *  * Redistributions in binary form must reproduce the above
 * copyright notice, this list of conditions and the following
 * disclaimer in the documentation and/or other materials provided
 *  with the distribution.
 *   * Neither the name of The Linux Foundation nor the names of its
 * contributors may be used to endorse or promote products derived
 * from this software without specific prior written permission.
 *
 * THIS SOFTWARE IS PROVIDED "AS IS" AND ANY EXPRESS OR IMPLIED
 * WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 * MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NON-INFRINGEMENT
 * ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR CONTRIBUTORS
 * BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR
 * CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF
 * SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR
 * BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE
 * OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 * IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
*/

/*
 * Changes from Qualcomm Innovation Center are provided under the following license:
 *
 * Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
 *
 *  Redistribution and use in source and binary forms, with or without
 *  modification, are permitted (subject to the limitations in the
 *  disclaimer below) provided that the following conditions are met:
 *
 *      * Redistributions of source code must retain the above copyright
 *        notice, this list of conditions and the following disclaimer.
 *
 *      * Redistributions in binary form must reproduce the above
 *        copyright notice, this list of conditions and the following
 *        disclaimer in the documentation and/or other materials provided
 *        with the distribution.
 *
 *      * Neither the name of Qualcomm Innovation Center, Inc. nor the names of its
 *        contributors may be used to endorse or promote products derived
 *        from this software without specific prior written permission.
 *
 *  NO EXPRESS OR IMPLIED LICENSES TO ANY PARTY'S PATENT RIGHTS ARE
 *  GRANTED BY THIS LICENSE. THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT
 *  HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED
 *  WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
 *  MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE DISCLAIMED.
 *  IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR
 *  ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 *  DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE
 *  GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS
 *  INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER
 *  IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 *  OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN
 *  IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 */

#include "AutoGen.h"
#include <Board.h>
#include <Library/BootImage.h>
#include <Library/UpdateCmdLine.h>
#include <Library/UpdateDeviceTree.h>
#include <Protocol/EFICardInfo.h>
#include <Protocol/EFIPlatformInfoTypes.h>

#include <LinuxLoaderLib.h>

STATIC struct BoardInfo platform_board_info;

STATIC CONST CHAR8 *DeviceType[] = {
        [EMMC] = "EMMC",
        [UFS] = "UFS",
        [NAND] = "NAND",
        [NVME] = "NVME",
        [VBLK] = "VBLK",
        [UNKNOWN] = "Unknown",
};

STATIC CONST UINT32 DeviceTypeMedia[] = {
        [EMMC] = SIGNATURE_32 ('e', 'm', 'm', 'c'),
        [UFS] = SIGNATURE_32 ('u', 'f', 's', ' '),
        [NAND] = SIGNATURE_32 ('n', 'a', 'n', 'd'),
        [NVME] = SIGNATURE_32 ('n', 'v' , 'm', 'e'),
        [VBLK] = SIGNATURE_32 ('V', 'B', 'L', 'K'),
};

RamPartitionEntry *RamPartitionEntries = NULL;

STATIC EFI_STATUS
GetRamPartitions (RamPartitionEntry **RamPartitions, UINT32 *NumPartitions)
{

  EFI_STATUS Status = EFI_NOT_FOUND;
  EFI_RAMPARTITION_PROTOCOL *pRamPartProtocol = NULL;

  Status = gBS->LocateProtocol (&gEfiRamPartitionProtocolGuid, NULL,
                                (VOID **)&pRamPartProtocol);
  if (EFI_ERROR (Status) || (pRamPartProtocol == NULL)) {
    DEBUG ((EFI_D_ERROR,
            "Locate EFI_RAMPARTITION_Protocol failed, Status =  (0x%x)\r\n",
            Status));
    return EFI_NOT_FOUND;
  }
  Status = pRamPartProtocol->GetRamPartitions (pRamPartProtocol, NULL,
                                               NumPartitions);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    *RamPartitions = AllocateZeroPool (
                         *NumPartitions * sizeof (RamPartitionEntry));
    if (*RamPartitions == NULL)
      return EFI_OUT_OF_RESOURCES;

    Status = pRamPartProtocol->GetRamPartitions (pRamPartProtocol,
                                                 *RamPartitions, NumPartitions);
    if (EFI_ERROR (Status) || (*NumPartitions < 1)) {
      DEBUG ((EFI_D_ERROR, "Failed to get RAM partitions"));
      FreePool (*RamPartitions);
      *RamPartitions = NULL;
      return EFI_NOT_FOUND;
    }
  } else {
    DEBUG ((EFI_D_ERROR, "Error Occured while populating RamPartitions\n"));
    return EFI_PROTOCOL_ERROR;
  }
  return Status;
}

EFI_STATUS
ReadRamPartitions (RamPartitionEntry **RamPartitions, UINT32 *NumPartitions)
{
  STATIC UINT32 NumPartitionEntries = 0;
  EFI_STATUS Status = EFI_SUCCESS;

  if (RamPartitionEntries == NULL) {
    NumPartitionEntries = 0;
    Status = GetRamPartitions (&RamPartitionEntries, &NumPartitionEntries);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Error returned from GetRamPartitions %r\n",
              Status));
      return Status;
    }
    if (!RamPartitionEntries) {
      DEBUG ((EFI_D_ERROR, "RamPartitions is NULL\n"));
      return EFI_NOT_FOUND;
    }
  }

  *RamPartitions = RamPartitionEntries;
  *NumPartitions = NumPartitionEntries;

  return Status;
}

EFI_STATUS
GetGranuleSize (UINT32 *MinPasrGranuleSize)
{
  EFI_STATUS Status = EFI_NOT_FOUND;
  EFI_RAMPARTITION_PROTOCOL *pRamPartProtocol = NULL;

  Status = gBS->LocateProtocol (&gEfiRamPartitionProtocolGuid, NULL,
                                (VOID **)&pRamPartProtocol);
  if (EFI_ERROR (Status) ||
        (pRamPartProtocol == NULL)) {
    DEBUG ((EFI_D_ERROR,
            "Locate EFI_RAMPARTITION_Protocol failed, Status = %r \n",
            Status));
    return Status;
  }

  if (pRamPartProtocol->Revision < EFI_RAMPARTITION_PROTOCOL_REVISION) {
    DEBUG ((EFI_D_ERROR, "WARNING: Unsupported EFI_RAMPARTITION_PROTOCOL\n"));
    return EFI_UNSUPPORTED;
  }

  Status = pRamPartProtocol->GetMinPasrSize (pRamPartProtocol,
                                             MinPasrGranuleSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "Failed to get MinPasrSize, Status = %r\n",
            Status));
    return Status;
  }
  return Status;
}

EFI_STATUS
BaseMem (UINT64 *BaseMemory)
{
  EFI_STATUS Status = EFI_NOT_FOUND;
#ifdef AUTO_VIRT_ABL
  UINTN DataSize = 0;
  DataSize = sizeof (*BaseMemory);
  Status = gRT->GetVariable ((CHAR16 *)L"MemoryBase", &gQcomTokenSpaceGuid,
                          NULL, &DataSize, BaseMemory);
#else
  RamPartitionEntry *RamPartitions = NULL;
  UINT32 NumPartitions = 0;
  UINT64 SmallestBase;
  UINT32 i = 0;

  Status = ReadRamPartitions (&RamPartitions, &NumPartitions);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error returned from ReadRamPartitions %r\n", Status));
    return Status;
  }
  SmallestBase = RamPartitions[0].Base;
  for (i = 0; i < NumPartitions; i++) {
    if (SmallestBase > RamPartitions[i].Base)
      SmallestBase = RamPartitions[i].Base;
  }
  *BaseMemory = SmallestBase;
#endif
  DEBUG ((EFI_D_INFO, "Memory Base Address: 0x%x\n", *BaseMemory));

  return Status;
}

STATIC EFI_STATUS
GetChipInfo (struct BoardInfo *platform_board_info,
             EFIChipInfoModemType *ModemType)
{
  EFI_STATUS Status;
  EFI_CHIPINFO_PROTOCOL *pChipInfoProtocol;

  Status = gBS->LocateProtocol (&gEfiChipInfoProtocolGuid, NULL,
                                (VOID **)&pChipInfoProtocol);
  if (EFI_ERROR (Status))
    return Status;
  Status = pChipInfoProtocol->GetChipId (pChipInfoProtocol,
                                         (EFIChipInfoIdType *)&platform_board_info->RawChipId);
  if (EFI_ERROR (Status))
    return Status;
  Status = pChipInfoProtocol->GetChipVersion (
      pChipInfoProtocol, &platform_board_info->ChipVersion);
  if (EFI_ERROR (Status))
    return Status;
  Status = pChipInfoProtocol->GetFoundryId (pChipInfoProtocol,
                                            &platform_board_info->FoundryId);
  if (EFI_ERROR (Status))
    return Status;
  if (pChipInfoProtocol->Revision >= EFI_CHIPINFO_VERSION (1, 6)) {
    Status = pChipInfoProtocol->GetRawPackageType (
        pChipInfoProtocol, &platform_board_info->PackageId);
    if (EFI_ERROR (Status)) {
      platform_board_info->PackageId = 0;
    }
  } else {
    platform_board_info->PackageId = 0;
  }
  Status = pChipInfoProtocol->GetModemSupport (
      pChipInfoProtocol, ModemType);
  if (EFI_ERROR (Status))
    return Status;

  return Status;
}

STATIC EFI_STATUS
GetPlatformInfo (struct BoardInfo *platform_board_info)
{
  EFI_STATUS eResult;
  EFI_PLATFORMINFO_PROTOCOL *hPlatformInfoProtocol;

  eResult = gBS->LocateProtocol (&gEfiPlatformInfoProtocolGuid, NULL,
                                 (VOID **)&hPlatformInfoProtocol);
  if (eResult != EFI_SUCCESS) {
    AsciiPrint ("Error: Failed to locate PlatformInfo protocol.\n");
    goto endtest;
  }

  eResult = hPlatformInfoProtocol->GetPlatformInfo (
      hPlatformInfoProtocol, &platform_board_info->PlatformInfo);
  if (eResult != EFI_SUCCESS) {
    AsciiPrint ("Error: GetPlatformInfo failed.\n");
    goto endtest;
  }

  if (platform_board_info->PlatformInfo.platform >=
      EFI_PLATFORMINFO_NUM_TYPES) {
    AsciiPrint ("Error: Unknown platform type (%d).\n",
                platform_board_info->PlatformInfo.platform);
    eResult = EFI_PROTOCOL_ERROR;
    goto endtest;
  }

  DEBUG ((EFI_D_VERBOSE, "Platform Info : 0x%x\n",
          platform_board_info->PlatformInfo.platform));
endtest:
  return eResult;
}

STATIC EFI_STATUS
GetPmicInfoExt (UINT32 PmicDeviceIndex,
                EFI_PM_DEVICE_INFO_EXT_TYPE *pmic_info_ext)
{
  EFI_STATUS Status;
  EFI_QCOM_PMIC_VERSION_PROTOCOL *pPmicVersionProtocol;

  Status = gBS->LocateProtocol (&gQcomPmicVersionProtocolGuid, NULL,
                                (VOID **)&pPmicVersionProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error locating pmic protocol: %r\n", Status));
    return Status;
  }

  Status =
      pPmicVersionProtocol->GetPmicInfoExt (PmicDeviceIndex, pmic_info_ext);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_VERBOSE, "Error getting pmic info ext: %r\n", Status));
    return Status;
  }
  return Status;
}

STATIC EFI_STATUS
GetPmicInfo (UINT32 PmicDeviceIndex,
             EFI_PM_DEVICE_INFO_TYPE *pmic_info,
             UINT64 *Revision)
{
  EFI_STATUS Status;
  EFI_QCOM_PMIC_VERSION_PROTOCOL *pPmicVersionProtocol;

  Status = gBS->LocateProtocol (&gQcomPmicVersionProtocolGuid, NULL,
                                (VOID **)&pPmicVersionProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error locating pmic protocol: %r\n", Status));
    return Status;
  }

  *Revision = pPmicVersionProtocol->Revision;

  Status = pPmicVersionProtocol->GetPmicInfo (PmicDeviceIndex, pmic_info);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error getting pmic info: %r\n", Status));
    return Status;
  }
  return Status;
}

/**
 Device Handler Info

 @param[out]     HndlInfo  : Pointer to array of HandleInfo structures
                               in which the output is returned.
 @param[in, out] MaxHandles  : On input, max number of handle structures
                               the buffer can hold, On output, the number
                               of handle structures returned.
 @param[in]      Type        : Device Type : UNKNOWN, UFS, EMMC, NAND, NVME,
                                             VBLK
 @retval         EFI_STATUS  : Return Success on getting Handler Info
 **/

STATIC EFI_STATUS
GetDeviceHandleInfo (VOID *HndlInfo, UINT32 MaxHandles, MemCardType Type)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  UINT32 Attribs = 0;
  PartiSelectFilter HandleFilter;
  HandleInfo *HandleInfoList = HndlInfo;

  Attribs |= BLK_IO_SEL_MATCH_ROOT_DEVICE;
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;

  switch (Type) {
  case UFS:
    HandleFilter.RootDeviceType = &gEfiUfsLU0Guid;
    break;
  case EMMC:
    HandleFilter.RootDeviceType = &gEfiEmmcUserPartitionGuid;
    break;
  case NAND:
    HandleFilter.RootDeviceType = &gEfiNandUserPartitionGuid;
    break;
  case NVME:
    HandleFilter.RootDeviceType = &gEfiNvme0Guid;
    break;
#ifdef AUTO_VIRT_ABL
  case VBLK:
    HandleFilter.RootDeviceType = &gVirtioMmioTransportGuid;
    break;
#endif
  case UNKNOWN:
  default:
    DEBUG ((EFI_D_ERROR, "Device type unknown\n"));
    return Status;
  }

  Status =
     GetBlkIOHandles (Attribs, &HandleFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status) ||
     MaxHandles == 0) {
    DEBUG ((EFI_D_ERROR, "Get BlkIohandles failed\n"));
    return Status;
  }
  return Status;
}

/**
 Return a device type
 @retval         Device type : UNKNOWN | UFS | EMMC | NAND | NVME | VBLK
 **/
STATIC UINT32
GetCompatibleRootDeviceType (VOID)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  HandleInfo HandleInfoList[HANDLE_MAX_INFO_LIST];
  UINT32 MaxHandles = ARRAY_SIZE (HandleInfoList);
  UINT32 Index;

  for (Index = 0; Index < UNKNOWN; Index++) {
    Status = GetDeviceHandleInfo (HandleInfoList, MaxHandles, Index);
    if (Status == EFI_SUCCESS) {
      return Index;
    }
  }

  return Index;
}

/**
 Return a device type
 @retval         Device type : UNKNOWN | UFS | EMMC | NAND | NVME | VBLK
                               default is UNKNOWN
 **/

MemCardType
CheckRootDeviceType (VOID)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  STATIC MemCardType Type = UNKNOWN;
  MEM_CARD_INFO CardInfoData;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo;
  /*For network boot, avoid uefi call to get the root device type
  and return UNKNOWN. */
  UINT32 Val = GetBootDeviceType ();

  if (Val == EFI_EMMC_NETWORK_FLASH_TYPE) {
    return UNKNOWN;
  }

  if (Type == UNKNOWN) {
    Status = gBS->LocateProtocol (&gEfiMemCardInfoProtocolGuid, NULL,
                                  (VOID **)&CardInfo);
    if (!EFI_ERROR (Status)) {

      Status = CardInfo->GetCardInfo (CardInfo, &CardInfoData);

      if (!EFI_ERROR (Status)) {
        if (!AsciiStrnCmp ((CHAR8 *)CardInfoData.card_type, "UFS",
                           AsciiStrLen ("UFS"))) {
          Type = UFS;
        } else if (!AsciiStrnCmp ((CHAR8 *)CardInfoData.card_type, "EMMC",
                                  AsciiStrLen ("EMMC"))) {
          Type = EMMC;
        } else if (!AsciiStrnCmp ((CHAR8 *)CardInfoData.card_type, "NAND",
                                  AsciiStrLen ("NAND"))) {
          Type = NAND;
        } else if (!AsciiStrnCmp ((CHAR8 *)CardInfoData.card_type, "NVME",
                                  AsciiStrLen ("NVME"))) {
          Type = NVME;
        } else if (!AsciiStrnCmp ((CHAR8 *)CardInfoData.card_type, "VBLK",
                                  AsciiStrLen ("VBLK"))) {
          Type = VBLK;
        } else {
          Type = GetCompatibleRootDeviceType ();
        }
      }
    }
  }
  return Type;
}

/**
 Get device type
 @param[out]  StrDeviceType  : Pointer to array of device type string.
 @param[in]   Len            : The size of the device type string
 **/
VOID
GetRootDeviceType (CHAR8 *StrDeviceType, UINT32 Len)
{
  UINT32 Type;

  Type = CheckRootDeviceType ();
  AsciiSPrint (StrDeviceType, Len, "%a", DeviceType[Type]);
}

/**
 Get device page size
 @param[out]  PageSize  : Pointer to the page size.
 **/
VOID
GetPageSize (UINT32 *PageSize)
{
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  HandleInfo HandleInfoList[HANDLE_MAX_INFO_LIST];
  UINT32 MaxHandles = ARRAY_SIZE (HandleInfoList);
  UINT32 Type;
  EFI_STATUS Status = EFI_INVALID_PARAMETER;

  *PageSize = BOOT_IMG_MAX_PAGE_SIZE;
  Type = CheckRootDeviceType ();
  Status = GetDeviceHandleInfo (HandleInfoList, MaxHandles, Type);
  if (Status == EFI_SUCCESS) {
    BlkIo = HandleInfoList[0].BlkIo;
    *PageSize = BlkIo->Media->BlockSize;
  }
}

UINT32
BoardPmicModel (UINT32 PmicDeviceIndex)
{
  EFI_STATUS Status;
  EFI_PM_DEVICE_INFO_TYPE pmic_info;
  UINT64 Revision;

  if ( BoardPlatformType () == EFI_PLATFORMINFO_TYPE_RUMI ) {
    return 0;
  }

  Status = GetPmicInfo (PmicDeviceIndex, &pmic_info, &Revision);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error getting pmic model info: %r\n", Status));
    ASSERT (0);
  }
  DEBUG ((EFI_D_VERBOSE, "PMIC Model 0x%x: 0x%x\n", PmicDeviceIndex,
          pmic_info.PmicModel));
  return pmic_info.PmicModel;
}

UINT32
BoardPmicTarget (UINT32 PmicDeviceIndex)
{
  UINT32 target;
  EFI_STATUS Status;
  UINT64 Revision;
  EFI_PM_DEVICE_INFO_TYPE pmic_info;
  EFI_PM_DEVICE_INFO_EXT_TYPE pmic_info_ext;

  if ( BoardPlatformType () == EFI_PLATFORMINFO_TYPE_RUMI ) {
    return 0;
  }

  Status = GetPmicInfo (PmicDeviceIndex, &pmic_info, &Revision);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error finding board pmic info: %r\n", Status));
    ASSERT (0);
  }

  if (Revision == PMIC_EXT_VERSION) {
    Status = GetPmicInfoExt (PmicDeviceIndex, &pmic_info_ext);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_VERBOSE, "Error finding board pmic info: %r\n", Status));
      return 0;
    }

    target = (pmic_info_ext.PmicVariantRevision << 24) |
             (pmic_info_ext.PmicAllLayerRevision << 16) |
             (pmic_info_ext.PmicMetalRevision << 8) | pmic_info_ext.PmicModel;
  } else {
    target = (pmic_info.PmicAllLayerRevision << 16) |
             (pmic_info.PmicMetalRevision << 8) | pmic_info.PmicModel;
  }

  DEBUG ((EFI_D_VERBOSE, "PMIC Target 0x%x: 0x%x\n", PmicDeviceIndex, target));
  return target;
}

EFI_STATUS BoardInit (VOID)
{
  EFI_STATUS Status;
  EFIChipInfoModemType ModemType;
  UINT32 DdrType;
  UINT32 BootDeviceType;
  EFI_SOFT_SKU_ID SKUId;

  Status = GetChipInfo (&platform_board_info, &ModemType);
  if (EFI_ERROR (Status))
    return Status;

  Status = GetPlatformInfo (&platform_board_info);
  if (EFI_ERROR (Status))
    return Status;

  Status = BoardDdrType (&DdrType);
  if (EFI_ERROR (Status))
    return Status;

  BootDeviceType = CheckRootDeviceType ();

  platform_board_info.HlosSubType = (BootDeviceType << BOOT_DEVICE_SHIFT);
  platform_board_info.HlosSubType |= (DdrType << DDR_SHIFT);

  BoardSoftSku (&SKUId);
  platform_board_info.SoftSkuId = SKUId.eSoftSKUId;

  if (BoardPlatformFusion ()) {
    AsciiSPrint ((CHAR8 *)platform_board_info.ChipBaseBand,
                  CHIP_BASE_BAND_LEN, "%a", CHIP_BASE_BAND_MDM);
  } else if (ModemType == 0) {
    AsciiSPrint ((CHAR8 *)platform_board_info.ChipBaseBand,
                  CHIP_BASE_BAND_LEN, "%a", CHIP_BASE_BAND_APQ);
  } else {
    AsciiSPrint ((CHAR8 *)platform_board_info.ChipBaseBand,
                  CHIP_BASE_BAND_LEN, "%a", CHIP_BASE_BAND_MSM);
  }

  DEBUG ((EFI_D_VERBOSE, "Raw Chip Id   : 0x%x\n",
          platform_board_info.RawChipId));
  DEBUG ((EFI_D_VERBOSE, "Chip Version  : 0x%x\n",
          platform_board_info.ChipVersion));
  DEBUG ((EFI_D_VERBOSE, "Foundry Id    : 0x%x\n",
          platform_board_info.FoundryId));
  DEBUG ((EFI_D_VERBOSE, "Chip BaseBand    : %a\n",
          platform_board_info.ChipBaseBand));
  DEBUG ((EFI_D_VERBOSE, "Fusion Value    : %d\n",
          platform_board_info.PlatformInfo.fusion));
  DEBUG ((EFI_D_VERBOSE, "HLOS SubType    : 0x%x\n",
          platform_board_info.HlosSubType));
  DEBUG ((EFI_D_VERBOSE, "SoftSKUId    : 0x%x\n",
          platform_board_info.SoftSkuId));

  return Status;
}

EFI_STATUS
UfsGetSetBootLun (UINT32 *UfsBootlun, BOOLEAN IsGet)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo;
  HandleInfo HandleInfoList[MAX_HANDLE_INFO_LIST];
  UINT32 Attribs = 0;
  UINT32 MaxHandles;
  PartiSelectFilter HandleFilter;

  Attribs |= BLK_IO_SEL_MATCH_ROOT_DEVICE;
  MaxHandles = ARRAY_SIZE (HandleInfoList);
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;
  HandleFilter.RootDeviceType = &gEfiUfsLU0Guid;

  Status =
      GetBlkIOHandles (Attribs, &HandleFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status))
    return EFI_NOT_FOUND;

  Status =
      gBS->HandleProtocol (HandleInfoList[0].Handle,
                           &gEfiMemCardInfoProtocolGuid, (VOID **)&CardInfo);

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error locating MemCardInfoProtocol:%x\n", Status));
    return Status;
  }

  if (CardInfo->Revision < EFI_MEM_CARD_INFO_PROTOCOL_REVISION_3) {
    DEBUG ((EFI_D_ERROR, "This API not supported in Revision =%u\n",
            CardInfo->Revision));
    return EFI_NOT_FOUND;
  }

  if (IsGet == TRUE) {
    if (CardInfo->GetBootLU (CardInfo, UfsBootlun) == EFI_SUCCESS)
      DEBUG ((EFI_D_VERBOSE, "Get BootLun =%u\n", *UfsBootlun));
  } else {
    if (CardInfo->SetBootLU (CardInfo, *UfsBootlun) == EFI_SUCCESS)
      DEBUG ((EFI_D_VERBOSE, "SetBootLun =%u\n", *UfsBootlun));
  }
  return Status;
}

EFI_STATUS
GetMemCardInfo (VOID **MemCardInfo)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo = NULL;
  EFI_HANDLE *Handles = NULL;
  UINTN NumHandles = 0;
  UINT8 Index = 0;
  UINT8 Count = 0;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  BOOLEAN CardFound = FALSE;
  UINT32 MediaSignature = 0;
  BOOLEAN RemovableMedia = FALSE;

  // Locate all instances of MemCardInfoProtocol
  Status = gBS->LocateHandleBuffer (ByProtocol,
    &gEfiMemCardInfoProtocolGuid, NULL, &NumHandles, &Handles);
  if (EFI_ERROR (Status) ||
     !Handles) {
    DEBUG ((EFI_D_ERROR,
      "LocateHandleBuffer(gEfiMemCardInfoProtocolGuid) failed: %r\n",
      Status));
    return Status;
  }

  for (Index = 0; Index < NumHandles; Index++) {
    Status = gBS->HandleProtocol (Handles[Index],
                 &gEfiMemCardInfoProtocolGuid, (VOID **)&CardInfo);
    if (EFI_ERROR (Status)) {
      continue;
    }

    if (CardInfo->Revision >= EFI_MEM_CARD_INFO_PROTOCOL_REVISION_4 &&
        CardInfo->Media != NULL) {
      RemovableMedia = CardInfo->Media->RemovableMedia;
      MediaSignature = CardInfo->Media->MediaId;
    } else {
      Status = gBS->HandleProtocol (Handles[Index],
               &gEfiBlockIoProtocolGuid, (VOID **) &BlkIo);
      if (EFI_ERROR (Status)) {
        continue;
      }
      RemovableMedia = BlkIo->Media->RemovableMedia;
      MediaSignature = BlkIo->Media->MediaId;
    }

    if (RemovableMedia == FALSE) {
      for (Count = 0; Count < ARRAY_SIZE (DeviceTypeMedia); Count++) {
        if (DeviceTypeMedia[Count] == MediaSignature) {
          CardFound = TRUE;
          break;
        }
      }
    }

    if (CardFound) {
      *MemCardInfo = (VOID *) CardInfo;
      break;
    }
  }

  // free the buffer for the handles
  gBS->FreePool (Handles);
  return Status;
}

EFI_STATUS
BoardReadLenovoOemOwnInfoRaw (UINT32 Offset,
                              UINT32 FieldLen,
                              VOID *OutBuf)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  PartiSelectFilter PartiSelectFilter;
  HandleInfo HandleInfoList[1];
  UINT32 MaxHandles = ARRAY_SIZE (HandleInfoList);
  CHAR16 OemOwnInfoLabel[] = LENOVO_OEMOWNINFO_PARTITION_LABEL;
  UINT32 BlockSize;
  UINT64 RequiredBytes;
  EFI_LBA StartLba;
  UINT32 OffsetInBlock;
  UINTN AlignedSize;
  UINT8 *Buf = NULL;

  if ((OutBuf == NULL) || (FieldLen == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (&PartiSelectFilter, sizeof (PartiSelectFilter));
  PartiSelectFilter.PartitionLabel = OemOwnInfoLabel;

  Status = GetBlkIOHandles (BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                            BLK_IO_SEL_PARTITIONED_GPT |
                            BLK_IO_SEL_MATCH_PARTITION_LABEL,
                            &PartiSelectFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status) || (MaxHandles == 0)) {
    return EFI_NO_MEDIA;
  }

  BlkIo = HandleInfoList[0].BlkIo;
  if ((BlkIo == NULL) || (BlkIo->Media == NULL) ||
      (BlkIo->Media->BlockSize == 0)) {
    return EFI_DEVICE_ERROR;
  }

  BlockSize = BlkIo->Media->BlockSize;
  RequiredBytes = (UINT64)Offset + (UINT64)FieldLen;
  if (RequiredBytes > ((UINT64)BlkIo->Media->LastBlock + 1) * BlockSize) {
    return EFI_DEVICE_ERROR;
  }

  StartLba = (EFI_LBA)(Offset / BlockSize);
  OffsetInBlock = Offset % BlockSize;
  AlignedSize = (UINTN)(((UINT64)OffsetInBlock + (UINT64)FieldLen +
                         BlockSize - 1) / BlockSize) * BlockSize;
  Buf = AllocateZeroPool (AlignedSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, StartLba,
                              AlignedSize, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (OutBuf, Buf + OffsetInBlock, FieldLen);
  FreePool (Buf);
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ReadLenovoOemOwnInfoField (UINT32 Offset,
                           UINT32 FieldLen,
                           CHAR8 *OutBuf,
                           UINT32 OutBufLen)
{
  EFI_STATUS Status;
  UINT8 *RawBuf = NULL;
  UINT32 CopyLen;
  UINT32 OutLen = 0;
  UINT32 i;

  if ((OutBuf == NULL) || (OutBufLen == 0) || (FieldLen == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  OutBuf[0] = '\0';
  if (OutBufLen < 2) {
    return EFI_BUFFER_TOO_SMALL;
  }

  RawBuf = AllocateZeroPool (FieldLen);
  if (RawBuf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BoardReadLenovoOemOwnInfoRaw (Offset, FieldLen, RawBuf);
  if (EFI_ERROR (Status)) {
    FreePool (RawBuf);
    return Status;
  }

  {
    BOOLEAN AllZero = TRUE;
    BOOLEAN AllFf = TRUE;
    BOOLEAN AllBlank = TRUE;

    for (i = 0; i < FieldLen; i++) {
      UINT8 Byte = RawBuf[i];
      if (Byte != 0x00) {
        AllZero = FALSE;
      }
      if (Byte != 0xFF) {
        AllFf = FALSE;
      }
      if ((Byte != 0x00) && (Byte != 0xFF) &&
          (Byte != ' ') && (Byte != '\r') && (Byte != '\n')) {
        AllBlank = FALSE;
      }
    }

    if (AllZero || AllFf) {
      FreePool (RawBuf);
      return EFI_NOT_FOUND;
    }

    CopyLen = MIN (FieldLen, OutBufLen - 1);
    for (i = 0; i < CopyLen; i++) {
      UINT8 Byte = RawBuf[i];
      if ((Byte == '\0') || (Byte == 0xFF)) {
        break;
      }
      OutBuf[OutLen++] = (CHAR8)Byte;
    }
    OutBuf[OutLen] = '\0';

    while ((OutLen > 0) &&
           ((OutBuf[OutLen - 1] == ' ') ||
            (OutBuf[OutLen - 1] == '\r') ||
            (OutBuf[OutLen - 1] == '\n'))) {
      OutBuf[--OutLen] = '\0';
    }

    if (OutLen == 0) {
      FreePool (RawBuf);
      return AllBlank ? EFI_NOT_FOUND : EFI_COMPROMISED_DATA;
    }
  }

  for (i = 0; i < OutLen; i++) {
    UINT8 Byte = (UINT8)OutBuf[i];
    if ((Byte < 0x20) || (Byte > 0x7E)) {
      OutBuf[0] = '\0';
      FreePool (RawBuf);
      return EFI_COMPROMISED_DATA;
    }
  }

  FreePool (RawBuf);
  return EFI_SUCCESS;
}

EFI_STATUS
BoardReadLenovoGsn (CHAR8 *StrGsn, UINT32 Len)
{
  return ReadLenovoOemOwnInfoField (LENOVO_OEMOWNINFO_GSN_OFFSET,
                                    LENOVO_OEMOWNINFO_GSN_LEN,
                                    StrGsn,
                                    Len);
}

EFI_STATUS
BoardReadLenovoPsn (CHAR8 *StrPsn, UINT32 Len)
{
  return ReadLenovoOemOwnInfoField (LENOVO_OEMOWNINFO_PSN_OFFSET,
                                    LENOVO_OEMOWNINFO_PSN_LEN,
                                    StrPsn,
                                    Len);
}

EFI_STATUS
BoardReadLenovoBuildDisplayId (CHAR8 *StrBuildDisplayId, UINT32 Len)
{
  return ReadLenovoOemOwnInfoField (LENOVO_OEMOWNINFO_BUILD_DISPLAY_ID_OFFSET,
                                    LENOVO_OEMOWNINFO_BUILD_DISPLAY_ID_LEN,
                                    StrBuildDisplayId,
                                    Len);
}

EFI_STATUS
BoardReadLenovoModelName (CHAR8 *StrModelName, UINT32 Len)
{
  return ReadLenovoOemOwnInfoField (LENOVO_OEMOWNINFO_MODELNAME_OFFSET,
                                    LENOVO_OEMOWNINFO_MODELNAME_LEN,
                                    StrModelName,
                                    Len);
}

EFI_STATUS
BoardReadLenovoCountryCode (CHAR8 *StrCountryCode, UINT32 Len)
{
  return ReadLenovoOemOwnInfoField (LENOVO_OEMOWNINFO_COUNTRYCODE_OFFSET,
                                    LENOVO_OEMOWNINFO_COUNTRYCODE_LEN,
                                    StrCountryCode,
                                    Len);
}

EFI_STATUS
BoardReadLenovoWifiMac (CHAR8 *StrWifiMac, UINT32 Len)
{
  EFI_STATUS Status;
  UINT8 Raw[LENOVO_OEMOWNINFO_MAC_RAW_LEN];

  if ((StrWifiMac == NULL) || (Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  StrWifiMac[0] = '\0';
  if (Len < LENOVO_OEMOWNINFO_MAC_STR_LEN) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Status = BoardReadLenovoOemOwnInfoRaw (LENOVO_OEMOWNINFO_WIFIMAC_OFFSET,
                                         sizeof (Raw),
                                         Raw);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AsciiSPrint (StrWifiMac, Len, "%02x:%02x:%02x:%02x:%02x:%02x",
               Raw[0], Raw[1], Raw[2], Raw[3], Raw[4], Raw[5]);
  return EFI_SUCCESS;
}

EFI_STATUS
BoardReadLenovoBtMac (CHAR8 *StrBtMac, UINT32 Len)
{
  EFI_STATUS Status;
  UINT8 Raw[LENOVO_OEMOWNINFO_MAC_RAW_LEN];

  if ((StrBtMac == NULL) || (Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  StrBtMac[0] = '\0';
  if (Len < LENOVO_OEMOWNINFO_MAC_STR_LEN) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Status = BoardReadLenovoOemOwnInfoRaw (LENOVO_OEMOWNINFO_BTMAC_OFFSET,
                                         sizeof (Raw),
                                         Raw);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  AsciiSPrint (StrBtMac, Len, "%02x:%02x:%02x:%02x:%02x:%02x",
               Raw[5], Raw[4], Raw[3], Raw[2], Raw[1], Raw[0]);
  return EFI_SUCCESS;
}

STATIC EFI_GUID mQcomBoardIdProtocolGuid = {
    0xb1289d2a, 0x80f5, 0x4034, {0x88, 0xf0, 0x57, 0x6d, 0x1f, 0x7d, 0xd2, 0xb2}
};

typedef EFI_STATUS (EFIAPI *EFI_QCOM_BOARDID_GET_STRING) (OUT CHAR8 *Buf);

typedef struct {
  UINT64 Revision;
  EFI_QCOM_BOARDID_GET_STRING GetProjectStage;
  EFI_QCOM_BOARDID_GET_STRING GetProjectHwID;
  EFI_QCOM_BOARDID_GET_STRING GetProjectConfig;
} EFI_QCOM_BOARDID_PROTOCOL;

EFI_STATUS
BoardReadLenovoHwBoardId (CHAR8 *StrHwBoardId, UINT32 Len)
{
  EFI_STATUS Status;
  EFI_QCOM_BOARDID_PROTOCOL *BoardIdProtocol = NULL;
  CHAR8 TmpBuf[64];
  UINT32 OutLen;
  UINT32 i;

  if ((StrHwBoardId == NULL) || (Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  StrHwBoardId[0] = '\0';
  if (Len < 2) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Status = gBS->LocateProtocol (&mQcomBoardIdProtocolGuid, NULL,
                                (VOID **)&BoardIdProtocol);
  if (EFI_ERROR (Status) || (BoardIdProtocol == NULL) ||
      (BoardIdProtocol->GetProjectHwID == NULL)) {
    return EFI_NOT_FOUND;
  }

  ZeroMem (TmpBuf, sizeof (TmpBuf));
  Status = BoardIdProtocol->GetProjectHwID (TmpBuf);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  TmpBuf[sizeof (TmpBuf) - 1] = '\0';
  OutLen = (UINT32)AsciiStrLen (TmpBuf);
  while ((OutLen > 0) &&
         ((TmpBuf[OutLen - 1] == ' ') ||
          (TmpBuf[OutLen - 1] == '\r') ||
          (TmpBuf[OutLen - 1] == '\n'))) {
    TmpBuf[--OutLen] = '\0';
  }

  if (OutLen == 0) {
    return EFI_NOT_FOUND;
  }

  for (i = 0; i < OutLen; i++) {
    UINT8 Byte = (UINT8)TmpBuf[i];
    if ((Byte < 0x20) || (Byte > 0x7E)) {
      return EFI_NOT_FOUND;
    }
  }

  AsciiStrnCpyS (StrHwBoardId, Len, TmpBuf, Len - 1);
  return EFI_SUCCESS;
}

#define SHA256_ROTR(x, n) (((x) >> (n)) | ((x) << (32U - (n))))

STATIC VOID
Sha256Transform (UINT32 State[8], CONST UINT8 Block[64])
{
  STATIC CONST UINT32 K[64] = {
      0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U,
      0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
      0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U,
      0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
      0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
      0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
      0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U,
      0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
      0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U,
      0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
      0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U,
      0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
      0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U,
      0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
      0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
      0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U
  };
  UINT32 W[64];
  UINT32 a, b, c, d, e, f, g, h;
  UINT32 i;

  for (i = 0; i < 16; i++) {
    W[i] = ((UINT32)Block[i * 4] << 24) |
           ((UINT32)Block[i * 4 + 1] << 16) |
           ((UINT32)Block[i * 4 + 2] << 8) |
           ((UINT32)Block[i * 4 + 3]);
  }
  for (i = 16; i < 64; i++) {
    UINT32 s0 = SHA256_ROTR (W[i - 15], 7) ^ SHA256_ROTR (W[i - 15], 18) ^ (W[i - 15] >> 3);
    UINT32 s1 = SHA256_ROTR (W[i - 2], 17) ^ SHA256_ROTR (W[i - 2], 19) ^ (W[i - 2] >> 10);
    W[i] = W[i - 16] + s0 + W[i - 7] + s1;
  }

  a = State[0];
  b = State[1];
  c = State[2];
  d = State[3];
  e = State[4];
  f = State[5];
  g = State[6];
  h = State[7];

  for (i = 0; i < 64; i++) {
    UINT32 S1 = SHA256_ROTR (e, 6) ^ SHA256_ROTR (e, 11) ^ SHA256_ROTR (e, 25);
    UINT32 ch = (e & f) ^ ((~e) & g);
    UINT32 temp1 = h + S1 + ch + K[i] + W[i];
    UINT32 S0 = SHA256_ROTR (a, 2) ^ SHA256_ROTR (a, 13) ^ SHA256_ROTR (a, 22);
    UINT32 maj = (a & b) ^ (a & c) ^ (b & c);
    UINT32 temp2 = S0 + maj;

    h = g;
    g = f;
    f = e;
    e = d + temp1;
    d = c;
    c = b;
    b = a;
    a = temp1 + temp2;
  }

  State[0] += a;
  State[1] += b;
  State[2] += c;
  State[3] += d;
  State[4] += e;
  State[5] += f;
  State[6] += g;
  State[7] += h;
}

STATIC VOID
Sha256Compute (IN CONST UINT8 *Data, IN UINTN Len, OUT UINT8 Digest[32])
{
  UINT32 State[8] = {
      0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
      0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U
  };
  UINT8 Block[64];
  UINTN Offset = 0;
  UINTN Rem;
  UINT64 BitLen = (UINT64)Len * 8ULL;
  UINT32 i;

  while (Len - Offset >= 64) {
    Sha256Transform (State, Data + Offset);
    Offset += 64;
  }

  Rem = Len - Offset;
  ZeroMem (Block, sizeof (Block));
  if (Rem > 0) {
    CopyMem (Block, Data + Offset, Rem);
  }
  Block[Rem] = 0x80;

  if (Rem >= 56) {
    Sha256Transform (State, Block);
    ZeroMem (Block, sizeof (Block));
  }

  for (i = 0; i < 8; i++) {
    Block[56 + i] = (UINT8)((BitLen >> ((7 - i) * 8)) & 0xFF);
  }
  Sha256Transform (State, Block);

  for (i = 0; i < 8; i++) {
    Digest[i * 4]     = (UINT8)((State[i] >> 24) & 0xFF);
    Digest[i * 4 + 1] = (UINT8)((State[i] >> 16) & 0xFF);
    Digest[i * 4 + 2] = (UINT8)((State[i] >> 8) & 0xFF);
    Digest[i * 4 + 3] = (UINT8)(State[i] & 0xFF);
  }
}

EFI_STATUS
BoardReadLenovoUnlockSn (CHAR8 *StrUnlockSn1,
                         UINT32 Sn1Len,
                         CHAR8 *StrUnlockSn2,
                         UINT32 Sn2Len)
{
  STATIC CONST CHAR8 HexUpper[] = "0123456789ABCDEF";
  EFI_STATUS Status;
  EFI_CHIPINFO_PROTOCOL *pChipInfoProtocol = NULL;
  EFIChipInfoSerialNumType ChipSerial = 0;
  MEM_CARD_INFO CardInfoData;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo = NULL;
  HandleInfo HandleInfoList[HANDLE_MAX_INFO_LIST];
  UINT32 MaxHandles = ARRAY_SIZE (HandleInfoList);
  MemCardType Type;
  CHAR8 BoardSn[256];
  UINT32 PrefixLen;
  UINT32 CopyLen;
  UINT32 TotalLen;
  UINT8 Digest[32];
  UINT32 i;

  if ((StrUnlockSn1 == NULL) || (StrUnlockSn2 == NULL) ||
      (Sn1Len == 0) || (Sn2Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  StrUnlockSn1[0] = '\0';
  StrUnlockSn2[0] = '\0';
  if ((Sn1Len <= LENOVO_BL_UNLOCK_SN_HALF_LEN) ||
      (Sn2Len <= LENOVO_BL_UNLOCK_SN_HALF_LEN)) {
    return EFI_BUFFER_TOO_SMALL;
  }

  Status = gBS->LocateProtocol (&gEfiChipInfoProtocolGuid, NULL,
                                (VOID **)&pChipInfoProtocol);
  if (EFI_ERROR (Status) || (pChipInfoProtocol == NULL) ||
      (pChipInfoProtocol->GetSerialNumber == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  Status = pChipInfoProtocol->GetSerialNumber (pChipInfoProtocol, &ChipSerial);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  ZeroMem (BoardSn, sizeof (BoardSn));
  AsciiSPrint (BoardSn, sizeof (BoardSn), "%x-", ChipSerial);
  PrefixLen = (UINT32)AsciiStrLen (BoardSn);

  Type = CheckRootDeviceType ();
  if (Type == UNKNOWN) {
    return EFI_NOT_FOUND;
  }

  Status = GetDeviceHandleInfo (HandleInfoList, MaxHandles, Type);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->HandleProtocol (HandleInfoList[0].Handle,
                                &gEfiMemCardInfoProtocolGuid,
                                (VOID **)&CardInfo);
  if (EFI_ERROR (Status) || (CardInfo == NULL) ||
      (CardInfo->GetCardInfo == NULL)) {
    return EFI_ERROR (Status) ? Status : EFI_NOT_FOUND;
  }

  ZeroMem (&CardInfoData, sizeof (CardInfoData));
  Status = CardInfo->GetCardInfo (CardInfo, &CardInfoData);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  CopyLen = MIN ((UINT32)(sizeof (BoardSn) - 1U) - PrefixLen,
                 CardInfoData.serial_num_len);
  if (CopyLen > 0) {
    CopyMem (BoardSn + PrefixLen, CardInfoData.product_serial_num, CopyLen);
  }
  TotalLen = PrefixLen + CopyLen;

  Sha256Compute ((CONST UINT8 *)BoardSn, TotalLen, Digest);

  for (i = 0; i < 16; i++) {
    StrUnlockSn1[i * 2]     = HexUpper[(Digest[i] >> 4) & 0x0F];
    StrUnlockSn1[i * 2 + 1] = HexUpper[Digest[i] & 0x0F];
    StrUnlockSn2[i * 2]     = HexUpper[(Digest[i + 16] >> 4) & 0x0F];
    StrUnlockSn2[i * 2 + 1] = HexUpper[Digest[i + 16] & 0x0F];
  }
  StrUnlockSn1[LENOVO_BL_UNLOCK_SN_HALF_LEN] = '\0';
  StrUnlockSn2[LENOVO_BL_UNLOCK_SN_HALF_LEN] = '\0';

  return EFI_SUCCESS;
}

EFI_STATUS
BoardSerialNum (CHAR8 *StrSerialNum, UINT32 Len)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  MEM_CARD_INFO CardInfoData;
  EFI_MEM_CARDINFO_PROTOCOL *CardInfo = NULL;
  EFI_CHIPINFO_PROTOCOL *ChipInfo;
  UINT32 SerialNo;
  MemCardType Type = EMMC;

  if ((StrSerialNum == NULL) || (Len == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  Type = CheckRootDeviceType ();
  if ((Type == UNKNOWN) ||
        (Type == VBLK)) {
    Status = gBS->LocateProtocol (&gEfiChipInfoProtocolGuid, NULL,
                                  (VOID **)&ChipInfo);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error locating ChipInfoProtocol: %x\n", Status));
      return Status;
    }

    Status = ChipInfo->GetSerialNumber (ChipInfo, &SerialNo);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error getting serial number from ChipInfo: %x\n",
              Status));
      return Status;
    }

    AsciiSPrint (StrSerialNum, Len, "%x", SerialNo);
    ToLower (StrSerialNum);
    return Status;
  }

  Status = GetMemCardInfo ((VOID **)&CardInfo);
  if (Status != EFI_SUCCESS ||
     !CardInfo) {
    DEBUG ((EFI_D_ERROR, "Failed to get memory card info\n"));
    return Status;
  }

  if (CardInfo->GetCardInfo (CardInfo, &CardInfoData) == EFI_SUCCESS) {
    if (Type == UFS) {
      Status = gBS->CalculateCrc32 (CardInfoData.product_serial_num,
                                    CardInfoData.serial_num_len, &SerialNo);
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR,
                "Error calculating Crc of the unicode serial number: %x\n",
                Status));
        return Status;
      }
      AsciiSPrint (StrSerialNum, Len, "%x", SerialNo);
    } else {
      AsciiSPrint (StrSerialNum, Len, "%x",
                   *(UINT32 *)CardInfoData.product_serial_num);
    }

    /* adb is case sensitive, convert the serial number to lower case
     * to maintain uniformity across the system. */
    ToLower (StrSerialNum);
  }
  return Status;
}

/* Helper APIs for device tree selection */
UINT32 BoardPlatformRawChipId (VOID)
{
  return platform_board_info.RawChipId;
}

EFIChipInfoVersionType BoardPlatformChipVersion (VOID)
{
  return platform_board_info.ChipVersion;
}

EFIChipInfoFoundryIdType BoardPlatformFoundryId (VOID)
{
  return platform_board_info.FoundryId;
}

UINT32 BoardPlatformPackageId (VOID)
{
  return platform_board_info.PackageId;
}

CHAR8 *BoardPlatformChipBaseBand (VOID)
{
  return platform_board_info.ChipBaseBand;
}

EFI_PLATFORMINFO_PLATFORM_TYPE BoardPlatformType (VOID)
{
  return platform_board_info.PlatformInfo.platform;
}

UINT32 BoardPlatformVersion (VOID)
{
  return platform_board_info.PlatformInfo.version;
}

UINT32 BoardPlatformSubType (VOID)
{
  return platform_board_info.PlatformInfo.subtype;
}

UINT32 BoardOEMVariantId (VOID)
{
  return platform_board_info.PlatformInfo.OEMVariantID;
}

BOOLEAN BoardPlatformFusion (VOID)
{
  return platform_board_info.PlatformInfo.fusion;
}

UINT32 BoardTargetId (VOID)
{
  UINT32 Target;

  Target = (((platform_board_info.PlatformInfo.subtype & 0xff) << 24) |
            (((platform_board_info.PlatformInfo.version >> 16) & 0xff) << 16) |
            ((platform_board_info.PlatformInfo.version & 0xff) << 8) |
            (platform_board_info.PlatformInfo.platform & 0xff));

  return Target;
}

VOID
BoardHwPlatformName (CHAR8 *StrHwPlatform, UINT32 Len)
{
  EFI_STATUS Status;
  EFI_CHIPINFO_PROTOCOL *pChipInfoProtocol;
  UINT32 ChipIdValidLen = 4;

  if (StrHwPlatform == NULL) {
    DEBUG ((EFI_D_ERROR, "Error: HW Platform string is NULL\n"));
    return;
  }

  Status = gBS->LocateProtocol (&gEfiChipInfoProtocolGuid, NULL,
                                (VOID **)&pChipInfoProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG (
        (EFI_D_ERROR, "Locate Protocol failed for gEfiChipInfoProtocolGuid\n"));
    return;
  }

  Status = pChipInfoProtocol->GetChipIdString (
      pChipInfoProtocol, StrHwPlatform,
      EFICHIPINFO_MAX_ID_LENGTH > Len ? Len : EFICHIPINFO_MAX_ID_LENGTH);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to Get the ChipIdString\n"));
    return;
  }

  if (Len < ChipIdValidLen)
    StrHwPlatform[Len - 1] = '\0';
  else
    StrHwPlatform[ChipIdValidLen - 1] = '\0';
}

EFI_STATUS GetDdrSize (UINT64 *DdrSizeRet)
{
  EFI_STATUS Status;
  RamPartitionEntry *RamPartitions = NULL;
  UINT32 i = 0;
  STATIC UINT64 DdrSize;
  UINT32 NumPartitions = 0;

  if (DdrSizeRet == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (DdrSize) {
    *DdrSizeRet = DdrSize;
    return EFI_SUCCESS;
  }

  Status = ReadRamPartitions (&RamPartitions, &NumPartitions);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error returned from GetRamPartitions %r\n", Status));
    return Status;
  }

  *DdrSizeRet = 0;

  for (i = 0; i < NumPartitions; i++) {
    *DdrSizeRet += RamPartitions[i].AvailableLength;
  }

  DdrSize = *DdrSizeRet;

  return Status;
}

EFI_STATUS BoardDdrType (UINT32 *Type)
{
  EFI_STATUS Status;
  UINT64 DdrSize = 0;

  Status = GetDdrSize (&DdrSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error getting DDR size %r\n", Status));
    return Status;
  }

  DEBUG ((EFI_D_INFO, "Total DDR Size: 0x%016lx \n", DdrSize));

  *Type = 0;
  if (DdrSize <= DDR_128MB) {
    *Type = DDRTYPE_128MB;
  } else if (DdrSize <= DDR_256MB) {
    *Type = DDRTYPE_256MB;
  } else if (DdrSize <= DDR_512MB) {
    *Type = DDRTYPE_512MB;
  } else if (DdrSize <= DDR_1024MB) {
    *Type = DDRTYPE_1024MB;
  } else if (DdrSize <= DDR_2048MB) {
    *Type = DDRTYPE_2048MB;
  } else if (DdrSize <= DDR_3072MB) {
    *Type = DDRTYPE_3072MB;
  } else if (DdrSize <= DDR_4096MB) {
    *Type = DDRTYPE_4096MB;
  }

  return Status;
}

UINT32 BoardPlatformHlosSubType (VOID)
{
  return platform_board_info.HlosSubType;
}

VOID BoardSoftSku (EFI_SOFT_SKU_ID *SKUId)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_QTI_SOFT_SKU_PROTOCOL *pSoftSkuProtocol = NULL;
  EFI_SOFT_SKU_STATUS TAStatus;

  SKUId->eSoftSKUId = 0;
  Status = gBS->LocateProtocol (&gEfiSoftSkuProtocolGuid, NULL,
                                       (VOID **)&pSoftSkuProtocol);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
          "Locate EFI_SOFTSKU_Protocol failed, Status = (0x%x)\r\n", Status));
    return;
  }

  Status = pSoftSkuProtocol->SoftSKUQueryStatus (&TAStatus);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "SoftSKUQueryStatus failed, Status = (0x%x)\r\n", Status));
    SKUId->eSoftSKUId = 1;
    return;
  }

  if (TAStatus.eTALoadStatus == SOFT_SKU_STATUS_SUCCESS) {
    Status = pSoftSkuProtocol->SoftSKUQuerySKUId (SKUId);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "SoftSKUQuerySKUId failed, Status = (0x%x)\r\n", Status));
      SKUId->eSoftSKUId = 1;
    }

    DEBUG ((EFI_D_VERBOSE,
            "SkuId Query Success, SkuId:(0x%x)\r\n", SKUId->eSoftSKUId));
  }
}

UINT32 BoardSoftSkuId (VOID)
{
  return platform_board_info.SoftSkuId;
}
