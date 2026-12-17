/* Copyright (c) 2016-2018, 2021 The Linux Foundation. All rights reserved.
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
 * Changes from Qualcomm Technologies, Inc. are provided under the following license:
 * Copyright (c) Qualcomm Technologies, Inc. and/or its subsidiaries.
 * SPDX-License-Identifier: BSD-3-Clause-Clear
 *
 */

#include "AutoGen.h"
#include "LinuxLoaderLib.h"
#include "Board.h"
#include <FastbootLib/FastbootCmds.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/Recovery.h>
#include <Library/StackCanary.h>

#define GOLDEN_SNAPSHOT_MAGIC 0x575757

STATIC DeviceInfo DevInfo;
STATIC BOOLEAN FirstReadDevInfo = TRUE;
STATIC DEVICE_INFO_SOURCE DevInfoSource = DEVICE_INFO_SOURCE_UNKNOWN;

BOOLEAN IsSnapshotGolden (VOID)
{
  return (DevInfo.GoldenSnapshot == GOLDEN_SNAPSHOT_MAGIC) ? TRUE : FALSE;
}

BOOLEAN IsUnlocked (VOID)
{
  return DevInfo.is_unlocked;
}

BOOLEAN IsUnlockCritical (VOID)
{
  return DevInfo.is_unlock_critical;
}

BOOLEAN IsEnforcing (VOID)
{
  return DevInfo.verity_mode;
}

BOOLEAN IsChargingScreenEnable (VOID)
{
  return DevInfo.is_charger_screen_enabled;
}

VOID
GetDevInfo (DeviceInfo **DevInfoPtr)
{
  *DevInfoPtr = &DevInfo;
}
VOID
GetBootloaderVersion (CHAR8 *BootloaderVersion, UINT32 Len)
{
  if ((BootloaderVersion == NULL) || (Len == 0)) {
    return;
  }

  DevInfo.bootloader_version[MAX_VERSION_LEN - 1] = '\0';
  AsciiSPrint (BootloaderVersion, Len, "%a",
               (DevInfo.bootloader_version[0] != '\0') ? DevInfo.bootloader_version : "unknown");
}

VOID
GetRadioVersion (CHAR8 *RadioVersion, UINT32 Len)
{
  if ((RadioVersion == NULL) || (Len == 0)) {
    return;
  }

  DevInfo.radio_version[MAX_VERSION_LEN - 1] = '\0';
  AsciiSPrint (RadioVersion, Len, "%a",
               (DevInfo.radio_version[0] != '\0') ? DevInfo.radio_version : "unknown");
}

EFI_STATUS
EnableChargingScreen (BOOLEAN IsEnabled)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (IsChargingScreenEnable () != IsEnabled) {
    DevInfo.is_charger_screen_enabled = IsEnabled;
    Status = ReadWriteDeviceInfo (WRITE_CONFIG, &DevInfo, sizeof (DevInfo));
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error %a charger screen: %r\n",
              (IsEnabled ? "Enabling" : "Disabling"), Status));
      return Status;
    }
  }

  return Status;
}

EFI_STATUS
StoreAudioFrameWork (CONST CHAR8 *CmdLine, UINT32 CmdLineLen)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (CmdLineLen > ARRAY_SIZE (DevInfo.AudioFramework)) {
    DEBUG ((EFI_D_ERROR, "Audio framework is invalid, size too large!\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  gBS->SetMem (DevInfo.AudioFramework, sizeof (DevInfo.AudioFramework), 0);
  gBS->CopyMem (DevInfo.AudioFramework, (CHAR8 *) CmdLine, CmdLineLen);

  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to store audio framework: %r\n", Status));
    return Status;
  }
  return Status;
}

EFI_STATUS
ReadAudioFrameWork (CHAR8 **CmdLine, UINT32 *CmdLineLen)
{
  EFI_STATUS Status = EFI_SUCCESS;

  Status =
      ReadWriteDeviceInfo (READ_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to read audio framework: %r\n", Status));
    return Status;
  }

  *CmdLine = DevInfo.AudioFramework;
  *CmdLineLen = ARRAY_SIZE (DevInfo.AudioFramework);

  return Status;
}

EFI_STATUS
EnableEnforcingMode (BOOLEAN IsEnabled)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (IsEnforcing () != IsEnabled) {
    DevInfo.verity_mode = IsEnabled;
    Status = ReadWriteDeviceInfo (WRITE_CONFIG, &DevInfo, sizeof (DevInfo));
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "VBRwDeviceState Returned error: %r\n", Status));
      return Status;
    }
  }

  return Status;
}

STATIC EFI_STATUS
SetUnlockValue (BOOLEAN State)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (IsUnlocked () != State) {
    DevInfo.is_unlocked = State;
    Status = ReadWriteDeviceInfo (WRITE_CONFIG, &DevInfo, sizeof (DevInfo));
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable set the unlock value: %r\n", Status));
      return Status;
    }
  }

  return Status;
}

STATIC EFI_STATUS
SetUnlockCriticalValue (BOOLEAN State)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (IsUnlockCritical () != State) {
    DevInfo.is_unlock_critical = State;
    Status = ReadWriteDeviceInfo (WRITE_CONFIG, &DevInfo, sizeof (DevInfo));
    if (Status != EFI_SUCCESS) {
      DEBUG (
          (EFI_D_ERROR, "Unable set the unlock critical value: %r\n", Status));
      return Status;
    }
  }
  return Status;
}

EFI_STATUS
SetDeviceUnlockValue (UINT32 Type, BOOLEAN State)
{
  EFI_STATUS Status = EFI_SUCCESS;
  struct RecoveryMessage Msg;
  EFI_GUID Ptype = gEfiMiscPartitionGuid;
  MemCardType CardType = UNKNOWN;

  switch (Type) {
  case UNLOCK:
    Status = SetUnlockValue (State);
    break;
  case UNLOCK_CRITICAL:
    Status = SetUnlockCriticalValue (State);
    break;
  default:
    Status = EFI_UNSUPPORTED;
    break;
  }
  if (Status != EFI_SUCCESS)
    return Status;

  Status = ResetDeviceState ();
  if (Status != EFI_SUCCESS) {
    if (Type == UNLOCK)
      SetUnlockValue (!State);
    else if (Type == UNLOCK_CRITICAL)
      SetUnlockCriticalValue (!State);

    DEBUG ((EFI_D_ERROR, "Unable to set the Value: %r", Status));
    return Status;
  }

  gBS->SetMem ((VOID *)&Msg, sizeof (Msg), 0);
  Status = AsciiStrnCpyS (Msg.Recovery, sizeof (Msg.Recovery),
                          RECOVERY_WIPE_DATA, AsciiStrLen (RECOVERY_WIPE_DATA));
  if (Status == EFI_SUCCESS) {
    CardType = CheckRootDeviceType ();
    if (CardType == NAND) {
      Status = GetNandMiscPartiGuid (&Ptype);
      if (Status != EFI_SUCCESS) {
        return Status;
      }
    }

    Status = WriteToPartition (&Ptype, &Msg, sizeof (Msg));
  }

  return Status;
}

EFI_STATUS
UpdateDevInfo (CHAR16 *Pname, CHAR8 *ImgVersion)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (!StrCmp ((CONST CHAR16 *)Pname, (CONST CHAR16 *)L"bootloader")) {
    AsciiStrnCpyS (DevInfo.bootloader_version, MAX_VERSION_LEN, FixedPcdGetPtr(PcdABLProduct),
                   AsciiStrLen (FixedPcdGetPtr(PcdABLProduct)));
    AsciiStrnCatS (DevInfo.bootloader_version, MAX_VERSION_LEN, "-",
                   AsciiStrLen ("-"));
    AsciiStrnCatS (DevInfo.bootloader_version, MAX_VERSION_LEN, ImgVersion,
                   AsciiStrLen (ImgVersion));
  } else {
    AsciiStrnCpyS (DevInfo.radio_version, MAX_VERSION_LEN, FixedPcdGetPtr(PcdABLProduct),
                   AsciiStrLen (FixedPcdGetPtr(PcdABLProduct)));
    AsciiStrnCatS (DevInfo.radio_version, MAX_VERSION_LEN, "-",
                   AsciiStrLen ("-"));
    AsciiStrnCatS (DevInfo.radio_version, MAX_VERSION_LEN, ImgVersion,
                   AsciiStrLen (ImgVersion));
  }

  /*Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
  }*/
  return Status;
}


#ifdef AUTO_VIRT_ABL
STATIC EFI_STATUS
ResetDeviceStateAndRecovery (UINT32 Type, BOOLEAN State)
{
  EFI_STATUS Status = EFI_SUCCESS;
#ifndef AUTO_LVGVM_ABL
  struct RecoveryMessage Msg;
  EFI_GUID Ptype = gEfiMiscPartitionGuid;
#endif

  Status = ResetDeviceState ();
  if (Status != EFI_SUCCESS) {
    if (Type == UNLOCK) {
      SetUnlockValue (!State);
    } else if (Type == UNLOCK_CRITICAL) {
      SetUnlockCriticalValue (!State);
    }

    DEBUG ((EFI_D_ERROR, "Unable to set the Value: %r", Status));
    return Status;
  }

#ifndef AUTO_LVGVM_ABL
  gBS->SetMem ((VOID *)&Msg, sizeof (Msg), 0);
  Status = AsciiStrnCpyS (Msg.Recovery, sizeof (Msg.Recovery),
                          RECOVERY_WIPE_DATA, AsciiStrLen (RECOVERY_WIPE_DATA));
  if (Status == EFI_SUCCESS) {
    Status = WriteToPartition (&Ptype, &Msg, sizeof (Msg));
  }
#endif

  return Status;
}


STATIC EFI_STATUS
SetResetDeviceStateValue (BOOLEAN State)
{
  EFI_STATUS Status = EFI_SUCCESS;

  DEBUG ((EFI_D_VERBOSE, "SetResetDeviceStateValue\n"));
  DevInfo.IsResetDeviceState = State;
  Status = ReadWriteDeviceInfo (WRITE_CONFIG, &DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable set the IsResetDeviceState value: %r\n",
                         Status));
    return Status;
  }

  return Status;
}
#endif

STATIC EFI_STATUS
ReadDevInfoFromPartition (OUT DeviceInfo *OutDevInfo)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  PartiSelectFilter HandleFilter;
  HandleInfo HandleInfoList[1];
  UINT32 MaxHandles = ARRAY_SIZE (HandleInfoList);
  UINT32 BlkIOAttrib = 0;
  CHAR16 DevInfoLabel[] = L"devinfo";
  UINT32 BlockSize;
  UINTN AlignedSize;
  VOID *Buf = NULL;

  if (OutDevInfo == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  BlkIOAttrib = BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                BLK_IO_SEL_PARTITIONED_GPT |
                BLK_IO_SEL_MATCH_PARTITION_LABEL;

  gBS->SetMem (&HandleFilter, sizeof (HandleFilter), 0);
  HandleFilter.PartitionLabel = DevInfoLabel;

  Status = GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "devinfo GetBlkIOHandles failed: %r\n", Status));
    return Status;
  }

  if (MaxHandles == 0) {
    DEBUG ((EFI_D_ERROR, "devinfo partition not found\n"));
    return EFI_NOT_FOUND;
  }

  BlkIo = HandleInfoList[0].BlkIo;
  if ((BlkIo == NULL) || (BlkIo->Media == NULL) || (BlkIo->Media->BlockSize == 0)) {
    return EFI_DEVICE_ERROR;
  }

  BlockSize = BlkIo->Media->BlockSize;
  AlignedSize = ((sizeof (DeviceInfo) + BlockSize - 1) / BlockSize) * BlockSize;

  Buf = AllocateZeroPool (AlignedSize);
  if (Buf == NULL) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate buffer for devinfo partition\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, AlignedSize, Buf);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to read devinfo partition: %r\n", Status));
    FreePool (Buf);
    return Status;
  }

  if (CompareMem (Buf, DEVICE_MAGIC, DEVICE_MAGIC_SIZE) != 0) {
    DEBUG ((EFI_D_ERROR, "devinfo partition magic mismatch\n"));
    FreePool (Buf);
    return EFI_NOT_FOUND;
  }

  gBS->CopyMem (OutDevInfo, Buf, sizeof (DeviceInfo));
  FreePool (Buf);
  return EFI_SUCCESS;
}

EFI_STATUS DeviceInfoInit (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    gBS->SetMem (&DevInfo, sizeof (DevInfo), 0);
    Status =
        ReadWriteDeviceInfo (READ_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
    if (!EFI_ERROR (Status) &&
        (CompareMem (DevInfo.magic, DEVICE_MAGIC, DEVICE_MAGIC_SIZE) == 0)) {
      DevInfoSource = DEVICE_INFO_SOURCE_RPMB;
    } else {
      DEBUG ((EFI_D_ERROR,
              "Unable to Read Device Info via VBRwDeviceState (%r), trying devinfo\n",
              Status));
      gBS->SetMem (&DevInfo, sizeof (DevInfo), 0);
      Status = ReadDevInfoFromPartition (&DevInfo);
      if (!EFI_ERROR (Status)) {
        DevInfoSource = DEVICE_INFO_SOURCE_DEVINFO_PART;
      } else {
        DEBUG ((EFI_D_ERROR,
                "Unable to Read devinfo partition (%r), using read-only defaults\n",
                Status));
        gBS->SetMem (&DevInfo, sizeof (DevInfo), 0);
        gBS->CopyMem (DevInfo.magic, DEVICE_MAGIC, DEVICE_MAGIC_SIZE);
        DevInfo.is_unlocked = !IsSecureBootEnabled ();
        DevInfo.is_unlock_critical = DevInfo.is_unlocked;
        DevInfo.is_charger_screen_enabled = FALSE;
        DevInfo.verity_mode = TRUE;
        DevInfoSource = DEVICE_INFO_SOURCE_DEFAULTS;
        Status = EFI_SUCCESS;
      }
    }

    DevInfo.bootloader_version[MAX_VERSION_LEN - 1] = '\0';
    DevInfo.radio_version[MAX_VERSION_LEN - 1] = '\0';

#ifdef AUTO_VIRT_ABL
    if (DevInfo.IsResetDeviceState == TRUE) {
      DEBUG ((EFI_D_VERBOSE, "Call ResetDeviceStateAndRecovery\n"));
      if (DevInfo.Type == UNLOCK) {
        Status = ResetDeviceStateAndRecovery (UNLOCK, DevInfo.is_unlocked);
      } else if (DevInfo.Type == UNLOCK_CRITICAL) {
        Status = ResetDeviceStateAndRecovery (UNLOCK_CRITICAL,
                                             DevInfo.is_unlock_critical);
      }

      if (Status == EFI_SUCCESS) {
        Status = SetResetDeviceStateValue (FALSE);
      } else {
        DEBUG ((EFI_D_ERROR, "Unable to Reset Device State: %r\n", Status));
      }
    }
#endif
    FirstReadDevInfo = FALSE;
  }

  if (CompareMem (DevInfo.magic, DEVICE_MAGIC, DEVICE_MAGIC_SIZE)) {
    DEBUG ((EFI_D_ERROR, "Device Magic does not match\n"));
    gBS->SetMem (&DevInfo, sizeof (DevInfo), 0);
    gBS->CopyMem (DevInfo.magic, DEVICE_MAGIC, DEVICE_MAGIC_SIZE);
    DevInfo.user_public_key_length = 0;
    gBS->SetMem (DevInfo.rollback_index, sizeof (DevInfo.rollback_index), 0);
    gBS->SetMem (DevInfo.user_public_key, sizeof (DevInfo.user_public_key), 0);
#ifdef AUTO_VIRT_ABL
    DevInfo.IsResetDeviceState = FALSE;
#endif
    if (IsSecureBootEnabled ()) {
      DevInfo.is_unlocked = FALSE;
      DevInfo.is_unlock_critical = FALSE;
    } else {
      DevInfo.is_unlocked = TRUE;
      DevInfo.is_unlock_critical = TRUE;
    }
    DevInfo.is_charger_screen_enabled = FALSE;
    DevInfo.verity_mode = TRUE;
    DevInfoSource = DEVICE_INFO_SOURCE_DEFAULTS;
    /* Keep strictly read-only during init so RPMB/devinfo is never overwritten. */
  }

  return Status;
}

DEVICE_INFO_SOURCE
GetDeviceInfoSource (VOID)
{
  return DevInfoSource;
}

CONST CHAR8 *
GetDeviceInfoSourceString (VOID)
{
  switch (DevInfoSource) {
  case DEVICE_INFO_SOURCE_RPMB:
    return "rpmb";
  case DEVICE_INFO_SOURCE_DEVINFO_PART:
    return "devinfo-part";
  case DEVICE_INFO_SOURCE_DEFAULTS:
    return "defaults";
  default:
    return "unknown";
  }
}

EFI_STATUS
ReadOemRegionString (OUT CHAR8 *RegionBuf, IN UINT32 RegionBufLen)
{
  BOOLEAN Magic1Ok;
  BOOLEAN Magic2Ok;
  UINT32 MaxCopy;
  UINT32 OutLen = 0;
  UINT32 i;

  if ((RegionBuf == NULL) || (RegionBufLen < LENOVO_REGION_STR_LEN)) {
    if ((RegionBuf != NULL) && (RegionBufLen > 0)) {
      RegionBuf[0] = '\0';
    }
    return EFI_INVALID_PARAMETER;
  }

  RegionBuf[0] = '\0';

  if (FirstReadDevInfo || (DevInfoSource != DEVICE_INFO_SOURCE_RPMB)) {
    AsciiStrCpyS (RegionBuf, RegionBufLen, "unavailable");
    return EFI_NOT_READY;
  }

  Magic1Ok = (CompareMem (DevInfo.OemRegion.Magic1,
                          LENOVO_REGION_MAGIC1,
                          LENOVO_REGION_MAGIC_LEN) == 0);
  Magic2Ok = (CompareMem (DevInfo.OemRegion.Magic2,
                          LENOVO_REGION_MAGIC2,
                          LENOVO_REGION_MAGIC_LEN) == 0);

  if (!Magic1Ok && !Magic2Ok) {
    CONST UINT8 *Raw = (CONST UINT8 *)&DevInfo.OemRegion;
    BOOLEAN AllZero = TRUE;
    BOOLEAN AllFf = TRUE;

    for (i = 0; i < sizeof (DevInfo.OemRegion); i++) {
      if (Raw[i] != 0x00) {
        AllZero = FALSE;
      }
      if (Raw[i] != 0xFF) {
        AllFf = FALSE;
      }
    }

    if (AllZero || AllFf) {
      AsciiStrCpyS (RegionBuf, RegionBufLen, "unset");
      return EFI_NOT_FOUND;
    }

    AsciiStrCpyS (RegionBuf, RegionBufLen, "corrupt");
    return EFI_COMPROMISED_DATA;
  }

  if (!Magic1Ok || !Magic2Ok ||
      (DevInfo.OemRegion.Version >= LENOVO_REGION_MAX_VER)) {
    AsciiStrCpyS (RegionBuf, RegionBufLen, "corrupt");
    return EFI_COMPROMISED_DATA;
  }

  MaxCopy = MIN (LENOVO_REGION_STR_LEN, RegionBufLen - 1);
  for (i = 0; i < MaxCopy; i++) {
    CHAR8 Ch = DevInfo.OemRegion.Region[i];
    if (Ch == '\0') {
      break;
    }
    if ((Ch < ' ') || (Ch >= 0x7F)) {
      AsciiStrCpyS (RegionBuf, RegionBufLen, "corrupt");
      return EFI_COMPROMISED_DATA;
    }
    RegionBuf[OutLen++] = Ch;
  }

  while ((OutLen > 0) &&
         ((RegionBuf[OutLen - 1] == ' ') || (RegionBuf[OutLen - 1] == '\t'))) {
    OutLen--;
  }
  RegionBuf[OutLen] = '\0';

  if (OutLen != 3) {
    AsciiStrCpyS (RegionBuf, RegionBufLen, "corrupt");
    return EFI_COMPROMISED_DATA;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
WriteOemRegion (IN CONST CHAR8 *Region)
{
  EFI_STATUS Status;
  OemRegionInfo Backup;
  UINTN RegionLen;

  if (FirstReadDevInfo) {
    DEBUG ((EFI_D_ERROR, "WriteOemRegion DeviceInfo not initalized \n"));
    return EFI_NOT_STARTED;
  }

  if (Region == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  RegionLen = AsciiStrLen (Region);
  if ((RegionLen == 0) || (RegionLen > LENOVO_REGION_STR_LEN)) {
    return EFI_INVALID_PARAMETER;
  }

  if (DevInfoSource != DEVICE_INFO_SOURCE_RPMB) {
    DEBUG ((EFI_D_ERROR,
            "WriteOemRegion: RPMB DeviceInfo unavailable (source=%a)\n",
            GetDeviceInfoSourceString ()));
    return EFI_NOT_READY;
  }

  gBS->CopyMem (&Backup, &DevInfo.OemRegion, sizeof (Backup));

  gBS->SetMem (&DevInfo.OemRegion, sizeof (DevInfo.OemRegion), 0);
  gBS->CopyMem (DevInfo.OemRegion.Magic1, LENOVO_REGION_MAGIC1,
                LENOVO_REGION_MAGIC_LEN);
  DevInfo.OemRegion.Version = LENOVO_REGION_VERSION;
  AsciiStrnCpyS (DevInfo.OemRegion.Region, sizeof (DevInfo.OemRegion.Region),
                 Region, RegionLen);
  gBS->CopyMem (DevInfo.OemRegion.Magic2, LENOVO_REGION_MAGIC2,
                LENOVO_REGION_MAGIC_LEN);

  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (EFI_ERROR (Status)) {
    gBS->CopyMem (&DevInfo.OemRegion, &Backup, sizeof (Backup));
    DEBUG ((EFI_D_ERROR, "Unable to write RPMB region lock: %r\n", Status));
  }

  return Status;
}

EFI_STATUS
ClearAllRollbackIndices (VOID)
{
  EFI_STATUS Status;
  UINT64 Backup[MAX_VB_PARTITIONS];

  if (FirstReadDevInfo) {
    DEBUG ((EFI_D_ERROR, "ClearAllRollbackIndices DeviceInfo not initalized \n"));
    return EFI_NOT_STARTED;
  }

  if (DevInfoSource != DEVICE_INFO_SOURCE_RPMB) {
    DEBUG ((EFI_D_ERROR,
            "ClearAllRollbackIndices: RPMB DeviceInfo unavailable (source=%a)\n",
            GetDeviceInfoSourceString ()));
    return EFI_NOT_READY;
  }

  gBS->CopyMem (Backup, DevInfo.rollback_index, sizeof (Backup));
  gBS->SetMem (DevInfo.rollback_index, sizeof (DevInfo.rollback_index), 0);

  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (EFI_ERROR (Status)) {
    gBS->CopyMem (DevInfo.rollback_index, Backup, sizeof (Backup));
    DEBUG ((EFI_D_ERROR, "Unable to clear RPMB rollback indices: %r\n",
            Status));
  }

  return Status;
}

EFI_STATUS
ReadRollbackIndex (UINT32 Loc, UINT64 *RollbackIndex)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    Status = EFI_NOT_STARTED;
    DEBUG ((EFI_D_ERROR, "ReadRollbackIndex DeviceInfo not initalized \n"));
    return Status;
  }

  if (Loc >= ARRAY_SIZE (DevInfo.rollback_index)) {
    Status = EFI_INVALID_PARAMETER;
    DEBUG ((EFI_D_ERROR, "ReadRollbackIndex Loc out of range, "
                         "index: %d, array len: %d\n",
            Loc, ARRAY_SIZE (DevInfo.rollback_index)));
    return Status;
  }

  *RollbackIndex = DevInfo.rollback_index[Loc];
  return Status;
}

EFI_STATUS
WriteRollbackIndex (UINT32 Loc, UINT64 RollbackIndex)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    Status = EFI_NOT_STARTED;
    DEBUG ((EFI_D_ERROR, "WriteRollbackIndex DeviceInfo not initalized \n"));
    return Status;
  }

  if (Loc >= ARRAY_SIZE (DevInfo.rollback_index)) {
    Status = EFI_INVALID_PARAMETER;
    DEBUG ((EFI_D_ERROR, "WriteRollbackIndex Loc out of range, "
                         "index: %d, array len: %d\n",
            Loc, ARRAY_SIZE (DevInfo.rollback_index)));
    return Status;
  }

  DevInfo.rollback_index[Loc] = RollbackIndex;
  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
    return Status;
  }
  return Status;
}

EFI_STATUS
StoreUserKey (CHAR8 *UserKey, UINT32 UserKeySize)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    Status = EFI_NOT_STARTED;
    DEBUG ((EFI_D_ERROR, "StoreUserKey DeviceInfo not initalized \n"));
    return Status;
  }

  if (UserKeySize > ARRAY_SIZE (DevInfo.user_public_key)) {
    DEBUG ((EFI_D_ERROR, "StoreUserKey, UserKeySize too large!\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  gBS->CopyMem (DevInfo.user_public_key, UserKey, UserKeySize);
  DevInfo.user_public_key_length = UserKeySize;
  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
    return Status;
  }
  return Status;
}

EFI_STATUS EraseUserKey (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    Status = EFI_NOT_STARTED;
    DEBUG ((EFI_D_ERROR, "EraseUserKey DeviceInfo not initalized \n"));
    return Status;
  }

  gBS->SetMem (DevInfo.user_public_key, sizeof (DevInfo.user_public_key), 0);
  DevInfo.user_public_key_length = 0;
  Status =
      ReadWriteDeviceInfo (WRITE_CONFIG, (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
    return Status;
  }
  return Status;
}

EFI_STATUS
GetUserKey (CHAR8 **UserKey, UINT32 *UserKeySize)
{
  if (FirstReadDevInfo) {
    DEBUG ((EFI_D_ERROR, "GetUserKey DeviceInfo not initalized \n"));
    return EFI_NOT_STARTED;
  }

  *UserKey = DevInfo.user_public_key;
  *UserKeySize = DevInfo.user_public_key_length;
  return EFI_SUCCESS;
}


EFI_STATUS ReadPersistentValue (CONST UINT8 *Name, UINTN NameSize,
                                UINT8 *Value, UINTN *ValueSize)
{
   BOOLEAN  NameFound = FALSE;
   UINT32   i;

   if (FirstReadDevInfo) {
      DEBUG ((EFI_D_ERROR, "ReadPersistentValue DeviceInfo not initalized \n"));
      return EFI_NOT_STARTED;
   }

   if ( Name == NULL ||
        NameSize == 0 ||
        ValueSize == NULL  )
      return EFI_INVALID_PARAMETER;

   for ( i = 0; i < MAX_ENTRY_SIZE; ++i )
   {
      if ( DevInfo.persistent_value[i].in_use == 1 &&
          NameSize == DevInfo.persistent_value[i].name_size &&
          CompareMem ( Name, DevInfo.persistent_value[i].name, NameSize ) == 0 )
      {
         NameFound = TRUE;
         break;
      }
   }

   if ( NameFound == FALSE ) {
      return EFI_NOT_FOUND;
   }

   if ( DevInfo.persistent_value[i].value_size == 0 ) {
      return EFI_NOT_FOUND;
   }

   if ( *ValueSize < DevInfo.persistent_value[i].value_size )
   {
      *ValueSize =  DevInfo.persistent_value[i].value_size;
      return EFI_BUFFER_TOO_SMALL;
   }

   if ( Value == NULL ) {
      return EFI_INVALID_PARAMETER;
   }

   gBS->CopyMem ( Value,
                  DevInfo.persistent_value[i].value,
                  DevInfo.persistent_value[i].value_size);
   *ValueSize =  DevInfo.persistent_value[i].value_size;

   return EFI_SUCCESS;
}


EFI_STATUS WritePersistentValue (CONST UINT8 *Name, UINTN NameSize,
                                 CONST UINT8 *Value, UINTN ValueSize)
{
   EFI_STATUS Status = EFI_SUCCESS;
   BOOLEAN    NameFound = FALSE;
   BOOLEAN    SlotFound = FALSE;
   UINT32     NameFoundIndex = 0;
   UINT32     SlotFoundIndex = 0;
   UINT32     i;

   if (FirstReadDevInfo) {
      DEBUG ((EFI_D_ERROR, "ReadPersistentValue DeviceInfo not initalized \n"));
      return EFI_NOT_STARTED;
   }

   if ( Name == NULL ||
        NameSize == 0 ) {
      return EFI_INVALID_PARAMETER;
   }

   if ( NameSize > MAX_NAME_SIZE ) {
      return EFI_NOT_FOUND;
   }

   if ( ValueSize > MAX_VALUE_SIZE ) {
      return EFI_BAD_BUFFER_SIZE;
   }

   for ( i = 0; i < MAX_ENTRY_SIZE; ++i )
   {
      if ( DevInfo.persistent_value[i].in_use == 1 )
      {
          if ( NameSize == DevInfo.persistent_value[i].name_size &&
               CompareMem ( Name, DevInfo.persistent_value[i].name, NameSize )
               == 0 )
          {
             NameFound = TRUE;
             NameFoundIndex = i;
             break;
          }
       }
       else
       {
          if ( SlotFound == FALSE )
          {
             SlotFound = TRUE;
             SlotFoundIndex = i;
          }
       }
   }

   DEBUG ((EFI_D_ERROR, "NameFound %d NameIndex %d SlotFound %d SlotIndex %d\n",
           NameFound, NameFoundIndex, SlotFound, SlotFoundIndex ));

   if ( NameFound == TRUE )
   {
      if ( ValueSize == 0 )
      {
         gBS->SetMem ( &DevInfo.persistent_value[NameFoundIndex],
                       sizeof (persistent_value_type),
                       0 );
      }
      else
      {
         if ( Value == NULL ) {
            return EFI_INVALID_PARAMETER;
         }

         gBS->CopyMem ( (void *)DevInfo.persistent_value[NameFoundIndex].value,
                        (void *)Value,
                         ValueSize);
         DevInfo.persistent_value[NameFoundIndex].value_size =(UINT16)ValueSize;
      }
   }
   else if ( SlotFound == TRUE )
   {
      if ( Value == NULL ) {
         return EFI_INVALID_PARAMETER;
      }

      if ( ValueSize == 0 ) {
         return EFI_SUCCESS;
      }

      gBS->CopyMem ( (void *)DevInfo.persistent_value[SlotFoundIndex].name,
                     (void *)Name,
                      NameSize);
      DevInfo.persistent_value[SlotFoundIndex].name_size = NameSize;
      gBS->CopyMem ( (void *)DevInfo.persistent_value[SlotFoundIndex].value,
                     (void *)Value,
                     ValueSize);
      DevInfo.persistent_value[SlotFoundIndex].value_size = (UINT16)ValueSize;
      DevInfo.persistent_value[SlotFoundIndex].in_use = 1;
   }
   else
   {
      DEBUG ((EFI_D_ERROR, "No more slot available\n"));
      return EFI_INVALID_PARAMETER;
   }

   Status = ReadWriteDeviceInfo ( WRITE_CONFIG,
                                  (VOID *)&DevInfo,
                                  sizeof (DevInfo) );
   if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: 0x%x\n", Status));
   }

   return Status;
}

EFI_STATUS
SetSnapshotGolden (UINTN Val)
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (FirstReadDevInfo) {
    Status = EFI_NOT_STARTED;
    DEBUG ((EFI_D_ERROR, "Erase swap on restore DeviceInfo not initalized \n"));
    return Status;
  }

  DevInfo.GoldenSnapshot = Val;
  Status = ReadWriteDeviceInfo (WRITE_CONFIG,
                        (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
  }
  return Status;
}

/* Set FDR Flag and clear FRS secret from DevInfo*/
EFI_STATUS
SetFDRFlag (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;

  DevInfo.FdrFlag = 1;
  DevInfo.FrsSecLen = 0;
  gBS->SetMem (DevInfo.FrsSec, sizeof (DevInfo.FrsSec), 0);
  Status = ReadWriteDeviceInfo (WRITE_CONFIG,
                        (VOID *)&DevInfo, sizeof (DevInfo));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Write Device Info: %r\n", Status));
  }

  return Status;
}
