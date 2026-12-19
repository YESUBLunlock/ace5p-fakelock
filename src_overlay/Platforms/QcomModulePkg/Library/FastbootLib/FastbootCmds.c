/** @file

  Copyright (c) 2013-2014, ARM Ltd. All rights reserved.<BR>

  This program and the accompanying materials
  are licensed and made available under the terms and conditions of the BSD
License
  which accompanies this distribution.  The full text of the license may be
found at
  http://opensource.org/licenses/bsd-license.php

  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR IMPLIED.

**/

/*
 * Copyright (c) 2009, Google Inc.
 * All rights reserved.
 *
 * Copyright (c) 2015 - 2021, The Linux Foundation. All rights reserved.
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
 *   WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF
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

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DevicePathLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/ThreadStack.h>
#include <Library/UefiApplicationEntryPoint.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include "../BootLib/FastbootVersionInfo.h"
#ifndef PABL_FB_VERSION_NAME
#define PABL_FB_VERSION_NAME "v0.0.0-dev"
#endif
#ifndef PABL_FB_VERSION_CODE_STR
#define PABL_FB_VERSION_CODE_STR "0"
#endif
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UnlockMenu.h>
#include <Library/BootLinux.h>
#include <Uefi.h>

#include <Guid/EventGroup.h>

#include <Protocol/BlockIo.h>
#include <Protocol/DiskIo.h>
#include <Protocol/EFIUsbDevice.h>
#include <Protocol/EFIUbiFlasher.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextOut.h>
#include <Protocol/EFIDisplayUtils.h>

#include "AutoGen.h"
#include "BootImage.h"
#include "BootLinux.h"
#include "BootStats.h"
#include "FastbootCmds.h"
#include "FastbootMain.h"
#include <Library/FastbootMenu.h>
#include <Library/TrailingBoot.h>
#include "LinuxLoaderLib.h"
#include "MetaFormat.h"
#include "SparseFormat.h"
#include "Recovery.h"

STATIC struct GetVarPartitionInfo part_info[] = {
    {"system", "partition-size:", "partition-type:", "", "ext4"},
    {"userdata", "partition-size:", "partition-type:", "", "f2fs"},
    {"cache", "partition-size:", "partition-type:", "", "ext4"},
};

STATIC struct GetVarPartitionInfo PublishedPartInfo[MAX_NUM_PARTITIONS];

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
STATIC CONST CHAR16 *CriticalPartitions[] = {
    L"abl",     L"rpm",         L"tz",       L"sdi",       L"xbl",
    L"hyp",     L"pmic",        L"bootloader", L"devinfo",  L"partition",
    L"devcfg",  L"ddr",         L"frp",      L"cdt",       L"cmnlib",
    L"cmnlib64", L"keymaster",  L"mdtp",     L"aop",       L"multiimgoem",
    L"secdata", L"imagefv",     L"qupfw",    L"uefisecapp", L"shrm",
    L"cpucp",   L"storsec",     L"pvmfw",    L"persist",   L"oemowninfo",
    L"modemst", L"fsg",         L"mibib"};

STATIC BOOLEAN
IsCriticalPartition (CHAR16 *PartitionName);

STATIC CONST CHAR16 *VirtualAbCriticalPartitions[] = {
    L"misc",  L"metadata",  L"userdata"};

STATIC BOOLEAN
CheckVirtualAbCriticalPartition (CHAR16 *PartitionName);
#endif

#define FASTBOOT_RSP_BUF_SIZE 256

STATIC FASTBOOT_VAR *Varlist;
STATIC BOOLEAN Finished = FALSE;
STATIC CHAR8 StrSerialNum[MAX_RSP_SIZE];
STATIC CHAR8 StrRpmbRegion[MAX_RSP_SIZE];
STATIC CHAR8 RollbackIndexVar[MAX_VB_PARTITIONS][24];
STATIC CHAR8 RollbackIndexVal[MAX_VB_PARTITIONS][MAX_RSP_SIZE];
STATIC CHAR8 FullProduct[MAX_RSP_SIZE];
STATIC CHAR8 StrVariant[MAX_RSP_SIZE];
STATIC CHAR8 StrBatteryVoltage[MAX_RSP_SIZE];
STATIC CHAR8 StrBatterySocOk[MAX_RSP_SIZE];
STATIC CHAR8 ChargeScreenEnable[MAX_RSP_SIZE];
STATIC CHAR8 OffModeCharge[MAX_RSP_SIZE];
STATIC CHAR8 StrSocVersion[MAX_RSP_SIZE];
STATIC CHAR8 LogicalBlkSizeStr[MAX_RSP_SIZE];
STATIC CHAR8 EraseBlkSizeStr[MAX_RSP_SIZE];
STATIC CHAR8 MaxDownloadSizeStr[MAX_RSP_SIZE];
STATIC CHAR8 MaxFetchSizeStr[MAX_RSP_SIZE];
STATIC CHAR8 AllowRpmbOpsStr[MAX_RSP_SIZE] = "no";
STATIC CHAR8 AllowCriticalFlashStr[MAX_RSP_SIZE] = "no";
STATIC CHAR8 LogDisplayStr[MAX_RSP_SIZE] = "yes";
STATIC CHAR8 RecordEarlyKlogStr[8] = "no";
STATIC CHAR8 TrailingBootVarStr[MAX_RSP_SIZE] = "absent";
STATIC CHAR8 PrimaryBootOsVarStr[MAX_RSP_SIZE] = "fastboot";
STATIC CHAR8 OemRotStatusStr[32] = "unknown";
STATIC CHAR8 OemRotSourceStr[NO_AVB_ROT_SRC_MAX_LEN] = "none";
STATIC CHAR8 OemRotPkLenStr[16] = "0";
STATIC CHAR8 OemRotPkSha256Str[65] = "";
STATIC CHAR8 OemRotDigestSha256Str[65] = "";
STATIC CHAR8 OemRotOsVerStr[16] = "0x0";
STATIC CHAR8 OemRotSplStr[16] = "0x0";
STATIC CHAR8 OemRotFrsStr[64] = "unknown";
STATIC CHAR8 SnapshotMergeState[MAX_RSP_SIZE];

struct GetVarSlotInfo {
  CHAR8 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  CHAR8 SlotSuccessfulVar[SLOT_ATTR_SIZE];
  CHAR8 SlotUnbootableVar[SLOT_ATTR_SIZE];
  CHAR8 SlotRetryCountVar[SLOT_ATTR_SIZE];
  CHAR8 SlotSuccessfulVal[ATTR_RESP_SIZE];
  CHAR8 SlotUnbootableVal[ATTR_RESP_SIZE];
  CHAR8 SlotRetryCountVal[ATTR_RESP_SIZE];
};

STATIC struct GetVarSlotInfo *BootSlotInfo = NULL;
STATIC CHAR8 SlotSuffixArray[SLOT_SUFFIX_ARRAY_SIZE];
STATIC CHAR8 SlotCountVar[ATTR_RESP_SIZE];
STATIC CHAR8 CurrentSlotFB[MAX_SLOT_SUFFIX_SZ];

/*Note: This needs to be used only when Slot already has prefix "_" */
#define SKIP_FIRSTCHAR_IN_SLOT_SUFFIX(Slot)                                    \
  do {                                                                         \
    int i = 0;                                                                 \
    do {                                                                       \
      Slot[i] = Slot[i + 1];                                                   \
      i++;                                                                     \
    } while (i < MAX_SLOT_SUFFIX_SZ - 1);                                      \
  } while (0);

#define MAX_DISPLAY_PANEL_OVERRIDE 256
#define MAX_GPU_CONFIG_OVERRIDE 256

/*This variable is used to skip populating the FastbootVar
 * When PopulateMultiSlotInfo called while flashing each Lun
 */
STATIC BOOLEAN InitialPopulate = FALSE;
STATIC UINT32 SlotCount;
extern struct PartitionEntry PtnEntries[MAX_NUM_PARTITIONS];

STATIC ANDROID_FASTBOOT_STATE mState = ExpectCmdState;
/* When in ExpectDataState, the number of bytes of data to expect: */
STATIC UINT64 mNumDataBytes;
STATIC UINT64 mFlashNumDataBytes;
/* .. and the number of bytes so far received this data phase */
STATIC UINT64 mBytesReceivedSoFar;
/*  and the buffer to save data into */
STATIC UINT8 *mDataBuffer = NULL;
/*  and the offset for usb to save data into */
STATIC UINT8 *mFlashDataBuffer = NULL;
STATIC UINT8 *mUsbDataBuffer = NULL;

STATIC EFI_KERNEL_PROTOCOL  *KernIntf = NULL;
STATIC BOOLEAN IsMultiThreadSupported = FALSE;
STATIC BOOLEAN IsFlashComplete = TRUE;
STATIC LockHandle *LockDownload;
STATIC LockHandle *LockFlash;

STATIC EFI_STATUS FlashResult = EFI_SUCCESS;
#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
STATIC EFI_EVENT UsbTimerEvent;
#endif

STATIC UINT64 MaxDownLoadSize = 0;

STATIC INT32 Lun = NO_LUN;
STATIC BOOLEAN LunSet;

STATIC FASTBOOT_CMD *cmdlist;
STATIC UINT32 IsAllowUnlock;
STATIC BOOLEAN mAllowRpmbOperations = FALSE;

STATIC BOOLEAN
IsRpmbOperationAllowed (VOID)
{
  return mAllowRpmbOperations;
}

STATIC BOOLEAN mAllowCriticalFlash = FALSE;

STATIC BOOLEAN
IsCriticalFlashAllowed (VOID)
{
  return IsUnlockCritical () || mAllowCriticalFlash;
}

STATIC EFI_STATUS
GetPartitionSizeViaName (IN CHAR16 *PartName, OUT CHAR8 *PartSize);
STATIC EFI_STATUS
FastbootCommandSetup (VOID *Base, UINT64 Size);
STATIC VOID
AcceptCmd (IN UINT64 Size, IN CHAR8 *Data);
STATIC VOID
AcceptCmdHandler (IN EFI_EVENT Event, IN VOID *Context);
STATIC VOID
RefreshTrailingBootVars (VOID);
STATIC VOID
RefreshPostAblMiscVars (VOID);
STATIC BOOLEAN
ParseTrailingBootFlashTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  );
STATIC BOOLEAN
ParseFrontPablFlashTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  );
STATIC BOOLEAN
ParseBootRedirectTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  );
STATIC BOOLEAN
ParseRawBootTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  );

#define NAND_PAGES_PER_BLOCK 64

#define UBI_HEADER_MAGIC "UBI#"
#define UBI_NUM_IMAGES 1
typedef struct UbiHeader {
  CHAR8 HdrMagic[4];
} UbiHeader_t;

typedef struct {
  UINT64 Size;
  VOID *Data;
} CmdInfo;

typedef struct {
  CHAR16 PartitionName[MAX_GPT_NAME_SIZE];
  UINT32 PartitionSize;
  UINT8 *FlashDataBuffer;
  UINT64 FlashNumDataBytes;
} FlashInfo;

STATIC BOOLEAN FlashSplitNeeded;
STATIC BOOLEAN UsbTimerStarted;

BOOLEAN IsUsbTimerStarted (VOID) {
  return UsbTimerStarted;
}

BOOLEAN IsFlashSplitNeeded (VOID)
{
  if (IsUseMThreadParallel ()) {
    return FlashSplitNeeded;
  } else {
    return UsbTimerStarted;
  }
}

BOOLEAN FlashComplete (VOID)
{
  return IsFlashComplete;
}

#ifdef DISABLE_PARALLEL_DOWNLOAD_FLASH
BOOLEAN IsDisableParallelDownloadFlash (VOID)
{
  return TRUE;
}
#else
BOOLEAN IsDisableParallelDownloadFlash (VOID)
{
  return FALSE;
}
#endif

/* Clean up memory for the getvar and cmdlist variables
 * during exit.
 */
STATIC EFI_STATUS FastbootUnInit (VOID)
{
  FASTBOOT_VAR *Var;
  FASTBOOT_CMD *cmd;

  while (Varlist) {
    Var = Varlist;
    Varlist = Varlist->next;
    FreePool (Var);
  }

  while (cmdlist) {
    cmd = cmdlist;
    cmdlist = cmdlist->next;
    FreePool (cmd);
  }
  return EFI_SUCCESS;
}

/* Publish a variable readable by the built-in getvar command
 * These Variables must not be temporary, shallow copies are used.
 */
STATIC VOID
FastbootPublishVar (IN CONST CHAR8 *Name, IN CONST CHAR8 *Value)
{
  FASTBOOT_VAR *Var;
  Var = AllocateZeroPool (sizeof (*Var));
  if (Var) {
    Var->next = Varlist;
    Varlist = Var;
    Var->name = Name;
    Var->value = Value;
  } else {
    DEBUG ((EFI_D_VERBOSE,
            "Failed to publish a variable readable(%a): malloc error!\n",
            Name));
  }
}

/* Returns the Remaining amount of bytes expected
 * This lets us bypass ZLT issues
 */
UINTN GetXfrSize (VOID)
{
  UINTN BytesLeft = mNumDataBytes - mBytesReceivedSoFar;
  if ((mState == ExpectDataState) && (BytesLeft < USB_BUFFER_SIZE))
    return BytesLeft;

  return USB_BUFFER_SIZE;
}

/* Acknowlege to host, INFO, OKAY and FAILURE */
STATIC VOID
FastbootAck (IN CONST CHAR8 *code, CONST CHAR8 *Reason)
{
  if (Reason == NULL)
    Reason = "";

  AsciiSPrint (GetFastbootDeviceData ()->gTxBuffer, FASTBOOT_RSP_BUF_SIZE,
               "%a%a", code, Reason);
  GetFastbootDeviceData ()->UsbDeviceProtocol->Send (
      ENDPOINT_OUT, AsciiStrLen (GetFastbootDeviceData ()->gTxBuffer),
      GetFastbootDeviceData ()->gTxBuffer);
  DEBUG ((EFI_D_VERBOSE, "Sending %d:%a\n",
          AsciiStrLen (GetFastbootDeviceData ()->gTxBuffer),
          GetFastbootDeviceData ()->gTxBuffer));
}

VOID
FastbootFail (IN CONST CHAR8 *Reason)
{
  FastbootAck ("FAIL", Reason);
}

VOID
FastbootInfo (IN CONST CHAR8 *Info)
{
  FastbootAck ("INFO", Info);
}

VOID
FastbootOkay (IN CONST CHAR8 *info)
{
  FastbootAck ("OKAY", info);
}

VOID PartitionDump (VOID)
{
  EFI_STATUS Status;
  EFI_PARTITION_ENTRY *PartEntry;
  UINT16 i;
  UINT32 j;
  /* By default the LunStart and LunEnd would point to '0' and max value */
  UINT32 LunStart = 0;
  UINT32 LunEnd = GetMaxLuns ();

  /* If Lun is set in the Handle flash command then find the block io for that
   * lun */
  if (LunSet) {
    LunStart = Lun;
    LunEnd = Lun + 1;
  }
  for (i = LunStart; i < LunEnd; i++) {
    for (j = 0; j < Ptable[i].MaxHandles; j++) {
      Status =
          gBS->HandleProtocol (Ptable[i].HandleInfoList[j].Handle,
                               &gEfiPartitionRecordGuid, (VOID **)&PartEntry);
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_VERBOSE, "Error getting the partition record for Lun %d "
                               "and Handle: %d : %r\n",
                i, j, Status));
        continue;
      }
      DEBUG ((EFI_D_INFO, "Name:[%s] StartLba: %u EndLba:%u\n",
              PartEntry->PartitionName, PartEntry->StartingLBA,
              PartEntry->EndingLBA));
    }
  }
}

EFI_STATUS
PartitionGetInfo (IN CHAR16 *PartitionName,
                  OUT EFI_BLOCK_IO_PROTOCOL **BlockIo,
                  OUT EFI_HANDLE **Handle)
{
  EFI_STATUS Status;
  EFI_PARTITION_ENTRY *PartEntry;
  UINT16 i;
  UINT32 j;
  /* By default the LunStart and LunEnd would point to '0' and max value */
  UINT32 LunStart = 0;
  UINT32 LunEnd = GetMaxLuns ();

  /* If Lun is set in the Handle flash command then find the block io for that
   * lun */
  if (LunSet) {
    LunStart = Lun;
    LunEnd = Lun + 1;
  }
  for (i = LunStart; i < LunEnd; i++) {
    for (j = 0; j < Ptable[i].MaxHandles; j++) {
      Status =
          gBS->HandleProtocol (Ptable[i].HandleInfoList[j].Handle,
                               &gEfiPartitionRecordGuid, (VOID **)&PartEntry);
      if (EFI_ERROR (Status)) {
        continue;
      }
      if (!(StrCmp (PartitionName, PartEntry->PartitionName))) {
        *BlockIo = Ptable[i].HandleInfoList[j].BlkIo;
        *Handle = Ptable[i].HandleInfoList[j].Handle;
        return Status;
      }
    }
  }

  DEBUG ((EFI_D_ERROR, "Partition not found : %s\n", PartitionName));
  return EFI_NOT_FOUND;
}

STATIC VOID FastbootPublishSlotVars (VOID)
{
  UINT32 i;
  UINT32 j;
  CHAR8 *Suffix = NULL;
  UINT32 PartitionCount = 0;
  CHAR8 PartitionNameAscii[MAX_GPT_NAME_SIZE];
  UINT32 RetryCount = 0;
  BOOLEAN Set = FALSE;

  GetPartitionCount (&PartitionCount);
  /*Scan through partition entries, populate the attributes*/
  for (i = 0, j = 0; i < PartitionCount && j < SlotCount; i++) {
    UnicodeStrToAsciiStrS (PtnEntries[i].PartEntry.PartitionName,
                           PartitionNameAscii, MAX_GPT_NAME_SIZE);

    if (!(AsciiStrnCmp (PartitionNameAscii, "boot", AsciiStrLen ("boot")))) {
      Suffix = PartitionNameAscii + AsciiStrLen ("boot_");

      AsciiStrnCpyS (BootSlotInfo[j].SlotSuffix, MAX_SLOT_SUFFIX_SZ, Suffix,
                     AsciiStrLen (Suffix));
      AsciiStrnCpyS (BootSlotInfo[j].SlotSuccessfulVar, SLOT_ATTR_SIZE,
                     "slot-successful:", AsciiStrLen ("slot-successful:"));
      Set = PtnEntries[i].PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL
                ? TRUE
                : FALSE;
      AsciiStrnCpyS (BootSlotInfo[j].SlotSuccessfulVal, ATTR_RESP_SIZE,
                     Set ? "yes" : "no",
                     Set ? AsciiStrLen ("yes") : AsciiStrLen ("no"));
      AsciiStrnCatS (BootSlotInfo[j].SlotSuccessfulVar, SLOT_ATTR_SIZE, Suffix,
                     AsciiStrLen (Suffix));
      FastbootPublishVar (BootSlotInfo[j].SlotSuccessfulVar,
                          BootSlotInfo[j].SlotSuccessfulVal);

      AsciiStrnCpyS (BootSlotInfo[j].SlotUnbootableVar, SLOT_ATTR_SIZE,
                     "slot-unbootable:", AsciiStrLen ("slot-unbootable:"));
      Set = PtnEntries[i].PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL
                ? TRUE
                : FALSE;
      AsciiStrnCpyS (BootSlotInfo[j].SlotUnbootableVal, ATTR_RESP_SIZE,
                     Set ? "yes" : "no",
                     Set ? AsciiStrLen ("yes") : AsciiStrLen ("no"));
      AsciiStrnCatS (BootSlotInfo[j].SlotUnbootableVar, SLOT_ATTR_SIZE, Suffix,
                     AsciiStrLen (Suffix));
      FastbootPublishVar (BootSlotInfo[j].SlotUnbootableVar,
                          BootSlotInfo[j].SlotUnbootableVal);

      AsciiStrnCpyS (BootSlotInfo[j].SlotRetryCountVar, SLOT_ATTR_SIZE,
                     "slot-retry-count:", AsciiStrLen ("slot-retry-count:"));
      RetryCount =
          (PtnEntries[i].PartEntry.Attributes & PART_ATT_MAX_RETRY_COUNT_VAL) >>
          PART_ATT_MAX_RETRY_CNT_BIT;
      AsciiSPrint (BootSlotInfo[j].SlotRetryCountVal, ATTR_RESP_SIZE, "%llu",
                   RetryCount);
      AsciiStrnCatS (BootSlotInfo[j].SlotRetryCountVar, SLOT_ATTR_SIZE, Suffix,
                     AsciiStrLen (Suffix));
      FastbootPublishVar (BootSlotInfo[j].SlotRetryCountVar,
                          BootSlotInfo[j].SlotRetryCountVal);
      j++;
    }
  }
  FastbootPublishVar ("has-slot:boot", "yes");
  UnicodeStrToAsciiStrS (GetCurrentSlotSuffix ().Suffix, CurrentSlotFB, sizeof (CurrentSlotFB));

  /* Here CurrentSlotFB will only have value of "_a" or "_b".*/
  SKIP_FIRSTCHAR_IN_SLOT_SUFFIX (CurrentSlotFB);

  FastbootPublishVar ("current-slot", CurrentSlotFB);
  FastbootPublishVar ("has-slot:system",
                      PartitionHasMultiSlot ((CONST CHAR16 *)L"system") ? "yes"
                                                                        : "no");
  FastbootPublishVar ("has-slot:modem",
                      PartitionHasMultiSlot ((CONST CHAR16 *)L"modem") ? "yes"
                                                                       : "no");
  return;
}

/*Function to populate attribute fields
 *Note: It traverses through the partition entries structure,
 *populates has-slot, slot-successful,slot-unbootable and
 *slot-retry-count attributes of the boot slots.
 */
STATIC VOID PopulateMultislotMetadata (VOID)
{
  UINT32 i;
  UINT32 j;
  UINT32 PartitionCount = 0;
  CHAR8 *Suffix = NULL;
  CHAR8 PartitionNameAscii[MAX_GPT_NAME_SIZE];

  GetPartitionCount (&PartitionCount);
  if (!InitialPopulate) {
    /*Traverse through partition entries,count matching slots with boot */
    for (i = 0; i < PartitionCount; i++) {
      UnicodeStrToAsciiStrS (PtnEntries[i].PartEntry.PartitionName,
                             PartitionNameAscii, MAX_GPT_NAME_SIZE);
      if (!(AsciiStrnCmp (PartitionNameAscii, "boot", AsciiStrLen ("boot")))) {
        SlotCount++;
        Suffix = PartitionNameAscii + AsciiStrLen ("boot");
        if (!AsciiStrStr (SlotSuffixArray, Suffix)) {
          AsciiStrnCatS (SlotSuffixArray, sizeof (SlotSuffixArray), Suffix,
                         AsciiStrLen (Suffix));
          AsciiStrnCatS (SlotSuffixArray, sizeof (SlotSuffixArray), ",",
                         AsciiStrLen (","));
        }
      }
    }

    AsciiSPrint (SlotCountVar, sizeof (SlotCountVar), "%d", SlotCount);
    FastbootPublishVar ("slot-count", SlotCountVar);

    /*Allocate memory for available number of slots*/
    BootSlotInfo = AllocateZeroPool (
                         SlotCount * sizeof (struct GetVarSlotInfo));
    if (BootSlotInfo == NULL) {
      DEBUG ((EFI_D_ERROR, "Unable to allocate memory for BootSlotInfo\n"));
      return;
    }
    FastbootPublishSlotVars ();
    InitialPopulate = TRUE;
  } else {
    /*While updating gpt from fastboot dont need to populate all the variables
     * as above*/
    for (i = 0; i < SlotCount; i++) {
      AsciiStrnCpyS (BootSlotInfo[i].SlotSuccessfulVal,
                     sizeof (BootSlotInfo[i].SlotSuccessfulVal), "no",
                     AsciiStrLen ("no"));
      AsciiStrnCpyS (BootSlotInfo[i].SlotUnbootableVal,
                     sizeof (BootSlotInfo[i].SlotUnbootableVal), "no",
                     AsciiStrLen ("no"));
      AsciiSPrint (BootSlotInfo[i].SlotRetryCountVal,
                   sizeof (BootSlotInfo[j].SlotRetryCountVal), "%d",
                   MAX_RETRY_COUNT);
    }
  }
  return;
}

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
/* Helper function to write data to disk */
STATIC EFI_STATUS
WriteToDisk (IN EFI_BLOCK_IO_PROTOCOL *BlockIo,
             IN EFI_HANDLE *Handle,
             IN VOID *Image,
             IN UINT64 Size,
             IN UINT64 offset)
{
  return WriteBlockToPartitionNoFlush (BlockIo, Handle, offset, Size, Image);
}

STATIC BOOLEAN
GetPartitionHasSlot (CHAR16 *PartitionName,
                     UINT32 PnameMaxSize,
                     CHAR16 *SlotSuffix,
                     UINT32 SlotSuffixMaxSize)
{
  INT32 Index = INVALID_PTN;
  BOOLEAN HasSlot = FALSE;
  Slot CurrentSlot;

  Index = GetPartitionIndex (PartitionName);
  if (Index == INVALID_PTN) {
    CurrentSlot = GetCurrentSlotSuffix ();
    StrnCpyS (SlotSuffix, SlotSuffixMaxSize, CurrentSlot.Suffix,
              StrLen (CurrentSlot.Suffix));
    StrnCatS (PartitionName, PnameMaxSize, CurrentSlot.Suffix,
              StrLen (CurrentSlot.Suffix));
    HasSlot = TRUE;
  } else {
    /*Check for _a or _b slots, if available then copy to SlotSuffix Array*/
    if (StrStr (PartitionName, (CONST CHAR16 *)L"_a") ||
        StrStr (PartitionName, (CONST CHAR16 *)L"_b")) {
      StrnCpyS (SlotSuffix, SlotSuffixMaxSize,
                (PartitionName + (StrLen (PartitionName) - 2)), 2);
      HasSlot = TRUE;
    }
  }
  return HasSlot;
}

STATIC EFI_STATUS
HandleChunkTypeRaw (sparse_header_t *sparse_header,
        chunk_header_t *chunk_header,
        VOID **Image,
        SparseImgParam *SparseImgData)
{
  EFI_STATUS Status;

  if (sparse_header == NULL ||
      chunk_header == NULL ||
      *Image == NULL ||
      SparseImgData == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input Parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  if ((UINT64)chunk_header->total_sz !=
      ((UINT64)sparse_header->chunk_hdr_sz +
       SparseImgData->ChunkDataSz)) {
    DEBUG ((EFI_D_ERROR, "Bogus chunk size for chunk type Raw\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (CHECK_ADD64 ((UINT64)*Image, SparseImgData->ChunkDataSz)) {
    DEBUG ((EFI_D_ERROR,
            "Integer overflow while adding Image and chunk data sz\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (SparseImgData->ImageEnd < (UINT64)*Image +
      SparseImgData->ChunkDataSz) {
    DEBUG ((EFI_D_ERROR,
            "buffer overreads occured due to invalid sparse header\n"));
    return EFI_INVALID_PARAMETER;
  }

  /* Data is validated, now write to the disk */
  SparseImgData->WrittenBlockCount =
    SparseImgData->TotalBlocks * SparseImgData->BlockCountFactor;
  Status = WriteToDisk (SparseImgData->BlockIo, SparseImgData->Handle,
                        *Image,
                        SparseImgData->ChunkDataSz,
                        SparseImgData->WrittenBlockCount);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Flash Write Failure\n"));
    return Status;
  }

  if (SparseImgData->TotalBlocks >
       (MAX_UINT32 - chunk_header->chunk_sz)) {
    DEBUG ((EFI_D_ERROR, "Bogus size for RAW chunk Type\n"));
    return EFI_INVALID_PARAMETER;
  }

  SparseImgData->TotalBlocks += chunk_header->chunk_sz;
  *Image += SparseImgData->ChunkDataSz;

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
HandleChunkTypeFill (sparse_header_t *sparse_header,
        chunk_header_t *chunk_header,
        VOID **Image,
        SparseImgParam *SparseImgData)
{
  UINT32 *FillBuf = NULL;
  UINT32 FillVal;
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 MaxBatchBlocks;
  UINT32 BatchBlocks;
  UINT32 Remaining;
  UINT32 WordIdx;
  UINT32 WordsPerBatch;

  if (sparse_header == NULL ||
      chunk_header == NULL ||
      *Image == NULL ||
      SparseImgData == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input Parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (chunk_header->total_sz !=
     (sparse_header->chunk_hdr_sz + sizeof (UINT32))) {
    DEBUG ((EFI_D_ERROR, "Bogus chunk size for chunk type FILL\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (CHECK_ADD64 ((UINT64)*Image, sizeof (UINT32))) {
    DEBUG ((EFI_D_ERROR,
              "Integer overflow while adding Image and uint32\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (SparseImgData->ImageEnd < (UINT64)*Image + sizeof (UINT32)) {
    DEBUG ((EFI_D_ERROR,
            "Buffer overread occured due to invalid sparse header\n"));
    return EFI_INVALID_PARAMETER;
  }

  FillVal = *(UINT32 *)*Image;
  *Image = (CHAR8 *)*Image + sizeof (UINT32);

  MaxBatchBlocks = (1024U * 1024U) / sparse_header->blk_sz;
  if (MaxBatchBlocks == 0U) {
    MaxBatchBlocks = 1U;
  }
  BatchBlocks = MIN (chunk_header->chunk_sz, MaxBatchBlocks);
  if (BatchBlocks == 0U) {
    return EFI_SUCCESS;
  }

  FillBuf = AllocateZeroPool ((UINTN)BatchBlocks * (UINTN)sparse_header->blk_sz);
  if (!FillBuf && (BatchBlocks > 1U)) {
    BatchBlocks = 1U;
    FillBuf = AllocateZeroPool (sparse_header->blk_sz);
  }
  if (!FillBuf) {
    DEBUG ((EFI_D_ERROR, "Malloc failed for: CHUNK_TYPE_FILL\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  WordsPerBatch = ((UINTN)BatchBlocks * (UINTN)sparse_header->blk_sz) / sizeof (FillVal);
  for (WordIdx = 0; WordIdx < WordsPerBatch; WordIdx++) {
    FillBuf[WordIdx] = FillVal;
  }

  Remaining = chunk_header->chunk_sz;
  while (Remaining > 0U) {
    UINT32 WriteBlocks = MIN (Remaining, BatchBlocks);
    UINT64 WriteBytes = (UINT64)WriteBlocks * (UINT64)sparse_header->blk_sz;

    /* Make sure the data does not exceed the partition size */
    if ((UINT64)SparseImgData->TotalBlocks *
         (UINT64)sparse_header->blk_sz +
         WriteBytes >
         SparseImgData->PartitionSize) {
      DEBUG ((EFI_D_ERROR, "Chunk data size for fill type "
                            "exceeds partition size\n"));
      Status = EFI_VOLUME_FULL;
      goto out;
    }

    SparseImgData->WrittenBlockCount =
      SparseImgData->TotalBlocks *
        SparseImgData->BlockCountFactor;
    Status = WriteToDisk (SparseImgData->BlockIo,
                          SparseImgData->Handle,
                          (VOID *)FillBuf,
                          WriteBytes,
                          SparseImgData->WrittenBlockCount);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Flash write failure for FILL Chunk\n"));
      goto out;
    }

    SparseImgData->TotalBlocks += WriteBlocks;
    Remaining -= WriteBlocks;
  }

out:
  if (FillBuf) {
    FreePool (FillBuf);
    FillBuf = NULL;
  }
  return Status;
}

STATIC EFI_STATUS
ValidateChunkDataAndFlash (sparse_header_t *sparse_header,
             chunk_header_t *chunk_header,
             VOID **Image,
             SparseImgParam *SparseImgData)
{
  EFI_STATUS Status;

  if (sparse_header == NULL ||
      chunk_header == NULL ||
      *Image == NULL ||
      SparseImgData == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input Parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  switch (chunk_header->chunk_type) {
    case CHUNK_TYPE_RAW:
    Status = HandleChunkTypeRaw (sparse_header,
                                 chunk_header,
                                 Image,
                                 SparseImgData);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    break;

    case CHUNK_TYPE_FILL:
      Status = HandleChunkTypeFill (sparse_header,
                                    chunk_header,
                                    Image,
                                    SparseImgData);

      if (EFI_ERROR (Status)) {
        return Status;
      }

    break;

    case CHUNK_TYPE_DONT_CARE:
      if (SparseImgData->TotalBlocks >
           (MAX_UINT32 - chunk_header->chunk_sz)) {
        DEBUG ((EFI_D_ERROR, "bogus size for chunk DONT CARE type\n"));
        return EFI_INVALID_PARAMETER;
      }
      SparseImgData->TotalBlocks += chunk_header->chunk_sz;
    break;

    case CHUNK_TYPE_CRC:
      if (chunk_header->total_sz != sparse_header->chunk_hdr_sz) {
        DEBUG ((EFI_D_ERROR, "Bogus chunk size for chunk type CRC\n"));
        return EFI_INVALID_PARAMETER;
      }

      if (SparseImgData->TotalBlocks >
           (MAX_UINT32 - chunk_header->chunk_sz)) {
        DEBUG ((EFI_D_ERROR, "Bogus size for chunk type CRC\n"));
        return EFI_INVALID_PARAMETER;
      }

      SparseImgData->TotalBlocks += chunk_header->chunk_sz;


      if (CHECK_ADD64 ((UINT64)*Image, SparseImgData->ChunkDataSz)) {
        DEBUG ((EFI_D_ERROR,
                "Integer overflow while adding Image and chunk data sz\n"));
        return EFI_INVALID_PARAMETER;
      }

      *Image += (UINT32)SparseImgData->ChunkDataSz;
      if (SparseImgData->ImageEnd < (UINT64)*Image) {
        DEBUG ((EFI_D_ERROR, "buffer overreads occured due to "
                              "invalid sparse header\n"));
        return EFI_INVALID_PARAMETER;
      }
    break;

    default:
      DEBUG ((EFI_D_ERROR, "Unknown chunk type: %x\n",
             chunk_header->chunk_type));
      return EFI_INVALID_PARAMETER;
  }
  return EFI_SUCCESS;
}

/* Handle Sparse Image Flashing */
STATIC
EFI_STATUS
HandleSparseImgFlash (IN CHAR16 *PartitionName,
                      IN UINT32 PartitionMaxSize,
                      IN VOID *Image,
                      IN UINT64 sz)
{
  sparse_header_t *sparse_header;
  chunk_header_t *chunk_header;
  EFI_STATUS Status;

  SparseImgParam SparseImgData = {0};

  if (CHECK_ADD64 ((UINT64)Image, sz)) {
    DEBUG ((EFI_D_ERROR, "Integer overflow while adding Image and sz\n"));
    return EFI_INVALID_PARAMETER;
  }

  SparseImgData.ImageEnd = (UINT64)Image + sz;
  /* Caller to ensure that the partition is present in the Partition Table*/
  Status = PartitionGetInfo (PartitionName,
                             &(SparseImgData.BlockIo),
                             &(SparseImgData.Handle));

  if (Status != EFI_SUCCESS)
    return Status;
  if (!SparseImgData.BlockIo) {
    DEBUG ((EFI_D_ERROR, "BlockIo for %a is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }
  if (!SparseImgData.Handle) {
    DEBUG ((EFI_D_ERROR, "EFI handle for %a is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }
  // Check image will fit on device
  SparseImgData.PartitionSize = GetPartitionSize (SparseImgData.BlockIo);
  if (!SparseImgData.PartitionSize) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if (sz < sizeof (sparse_header_t)) {
    DEBUG ((EFI_D_ERROR, "Input image is invalid\n"));
    return EFI_INVALID_PARAMETER;
  }

  sparse_header = (sparse_header_t *)Image;
  if (((UINT64)sparse_header->total_blks * (UINT64)sparse_header->blk_sz) >
      SparseImgData.PartitionSize) {
    DEBUG ((EFI_D_ERROR, "Image is too large for the partition\n"));
    return EFI_VOLUME_FULL;
  }

  Image += sizeof (sparse_header_t);

  if (sparse_header->file_hdr_sz != sizeof (sparse_header_t)) {
    DEBUG ((EFI_D_ERROR, "Sparse header size mismatch\n"));
    return EFI_BAD_BUFFER_SIZE;
  }

  if (!sparse_header->blk_sz) {
    DEBUG ((EFI_D_ERROR, "Invalid block size in the sparse header\n"));
    return EFI_INVALID_PARAMETER;
  }

  if ((sparse_header->blk_sz) % (SparseImgData.BlockIo->Media->BlockSize)) {
    DEBUG ((EFI_D_ERROR, "Unsupported sparse block size %x\n",
            sparse_header->blk_sz));
    return EFI_INVALID_PARAMETER;
  }

  SparseImgData.BlockCountFactor = (sparse_header->blk_sz) /
                                   (SparseImgData.BlockIo->Media->BlockSize);

  DEBUG ((EFI_D_VERBOSE, "=== Sparse Image Header ===\n"));
  DEBUG ((EFI_D_VERBOSE, "magic: 0x%x\n", sparse_header->magic));
  DEBUG (
      (EFI_D_VERBOSE, "major_version: 0x%x\n", sparse_header->major_version));
  DEBUG (
      (EFI_D_VERBOSE, "minor_version: 0x%x\n", sparse_header->minor_version));
  DEBUG ((EFI_D_VERBOSE, "file_hdr_sz: %d\n", sparse_header->file_hdr_sz));
  DEBUG ((EFI_D_VERBOSE, "chunk_hdr_sz: %d\n", sparse_header->chunk_hdr_sz));
  DEBUG ((EFI_D_VERBOSE, "blk_sz: %d\n", sparse_header->blk_sz));
  DEBUG ((EFI_D_VERBOSE, "total_blks: %d\n", sparse_header->total_blks));
  DEBUG ((EFI_D_VERBOSE, "total_chunks: %d\n", sparse_header->total_chunks));

  /* Start processing the chunks */
  for (SparseImgData.Chunk = 0;
       SparseImgData.Chunk < sparse_header->total_chunks;
       SparseImgData.Chunk++) {

    if (((UINT64)SparseImgData.TotalBlocks * (UINT64)sparse_header->blk_sz) >=
        SparseImgData.PartitionSize) {
      DEBUG ((EFI_D_ERROR, "Size of image is too large for the partition\n"));
      return EFI_VOLUME_FULL;
    }

    /* Read and skip over chunk header */
    chunk_header = (chunk_header_t *)Image;

    if (CHECK_ADD64 ((UINT64)Image, sizeof (chunk_header_t))) {
      DEBUG ((EFI_D_ERROR,
              "Integer overflow while adding Image and chunk header\n"));
      return EFI_INVALID_PARAMETER;
    }
    Image += sizeof (chunk_header_t);

    if (SparseImgData.ImageEnd < (UINT64)Image) {
      DEBUG ((EFI_D_ERROR,
              "buffer overreads occured due to invalid sparse header\n"));
      return EFI_BAD_BUFFER_SIZE;
    }

    DEBUG ((EFI_D_VERBOSE, "=== Chunk Header ===\n"));
    DEBUG ((EFI_D_VERBOSE, "chunk_type: 0x%x\n", chunk_header->chunk_type));
    DEBUG ((EFI_D_VERBOSE, "chunk_data_sz: 0x%x\n", chunk_header->chunk_sz));
    DEBUG ((EFI_D_VERBOSE, "total_size: 0x%x\n", chunk_header->total_sz));

    if (sparse_header->chunk_hdr_sz != sizeof (chunk_header_t)) {
      DEBUG ((EFI_D_ERROR, "chunk header size mismatch\n"));
      return EFI_INVALID_PARAMETER;
    }

    SparseImgData.ChunkDataSz = (UINT64)sparse_header->blk_sz *
                                 chunk_header->chunk_sz;
    /* Make sure that chunk size calculate from sparse image does not exceed the
     * partition size
     */
    if ((UINT64)SparseImgData.TotalBlocks *
        (UINT64)sparse_header->blk_sz +
        SparseImgData.ChunkDataSz >
        SparseImgData.PartitionSize) {
      DEBUG ((EFI_D_ERROR, "Chunk data size exceeds partition size\n"));
      return EFI_VOLUME_FULL;
    }

    Status = ValidateChunkDataAndFlash (sparse_header,
                                        chunk_header,
                                        &Image,
                                        &SparseImgData);

    if (EFI_ERROR (Status)) {
      return Status;
    }
  }

  DEBUG ((EFI_D_INFO, "Wrote %d blocks, expected to write %d blocks\n",
            SparseImgData.TotalBlocks, sparse_header->total_blks));

  if (SparseImgData.TotalBlocks != sparse_header->total_blks) {
    DEBUG ((EFI_D_ERROR, "Sparse Image Write Failure\n"));
    Status = EFI_VOLUME_CORRUPTED;
  } else if (((SparseImgData.BlockIo)->FlushBlocks (SparseImgData.BlockIo))
               != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Sparse Image Flush Failure\n"));
    Status = EFI_DEVICE_ERROR;
  }
  return Status;
}

STATIC VOID
FastbootUpdateAttr (CONST CHAR16 *SlotSuffix)
{
  struct PartitionEntry *Ptn_Entries_Ptr = NULL;
  UINT32 j;
  INT32 Index;
  CHAR16 PartName[MAX_GPT_NAME_SIZE];
  CHAR8 SlotSuffixAscii[MAX_SLOT_SUFFIX_SZ];
  UnicodeStrToAsciiStrS (SlotSuffix, SlotSuffixAscii, sizeof (SlotSuffixAscii));

  StrnCpyS (PartName, StrLen ((CONST CHAR16 *)L"boot") + 1,
            (CONST CHAR16 *)L"boot", StrLen ((CONST CHAR16 *)L"boot"));
  StrnCatS (PartName, MAX_GPT_NAME_SIZE - 1, SlotSuffix, StrLen (SlotSuffix));

  Index = GetPartitionIndex (PartName);
  if (Index == INVALID_PTN) {
    DEBUG ((EFI_D_ERROR, "Error boot partition for slot: %s not found\n",
            SlotSuffix));
    return;
  }
  Ptn_Entries_Ptr = &PtnEntries[Index];
  Ptn_Entries_Ptr->PartEntry.Attributes &=
      (~PART_ATT_SUCCESSFUL_VAL & ~PART_ATT_UNBOOTABLE_VAL);
  Ptn_Entries_Ptr->PartEntry.Attributes |=
      (PART_ATT_PRIORITY_VAL | PART_ATT_MAX_RETRY_COUNT_VAL);

  UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
  for (j = 0; j < SlotCount; j++) {
    if (AsciiStrStr (SlotSuffixAscii, BootSlotInfo[j].SlotSuffix)) {
      AsciiStrnCpyS (BootSlotInfo[j].SlotSuccessfulVal,
                     sizeof (BootSlotInfo[j].SlotSuccessfulVal), "no",
                     AsciiStrLen ("no"));
      AsciiStrnCpyS (BootSlotInfo[j].SlotUnbootableVal,
                     sizeof (BootSlotInfo[j].SlotUnbootableVal), "no",
                     AsciiStrLen ("no"));
      AsciiSPrint (BootSlotInfo[j].SlotRetryCountVal,
                   sizeof (BootSlotInfo[j].SlotRetryCountVal), "%d",
                   MAX_RETRY_COUNT);
    }
  }
}

#ifdef NAND_UBI_VOLUME_FLASHING_ENABLED
/* UBI Volume flashing */
STATIC
EFI_STATUS
HandleUbiVolFlash (
  IN CHAR16  *VolumeName,
  IN UINT32 VolumeMaxSize,
  IN VOID   *Image,
  IN UINT64   Size)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 UbiPageSize;
  UINT32 UbiBlockSize;
  EFI_UBI_FLASHER_PROTOCOL *Ubi;
  UBI_FLASHER_HANDLE UbiFlasherHandle;
  CHAR8 VolumeNameAscii[MAX_GPT_NAME_SIZE] = {'\0'};

  Status = gBS->LocateProtocol (&gEfiUbiFlasherProtocolGuid,
                                NULL,
                                (VOID **) &Ubi);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "UBI Volume flashing not supported\n"));
    return Status;
  }

  UnicodeStrToAsciiStrS (VolumeName, VolumeNameAscii, MAX_GPT_NAME_SIZE);
  Status = Ubi->UbiFlasherOpen (VolumeNameAscii,
                                &UbiFlasherHandle,
                                &UbiPageSize,
                                &UbiBlockSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to open UBI volume\n"));
    return Status;
  }

  /* Note: sparse image is not supported for ubi volume flashing */
  Status = Ubi->UbiFlasherWrite (UbiFlasherHandle, 1, Image, Size);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to write UBI volume\n"));
  }

  Status = Ubi->UbiFlasherClose (UbiFlasherHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to close UBI volume\n"));
    return Status;
  }

  return Status;
}
#endif

/* Raw Image flashing */
STATIC
EFI_STATUS
HandleRawImgFlash (IN CHAR16 *PartitionName,
                   IN UINT32 PartitionMaxSize,
                   IN VOID *Image,
                   IN UINT64 Size)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  UINT64 PartitionSize;
  EFI_HANDLE *Handle = NULL;
  CHAR16 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  BOOLEAN MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
  BOOLEAN HasSlot = FALSE;
#ifdef NAND_UBI_VOLUME_FLASHING_ENABLED
  CHAR16 OrigPartitionName[MAX_GPT_NAME_SIZE];

  /* The MultiSlot logic may not be applicable for all volumes, thus we need
   * to retain the original partition name for volume flashing.
  */
  StrnCpyS (OrigPartitionName, PartitionMaxSize,
                PartitionName, PartitionMaxSize);
#endif
  /* For multislot boot the partition may not support a/b slots.
   * Look for default partition, if it does not exist then try for a/b
   */
  if (MultiSlotBoot)
    HasSlot = GetPartitionHasSlot (PartitionName, PartitionMaxSize, SlotSuffix,
                                   MAX_SLOT_SUFFIX_SZ);

  Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
  if (Status != EFI_SUCCESS) {
#ifdef NAND_UBI_VOLUME_FLASHING_ENABLED
    DEBUG ((EFI_D_ERROR, "[%s] Partition Not Found - trying volume\n",
            OrigPartitionName));
    Status = HandleUbiVolFlash (OrigPartitionName,
            ARRAY_SIZE (OrigPartitionName), Image, Size);
#endif
    return Status;
  }
  if (!BlockIo) {
    DEBUG ((EFI_D_ERROR, "BlockIo for %a is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }
  if (!Handle) {
    DEBUG ((EFI_D_ERROR, "EFI handle for %a is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }

  /* Check image will fit on device */
  PartitionSize = GetPartitionSize (BlockIo);
  if (PartitionSize < Size ||
      !PartitionSize) {
    DEBUG ((EFI_D_ERROR, "Partition not big enough.\n"));
    DEBUG ((EFI_D_ERROR, "Partition Size:\t%d\nImage Size:\t%d\n",
            PartitionSize, Size));

    return EFI_VOLUME_FULL;
  }

  Status = WriteBlockToPartition (BlockIo, Handle, 0, Size, Image);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Writing Block to partition Failure\n"));
  }

  if (MultiSlotBoot && HasSlot &&
      !(StrnCmp (PartitionName, (CONST CHAR16 *)L"boot",
                 StrLen ((CONST CHAR16 *)L"boot"))))
    FastbootUpdateAttr (SlotSuffix);

  return Status;
}

/* UBI Image flashing */
STATIC
EFI_STATUS
HandleUbiImgFlash (
  IN CHAR16  *PartitionName,
  IN UINT32 PartitionMaxSize,
  IN VOID   *Image,
  IN UINT64   Size)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  UINT32 UbiPageSize;
  UINT32 UbiBlockSize;
  EFI_UBI_FLASHER_PROTOCOL *Ubi;
  UBI_FLASHER_HANDLE UbiFlasherHandle;
  EFI_HANDLE *Handle = NULL;
  CHAR16 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  BOOLEAN MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
  BOOLEAN HasSlot = FALSE;
  CHAR8 PartitionNameAscii[MAX_GPT_NAME_SIZE] = {'\0'};
  UINT64 PartitionSize = 0;

  /* For multislot boot the partition may not support a/b slots.
   * Look for default partition, if it does not exist then try for a/b
   */
  if (MultiSlotBoot) {
    HasSlot =  GetPartitionHasSlot (PartitionName,
                                    PartitionMaxSize,
                                    SlotSuffix,
                                    MAX_SLOT_SUFFIX_SZ);
    DEBUG ((EFI_D_VERBOSE, "Partition has slot=%d\n", HasSlot));
  }

  Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Unable to get Parition Info\n"));
    return Status;
  }

  /* Check if Image fits into partition */
  PartitionSize = GetPartitionSize (BlockIo);
  if (Size > PartitionSize ||
    !PartitionSize) {
    DEBUG ((EFI_D_ERROR, "Input Size is invalid\n"));
    return EFI_INVALID_PARAMETER;
  }

  Status = gBS->LocateProtocol (&gEfiUbiFlasherProtocolGuid,
                                NULL,
                                (VOID **) &Ubi);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "UBI Image flashing not supported.\n"));
    return Status;
  }

  UnicodeStrToAsciiStrS (PartitionName, PartitionNameAscii, MAX_GPT_NAME_SIZE);
  Status = Ubi->UbiFlasherOpen (PartitionNameAscii,
                                &UbiFlasherHandle,
                                &UbiPageSize,
                                &UbiBlockSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Unable to open UBI Protocol.\n"));
    return Status;
  }

  /* UBI_NUM_IMAGES can replace with number of sparse images being flashed. */
  Status = Ubi->UbiFlasherWrite (UbiFlasherHandle, UBI_NUM_IMAGES, Image, Size);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Unable to open UBI Protocol.\n"));
    return Status;
  }

  Status = Ubi->UbiFlasherClose (UbiFlasherHandle);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Unable to close UBI Protocol.\n"));
    return Status;
  }

  return Status;
}

/* Meta Image flashing */
STATIC
EFI_STATUS
HandleMetaImgFlash (IN CHAR16 *PartitionName,
                    IN UINT32 PartitionMaxSize,
                    IN VOID *Image,
                    IN UINT64 Size)
{
  UINT32 i;
  UINT32 images;
  EFI_STATUS Status = EFI_DEVICE_ERROR;
  img_header_entry_t *img_header_entry;
  meta_header_t *meta_header;
  CHAR16 PartitionNameFromMeta[MAX_GPT_NAME_SIZE];
  UINT64 ImageEnd = 0;
  BOOLEAN PnameTerminated = FALSE;
  UINT32 j;

  if (Size < sizeof (meta_header_t)) {
    DEBUG ((EFI_D_ERROR,
            "Error: The size is smaller than the image header size\n"));
    return EFI_INVALID_PARAMETER;
  }

  meta_header = (meta_header_t *)Image;
  img_header_entry = (img_header_entry_t *)(Image + sizeof (meta_header_t));
  images = meta_header->img_hdr_sz / sizeof (img_header_entry_t);
  if (images > MAX_IMAGES_IN_METAIMG) {
    DEBUG (
        (EFI_D_ERROR,
         "Error: Number of images(%u)in meta_image are greater than expected\n",
         images));
    return EFI_INVALID_PARAMETER;
  }

  if (Size <= (sizeof (meta_header_t) + meta_header->img_hdr_sz)) {
    DEBUG (
        (EFI_D_ERROR,
         "Error: The size is smaller than image header size + entry size\n"));
    return EFI_INVALID_PARAMETER;
  }

  if (CHECK_ADD64 ((UINT64)Image, Size)) {
    DEBUG ((EFI_D_ERROR, "Integer overflow detected in %d, %a\n", __LINE__,
            __FUNCTION__));
    return EFI_BAD_BUFFER_SIZE;
  }
  ImageEnd = (UINT64)Image + Size;

  for (i = 0; i < images; i++) {
    PnameTerminated = FALSE;

    if (!img_header_entry[i].ptn_name[0] ||
        img_header_entry[i].start_offset == 0 || img_header_entry[i].size == 0)
      break;

    if (CHECK_ADD64 ((UINT64)Image, img_header_entry[i].start_offset)) {
      DEBUG ((EFI_D_ERROR, "Integer overflow detected in %d, %a\n", __LINE__,
              __FUNCTION__));
      return EFI_BAD_BUFFER_SIZE;
    }
    if (CHECK_ADD64 ((UINT64) (Image + img_header_entry[i].start_offset),
                     img_header_entry[i].size)) {
      DEBUG ((EFI_D_ERROR, "Integer overflow detected in %d, %a\n", __LINE__,
              __FUNCTION__));
      return EFI_BAD_BUFFER_SIZE;
    }
    if (ImageEnd < ((UINT64)Image + img_header_entry[i].start_offset +
                    img_header_entry[i].size)) {
      DEBUG ((EFI_D_ERROR, "Image size mismatch\n"));
      return EFI_INVALID_PARAMETER;
    }

    for (j = 0; j < MAX_GPT_NAME_SIZE; j++) {
      if (!(img_header_entry[i].ptn_name[j])) {
        PnameTerminated = TRUE;
        break;
      }
    }
    if (!PnameTerminated) {
      DEBUG ((EFI_D_ERROR, "ptn_name string not terminated properly\n"));
      return EFI_INVALID_PARAMETER;
    }
    AsciiStrToUnicodeStrS (img_header_entry[i].ptn_name, PartitionNameFromMeta, MAX_GPT_NAME_SIZE);

    if (!IsCriticalFlashAllowed () &&
        IsCriticalPartition (PartitionNameFromMeta)) {
      FastbootFail ("Flashing is not allowed for Critical Partitions\n");
      return EFI_INVALID_PARAMETER;
    }

    Status = HandleRawImgFlash (
        PartitionNameFromMeta, ARRAY_SIZE (PartitionNameFromMeta),
        (void *)Image + img_header_entry[i].start_offset,
        img_header_entry[i].size);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Meta Image Write Failure\n"));
      return Status;
    }
  }

  Status = UpdateDevInfo (PartitionName, meta_header->img_version);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to Update DevInfo\n"));
  }
  return Status;
}

/* Erase partition */
STATIC EFI_STATUS
FastbootErasePartition (IN CHAR16 *PartitionName)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;

  Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
  if (Status != EFI_SUCCESS)
    return Status;
  if (!BlockIo) {
    DEBUG ((EFI_D_ERROR, "BlockIo for %s is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }
  if (!Handle) {
    DEBUG ((EFI_D_ERROR, "EFI handle for %s is corrupted\n", PartitionName));
    return EFI_VOLUME_CORRUPTED;
  }

  Status = ErasePartition (BlockIo, Handle);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Partition Erase failed: %r\n", Status));
    return Status;
  }

  if (!(StrCmp (L"userdata", PartitionName))) {
    EFI_STATUS ResetStatus = ResetDeviceState ();
    if (EFI_ERROR (ResetStatus)) {
      DEBUG ((EFI_D_WARN,
              "ResetDeviceState non-fatal on userdata erase: %r\n",
              ResetStatus));
    }
  }

  return EFI_SUCCESS;
}

INT32 __attribute__ ( (no_sanitize ("safe-stack")))
SparseImgFlashThread (VOID* Arg)
{
  Thread* CurrentThread = KernIntf->Thread->GetCurrentThread ();
  FlashInfo* ThreadFlashInfo = (FlashInfo*) Arg;

  if (!ThreadFlashInfo || !ThreadFlashInfo->FlashDataBuffer) {
    return 0;
  }

  KernIntf->Lock->AcquireLock (LockFlash);
  IsFlashComplete = FALSE;
  FlashSplitNeeded = TRUE;

  HandleSparseImgFlash (ThreadFlashInfo->PartitionName,
          ThreadFlashInfo->PartitionSize,
          ThreadFlashInfo->FlashDataBuffer,
          ThreadFlashInfo->FlashNumDataBytes);

  FlashSplitNeeded = FALSE;
  IsFlashComplete = TRUE;
  KernIntf->Lock->ReleaseLock (LockFlash);

  ThreadStackNodeRemove (CurrentThread);

  FreePool (ThreadFlashInfo);
  ThreadFlashInfo = NULL;

  KernIntf->Thread->ThreadExit (0);

  return 0;
}

EFI_STATUS CreateSparseImgFlashThread (IN FlashInfo* ThreadFlashInfo)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Thread* SparseImgFlashTD = NULL;

  SparseImgFlashTD = KernIntf->Thread->ThreadCreate ("SparseImgFlashThread",
      SparseImgFlashThread, (VOID*)ThreadFlashInfo, UEFI_THREAD_PRIORITY,
      DEFAULT_STACK_SIZE);

  if (SparseImgFlashTD == NULL) {
    return EFI_NOT_READY;
  }

  AllocateUnSafeStackPtr (SparseImgFlashTD);

  Status = KernIntf->Thread->ThreadResume (SparseImgFlashTD);
  return Status;
}

#endif

/* Handle Download Command */
STATIC VOID
CmdDownload (IN CONST CHAR8 *arg, IN VOID *data, IN UINT32 sz)
{
  CHAR8 Response[13];
  CHAR8 *NumBytesString = (CHAR8 *)arg;

  /* Argument is 8-character ASCII string hex representation of number of
   * bytes that will be sent in the data phase.Response is "DATA" + that same
   * 8-character string.
   */

  if (AsciiStrLen (NumBytesString) > ASCII_HEX_STRING_MAX_LENGTH ) {
    DEBUG ((EFI_D_ERROR, "ERROR: Invalid argument size\n"));
    FastbootFail (" Invalid argument size");
    return;
  }

  // Parse out number of data bytes to expect
  mNumDataBytes = AsciiStrHexToUint64 (NumBytesString);
  if (mNumDataBytes == 0) {
    DEBUG (
        (EFI_D_ERROR, "ERROR: Fail to get the number of bytes to download.\n"));
    FastbootFail ("Failed to get the number of bytes to download");
    return;
  }

  if (mNumDataBytes > MaxDownLoadSize) {
    DEBUG ((EFI_D_ERROR,
            "ERROR: Data size (%d) is more than max download size (%d)\n",
            mNumDataBytes, MaxDownLoadSize));
    FastbootFail ("Requested download size is more than max allowed\n");
    return;
  }

  AsciiSPrint (Response, sizeof (Response), "DATA%08x", (UINT32)mNumDataBytes);

  gBS->CopyMem (GetFastbootDeviceData ()->gTxBuffer, Response, 12);

  if (IsUseMThreadParallel ()) {
    KernIntf->Lock->AcquireLock (LockDownload);
  }

  mState = ExpectDataState;
  mBytesReceivedSoFar = 0;
  GetFastbootDeviceData ()->UsbDeviceProtocol->Send (
      ENDPOINT_OUT, 12, GetFastbootDeviceData ()->gTxBuffer);
  DEBUG ((EFI_D_VERBOSE, "CmdDownload: Send 12 %a\n", Response));
}

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
/*  Function needed for event notification callback */
STATIC VOID
BlockIoCallback (IN EFI_EVENT Event, IN VOID *Context)
{
}

#ifdef ENABLE_USB_TIMER_PARALLEL_SPARSE
STATIC VOID
UsbTimerHandler (IN EFI_EVENT Event, IN VOID *Context)
{
  HandleUsbEvents ();
  if (FastbootFatal ())
    DEBUG ((EFI_D_ERROR, "Continue detected, Exiting App...\n"));
}

STATIC EFI_STATUS
HandleUsbEventsInTimer ()
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (UsbTimerEvent)
    return Status;

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                             UsbTimerHandler, NULL, &UsbTimerEvent);

  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (UsbTimerEvent, TimerPeriodic, 100000);
  }

  return Status;
}
#endif

STATIC VOID StopUsbTimer (VOID)
{
  if (UsbTimerEvent) {
    gBS->SetTimer (UsbTimerEvent, TimerCancel, 0);
    gBS->CloseEvent (UsbTimerEvent);
    UsbTimerEvent = NULL;
  }

  UsbTimerStarted = FALSE;
}
#else
STATIC VOID StopUsbTimer (VOID)
{
  return;
}
#endif

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
STATIC BOOLEAN
NamePropertyMatches (CHAR8 *Name)
{

  return (BOOLEAN) (
      !AsciiStrnCmp (Name, "has-slot", AsciiStrLen ("has-slot")) ||
      !AsciiStrnCmp (Name, "current-slot", AsciiStrLen ("current-slot")) ||
      !AsciiStrnCmp (Name, "slot-retry-count",
                     AsciiStrLen ("slot-retry-count")) ||
      !AsciiStrnCmp (Name, "slot-unbootable",
                     AsciiStrLen ("slot-unbootable")) ||
      !AsciiStrnCmp (Name, "slot-successful",
                     AsciiStrLen ("slot-successful")) ||
      !AsciiStrnCmp (Name, "slot-suffixes", AsciiStrLen ("slot-suffixes")) ||
      !AsciiStrnCmp (Name, "partition-type:system",
                     AsciiStrLen ("partition-type:system")) ||
      !AsciiStrnCmp (Name, "partition-size:system",
                     AsciiStrLen ("partition-size:system")));
}

STATIC VOID ClearFastbootVarsofAB (VOID)
{
  FASTBOOT_VAR *CurrentList = NULL;
  FASTBOOT_VAR *PrevList = NULL;
  FASTBOOT_VAR *NextList = NULL;

  for (CurrentList = Varlist; CurrentList != NULL; CurrentList = NextList) {
    NextList = CurrentList->next;
    if (!NamePropertyMatches ((CHAR8 *)CurrentList->name)) {
      PrevList = CurrentList;
      continue;
    }

    if (!PrevList)
      Varlist = CurrentList->next;
    else
      PrevList->next = CurrentList->next;

    FreePool (CurrentList);
    CurrentList = NULL;
  }
}

VOID
IsBootPtnUpdated (INT32 Lun, BOOLEAN *BootPtnUpdated)
{
  EFI_STATUS Status;
  EFI_PARTITION_ENTRY *PartEntry;
  UINT32 j;

  *BootPtnUpdated = FALSE;
  if (Lun == NO_LUN)
    Lun = 0;

  for (j = 0; j < Ptable[Lun].MaxHandles; j++) {
    Status =
        gBS->HandleProtocol (Ptable[Lun].HandleInfoList[j].Handle,
                             &gEfiPartitionRecordGuid, (VOID **)&PartEntry);

    if (EFI_ERROR (Status)) {
      DEBUG ((
          EFI_D_VERBOSE,
          "Error getting the partition record for Lun %d and Handle: %d : %r\n",
          Lun, j, Status));
      continue;
    }

    if (!StrnCmp (PartEntry->PartitionName, L"boot", StrLen (L"boot"))) {
      DEBUG ((EFI_D_VERBOSE, "Boot Partition is updated\n"));
      *BootPtnUpdated = TRUE;
      return;
    }
  }
}

STATIC BOOLEAN
IsCriticalPartition (CHAR16 *PartitionName)
{
  UINT32 i = 0;

  if (PartitionName == NULL)
    return FALSE;

  for (i = 0; i < ARRAY_SIZE (CriticalPartitions); i++) {
    if (!StrnCmp (PartitionName, CriticalPartitions[i],
                  StrLen (CriticalPartitions[i])))
      return TRUE;
  }

  return FALSE;
}

STATIC BOOLEAN
CheckVirtualAbCriticalPartition (CHAR16 *PartitionName)
{
  VirtualAbMergeStatus SnapshotMergeStatus;
  UINT32 Iter = 0;

  SnapshotMergeStatus = GetSnapshotMergeStatus ();
  if ((SnapshotMergeStatus == MERGING ||
      SnapshotMergeStatus == SNAPSHOTTED)) {
    for (Iter = 0; Iter < ARRAY_SIZE (VirtualAbCriticalPartitions); Iter++) {
      if (!StrnCmp (PartitionName, VirtualAbCriticalPartitions[Iter],
                  StrLen (VirtualAbCriticalPartitions[Iter])))
        return TRUE;
    }
  }

  return FALSE;
}

STATIC VOID ExchangeFlashAndUsbDataBuf (VOID)
{
  VOID *mTmpbuff;

  if (IsUseMThreadParallel ()) {
    KernIntf->Lock->AcquireLock (LockDownload);
    KernIntf->Lock->AcquireLock (LockFlash);
  }

  mTmpbuff = mUsbDataBuffer;
  mUsbDataBuffer = mFlashDataBuffer;
  mFlashDataBuffer = mTmpbuff;
  mFlashNumDataBytes = mNumDataBytes;

  if (IsUseMThreadParallel ()) {
    KernIntf->Lock->ReleaseLock (LockFlash);
    KernIntf->Lock->ReleaseLock (LockDownload);
  }
}

STATIC EFI_STATUS
ReenumeratePartTable (VOID)
{
  EFI_STATUS Status;
  LunSet = FALSE;
  EFI_EVENT gBlockIoRefreshEvt;
  BOOLEAN MultiSlotBoot = FALSE;
  BOOLEAN BootPtnUpdated = FALSE;

  Status =
    gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, BlockIoCallback,
                        NULL, &gBlockIoRefreshGuid, &gBlockIoRefreshEvt);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Creating event for Block Io refresh:%x\n",
            Status));
    return Status;
  }

  Status = gBS->SignalEvent (gBlockIoRefreshEvt);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Signalling event for Block Io refresh:%x\n",
            Status));
    return Status;
  }
  Status = EnumeratePartitions ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Enumeration of partitions failed\n"));
    return Status;
  }
  UpdatePartitionEntries ();

  IsBootPtnUpdated (Lun, &BootPtnUpdated);
  if (BootPtnUpdated) {
    /*Check for multislot boot support*/
    MultiSlotBoot = PartitionHasMultiSlot (L"boot");
    if (MultiSlotBoot) {
      UpdatePartitionAttributes (PARTITION_ALL);
      FindPtnActiveSlot ();
      PopulateMultislotMetadata ();
      DEBUG ((EFI_D_VERBOSE, "Multi Slot boot is supported\n"));
    } else {
      DEBUG ((EFI_D_VERBOSE, "Multi Slot boot is not supported\n"));
      if (BootSlotInfo == NULL) {
        DEBUG ((EFI_D_VERBOSE, "No change in Ptable\n"));
      } else {
        DEBUG ((EFI_D_VERBOSE, "Nullifying A/B info\n"));
        ClearFastbootVarsofAB ();
        FreePool (BootSlotInfo);
        BootSlotInfo = NULL;
        gBS->SetMem ((VOID *)SlotSuffixArray, SLOT_SUFFIX_ARRAY_SIZE, 0);
        InitialPopulate = FALSE;
      }
    }
  }

  DEBUG ((EFI_D_INFO, "*************** New partition Table Dump Start "
                      "*******************\n"));
  PartitionDump ();
  DEBUG ((EFI_D_INFO, "*************** New partition Table Dump End   "
                      "*******************\n"));
  return Status;
}


STATIC VOID
WaitForTransferComplete (VOID);

STATIC VOID
FastbootGptInfoCallback (IN CONST CHAR8 *Info)
{
  if ((Info != NULL) && (Info[0] != '\0')) {
    FastbootInfo (Info);
    WaitForTransferComplete ();
  }
}

STATIC BOOLEAN
IsDualSlotAbTarget (IN CONST CHAR16 *PartitionName,
                    OUT CHAR16 *SlotAName,
                    IN UINT32 SlotAMaxLen,
                    OUT CHAR16 *SlotBName,
                    IN UINT32 SlotBMaxLen)
{
  UINTN Len;
  CHAR16 BaseName[MAX_GPT_NAME_SIZE];

  if ((PartitionName == NULL) || (SlotAName == NULL) || (SlotBName == NULL)) {
    return FALSE;
  }

  if (!PartitionHasMultiSlot ((CONST CHAR16 *)L"boot")) {
    return FALSE;
  }

  Len = StrLen (PartitionName);
  if ((Len <= 3) || (StrCmp (PartitionName + Len - 3, L"_ab") != 0)) {
    return FALSE;
  }

  /* Respect an actual GPT partition if one is literally named *_ab. */
  if (GetPartitionIndex ((CHAR16 *)PartitionName) != INVALID_PTN) {
    return FALSE;
  }

  if ((Len - 3 + 2 >= SlotAMaxLen) || (Len - 3 + 2 >= SlotBMaxLen) ||
      (Len - 3 >= ARRAY_SIZE (BaseName))) {
    return FALSE;
  }

  StrnCpyS (BaseName, ARRAY_SIZE (BaseName), PartitionName, Len - 3);
  BaseName[Len - 3] = L'\0';

  UnicodeSPrint (SlotAName, SlotAMaxLen * sizeof (CHAR16), L"%s_a", BaseName);
  UnicodeSPrint (SlotBName, SlotBMaxLen * sizeof (CHAR16), L"%s_b", BaseName);
  return TRUE;
}

STATIC EFI_STATUS
FlashPartitionTarget (IN CHAR16 *PartitionName,
                      IN UINT32 PartitionNameMaxLen,
                      IN BOOLEAN AllowParallelSparse,
                      IN BOOLEAN SendOkayOnSuccess)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_STATUS RetStatus = EFI_SUCCESS;
  sparse_header_t *sparse_header;
  meta_header_t *meta_header;
  UbiHeader_t *UbiHeader;
  BOOLEAN MultiSlotBoot = FALSE;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  BOOLEAN HasSlot = FALSE;
  CHAR16 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  CHAR8 FlashResultStr[MAX_RSP_SIZE] = "";
  UINT64 PartitionSize = 0;

  sparse_header = (sparse_header_t *)mFlashDataBuffer;
  meta_header = (meta_header_t *)mFlashDataBuffer;
  UbiHeader = (UbiHeader_t *)mFlashDataBuffer;

  /* Send okay for next data sending */
  if (sparse_header->magic == SPARSE_HEADER_MAGIC) {
    MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
    if (MultiSlotBoot) {
      HasSlot = GetPartitionHasSlot (PartitionName,
                                     PartitionNameMaxLen,
                                     SlotSuffix, MAX_SLOT_SUFFIX_SZ);
      if (HasSlot) {
        DEBUG ((EFI_D_VERBOSE, "Partition %s has slot\n", PartitionName));
      }
    }

    Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
    if (EFI_ERROR (Status)) {
      FastbootFail ("Partition not found");
      return Status;
    }

    PartitionSize = GetPartitionSize (BlockIo);
    if (!PartitionSize) {
      FastbootFail ("Partition error size");
      return EFI_BAD_BUFFER_SIZE;
    }

    if (AllowParallelSparse && IsUseMThreadParallel () &&
        (PartitionSize > MaxDownLoadSize) &&
        !IsDisableParallelDownloadFlash ()) {
      FlashInfo* ThreadFlashInfo = AllocateZeroPool (sizeof (FlashInfo));
      if (!ThreadFlashInfo) {
        DEBUG ((EFI_D_ERROR,
                "ERROR: Failed to allocate memory for ThreadFlashInfo\n"));
        return EFI_OUT_OF_RESOURCES;
      }

      ThreadFlashInfo->FlashDataBuffer = mFlashDataBuffer,
      ThreadFlashInfo->FlashNumDataBytes = mFlashNumDataBytes;

      StrnCpyS (ThreadFlashInfo->PartitionName, MAX_GPT_NAME_SIZE,
              PartitionName, PartitionNameMaxLen);
      ThreadFlashInfo->PartitionSize = PartitionNameMaxLen;

      Status = CreateSparseImgFlashThread (ThreadFlashInfo);
      if (!EFI_ERROR (Status) && SendOkayOnSuccess) {
        FastbootOkay ("");
      }
    }

    if (EFI_ERROR (Status) ||
      !AllowParallelSparse ||
      !IsUseMThreadParallel () ||
      (PartitionSize <= MaxDownLoadSize) ||
      IsDisableParallelDownloadFlash ()) {
      FlashResult = HandleSparseImgFlash (PartitionName,
                                        PartitionNameMaxLen,
                                        mFlashDataBuffer, mFlashNumDataBytes);
      IsFlashComplete = TRUE;
      StopUsbTimer ();
    }
  } else if (!AsciiStrnCmp (UbiHeader->HdrMagic, UBI_HEADER_MAGIC, 4)) {
    FlashResult = HandleUbiImgFlash (PartitionName,
                                     PartitionNameMaxLen,
                                     mFlashDataBuffer,
                                     mFlashNumDataBytes);
  } else if (meta_header->magic == META_HEADER_MAGIC) {
    FlashResult = HandleMetaImgFlash (PartitionName,
                                      PartitionNameMaxLen,
                                      mFlashDataBuffer, mFlashNumDataBytes);
  } else {
    FlashResult = HandleRawImgFlash (PartitionName,
                                     PartitionNameMaxLen,
                                     mFlashDataBuffer, mFlashNumDataBytes);
  }

  /*
   * For Non-sparse image: Check flash result and update the result
   * Also, Handle if there is Failure in handling USB events especially for
   * sparse images.
   */
  if ((sparse_header->magic != SPARSE_HEADER_MAGIC) ||
        !AllowParallelSparse ||
        !IsUseMThreadParallel () ||
        (PartitionSize <= MaxDownLoadSize) ||
        IsDisableParallelDownloadFlash () ||
        (Status != EFI_SUCCESS)) {
    if (EFI_ERROR (FlashResult)) {
      if (FlashResult == EFI_NOT_FOUND) {
        AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "(%s) No such partition",
                     PartitionName);
      } else {
        AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "%a : %r",
                     "Error flashing partition", FlashResult);
      }

      DEBUG ((EFI_D_ERROR, "%a\n", FlashResultStr));
      FastbootFail (FlashResultStr);

      /* Reset the Flash Result for next flash command */
      RetStatus = FlashResult;
      FlashResult = EFI_SUCCESS;
      return RetStatus;
    } else {
      DEBUG ((EFI_D_INFO, "flash image status:  %r\n", FlashResult));
      if (SendOkayOnSuccess) {
        FastbootOkay ("");
      }
    }
  }

  return EFI_SUCCESS;
}

/* Handle Flash Command */
STATIC VOID
CmdFlash (IN CONST CHAR8 *arg, IN VOID *data, IN UINT32 sz)
{
  EFI_STATUS Status = EFI_SUCCESS;
  CHAR16 PartitionName[MAX_GPT_NAME_SIZE];
  CHAR16 SlotNames[2][MAX_GPT_NAME_SIZE];
  CHAR16 *Token = NULL;
  LunSet = FALSE;
  UINT32 UfsBootLun = 0;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];
  /* For partition info */
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  CHAR8 FlashResultStr[MAX_RSP_SIZE] = "";
  UINT32 Ret;
  UINT32 SlotIdx;
  VirtualAbMergeStatus SnapshotMergeStatus;
  BOOLEAN EraseLun = FALSE;

  ExchangeFlashAndUsbDataBuf ();
  if (mFlashDataBuffer == NULL) {
    // Doesn't look like we were sent any data
    FastbootFail ("No data to flash");
    return;
  }

  if (AsciiStrLen (arg) >= MAX_GPT_NAME_SIZE) {
    FastbootFail ("Invalid partition name");
    return;
  }
  AsciiStrToUnicodeStrS (arg, PartitionName, MAX_GPT_NAME_SIZE);

  if (!IsCriticalFlashAllowed () && IsCriticalPartition (PartitionName)) {
    FastbootFail ("Flashing is not allowed for Critical Partitions\n");
    return;
  }

  if (IsDynamicPartitionSupport ()) {
    /* Virtual A/B is enabled by default.*/
    if (CheckVirtualAbCriticalPartition (PartitionName)) {
      AsciiSPrint (FlashResultStr, MAX_RSP_SIZE,
                    "Flashing of %s is not allowed in %a state",
                    PartitionName, SnapshotMergeState);
      FastbootFail (FlashResultStr);
      return;
    }

    SnapshotMergeStatus = GetSnapshotMergeStatus ();
    if (((SnapshotMergeStatus == MERGING) ||
          (SnapshotMergeStatus == SNAPSHOTTED)) &&
          !StrnCmp (PartitionName, L"super", StrLen (L"super"))) {

      Status = SetSnapshotMergeStatus (CANCELLED);
      if (Status != EFI_SUCCESS) {
        FastbootFail ("Failed to update snapshot state to cancel");
        return;
      }

      //updating fbvar snapshot-merge-state
      AsciiSPrint (SnapshotMergeState,
                    AsciiStrLen (VabSnapshotMergeStatus[NONE_MERGE_STATUS]) + 1,
                    "%a", VabSnapshotMergeStatus[NONE_MERGE_STATUS]);
    }
  }

  /* Handle virtual partition avb_custom_key */
  if (!StrnCmp (PartitionName, L"avb_custom_key", StrLen (L"avb_custom_key"))) {
    if (!IsRpmbOperationAllowed ()) {
      FastbootFail ("RPMB operations disabled, enable allow-rpmb-operations first");
      return;
    }
    DEBUG ((EFI_D_INFO, "flashing avb_custom_key\n"));
    Status = StoreUserKey (data, sz);
    if (Status != EFI_SUCCESS) {
      FastbootFail ("Flashing avb_custom_key failed");
    } else {
      FastbootOkay ("");
    }
    return;
  }

  {
    CHAR16 TrailingTargets[2][MAX_GPT_NAME_SIZE];
    UINT32 TrailingTargetCount = 0;
    BOOLEAN RedirectedFromBoot = FALSE;

    if (ParseTrailingBootFlashTarget (PartitionName, TrailingTargets,
                                      &TrailingTargetCount) ||
        (RedirectedFromBoot = ParseBootRedirectTarget (PartitionName,
                                                       TrailingTargets,
                                                       &TrailingTargetCount))) {
      sparse_header_t *SparseHdr = (sparse_header_t *)mFlashDataBuffer;
      meta_header_t *MetaHdr = (meta_header_t *)mFlashDataBuffer;
      UbiHeader_t *UbiHdr = (UbiHeader_t *)mFlashDataBuffer;
      PABL_TRAILING_BOOT_PLAN Plan;
      CHAR8 ErrMsg[128] = "";
      PABL_TRAILING_BOOT_META Meta;
      UINT32 Idx;

      if ((SparseHdr->magic == SPARSE_HEADER_MAGIC) ||
          (MetaHdr->magic == META_HEADER_MAGIC) ||
          (!AsciiStrnCmp (UbiHdr->HdrMagic, UBI_HEADER_MAGIC, 4))) {
        FastbootFail (RedirectedFromBoot
                          ? "boot->kernel_boot requires raw Android boot image"
                          : "kernel_boot requires raw Android boot image");
        goto out;
      }

      UINT64 TValStart = GetTimerCountms ();
      Status = ValidateAndPlanTrailingBootImage (mFlashDataBuffer,
                                                 mFlashNumDataBytes,
                                                 &Plan,
                                                 ErrMsg,
                                                 sizeof (ErrMsg));
      if (EFI_ERROR (Status)) {
        FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                          : "Invalid trailing boot image");
        goto out;
      }
      DEBUG ((EFI_D_WARN,
              "TrailingBoot validate: %llums (in=%lu B -> stored=%lu B)\n",
              (UINT64)(GetTimerCountms () - TValStart),
              (UINT64)mFlashNumDataBytes,
              Plan.StoredSize));

      if (TrailingTargetCount == 2) {
        for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
          ZeroMem (ErrMsg, sizeof (ErrMsg));
          Status = CheckTrailingBootTargetSlot (TrailingTargets[Idx], ErrMsg,
                                                sizeof (ErrMsg));
          if (EFI_ERROR (Status)) {
            FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                              : "Invalid trailing boot slot");
            goto out;
          }
        }
      }

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        ZeroMem (ErrMsg, sizeof (ErrMsg));
        Status = FlashTrailingBootImageValidated (TrailingTargets[Idx],
                                                  mFlashDataBuffer,
                                                  mFlashNumDataBytes,
                                                  &Plan,
                                                  &Meta,
                                                  ErrMsg,
                                                  sizeof (ErrMsg));
        if (EFI_ERROR (Status)) {
          FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                            : "Failed flashing trailing boot");
          goto out;
        }
        if (RedirectedFromBoot) {
          AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                       "Redirected %s -> trailing kernel (PABL-FB kept)",
                       TrailingTargets[Idx]);
          FastbootInfo (FlashResultStr);
          WaitForTransferComplete ();
        }
        AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                     "Flashed %s @ 0x%lx (%lu B)",
                     TrailingTargets[Idx],
                     Meta.PayloadOffset,
                     Meta.PayloadSize);
        FastbootInfo (FlashResultStr);
        WaitForTransferComplete ();
        if ((Meta.Flags & PABL_TB_FLAG_AVB_COMPACTED) != 0) {
          AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                       "Kept compact AVB meta (%lu B) for KeyMint",
                       Plan.VbmetaSize + AVB_FOOTER_SIZE_CONST);
          FastbootInfo (FlashResultStr);
          WaitForTransferComplete ();
        }
      }

      RefreshTrailingBootVars ();
      FastbootOkay ("");
      goto out;
    }

    if (ParseFrontPablFlashTarget (PartitionName, TrailingTargets,
                                    &TrailingTargetCount)) {
      sparse_header_t *SparseHdr = (sparse_header_t *)mFlashDataBuffer;
      meta_header_t *MetaHdr = (meta_header_t *)mFlashDataBuffer;
      UbiHeader_t *UbiHdr = (UbiHeader_t *)mFlashDataBuffer;
      PABL_FRONT_BOOT_PLAN FrontPlan;
      CHAR8 ErrMsg[128] = "";
      BOOLEAN TrailingPreserved = FALSE;
      UINT64 TrailingSize = 0;
      UINT32 Idx;
      BOOLEAN MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");

      if ((SparseHdr->magic == SPARSE_HEADER_MAGIC) ||
          (MetaHdr->magic == META_HEADER_MAGIC) ||
          (!AsciiStrnCmp (UbiHdr->HdrMagic, UBI_HEADER_MAGIC, 4))) {
        FastbootFail ("pabl_fb requires raw Android boot image");
        goto out;
      }

      Status = ValidateAndPlanFrontPablImage (mFlashDataBuffer,
                                              mFlashNumDataBytes,
                                              &FrontPlan,
                                              ErrMsg,
                                              sizeof (ErrMsg));
      if (EFI_ERROR (Status)) {
        FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                          : "Invalid PABL-FB boot image");
        goto out;
      }

      if (TrailingTargetCount == 2) {
        for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
          ZeroMem (ErrMsg, sizeof (ErrMsg));
          Status = CheckFrontPablTargetSlot (TrailingTargets[Idx], ErrMsg,
                                             sizeof (ErrMsg));
          if (EFI_ERROR (Status)) {
            FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                              : "Invalid PABL-FB target slot");
            goto out;
          }
        }
      }

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        ZeroMem (ErrMsg, sizeof (ErrMsg));
        TrailingPreserved = FALSE;
        TrailingSize = 0;
        Status = FlashFrontPablImageValidated (TrailingTargets[Idx],
                                               mFlashDataBuffer,
                                               mFlashNumDataBytes,
                                               &FrontPlan,
                                               &TrailingPreserved,
                                               &TrailingSize,
                                               ErrMsg,
                                               sizeof (ErrMsg));
        if (EFI_ERROR (Status)) {
          FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                            : "Failed flashing PABL-FB");
          goto out;
        }

        if (MultiSlotBoot && (StrLen (TrailingTargets[Idx]) > 4)) {
          FastbootUpdateAttr (TrailingTargets[Idx] + 4);
        }

        AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                     "Flashed PABL-FB to %s (%lu B)",
                     TrailingTargets[Idx],
                     FrontPlan.PurePayloadEnd);
        FastbootInfo (FlashResultStr);
        WaitForTransferComplete ();
        if (TrailingPreserved) {
          AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                       "Trailing kernel preserved (%lu B)",
                       TrailingSize);
          FastbootInfo (FlashResultStr);
          WaitForTransferComplete ();
        }
      }

      RefreshTrailingBootVars ();
      FastbootOkay ("");
      goto out;
    }

    if (ParseRawBootTarget (PartitionName, TrailingTargets,
                            &TrailingTargetCount)) {
      UINT32 Idx;

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        Status = PartitionGetInfo (TrailingTargets[Idx], &BlockIo, &Handle);
        if (EFI_ERROR (Status)) {
          AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "(%s) No such partition",
                       TrailingTargets[Idx]);
          FastbootFail (FlashResultStr);
          goto out;
        }
      }

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        Status = FlashPartitionTarget (TrailingTargets[Idx],
                                       ARRAY_SIZE (TrailingTargets[Idx]),
                                       FALSE, FALSE);
        if (EFI_ERROR (Status)) {
          goto out;
        }
        AsciiSPrint (FlashResultStr, sizeof (FlashResultStr),
                     "Flashed raw %s (%lu B)",
                     TrailingTargets[Idx],
                     (UINT64)mFlashNumDataBytes);
        FastbootInfo (FlashResultStr);
        WaitForTransferComplete ();
      }

      RefreshTrailingBootVars ();
      FastbootOkay ("");
      goto out;
    }
  }

  /* Find the lun number from input string */
  Token = StrStr (PartitionName, L":");

  if (Token) {
    /* Skip past ":" to the lun number */
    Token++;
    Lun = StrDecimalToUintn (Token);

    if (Lun >= MAX_LUNS) {
      FastbootFail ("Invalid Lun number passed\n");
      goto out;
    }

    LunSet = TRUE;
  }

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);

  if ((!StrnCmp (PartitionName, L"partition", StrLen (L"partition"))) ||
       ((!StrnCmp (PartitionName, L"mibib", StrLen (L"mibib"))) &&
       (!AsciiStrnCmp (BootDeviceType, "NAND", AsciiStrLen ("NAND"))))) {
    if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
      UfsGetSetBootLun (&UfsBootLun, TRUE); /* True = Get */
      if (UfsBootLun != 0x1) {
        UfsBootLun = 0x1;
        UfsGetSetBootLun (&UfsBootLun, FALSE); /* False = Set */
      }
    } else if (!AsciiStrnCmp (BootDeviceType, "EMMC", AsciiStrLen ("EMMC")) ||
               !AsciiStrnCmp (BootDeviceType, "NVME", AsciiStrLen ("NVME"))) {
      Lun = NO_LUN;
      LunSet = FALSE;
    }
    DEBUG ((EFI_D_INFO, "Attemping to update partition table\n"));
    DEBUG ((EFI_D_INFO, "*************** Current partition Table Dump Start "
                        "*******************\n"));
    PartitionDump ();
    DEBUG ((EFI_D_INFO, "*************** Current partition Table Dump End   "
                        "*******************\n"));
    if (!AsciiStrnCmp (BootDeviceType, "NAND", AsciiStrLen ("NAND"))) {
      Ret = PartitionVerifyMibibImage (mFlashDataBuffer);
      if (Ret) {
        FastbootFail ("Error Updating partition Table\n");
        goto out;
      }
      Status = HandleRawImgFlash (PartitionName,
                        ARRAY_SIZE (PartitionName),
                        mFlashDataBuffer, mFlashNumDataBytes);
    }
    else {
      CHAR8 GptErrMsg[MAX_RSP_SIZE] = "";
      GPT_IMAGE_KIND GptKind = GPT_IMAGE_KIND_INVALID;

      /* Xiaomi ABL behavior: plain `partition:<LUN>` updates the GPT without
       * erasing LUN data; `partition-erase:<LUN>` keeps the legacy destructive
       * path that erases the whole LUN first. Single-sided main/backup GPT
       * synthesis requires `flashing unlock_critical`. */
      EraseLun = !StrnCmp (PartitionName, L"partition-erase",
                           StrLen (L"partition-erase"));
      if (EraseLun) {
        DEBUG ((EFI_D_INFO, "update partition table (erase LUN data)\n"));
      } else {
        DEBUG ((EFI_D_INFO, "update partition GPT (don't erase LUN data)\n"));
      }
      Status = UpdatePartitionTable (mFlashDataBuffer, mFlashNumDataBytes,
                        Lun, Ptable, EraseLun, IsCriticalFlashAllowed (),
                        &GptKind, FastbootGptInfoCallback,
                        GptErrMsg, sizeof (GptErrMsg));
      /* Signal the Block IO to update and reenumerate the parition table */
      if (Status == EFI_SUCCESS) {
        Status = ReenumeratePartTable ();
        if (Status == EFI_SUCCESS) {
          FastbootOkay ("");
          goto out;
        }
      }
      FastbootFail ((GptErrMsg[0] != '\0') ? GptErrMsg
                                          : "Error Updating partition Table\n");
      goto out;
    }
    /* Signal the Block IO to update and reenumerate the parition table */
    if (Status == EFI_SUCCESS)  {
      Status = ReenumeratePartTable ();
      if (Status == EFI_SUCCESS) {
        FastbootOkay ("");
        goto out;
      }
    }
    FastbootFail ("Error Updating partition Table\n");
    goto out;
  }

  if (IsDualSlotAbTarget (PartitionName,
                          SlotNames[0], ARRAY_SIZE (SlotNames[0]),
                          SlotNames[1], ARRAY_SIZE (SlotNames[1]))) {
    for (SlotIdx = 0; SlotIdx < 2; SlotIdx++) {
      Status = PartitionGetInfo (SlotNames[SlotIdx], &BlockIo, &Handle);
      if (EFI_ERROR (Status)) {
        AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "(%s) No such partition",
                     SlotNames[SlotIdx]);
        FastbootFail (FlashResultStr);
        goto out;
      }
    }

    for (SlotIdx = 0; SlotIdx < 2; SlotIdx++) {
      Status = FlashPartitionTarget (SlotNames[SlotIdx],
                                     ARRAY_SIZE (SlotNames[SlotIdx]),
                                     FALSE, FALSE);
      if (EFI_ERROR (Status)) {
        goto out;
      }
      AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "Flash %s success",
                   SlotNames[SlotIdx]);
      FastbootInfo (FlashResultStr);
      WaitForTransferComplete ();
    }
    if (StrnCmp (PartitionName, L"vbmeta", 6) == 0) {
      RefreshTrailingBootVars ();
    }
    FastbootOkay ("");
  } else if (!StrCmp (PartitionName, L"misc")) {
    Status = FlashPartitionTarget (PartitionName, ARRAY_SIZE (PartitionName),
                                   FALSE, FALSE);
    if (!EFI_ERROR (Status)) {
      ReloadPostAblMiscCfg ();
      RefreshPostAblMiscVars ();
      FastbootInfo ("misc flashed; Post-ABL persistent config reloaded");
      WaitForTransferComplete ();
      FastbootOkay ("");
    }
  } else {
    Status = FlashPartitionTarget (PartitionName, ARRAY_SIZE (PartitionName),
                                   TRUE, TRUE);
    if (!EFI_ERROR (Status) && (StrnCmp (PartitionName, L"vbmeta", 6) == 0)) {
      RefreshTrailingBootVars ();
    }
  }

out:
  if ((!AsciiStrnCmp (arg, "system", AsciiStrLen ("system"))||
    !AsciiStrnCmp (arg, "super", AsciiStrLen ("super"))) &&
    !IsEnforcing () &&
    (FlashResult == EFI_SUCCESS)) {
     // reset dm_verity mode to enforcing
    Status = EnableEnforcingMode (TRUE);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "failed to update verity mode:  %r\n", Status));
    }
  }

  LunSet = FALSE;
}

STATIC VOID
CmdErase (IN CONST CHAR8 *arg, IN VOID *data, IN UINT32 sz)
{
  EFI_STATUS Status;
  CHAR16 OutputString[FASTBOOT_STRING_MAX_LENGTH];
  BOOLEAN HasSlot = FALSE;
  CHAR16 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  BOOLEAN MultiSlotBoot = PartitionHasMultiSlot (L"boot");
  CHAR16 PartitionName[MAX_GPT_NAME_SIZE];
  CHAR8 EraseResultStr[MAX_RSP_SIZE] = "";
  VirtualAbMergeStatus SnapshotMergeStatus;

  WaitForFlashFinished ();

  if (AsciiStrLen (arg) >= MAX_GPT_NAME_SIZE) {
    FastbootFail ("Invalid partition name");
    return;
  }
  AsciiStrToUnicodeStrS (arg, PartitionName, MAX_GPT_NAME_SIZE);


  if (!IsCriticalFlashAllowed () && IsCriticalPartition (PartitionName)) {
    FastbootFail ("Erase is not allowed for Critical Partitions\n");
    return;
  }

  if (IsDynamicPartitionSupport ()) {
    /* Virtual A/B feature is enabled by default. */
    if (CheckVirtualAbCriticalPartition (PartitionName)) {
      AsciiSPrint (EraseResultStr, MAX_RSP_SIZE,
                    "Erase of %s is not allowed in %a state",
                    PartitionName, SnapshotMergeState);
      FastbootFail (EraseResultStr);
      return;
    }

    SnapshotMergeStatus = GetSnapshotMergeStatus ();
    if (((SnapshotMergeStatus == MERGING) ||
          (SnapshotMergeStatus == SNAPSHOTTED)) &&
          !StrnCmp (PartitionName, L"super", StrLen (L"super"))) {

      Status = SetSnapshotMergeStatus (CANCELLED);
      if (Status != EFI_SUCCESS) {
        FastbootFail ("Failed to update snapshot state to cancel");
        return;
      }

      //updating fbvar snapshot-merge-state
      AsciiSPrint (SnapshotMergeState,
                    AsciiStrLen (VabSnapshotMergeStatus[NONE_MERGE_STATUS]) + 1,
                    "%a", VabSnapshotMergeStatus[NONE_MERGE_STATUS]);
    }
  }

  /* Handle virtual partition avb_custom_key */
  if (!StrnCmp (PartitionName, L"avb_custom_key", StrLen (L"avb_custom_key"))) {
    if (!IsRpmbOperationAllowed ()) {
      FastbootFail ("RPMB operations disabled, enable allow-rpmb-operations first");
      return;
    }
    DEBUG ((EFI_D_INFO, "erasing avb_custom_key\n"));
    Status = EraseUserKey ();
    if (Status != EFI_SUCCESS) {
      FastbootFail ("Erasing avb_custom_key failed");
    } else {
      FastbootOkay ("");
    }
    return;
  }

  {
    CHAR16 TrailingTargets[2][MAX_GPT_NAME_SIZE];
    UINT32 TrailingTargetCount = 0;
    BOOLEAN RedirectedFromBoot = FALSE;

    if (ParseTrailingBootFlashTarget (PartitionName, TrailingTargets,
                                      &TrailingTargetCount) ||
        (RedirectedFromBoot = ParseBootRedirectTarget (PartitionName,
                                                       TrailingTargets,
                                                       &TrailingTargetCount))) {
      CHAR8 ErrMsg[128] = "";
      UINT32 Idx;

      if (TrailingTargetCount == 2) {
        for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
          ZeroMem (ErrMsg, sizeof (ErrMsg));
          Status = CheckTrailingBootTargetSlot (TrailingTargets[Idx], ErrMsg,
                                                sizeof (ErrMsg));
          if (EFI_ERROR (Status)) {
            FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                              : "Invalid trailing boot slot");
            return;
          }
        }
      }

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        BOOLEAN HadTrailing = FALSE;

        ZeroMem (ErrMsg, sizeof (ErrMsg));
        Status = EraseTrailingBootImage (TrailingTargets[Idx], &HadTrailing,
                                         ErrMsg, sizeof (ErrMsg));
        if (EFI_ERROR (Status)) {
          FastbootFail ((ErrMsg[0] != '\0') ? ErrMsg
                                            : "Failed erasing trailing boot");
          return;
        }
        (VOID)HadTrailing;
        if (RedirectedFromBoot) {
          AsciiSPrint (EraseResultStr, sizeof (EraseResultStr),
                       "Redirected erase %s -> trailing (PABL-FB kept)",
                       TrailingTargets[Idx]);
          FastbootInfo (EraseResultStr);
          WaitForTransferComplete ();
        }
        AsciiSPrint (EraseResultStr, sizeof (EraseResultStr),
                     "Erased trailing kernel on %s",
                     TrailingTargets[Idx]);
        FastbootInfo (EraseResultStr);
        WaitForTransferComplete ();
      }

      RefreshTrailingBootVars ();
      FastbootOkay ("");
      return;
    }

    if (ParseFrontPablFlashTarget (PartitionName, TrailingTargets,
                                    &TrailingTargetCount)) {
      FastbootFail ("Refusing to erase pabl_fb; use 'erase raw_boot'");
      return;
    }

    if (ParseRawBootTarget (PartitionName, TrailingTargets,
                            &TrailingTargetCount)) {
      EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
      EFI_HANDLE *Handle = NULL;
      UINT32 Idx;

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        Status = PartitionGetInfo (TrailingTargets[Idx], &BlockIo, &Handle);
        if (EFI_ERROR (Status)) {
          AsciiSPrint (EraseResultStr, MAX_RSP_SIZE, "(%s) No such partition",
                       TrailingTargets[Idx]);
          FastbootFail (EraseResultStr);
          return;
        }
      }

      for (Idx = 0; Idx < TrailingTargetCount; Idx++) {
        Status = FastbootErasePartition (TrailingTargets[Idx]);
        if (EFI_ERROR (Status)) {
          FastbootFail ("Check device console.");
          DEBUG ((EFI_D_ERROR, "Couldn't erase image:  %r\n", Status));
          return;
        }
        if (MultiSlotBoot && (StrLen (TrailingTargets[Idx]) > 4)) {
          FastbootUpdateAttr (TrailingTargets[Idx] + 4);
        }
        AsciiSPrint (EraseResultStr, sizeof (EraseResultStr),
                     "Erased raw %s", TrailingTargets[Idx]);
        FastbootInfo (EraseResultStr);
        WaitForTransferComplete ();
      }

      RefreshTrailingBootVars ();
      FastbootOkay ("");
      return;
    }
  }

  /* In A/B to have backward compatibility user can still give fastboot flash
   * boot/system/modem etc
   * based on current slot Suffix try to look for "partition"_a/b if not found
   * fall back to look for
   * just the "partition" in case some of the partitions are no included for A/B
   * implementation
   */
  if (MultiSlotBoot)
    HasSlot = GetPartitionHasSlot (PartitionName, ARRAY_SIZE (PartitionName),
                                   SlotSuffix, MAX_SLOT_SUFFIX_SZ);

  // Build output string
  UnicodeSPrint (OutputString, sizeof (OutputString),
                 L"Erasing partition %s\r\n", PartitionName);
  Status = FastbootErasePartition (PartitionName);
  if (EFI_ERROR (Status)) {
    FastbootFail ("Check device console.");
    DEBUG ((EFI_D_ERROR, "Couldn't erase image:  %r\n", Status));
  } else {
    if (MultiSlotBoot && HasSlot &&
        !(StrnCmp (PartitionName, L"boot", StrLen (L"boot"))))
      FastbootUpdateAttr (SlotSuffix);
    if (!StrCmp (PartitionName, L"misc")) {
      ReloadPostAblMiscCfg ();
      RefreshPostAblMiscVars ();
      FastbootInfo ("misc cleared; Post-ABL persistent config reset and reloaded");
      WaitForTransferComplete ();
    } else if ((StrnCmp (PartitionName, L"vbmeta", 6) == 0) ||
               (StrnCmp (PartitionName, L"boot", 4) == 0)) {
      RefreshTrailingBootVars ();
    }
    FastbootOkay ("");
  }
}

/*Function to set given slot as high priority
 *Arg: slot Suffix
 *Note: increase the priority of slot to max priority
 *at the same time decrease the priority of other
 *slots.
 */
VOID
CmdSetActive (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR16 SetActive[MAX_GPT_NAME_SIZE] = L"boot";
  CHAR8 *InputSlot = NULL;
  CHAR16 InputSlotInUnicode[MAX_SLOT_SUFFIX_SZ];
  CHAR16 InputSlotInUnicodetemp[MAX_SLOT_SUFFIX_SZ];
  CONST CHAR8 *Delim = ":";
  UINT16 j = 0;
  BOOLEAN SlotVarUpdateComplete = FALSE;
  UINT32 SlotEnd = 0;
  BOOLEAN MultiSlotBoot = PartitionHasMultiSlot (L"boot");
  Slot NewSlot = {{0}};
  EFI_STATUS Status;

  if (!MultiSlotBoot) {
    FastbootFail ("This Command not supported");
    return;
  }

  if (!Arg) {
    FastbootFail ("Invalid Input Parameters");
    return;
  }

  if (IsDynamicPartitionSupport ()) {
    /* Virtual A/B feature is enabled by default.*/
    if (GetSnapshotMergeStatus () == MERGING) {
      FastbootFail ("Slot Change is not allowed in merging state");
      return;
    }
  }

  InputSlot = AsciiStrStr (Arg, Delim);
  if (InputSlot) {
    InputSlot++;
    if (AsciiStrLen (InputSlot) >= MAX_SLOT_SUFFIX_SZ) {
      FastbootFail ("Invalid Slot");
      return;
    }
    if (!AsciiStrStr (InputSlot, "_")) {
      AsciiStrToUnicodeStrS (InputSlot, InputSlotInUnicodetemp, MAX_SLOT_SUFFIX_SZ);
      StrnCpyS (InputSlotInUnicode, MAX_SLOT_SUFFIX_SZ, L"_", StrLen (L"_"));
      StrnCatS (InputSlotInUnicode, MAX_SLOT_SUFFIX_SZ, InputSlotInUnicodetemp,
                StrLen (InputSlotInUnicodetemp));
    } else {
      AsciiStrToUnicodeStrS (InputSlot, InputSlotInUnicode, MAX_SLOT_SUFFIX_SZ);
    }

    if ((AsciiStrLen (InputSlot) == MAX_SLOT_SUFFIX_SZ - 2) ||
        (AsciiStrLen (InputSlot) == MAX_SLOT_SUFFIX_SZ - 1)) {
      SlotEnd = AsciiStrLen (InputSlot);
      if ((InputSlot[SlotEnd] != '\0') ||
          !AsciiStrStr (SlotSuffixArray, InputSlot)) {
        DEBUG ((EFI_D_ERROR, "%a Invalid InputSlot Suffix\n", InputSlot));
        FastbootFail ("Invalid Slot Suffix");
        return;
      }
    }
    /*Arg will be either _a or _b, so apppend it to boot*/
    StrnCatS (SetActive, MAX_GPT_NAME_SIZE - 1, InputSlotInUnicode,
              StrLen (InputSlotInUnicode));
  } else {
    FastbootFail ("set_active _a or _b should be entered");
    return;
  }

  StrnCpyS (NewSlot.Suffix, ARRAY_SIZE (NewSlot.Suffix), InputSlotInUnicode,
            StrLen (InputSlotInUnicode));
  Status = SetActiveSlot (&NewSlot, TRUE);
  if (Status != EFI_SUCCESS) {
    FastbootFail ("set_active failed");
    return;
  }

  // Updating fbvar `current-slot'
  UnicodeStrToAsciiStrS (GetCurrentSlotSuffix ().Suffix, CurrentSlotFB, sizeof (CurrentSlotFB));

  /* Here CurrentSlotFB will only have value of "_a" or "_b".*/
  SKIP_FIRSTCHAR_IN_SLOT_SUFFIX (CurrentSlotFB);

  do {
    if (AsciiStrStr (BootSlotInfo[j].SlotSuffix, InputSlot)) {
      AsciiStrnCpyS (BootSlotInfo[j].SlotSuccessfulVal, ATTR_RESP_SIZE, "no",
                     AsciiStrLen ("no"));
      AsciiStrnCpyS (BootSlotInfo[j].SlotUnbootableVal, ATTR_RESP_SIZE, "no",
                     AsciiStrLen ("no"));
      AsciiSPrint (BootSlotInfo[j].SlotRetryCountVal,
                   sizeof (BootSlotInfo[j].SlotRetryCountVal), "%d",
                   MAX_RETRY_COUNT);
      SlotVarUpdateComplete = TRUE;
    }
    j++;
  } while (!SlotVarUpdateComplete);

  UpdatePartitionAttributes (PARTITION_ALL);
  RefreshTrailingBootVars ();
  FastbootOkay ("");
}
#endif

STATIC VOID
FlashCompleteHandler (IN EFI_EVENT Event, IN VOID *Context)
{
  EFI_STATUS Status = EFI_SUCCESS;

  /* Wait for flash completely before sending okay */
  if (!IsFlashComplete) {
    Status = gBS->SetTimer (Event, TimerRelative, 100000);
    if (EFI_ERROR (Status)) {
      FastbootFail ("Failed to set timer for waiting flash completely");
      goto Out;
    }
    return;
  }

  FastbootOkay ("");
Out:
  gBS->CloseEvent (Event);
  Event = NULL;
}

/* Parallel usb sending data and device writing data
 * It's need to delay to send okay until flashing finished for
 * next command.
 */
STATIC EFI_STATUS FastbootOkayDelay (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_EVENT FlashCompleteEvent = NULL;

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                             FlashCompleteHandler, NULL, &FlashCompleteEvent);
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to creat event for waiting flash completely");
    return Status;
  }

  Status = gBS->SetTimer (FlashCompleteEvent, TimerRelative, 100000);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (FlashCompleteEvent);
    FlashCompleteEvent = NULL;
    FastbootFail ("Failed to set timer for waiting flash completely");
  }

  return Status;
}

STATIC VOID
AcceptData (IN UINT64 Size, IN VOID *Data)
{
  UINT64 RemainingBytes = mNumDataBytes - mBytesReceivedSoFar;
  UINT32 PageSize = 0;
  UINT64 RoundSize = 0;

  /* Protocol doesn't say anything about sending extra data so just ignore it.*/
  if (Size > RemainingBytes) {
    Size = RemainingBytes;
  }

  mBytesReceivedSoFar += Size;

  /* Either queue the max transfer size 1 MB or only queue the remaining
   * amount of data left to avoid zlt issues
   */
  if (mBytesReceivedSoFar == mNumDataBytes) {
    /* Download Finished */
    DEBUG ((EFI_D_INFO, "Download Finished\n"));
    /* Zero initialized the surplus data buffer. It's risky to access the data
     * buffer which it's not zero initialized, its content might leak
     */
    GetPageSize (&PageSize);
    RoundSize = ROUND_TO_PAGE (mNumDataBytes, (UINT64)(PageSize - 1));
    if (RoundSize < MaxDownLoadSize) {
      gBS->SetMem ((VOID *)((UINT8 *)Data + mNumDataBytes),
                   (UINTN)(RoundSize - mNumDataBytes), 0);
    }
    mState = ExpectCmdState;

    if (IsUseMThreadParallel ())  {
      KernIntf->Lock->ReleaseLock (LockDownload);
      FastbootOkay ("");
    } else {
      /* Stop usb timer after data transfer completed */
      StopUsbTimer ();
      /* Postpone Fastboot Okay until flash completed */
      FastbootOkayDelay ();
    }
  } else {
    GetFastbootDeviceData ()->UsbDeviceProtocol->Send (
        ENDPOINT_IN, GetXfrSize (), (VOID *)((UINT8 *)Data + mBytesReceivedSoFar));
    DEBUG ((EFI_D_VERBOSE, "AcceptData: Send %d\n", GetXfrSize ()));
  }
}

/* Called based on the event received from USB device protocol:
 */
VOID
DataReady (IN UINT64 Size, IN VOID *Data)
{
  DEBUG ((EFI_D_VERBOSE, "DataReady %d\n", Size));
  if (mState == ExpectCmdState)
    AcceptCmd (Size, (CHAR8 *)Data);
  else if (mState == ExpectDataState)
    AcceptData (Size, Data);
  else {
    DEBUG ((EFI_D_ERROR, "DataReady Unknown status received\r\n"));
    return;
  }
}

STATIC VOID
FatalErrorNotify (IN EFI_EVENT Event, IN VOID *Context)
{
  DEBUG ((EFI_D_ERROR, "Fatal error sending command response. Exiting.\r\n"));
  Finished = TRUE;
}

STATIC VOID
OemRotBytesToHex (
  IN  CONST UINT8 *In,
  IN  UINTN       InLen,
  OUT CHAR8       *Out,
  IN  UINTN       OutSize
  )
{
  STATIC CONST CHAR8 HexDigits[] = "0123456789abcdef";
  UINTN Idx;

  if ((Out == NULL) || (OutSize == 0)) {
    return;
  }

  Out[0] = '\0';
  if ((In == NULL) || (OutSize < ((InLen * 2U) + 1U))) {
    return;
  }

  for (Idx = 0; Idx < InLen; Idx++) {
    Out[Idx * 2U] = HexDigits[(In[Idx] >> 4) & 0x0FU];
    Out[Idx * 2U + 1U] = HexDigits[In[Idx] & 0x0FU];
  }
  Out[InLen * 2U] = '\0';
}

STATIC VOID
RefreshOemRotVars (VOID)
{
  NO_AVB_OEM_ROT_INFO RotInfo;
  EFI_STATUS          Status;

  ZeroMem (&RotInfo, sizeof (RotInfo));
  Status = InspectNoAvbOemRot (NULL, 0, &RotInfo);
  if (EFI_ERROR (Status) || !RotInfo.HasPublicKey) {
    AsciiStrCpyS (OemRotStatusStr, sizeof (OemRotStatusStr), "error");
    AsciiStrCpyS (OemRotSourceStr, sizeof (OemRotSourceStr), "none");
    AsciiStrCpyS (OemRotPkLenStr, sizeof (OemRotPkLenStr), "0");
    OemRotPkSha256Str[0] = '\0';
    OemRotDigestSha256Str[0] = '\0';
    AsciiStrCpyS (OemRotOsVerStr, sizeof (OemRotOsVerStr), "0x0");
    AsciiStrCpyS (OemRotSplStr, sizeof (OemRotSplStr), "0x0");
    AsciiStrCpyS (OemRotFrsStr, sizeof (OemRotFrsStr), "unknown");
    return;
  }

  if (!RotInfo.FromOemPartition) {
    AsciiStrCpyS (OemRotStatusStr, sizeof (OemRotStatusStr), "fallback");
  } else if (RotInfo.IsUnlocked) {
    AsciiStrCpyS (OemRotStatusStr, sizeof (OemRotStatusStr), "unlocked");
  } else {
    AsciiStrCpyS (OemRotStatusStr, sizeof (OemRotStatusStr), "ok");
  }

  AsciiStrCpyS (OemRotSourceStr, sizeof (OemRotSourceStr),
                (RotInfo.SourceName[0] != '\0') ? RotInfo.SourceName : "unknown");
  AsciiSPrint (OemRotPkLenStr, sizeof (OemRotPkLenStr), "%u", RotInfo.PublicKeyLen);
  OemRotBytesToHex (RotInfo.PublicKeySha256, sizeof (RotInfo.PublicKeySha256),
                    OemRotPkSha256Str, sizeof (OemRotPkSha256Str));
  OemRotBytesToHex (RotInfo.RotDigestSha256, sizeof (RotInfo.RotDigestSha256),
                    OemRotDigestSha256Str, sizeof (OemRotDigestSha256Str));
  AsciiSPrint (OemRotOsVerStr, sizeof (OemRotOsVerStr), "0x%x",
               RotInfo.SystemVersion);
  AsciiSPrint (OemRotSplStr, sizeof (OemRotSplStr), "0x%x",
               RotInfo.SystemSecurityLevel);
  if (RotInfo.FdrFlag != 0) {
    AsciiSPrint (OemRotFrsStr, sizeof (OemRotFrsStr),
                 "pending-fdr (fdr=%u, seed_len=%u)",
                 RotInfo.FdrFlag, RotInfo.FrsSecLen);
  } else if (RotInfo.FrsSeedPresent) {
    AsciiSPrint (OemRotFrsStr, sizeof (OemRotFrsStr),
                 "ready (fdr=%u, seed_len=%u)",
                 RotInfo.FdrFlag, RotInfo.FrsSecLen);
  } else {
    AsciiSPrint (OemRotFrsStr, sizeof (OemRotFrsStr),
                 "absent (fdr=%u, seed_len=%u)",
                 RotInfo.FdrFlag, RotInfo.FrsSecLen);
  }
}

STATIC VOID
RefreshTrailingBootVars (VOID)
{
  EFI_STATUS              Status;
  CHAR16                  BootPartName[MAX_GPT_NAME_SIZE];
  CHAR8                   BootPartAscii[MAX_GPT_NAME_SIZE];
  PABL_TRAILING_BOOT_META Meta;
  UINT8                   Target = GetPrimaryBootTarget ();

  switch (Target) {
  case POST_ABL_PRIMARY_BOOT_ESP:
    AsciiStrCpyS (PrimaryBootOsVarStr, sizeof (PrimaryBootOsVarStr), "esp");
    break;
  case POST_ABL_PRIMARY_BOOT_ANDROID:
    AsciiStrCpyS (PrimaryBootOsVarStr, sizeof (PrimaryBootOsVarStr), "android");
    break;
  case POST_ABL_PRIMARY_BOOT_FASTBOOT:
  default:
    AsciiStrCpyS (PrimaryBootOsVarStr, sizeof (PrimaryBootOsVarStr), "fastboot");
    break;
  }

  ZeroMem (BootPartName, sizeof (BootPartName));
  Status = ResolveBootPartitionForSlot (NULL, BootPartName,
                                        ARRAY_SIZE (BootPartName));
  if (EFI_ERROR (Status)) {
    AsciiSPrint (TrailingBootVarStr, sizeof (TrailingBootVarStr),
                 "unavailable");
  } else {
    UnicodeStrToAsciiStrS (BootPartName, BootPartAscii, sizeof (BootPartAscii));
    Status = ReadTrailingBootMeta (BootPartName, &Meta);
    if (!EFI_ERROR (Status)) {
      AsciiSPrint (TrailingBootVarStr, sizeof (TrailingBootVarStr),
                   "present (slot=%a, %lu B, hv=%u, off=0x%lx)",
                   BootPartAscii, Meta.PayloadSize, Meta.HeaderVersion,
                   Meta.PayloadOffset);
    } else if (Status == EFI_NOT_FOUND) {
      AsciiSPrint (TrailingBootVarStr, sizeof (TrailingBootVarStr),
                   "absent (slot=%a)", BootPartAscii);
    } else {
      AsciiSPrint (TrailingBootVarStr, sizeof (TrailingBootVarStr),
                   "corrupt (slot=%a)", BootPartAscii);
    }
  }

  RefreshOemRotVars ();
  RefreshFastbootTrailingBootInfo ();
}

STATIC VOID
RefreshPostAblMiscVars (VOID)
{
  AsciiStrCpyS (LogDisplayStr, sizeof (LogDisplayStr),
                IsScreenLogDisplayEnabled () ? "yes" : "no");
  AsciiStrCpyS (RecordEarlyKlogStr, sizeof (RecordEarlyKlogStr),
                IsRecordEarlyKlogEnabled () ? "yes" : "no");
  RefreshTrailingBootVars ();
}

STATIC BOOLEAN
ParseBootVirtualFlashTarget (
  IN  CONST CHAR16 *PartName,
  IN  CONST CHAR16 *BasePrefix,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  )
{
  UINTN        BaseLen;
  CONST CHAR16 *Suffix;

  if ((PartName == NULL) || (BasePrefix == NULL) || (TargetCount == NULL)) {
    return FALSE;
  }

  *TargetCount = 0;
  BaseLen = StrLen (BasePrefix);
  if (StrnCmp (PartName, BasePrefix, BaseLen) != 0) {
    return FALSE;
  }

  Suffix = PartName + BaseLen;
  if (Suffix[0] == L'\0') {
    if (EFI_ERROR (ResolveBootPartitionForSlot (NULL, TargetParts[0],
                                                MAX_GPT_NAME_SIZE))) {
      return FALSE;
    }
    *TargetCount = 1;
    return TRUE;
  }

  if (StrCmp (Suffix, L"_a") == 0) {
    StrCpyS (TargetParts[0], MAX_GPT_NAME_SIZE, L"boot_a");
    *TargetCount = 1;
    return TRUE;
  }

  if (StrCmp (Suffix, L"_b") == 0) {
    StrCpyS (TargetParts[0], MAX_GPT_NAME_SIZE, L"boot_b");
    *TargetCount = 1;
    return TRUE;
  }

  if (StrCmp (Suffix, L"_ab") == 0) {
    if (!PartitionHasMultiSlot ((CONST CHAR16 *)L"boot")) {
      return FALSE;
    }
    StrCpyS (TargetParts[0], MAX_GPT_NAME_SIZE, L"boot_a");
    StrCpyS (TargetParts[1], MAX_GPT_NAME_SIZE, L"boot_b");
    *TargetCount = 2;
    return TRUE;
  }

  return FALSE;
}

STATIC BOOLEAN
ParseTrailingBootFlashTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  )
{
  return ParseBootVirtualFlashTarget (PartName, L"kernel_boot", TargetParts,
                                      TargetCount);
}

STATIC BOOLEAN
ParseFrontPablFlashTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  )
{
  return ParseBootVirtualFlashTarget (PartName, L"pabl_fb", TargetParts,
                                      TargetCount);
}

STATIC BOOLEAN
ParseBootRedirectTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  )
{
  return ParseBootVirtualFlashTarget (PartName, L"boot", TargetParts,
                                      TargetCount);
}

STATIC BOOLEAN
ParseRawBootTarget (
  IN  CONST CHAR16 *PartName,
  OUT CHAR16       TargetParts[2][MAX_GPT_NAME_SIZE],
  OUT UINT32       *TargetCount
  )
{
  return ParseBootVirtualFlashTarget (PartName, L"raw_boot", TargetParts,
                                      TargetCount);
}

STATIC VOID
CmdOemBootAndroid (CONST CHAR8 *Arg, VOID *Data, UINT32 Size);
STATIC VOID
CmdOemBootRecovery (CONST CHAR8 *Arg, VOID *Data, UINT32 Size);

/* Fatal error during fastboot */
BOOLEAN FastbootFatal (VOID)
{
  return (BOOLEAN)(Finished || IsBootToEspRequested () ||
                   IsBootToAndroidRequested () ||
                   IsBootToRecoveryRequested ());
}

/* This function must be called to deallocate the USB buffers, as well
 * as the main Fastboot Buffer. Also Frees Variable data Structure
 */
EFI_STATUS
FastbootCmdsUnInit (VOID)
{
  EFI_STATUS Status;
  FastbootDeviceData *Fbd = GetFastbootDeviceData ();

  if (mDataBuffer && Fbd != NULL && Fbd->UsbDeviceProtocol != NULL) {
    Status = Fbd->UsbDeviceProtocol->FreeTransferBuffer (
        (VOID *)mDataBuffer);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Failed to free up fastboot buffer\n"));
      return Status;
    }
  }
  mDataBuffer = NULL;
  FastbootUnInit ();
  if (Fbd != NULL && Fbd->UsbDeviceProtocol != NULL) {
    Fbd->UsbDeviceProtocol->Stop ();
  }
  Finished = FALSE;
  return EFI_SUCCESS;
}

/* This function must be called to check maximum allocatable chunk for
 * Fastboot Buffer.
 */
STATIC VOID
GetMaxAllocatableMemory (
  OUT UINT64 *FreeSize
  )
{
  EFI_MEMORY_DESCRIPTOR       *MemMap;
  EFI_MEMORY_DESCRIPTOR       *MemMapPtr;
  UINTN                       MemMapSize;
  UINTN                       MapKey, DescriptorSize;
  UINTN                       Index;
  UINTN                       MaxFree = 0;
  UINT32                      DescriptorVersion;
  EFI_STATUS                  Status;

  MemMapSize = 0;
  MemMap     = NULL;
  *FreeSize = 0;

  // Get size of current memory map.
  Status = gBS->GetMemoryMap (&MemMapSize, MemMap, &MapKey,
                              &DescriptorSize, &DescriptorVersion);
  /*
    If the MemoryMap buffer is too small, the EFI_BUFFER_TOO_SMALL error
    code is returned and the MemoryMapSize value contains the size of
    the buffer needed to contain the current memory map.
    The actual size of the buffer allocated for the consequent call
    to GetMemoryMap() should be bigger then the value returned in
    MemMapSize, since allocation of the new buffer may
    potentially increase memory map size.
  */
  if (Status != EFI_BUFFER_TOO_SMALL) {
    DEBUG ((EFI_D_ERROR, "ERROR: Undefined response get memory map\n"));
    return;
  }

  /*
    Allocate some additional memory as returned by MemMapSize,
    and query current memory map.
  */
  if (CHECK_ADD64 (MemMapSize, EFI_PAGE_SIZE)) {
    DEBUG ((EFI_D_ERROR, "ERROR: integer Overflow while adding additional"
                         "memory to MemMapSize"));
    return;
  }
  MemMapSize = MemMapSize + EFI_PAGE_SIZE;
  MemMap = AllocateZeroPool (MemMapSize);
  if (!MemMap) {
    DEBUG ((EFI_D_ERROR,
                    "ERROR: Failed to allocate memory for memory map\n"));
    return;
  }

  // Store pointer to be freed later.
  MemMapPtr = MemMap;
  // Get System MemoryMap
  Status = gBS->GetMemoryMap (&MemMapSize, MemMap, &MapKey,
                              &DescriptorSize, &DescriptorVersion);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ERROR: Failed to query memory map\n"));
    FreePool (MemMapPtr);
    return;
  }

  // Find largest free chunk of unallocated memory available.
  for (Index = 0; Index < MemMapSize / DescriptorSize; Index ++) {
    if (MemMap->Type == EfiConventionalMemory &&
          MaxFree < MemMap->NumberOfPages) {
          MaxFree = MemMap->NumberOfPages;
    }
    MemMap = (EFI_MEMORY_DESCRIPTOR *)((UINTN)MemMap + DescriptorSize);
  }

  *FreeSize = EFI_PAGES_TO_SIZE (MaxFree);
  DEBUG ((EFI_D_VERBOSE, "Free Memory available: %ld\n", *FreeSize));
  FreePool (MemMapPtr);
  return;
}

//Shoud block command until flash finished
VOID WaitForFlashFinished (VOID)
{
  if (!IsFlashComplete &&
    IsUseMThreadParallel ()) {
    KernIntf->Lock->AcquireLock (LockFlash);
    KernIntf->Lock->ReleaseLock (LockFlash);
  }
}

VOID ThreadSleep (TimeDuration Delay)
{
  KernIntf->Thread->ThreadSleep (Delay);
}

BOOLEAN IsUseMThreadParallel (VOID)
{
  if (FixedPcdGetBool (EnableMultiThreadFlash)) {
    return IsMultiThreadSupported;
  }

  return FALSE;
}

VOID InitMultiThreadEnv ()
{
  EFI_STATUS Status = EFI_SUCCESS;

  if (IsDisableParallelDownloadFlash ()) {
    return;
  }

  Status = gBS->LocateProtocol (&gEfiKernelProtocolGuid, NULL,
      (VOID **)&KernIntf);

  if ((Status != EFI_SUCCESS) ||
    (KernIntf == NULL) ||
    KernIntf->Version < EFI_KERNEL_PROTOCOL_VER_LOCK_API) {
    DEBUG ((EFI_D_VERBOSE, "Multi thread is not supported.\n"));
    return;
  }

  KernIntf->Lock->InitLock ("DOWNLOAD", &LockDownload);
  if (&LockDownload == NULL) {
     DEBUG ((EFI_D_ERROR, "InitLock LockDownload error \n"));
     return;
  }

  KernIntf->Lock->InitLock ("FLASH", &LockFlash);
  if (&LockFlash == NULL) {
    DEBUG ((EFI_D_ERROR, "InitLock LockFlash error \n"));
    KernIntf->Lock->DestroyLock (LockDownload);
    return;
  }

  //init MultiThreadEnv succeeded, use multi thread to flash
  IsMultiThreadSupported = TRUE;

  DEBUG ((EFI_D_VERBOSE,
          "InitMultiThreadEnv successfully, will use thread to flash \n"));
}

STATIC VOID GetBufferSize (UINT64 *MaxBufferSize, UINT64 *MinBufferSize)
{
  EFI_STATUS Status;
  UINT64 DdrSize = 0;

  Status = GetDdrSize (&DdrSize);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error getting DDR Type %r\n", Status));
    return;
  }

  if (DdrSize <= DDR_512MB) {
    /* 35MB */
    *MaxBufferSize = 36700160;
    /* 16MB */
    *MinBufferSize = 16777216;
  }
}

EFI_STATUS
FastbootCmdsInit (VOID)
{
  EFI_STATUS Status;
  EFI_EVENT mFatalSendErrorEvent;
  CHAR8 *FastBootBuffer;
  UINT64 MaxBufferSize = MAX_BUFFER_SIZE;
  UINT64 MinBufferSize = MIN_BUFFER_SIZE;

  mDataBuffer = NULL;
  mUsbDataBuffer = NULL;
  mFlashDataBuffer = NULL;
  mState = ExpectCmdState;
  mBytesReceivedSoFar = 0;
  mAllowRpmbOperations = FALSE;
  AsciiStrnCpyS (AllowRpmbOpsStr, sizeof (AllowRpmbOpsStr), "no", 2);
  mAllowCriticalFlash = FALSE;
  AsciiStrnCpyS (AllowCriticalFlashStr, sizeof (AllowCriticalFlashStr), "no", 2);
  Finished = FALSE;

  DEBUG ((EFI_D_INFO, "Fastboot: Initializing...\n"));

  /* Disable watchdog */
  Status = gBS->SetWatchdogTimer (0, 0x10000, 0, NULL);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Fastboot: Couldn't disable watchdog timer: %r\n",
            Status));
  }

  /* Create event to pass to FASTBOOT_PROTOCOL.Send, signalling a fatal error */
  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, FatalErrorNotify,
                             NULL, &mFatalSendErrorEvent);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Couldn't create Fastboot protocol send event: %r\n",
            Status));
    return Status;
  }

  /* Get the Max/Min download size for low memory */
  GetBufferSize (&MaxBufferSize, &MinBufferSize);

  /* Allocate buffer used to store images passed by the download command */
  GetMaxAllocatableMemory (&MaxDownLoadSize);
  if (!MaxDownLoadSize) {
    DEBUG ((EFI_D_ERROR, "Failed to get free memory for fastboot buffer\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  do {
    // Try allocating 3/4th of free memory available.
    MaxDownLoadSize = EFI_FREE_MEM_DIVISOR (MaxDownLoadSize);
    MaxDownLoadSize = LOCAL_ROUND_TO_PAGE (MaxDownLoadSize, EFI_PAGE_SIZE);
    if (MaxDownLoadSize < MinBufferSize) {
      DEBUG ((EFI_D_ERROR,
        "ERROR: Allocation fail for minimim buffer for fastboot\n"));
      return EFI_OUT_OF_RESOURCES;
    }

    /* If available buffer on target is more than max buffer size,
       we limit this to max buffer buffer size we support */
    if (MaxDownLoadSize > MaxBufferSize) {
      MaxDownLoadSize = MaxBufferSize;
    }

    Status =
        GetFastbootDeviceData ()->UsbDeviceProtocol->AllocateTransferBuffer (
                                      MaxDownLoadSize,
                                      (VOID **)&FastBootBuffer);
  }while (EFI_ERROR (Status));

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Not enough memory to Allocate Fastboot Buffer\n"));
    return Status;
  }

  /* Clear allocated buffer */
  gBS->SetMem ((VOID *)FastBootBuffer, MaxDownLoadSize , 0x0);
  DEBUG ((EFI_D_VERBOSE,
                  "Fastboot Buffer Size allocated: %ld\n", MaxDownLoadSize));

  MaxDownLoadSize = (CheckRootDeviceType () == NAND) ?
                              MaxDownLoadSize : MaxDownLoadSize / 2;

  FastbootCommandSetup ((VOID *)FastBootBuffer, MaxDownLoadSize);

  InitMultiThreadEnv ();

  return EFI_SUCCESS;
}

/* See header for documentation */
VOID
FastbootRegister (IN CONST CHAR8 *prefix,
                  IN VOID (*handle) (CONST CHAR8 *arg, VOID *data, UINT32 sz))
{
  FASTBOOT_CMD *cmd;

  cmd = AllocateZeroPool (sizeof (*cmd));
  if (cmd) {
    cmd->prefix = prefix;
    cmd->prefix_len = AsciiStrLen (prefix);
    cmd->handle = handle;
    cmd->next = cmdlist;
    cmdlist = cmd;
  } else {
    DEBUG ((EFI_D_VERBOSE,
            "Failed to allocate memory to cmd\n"));
  }
}

STATIC VOID
CmdReboot (IN CONST CHAR8 *arg, IN VOID *data, IN UINT32 sz)
{
  DEBUG ((EFI_D_INFO, "rebooting the device\n"));
  FastbootOkay ("");

  RebootDevice (NORMAL_MODE);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
CmdRebootRecovery (IN CONST CHAR8 *Arg, IN VOID *Data, IN UINT32 Size)
{
  EFI_STATUS Status = EFI_SUCCESS;

  Status = WriteRecoveryMessage (RECOVERY_BOOT_RECOVERY);
  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to reboot to recovery mode");
    return;
  }
  DEBUG ((EFI_D_INFO, "rebooting the device to recovery\n"));
  FastbootOkay ("");

  RebootDevice (NORMAL_MODE);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
CmdRebootFastboot (IN CONST CHAR8 *Arg, IN VOID *Data, IN UINT32 Size)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Status = WriteRecoveryMessage (RECOVERY_BOOT_FASTBOOT);
  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to reboot to fastboot mode");
    return;
  }
  DEBUG ((EFI_D_INFO, "rebooting the device to fastbootd\n"));
  FastbootOkay ("");

  RebootDevice (NORMAL_MODE);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
CmdUpdateSnapshot (IN CONST CHAR8 *Arg, IN VOID *Data, IN UINT32 Size)
{
  CHAR8 *Command = NULL;
  CONST CHAR8 *Delim = ":";
  EFI_STATUS Status = EFI_SUCCESS;

  Command = AsciiStrStr (Arg, Delim);
  if (Command) {
    Command++;

    if (!AsciiStrnCmp (Command, "merge", AsciiStrLen ("merge"))) {
      if (GetSnapshotMergeStatus () == MERGING) {
        CmdRebootFastboot (Arg, Data, Size);
      }
      FastbootOkay ("");
      return;
    } else if (!AsciiStrnCmp (Command, "cancel", AsciiStrLen ("cancel"))) {
      Status = SetSnapshotMergeStatus (CANCELLED);
      if (Status != EFI_SUCCESS) {
        FastbootFail ("Failed to update snapshot state to cancel");
        return;
      }

      //updating fbvar snapshot-merge-state
      AsciiSPrint (SnapshotMergeState,
                    AsciiStrLen (VabSnapshotMergeStatus[NONE_MERGE_STATUS]) + 1,
                    "%a", VabSnapshotMergeStatus[NONE_MERGE_STATUS]);
      FastbootOkay ("");
      return;
    }
  }
  FastbootFail ("Invalid snapshot-update command");
  return;
}

STATIC VOID
CmdContinue (IN CONST CHAR8 *Arg, IN VOID *Data, IN UINT32 Size)
{
  UINT8 Target = GetPrimaryBootTarget ();

  if (Target == POST_ABL_PRIMARY_BOOT_ESP) {
    ExitMenuKeysDetection ();
    FastbootOkay ("");
    WaitForTransferComplete ();
    RequestBootToEsp ();
    Finished = TRUE;
    return;
  }

  if (Target == POST_ABL_PRIMARY_BOOT_ANDROID) {
    CHAR16                  BootPartName[MAX_GPT_NAME_SIZE];
    PABL_TRAILING_BOOT_META Meta;
    EFI_STATUS              Status;

    Status = ResolveBootPartitionForSlot (NULL, BootPartName,
                                          ARRAY_SIZE (BootPartName));
    if (EFI_ERROR (Status) ||
        EFI_ERROR (ReadTrailingBootMeta (BootPartName, &Meta))) {
      FastbootFail ("No valid trailing boot image in active slot");
      return;
    }
    ExitMenuKeysDetection ();
    FastbootOkay ("");
    WaitForTransferComplete ();
    RequestBootToAndroid ();
    Finished = TRUE;
    return;
  }

  FastbootFail ("Primary Boot OS is Post-ABL Fastboot");
}

STATIC VOID UpdateGetVarVariable (VOID)
{
  BOOLEAN BatterySocOk = FALSE;
  UINT32 BatteryVoltage = 0;

  BatterySocOk = TargetBatterySocOk (&BatteryVoltage);
  AsciiSPrint (StrBatteryVoltage, sizeof (StrBatteryVoltage), "%d",
               BatteryVoltage);
  AsciiSPrint (StrBatterySocOk, sizeof (StrBatterySocOk), "%a",
               BatterySocOk ? "yes" : "no");
  AsciiSPrint (ChargeScreenEnable, sizeof (ChargeScreenEnable), "%d",
               IsChargingScreenEnable ());
  AsciiSPrint (OffModeCharge, sizeof (OffModeCharge), "%d",
               IsChargingScreenEnable ());
  RefreshTrailingBootVars ();
}

STATIC EFI_STATUS
WaitForTxComplete (IN UINTN ExpectedSize,
                   OUT BOOLEAN *Disconnected OPTIONAL)
{
  USB_DEVICE_EVENT Msg;
  USB_DEVICE_EVENT_DATA Payload;
  UINTN PayloadSize;

  if (Disconnected != NULL) {
    *Disconnected = FALSE;
  }

  /* Wait for the transfer to complete */
  while (1) {
    GetFastbootDeviceData ()->UsbDeviceProtocol->HandleEvent (&Msg,
            &PayloadSize, &Payload);
    if (UsbDeviceEventDeviceStateChange == Msg) {
      if (UsbDeviceStateDisconnected == Payload.DeviceState) {
        if (Disconnected != NULL) {
          *Disconnected = TRUE;
        }
        return EFI_DEVICE_ERROR;
      }
    } else if (UsbDeviceEventTransferNotification == Msg) {
      if (1 == USB_INDEX_TO_EP (Payload.TransferOutcome.EndpointIndex)) {
        if (USB_ENDPOINT_DIRECTION_IN ==
            USB_INDEX_TO_EPDIR (Payload.TransferOutcome.EndpointIndex)) {
          if (Payload.TransferOutcome.Status == UsbDeviceTransferStatusCompleteOK) {
            if ((ExpectedSize != 0) &&
                (Payload.TransferOutcome.BytesCompleted != ExpectedSize)) {
              DEBUG ((EFI_D_ERROR,
                      "Fastboot TX size mismatch: expected %u, sent %u\n",
                      (UINT32)ExpectedSize,
                      (UINT32)Payload.TransferOutcome.BytesCompleted));
              return EFI_DEVICE_ERROR;
            }
            return EFI_SUCCESS;
          } else if (Payload.TransferOutcome.Status ==
                     UsbDeviceTransferStatusCancelled) {
            return EFI_ABORTED;
          } else {
            return EFI_DEVICE_ERROR;
          }
        }
      }
    }
  }
}

STATIC VOID WaitForTransferComplete (VOID)
{
  WaitForTxComplete (0, NULL);
}

STATIC VOID CmdGetVarAll (VOID)
{
  FASTBOOT_VAR *Var;
  CHAR8 GetVarAll[FASTBOOT_RSP_BUF_SIZE];

  ZeroMem (GetVarAll, sizeof (GetVarAll));
  for (Var = Varlist; Var; Var = Var->next) {
    AsciiSPrint (GetVarAll, sizeof (GetVarAll), "%a:%a", Var->name, Var->value);
    FastbootInfo (GetVarAll);
    /* Wait for the transfer to complete */
    WaitForTransferComplete ();
    ZeroMem (GetVarAll, sizeof (GetVarAll));
  }

  FastbootOkay (GetVarAll);
}

STATIC VOID
CmdGetVar (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  FASTBOOT_VAR *Var;
  Slot CurrentSlot;
  CHAR16 PartNameUniStr[MAX_GPT_NAME_SIZE];
  CHAR8 LookupArg[MAX_FASTBOOT_COMMAND_SIZE + MAX_SLOT_SUFFIX_SZ];
  CHAR8 *Token;
  CHAR8 CurrentSlotAsc[MAX_SLOT_SUFFIX_SZ];
  CHAR8 DynSizeResp[MAX_RSP_SIZE];

  UpdateGetVarVariable ();

  if (!(AsciiStrCmp ("all", Arg))) {
    CmdGetVarAll ();
    return;
  }

  if (AsciiStrLen (Arg) >= sizeof (LookupArg)) {
    FastbootFail ("GetVar Variable Name Too Long");
    return;
  }

  AsciiStrCpyS (LookupArg, sizeof (LookupArg), Arg);

  Token = AsciiStrStr (LookupArg, "partition-");
  if (Token) {
    Token = AsciiStrStr (LookupArg, ":");
    if (Token) {
      Token = Token + AsciiStrLen (":");
      if (AsciiStrLen (Token) >= ARRAY_SIZE (PartNameUniStr)) {
        FastbootFail ("Invalid partition name");
        return;
      }

      AsciiStrToUnicodeStrS (Token, PartNameUniStr, ARRAY_SIZE (PartNameUniStr));

      if (PartitionHasMultiSlot (PartNameUniStr)) {
        CurrentSlot = GetCurrentSlotSuffix ();
        UnicodeStrToAsciiStrS (CurrentSlot.Suffix, CurrentSlotAsc,
                               ARRAY_SIZE (CurrentSlotAsc));
        AsciiStrnCatS (LookupArg, sizeof (LookupArg), CurrentSlotAsc,
                       AsciiStrLen (CurrentSlotAsc));
      }
    }
  }

  for (Var = Varlist; Var; Var = Var->next) {
    if (!AsciiStrCmp (Var->name, LookupArg)) {
      FastbootOkay (Var->value);
      return;
    }
  }

  if (!AsciiStrnCmp (LookupArg, "partition-size:",
                     AsciiStrLen ("partition-size:"))) {
    CONST CHAR8 *PartToken = LookupArg + AsciiStrLen ("partition-size:");
    if ((AsciiStrCmp (PartToken, "pabl_fb") == 0) ||
        (AsciiStrCmp (PartToken, "pabl_fb_a") == 0) ||
        (AsciiStrCmp (PartToken, "pabl_fb_b") == 0)) {
      CONST CHAR16 *Suffix = NULL;
      if (AsciiStrCmp (PartToken, "pabl_fb_a") == 0) {
        Suffix = L"_a";
      } else if (AsciiStrCmp (PartToken, "pabl_fb_b") == 0) {
        Suffix = L"_b";
      }
      if (!EFI_ERROR (ResolveBootPartitionForSlot (Suffix, PartNameUniStr,
                                                   ARRAY_SIZE (PartNameUniStr))) &&
          !EFI_ERROR (CheckFrontPablTargetSlot (PartNameUniStr, NULL, 0))) {
        AsciiSPrint (DynSizeResp, sizeof (DynSizeResp), "0x%llx",
                     (UINT64)PABL_BOOT_META_OFFSET);
        FastbootOkay (DynSizeResp);
        return;
      }
    }
    if ((AsciiStrCmp (PartToken, "kernel_boot") == 0) ||
        (AsciiStrCmp (PartToken, "kernel_boot_a") == 0) ||
        (AsciiStrCmp (PartToken, "kernel_boot_b") == 0)) {
      CONST CHAR16 *Suffix = NULL;
      if (AsciiStrCmp (PartToken, "kernel_boot_a") == 0) {
        Suffix = L"_a";
      } else if (AsciiStrCmp (PartToken, "kernel_boot_b") == 0) {
        Suffix = L"_b";
      }
      if (!EFI_ERROR (ResolveBootPartitionForSlot (Suffix, PartNameUniStr,
                                                   ARRAY_SIZE (PartNameUniStr))) &&
          !EFI_ERROR (GetPartitionSizeViaName (PartNameUniStr, DynSizeResp))) {
        FastbootOkay (DynSizeResp);
        return;
      }
    }
    if ((AsciiStrCmp (PartToken, "raw_boot") == 0) ||
        (AsciiStrCmp (PartToken, "raw_boot_a") == 0) ||
        (AsciiStrCmp (PartToken, "raw_boot_b") == 0)) {
      CONST CHAR16 *Suffix = NULL;
      if (AsciiStrCmp (PartToken, "raw_boot_a") == 0) {
        Suffix = L"_a";
      } else if (AsciiStrCmp (PartToken, "raw_boot_b") == 0) {
        Suffix = L"_b";
      }
      if (!EFI_ERROR (ResolveBootPartitionForSlot (Suffix, PartNameUniStr,
                                                   ARRAY_SIZE (PartNameUniStr))) &&
          !EFI_ERROR (GetPartitionSizeViaName (PartNameUniStr, DynSizeResp))) {
        FastbootOkay (DynSizeResp);
        return;
      }
    }
    if ((PartToken[0] != '\0') &&
        (AsciiStrLen (PartToken) < ARRAY_SIZE (PartNameUniStr))) {
      AsciiStrToUnicodeStrS (PartToken, PartNameUniStr,
                             ARRAY_SIZE (PartNameUniStr));
      if (!EFI_ERROR (GetPartitionSizeViaName (PartNameUniStr, DynSizeResp))) {
        FastbootOkay (DynSizeResp);
        return;
      }
    }
  }

  FastbootFail ("GetVar Variable Not found");
}

#ifdef ENABLE_BOOT_CMD
STATIC VOID
CmdBoot (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  boot_img_hdr *hdr = Data;
  boot_img_hdr_v3 *HdrV3 = Data;
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 ImageSizeActual = 0;
  UINT32 SigActual = SIGACTUAL;
  CHAR8 Resp[MAX_RSP_SIZE];
  BOOLEAN MdtpActive = FALSE;
  BootInfo Info = {0};

  if (FixedPcdGetBool (EnableMdtpSupport)) {
    Status = IsMdtpActive (&MdtpActive);

    if (EFI_ERROR (Status)) {
      FastbootFail (
          "Failed to get MDTP activation state, blocking fastboot boot");
      return;
    }

    if (MdtpActive == TRUE) {
      FastbootFail (
          "Fastboot boot command is not available while MDTP is active");
      return;
    }
  }
  if (Size < sizeof (boot_img_hdr)) {
    FastbootFail ("Invalid Boot image Header");
    return;
  }

  if (hdr->header_version <= BOOT_HEADER_VERSION_TWO) {
    hdr->cmdline[BOOT_ARGS_SIZE - 1] = '\0';
  } else {
    HdrV3->cmdline[BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE - 1] = '\0';
  }

  DEBUG ((EFI_D_WARN, "CmdBoot: received %u bytes (hv=%u)\n",
          Size, hdr->header_version));
  FlushMuRingLogToLogFs ("cmd-boot-start");

  SetBootDevImage ();

  Info.Images[0].ImageBuffer = Data;
  /* The actual image size will be updated in LoadImageAndAuth */
  Info.Images[0].ImageSize = Size;
  Info.Images[0].Name = "boot";
  Info.NumLoadedImages = 1;
  Info.MultiSlotBoot = PartitionHasMultiSlot (L"boot");

  if (Info.MultiSlotBoot) {
    Status = ClearUnbootable ();
    if (Status != EFI_SUCCESS) {
      FastbootFail ("CmdBoot: ClearUnbootable failed");
      goto out;
    }
  }

  Status = LoadImageAndAuth (&Info, FALSE, FALSE
  #ifndef USE_DUMMY_BCC
                            , &BccParamsRecvdFromAVB
  #endif
                            );
  if (Status != EFI_SUCCESS) {
    AsciiSPrint (Resp, sizeof (Resp),
                 "Failed to load/authenticate boot image: %r", Status);
    FastbootFail (Resp);
    goto out;
  }

  ImageSizeActual = Info.Images[0].ImageSize;

  if (ImageSizeActual > Size) {
    FastbootFail ("BootImage is Incomplete");
    goto out;
  }

  if (MaxDownLoadSize < (ImageSizeActual - SigActual)) {
    FastbootFail ("BootImage: Size is greater than max download size");
    goto out;
  }

  DEBUG ((EFI_D_WARN, "CmdBoot: LoadImageAndAuth OK (actual=%u, images=%u, hv=%u)\n",
          ImageSizeActual, Info.NumLoadedImages, Info.HeaderVersion));
  FlushMuRingLogToLogFs ("cmd-boot-auth");

  /* Exit keys' detection firstly */
  ExitMenuKeysDetection ();

  FastbootOkay ("");
  FastbootUsbDeviceStop ();
  ResetBootDevImage ();
  Status = BootLinux (&Info);
  DEBUG ((EFI_D_ERROR, "CmdBoot: BootLinux returned %r\n", Status));

out:
  FlushMuRingLogToLogFs ("cmd-boot-fail");
  ResetBootDevImage ();
  return;
}
#endif

STATIC BOOLEAN
ParseFastbootUint64 (IN CONST CHAR8 *Str, OUT UINT64 *OutVal)
{
  UINT64 Val = 0;
  UINT64 Digit = 0;
  BOOLEAN IsHex = FALSE;
  CONST CHAR8 *Ptr = Str;

  if ((Ptr == NULL) || (*Ptr == '\0') || (OutVal == NULL)) {
    return FALSE;
  }

  if ((Ptr[0] == '0') && ((Ptr[1] == 'x') || (Ptr[1] == 'X'))) {
    IsHex = TRUE;
    Ptr += 2;
    if (*Ptr == '\0') {
      return FALSE;
    }
  }

  while (*Ptr != '\0') {
    CHAR8 Ch = *Ptr++;
    if (IsHex) {
      if ((Ch >= '0') && (Ch <= '9')) {
        Digit = (UINT64)(Ch - '0');
      } else if ((Ch >= 'a') && (Ch <= 'f')) {
        Digit = (UINT64)(Ch - 'a' + 10);
      } else if ((Ch >= 'A') && (Ch <= 'F')) {
        Digit = (UINT64)(Ch - 'A' + 10);
      } else {
        return FALSE;
      }
      if (Val > ((MAX_UINT64 - Digit) >> 4)) {
        return FALSE;
      }
      Val = (Val << 4) | Digit;
    } else {
      if ((Ch >= '0') && (Ch <= '9')) {
        Digit = (UINT64)(Ch - '0');
      } else {
        return FALSE;
      }
      if (Val > ((MAX_UINT64 - Digit) / 10)) {
        return FALSE;
      }
      Val = (Val * 10) + Digit;
    }
  }

  *OutVal = Val;
  return TRUE;
}

STATIC VOID
CmdFetch (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  EFI_STATUS Status;
  EFI_USB_DEVICE_PROTOCOL *UsbProto;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  CHAR8 CmdBuf[MAX_FASTBOOT_COMMAND_SIZE + 1];
  CHAR8 *PartStr;
  CHAR8 *OffsetStr = NULL;
  CHAR8 *SizeStr = NULL;
  CHAR8 *Colon;
  CHAR16 PartitionName[MAX_GPT_NAME_SIZE];
  CHAR16 SlotSuffix[MAX_SLOT_SUFFIX_SZ];
  UINT64 PartitionSize;
  UINT64 Offset = 0;
  UINT64 FetchSize = 0;
  UINT64 Remaining;
  UINT64 CurOffset;
  UINT64 MaxChunk;
  UINT32 BlockSize;
  UINT8 *TxBuf;
  BOOLEAN Disconnected = FALSE;

  if ((Arg == NULL) || (Arg[0] == '\0')) {
    FastbootFail ("Invalid fetch arguments");
    return;
  }

  if (AsciiStrLen (Arg) >= sizeof (CmdBuf)) {
    FastbootFail ("Fetch command too long");
    return;
  }

  AsciiStrCpyS (CmdBuf, sizeof (CmdBuf), Arg);
  PartStr = CmdBuf;

  Colon = AsciiStrStr (PartStr, ":");
  if (Colon != NULL) {
    *Colon = '\0';
    OffsetStr = Colon + 1;
    Colon = AsciiStrStr (OffsetStr, ":");
    if (Colon != NULL) {
      *Colon = '\0';
      SizeStr = Colon + 1;
      if (AsciiStrStr (SizeStr, ":") != NULL) {
        FastbootFail ("Too many fetch arguments");
        return;
      }
    }
  }

  if (PartStr[0] == '\0') {
    FastbootFail ("Empty partition name");
    return;
  }

  if (AsciiStrLen (PartStr) >= ARRAY_SIZE (PartitionName)) {
    FastbootFail ("Invalid partition name");
    return;
  }

  AsciiStrToUnicodeStrS (PartStr, PartitionName, ARRAY_SIZE (PartitionName));

  if (StrCmp (PartitionName, L"raw_boot") == 0) {
    if (EFI_ERROR (ResolveBootPartitionForSlot (NULL, PartitionName,
                                                ARRAY_SIZE (PartitionName)))) {
      FastbootFail ("Partition not found");
      return;
    }
  } else if (StrCmp (PartitionName, L"raw_boot_a") == 0) {
    StrCpyS (PartitionName, ARRAY_SIZE (PartitionName), L"boot_a");
  } else if (StrCmp (PartitionName, L"raw_boot_b") == 0) {
    StrCpyS (PartitionName, ARRAY_SIZE (PartitionName), L"boot_b");
  }

  Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
  if (EFI_ERROR (Status) && PartitionHasMultiSlot ((CONST CHAR16 *)L"boot")) {
    GetPartitionHasSlot (PartitionName, ARRAY_SIZE (PartitionName), SlotSuffix,
                         MAX_SLOT_SUFFIX_SZ);
    Status = PartitionGetInfo (PartitionName, &BlockIo, &Handle);
  }

  if (EFI_ERROR (Status) || (BlockIo == NULL) || (BlockIo->Media == NULL)) {
    FastbootFail ("Partition not found");
    return;
  }

  PartitionSize = GetPartitionSize (BlockIo);
  BlockSize = BlockIo->Media->BlockSize;
  if ((PartitionSize == 0) || (BlockSize == 0)) {
    FastbootFail ("Invalid partition geometry");
    return;
  }

  if ((OffsetStr != NULL) && (OffsetStr[0] != '\0')) {
    if (!ParseFastbootUint64 (OffsetStr, &Offset)) {
      FastbootFail ("Invalid fetch offset");
      return;
    }
  }

  if (Offset >= PartitionSize) {
    FastbootFail ("Fetch offset out of partition bounds");
    return;
  }

  if ((SizeStr != NULL) && (SizeStr[0] != '\0')) {
    if (!ParseFastbootUint64 (SizeStr, &FetchSize)) {
      FastbootFail ("Invalid fetch size");
      return;
    }
  } else {
    FetchSize = PartitionSize - Offset;
  }

  if (FetchSize == 0) {
    FastbootFail ("Invalid fetch size");
    return;
  }

  if (FetchSize > (UINT64)MAX_FETCH_SIZE) {
    FastbootFail ("Fetch size exceeds max-fetch-size");
    return;
  }

  if (FetchSize > (PartitionSize - Offset)) {
    FastbootFail ("Fetch range exceeds partition size");
    return;
  }

  UsbProto = GetFastbootDeviceData ()->UsbDeviceProtocol;
  TxBuf = (UINT8 *)GetFastbootDeviceData ()->gTxBuffer;
  if ((UsbProto == NULL) || (TxBuf == NULL)) {
    FastbootFail ("USB TX buffer unavailable");
    return;
  }

  if (BlockSize > (UINT32)FASTBOOT_FETCH_IO_CHUNK_SIZE) {
    MaxChunk = BlockSize;
  } else {
    MaxChunk = ((UINT64)FASTBOOT_FETCH_IO_CHUNK_SIZE / BlockSize) * BlockSize;
  }
  if ((MaxChunk + (2ULL * BlockSize)) > (UINT64)USB_BUFFER_SIZE) {
    MaxChunk = (((UINT64)USB_BUFFER_SIZE - (2ULL * BlockSize)) / BlockSize) *
               BlockSize;
  }
  if (MaxChunk == 0) {
    FastbootFail ("Unsupported storage block size");
    return;
  }

  AsciiSPrint ((CHAR8 *)TxBuf, FASTBOOT_RSP_BUF_SIZE, "DATA%08x",
               (UINT32)FetchSize);
  Status = UsbProto->Send (ENDPOINT_OUT, 12, TxBuf);
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to send DATA header");
    return;
  }

  Status = WaitForTxComplete (12, &Disconnected);
  if (EFI_ERROR (Status)) {
    if (!Disconnected) {
      UsbProto->Send (ENDPOINT_IN, GetXfrSize (),
                      GetFastbootDeviceData ()->gRxBuffer);
    }
    return;
  }

  Remaining = FetchSize;
  CurOffset = Offset;
  while (Remaining > 0) {
    UINT64 ChunkLen = (Remaining > MaxChunk) ? MaxChunk : Remaining;
    EFI_LBA StartLba = CurOffset / BlockSize;
    UINTN IntraOff = (UINTN)(CurOffset % BlockSize);
    UINTN ReadBytes = ALIGN_VALUE (IntraOff + (UINTN)ChunkLen, BlockSize);

    Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, StartLba,
                                  ReadBytes, TxBuf);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "CmdFetch: ReadBlocks failed at offset 0x%lx len 0x%x: %r\n",
              CurOffset, (UINT32)ReadBytes, Status));
      FastbootFail ("Failed to read partition");
      return;
    }

    if (IntraOff != 0) {
      gBS->CopyMem (TxBuf, TxBuf + IntraOff, (UINTN)ChunkLen);
    }

    Status = UsbProto->Send (ENDPOINT_OUT, (UINTN)ChunkLen, TxBuf);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "CmdFetch: USB Send failed: %r\n", Status));
      UsbProto->Send (ENDPOINT_IN, GetXfrSize (),
                      GetFastbootDeviceData ()->gRxBuffer);
      return;
    }

    Status = WaitForTxComplete ((UINTN)ChunkLen, &Disconnected);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "CmdFetch: WaitForTxComplete failed: %r\n", Status));
      if (!Disconnected) {
        UsbProto->Send (ENDPOINT_IN, GetXfrSize (),
                        GetFastbootDeviceData ()->gRxBuffer);
      }
      return;
    }

    CurOffset += ChunkLen;
    Remaining -= ChunkLen;
  }

  FastbootOkay ("");
}

/* Strip leading/trailing whitespace from an oem sub-command argument.
 * The result is always NUL-terminated inside Buf. */
STATIC CONST CHAR8 *
OemArgTrim (IN CONST CHAR8 *Arg, OUT CHAR8 *Buf, IN UINTN BufSize)
{
  UINTN Len;

  if ((Buf == NULL) || (BufSize == 0)) {
    return "";
  }

  Buf[0] = '\0';
  if (Arg == NULL) {
    return Buf;
  }

  while (*Arg == ' ') {
    Arg++;
  }

  Len = AsciiStrLen (Arg);
  while ((Len > 0) &&
         ((Arg[Len - 1] == ' ') || (Arg[Len - 1] == '\r') ||
          (Arg[Len - 1] == '\n') || (Arg[Len - 1] == '\t'))) {
    Len--;
  }

  if (Len >= BufSize) {
    Len = BufSize - 1;
  }

  AsciiStrnCpyS (Buf, BufSize, Arg, Len);
  return Buf;
}

STATIC VOID
CmdOemAllowRpmbOperations (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 ArgBuf[32];
  CONST CHAR8 *Ptr;

  if ((Arg != NULL) && (Arg[0] != '\0') && (Arg[0] != ' ')) {
    FastbootFail ("Unknown command");
    return;
  }

  if ((Arg == NULL) || (Arg[0] == '\0')) {
    FastbootOkay (mAllowRpmbOperations ? "allow-rpmb-operations: 1"
                                       : "allow-rpmb-operations: 0");
    return;
  }

  Ptr = OemArgTrim (Arg, ArgBuf, sizeof (ArgBuf));
  if (*Ptr == '\0') {
    FastbootOkay (mAllowRpmbOperations ? "allow-rpmb-operations: 1"
                                       : "allow-rpmb-operations: 0");
    return;
  }

  if (!AsciiStrCmp (Ptr, "1")) {
    mAllowRpmbOperations = TRUE;
    AsciiStrnCpyS (AllowRpmbOpsStr, sizeof (AllowRpmbOpsStr), "yes", 3);
    FastbootOkay ("allow-rpmb-operations: 1 (volatile)");
  } else if (!AsciiStrCmp (Ptr, "0")) {
    mAllowRpmbOperations = FALSE;
    AsciiStrnCpyS (AllowRpmbOpsStr, sizeof (AllowRpmbOpsStr), "no", 2);
    FastbootOkay ("allow-rpmb-operations: 0");
  } else {
    FastbootFail ("Usage: fastboot oem allow-rpmb-operations <0|1>");
  }
}

STATIC VOID
CmdOemAllowCriticalFlash (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 ArgBuf[32];
  CONST CHAR8 *Ptr;

  if ((Arg != NULL) && (Arg[0] != '\0') && (Arg[0] != ' ')) {
    FastbootFail ("Unknown command");
    return;
  }

  if ((Arg == NULL) || (Arg[0] == '\0')) {
    FastbootInfo (mAllowCriticalFlash ? "allow-critical-flash: 1"
                                      : "allow-critical-flash: 0");
    WaitForTransferComplete ();
    FastbootOkay ("");
    return;
  }

  Ptr = OemArgTrim (Arg, ArgBuf, sizeof (ArgBuf));
  if (*Ptr == '\0') {
    FastbootInfo (mAllowCriticalFlash ? "allow-critical-flash: 1"
                                      : "allow-critical-flash: 0");
    WaitForTransferComplete ();
    FastbootOkay ("");
    return;
  }

  if (!AsciiStrCmp (Ptr, "1")) {
    mAllowCriticalFlash = TRUE;
    AsciiStrnCpyS (AllowCriticalFlashStr, sizeof (AllowCriticalFlashStr),
                   "yes", 3);
    FastbootInfo ("allow-critical-flash: 1 (volatile)");
    WaitForTransferComplete ();
    FastbootOkay ("");
  } else if (!AsciiStrCmp (Ptr, "0")) {
    mAllowCriticalFlash = FALSE;
    AsciiStrnCpyS (AllowCriticalFlashStr, sizeof (AllowCriticalFlashStr),
                   "no", 2);
    FastbootInfo ("allow-critical-flash: 0");
    WaitForTransferComplete ();
    FastbootOkay ("");
  } else {
    FastbootFail ("Usage: fastboot oem allow-critical-flash <0|1>");
  }
}

/* Re-sync the getvar cache after an RPMB DeviceInfo mutation. */
STATIC VOID
RefreshPublishedRpmbVars (VOID)
{
  UINT64 RollbackVal;
  UINT32 Idx;

  ReadOemRegionString (StrRpmbRegion, sizeof (StrRpmbRegion));

  for (Idx = 0; Idx < MAX_VB_PARTITIONS; Idx++) {
    if ((GetDeviceInfoSource () == DEVICE_INFO_SOURCE_RPMB) &&
        !EFI_ERROR (ReadRollbackIndex (Idx, &RollbackVal))) {
      AsciiSPrint (RollbackIndexVal[Idx], sizeof (RollbackIndexVal[Idx]), "%lu",
                   RollbackVal);
    } else {
      AsciiStrCpyS (RollbackIndexVal[Idx], sizeof (RollbackIndexVal[Idx]),
                    "unavailable");
    }
  }
}

/* `fastboot oem clearindex`: zero every rollback index slot in RPMB. */
STATIC VOID
CmdOemClearIndex (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 ArgBuf[32];
  CONST CHAR8 *Ptr;
  EFI_STATUS Status;

  Ptr = OemArgTrim (Arg, ArgBuf, sizeof (ArgBuf));
  if (*Ptr != '\0') {
    FastbootFail ("Usage: fastboot oem clearindex");
    return;
  }

  if (!IsRpmbOperationAllowed ()) {
    FastbootFail ("RPMB operations disabled, enable allow-rpmb-operations first");
    return;
  }

  Status = ClearAllRollbackIndices ();
  if (Status == EFI_NOT_READY) {
    FastbootFail ("RPMB DeviceInfo unavailable");
    return;
  }
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to clear RPMB rollback indices");
    return;
  }

  RefreshPublishedRpmbVars ();
  FastbootOkay ("Cleared rollback indices: 0..31");
}

/* `fastboot oem toggle-region`: unsupported on OnePlus hummer. */
STATIC VOID
CmdOemToggleRegion (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  (VOID)Arg;
  (VOID)Data;
  (VOID)Size;
  FastbootFail ("Unsupported on oneplus-hummer");
}

STATIC VOID
CmdOemOwnInfoGet (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  (VOID)Arg;
  (VOID)Data;
  (VOID)Size;
  FastbootFail ("Unsupported on oneplus-hummer");
}

STATIC VOID
SendFastbootInfoLine (
  IN CONST CHAR8 *Line
  )
{
  FastbootInfo (Line);
  WaitForTransferComplete ();
}

STATIC VOID
CmdOemVerifyOemRot (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  NO_AVB_OEM_ROT_INFO RotInfo;
  EFI_STATUS          Status;
  Slot                CurSlot;
  CHAR8               SlotAscii[MAX_SLOT_SUFFIX_SZ];
  CHAR8               Line[FASTBOOT_RSP_BUF_SIZE];
  CHAR8               PkHex[65];
  CHAR8               RotHex[65];
  CHAR8               BootPkHex[65];

  if ((Arg != NULL) && (Arg[0] != '\0') && (Arg[0] != ' ')) {
    FastbootFail ("Unknown command");
    return;
  }

  RefreshOemRotVars ();
  ZeroMem (&RotInfo, sizeof (RotInfo));
  Status = InspectNoAvbOemRot (NULL, 0, &RotInfo);
  if (EFI_ERROR (Status)) {
    FastbootFail ("InspectNoAvbOemRot failed");
    return;
  }

  CurSlot = GetCurrentSlotSuffix ();
  ZeroMem (SlotAscii, sizeof (SlotAscii));
  UnicodeStrToAsciiStrS (CurSlot.Suffix, SlotAscii, sizeof (SlotAscii));

  OemRotBytesToHex (RotInfo.PublicKeySha256, sizeof (RotInfo.PublicKeySha256),
                    PkHex, sizeof (PkHex));
  OemRotBytesToHex (RotInfo.RotDigestSha256, sizeof (RotInfo.RotDigestSha256),
                    RotHex, sizeof (RotHex));
  OemRotBytesToHex (RotInfo.TrailingBootPkSha256,
                    sizeof (RotInfo.TrailingBootPkSha256),
                    BootPkHex, sizeof (BootPkHex));

  AsciiSPrint (Line, sizeof (Line), "slot: %a",
               (SlotAscii[0] != '\0') ? SlotAscii : "none");
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "device_state: %a (noavb_color=green)",
               RotInfo.IsUnlocked ? "unlocked" : "locked");
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "oem_pk_source: %a",
               (RotInfo.SourceName[0] != '\0') ? RotInfo.SourceName : "none");
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "oem_pk_len: %u", RotInfo.PublicKeyLen);
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "oem_pk_sha256: %a", PkHex);
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "rot_digest_sha256: %a", RotHex);
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "boot_os_ver: 0x%x spl: 0x%x",
               RotInfo.SystemVersion, RotInfo.SystemSecurityLevel);
  SendFastbootInfoLine (Line);

  AsciiSPrint (Line, sizeof (Line), "frs_devinfo: %a", OemRotFrsStr);
  SendFastbootInfoLine (Line);

  if (!RotInfo.HasTrailingBootAvb || (RotInfo.TrailingBootPkLen == 0)) {
    SendFastbootInfoLine ("trailing_boot_pk: absent");
  } else if (RotInfo.TrailingBootPkMatchesOem) {
    SendFastbootInfoLine ("trailing_boot_pk: matches-oem");
  } else {
    BootPkHex[16] = '\0';
    AsciiSPrint (Line, sizeof (Line),
                 "trailing_boot_pk: differs-overridden (%a..., len=%u)",
                 BootPkHex, RotInfo.TrailingBootPkLen);
    SendFastbootInfoLine (Line);
  }

  if (!RotInfo.HasPublicKey) {
    SendFastbootInfoLine ("result: FAIL (no public key available)");
    FastbootFail ("No OEM public key found");
    return;
  }
  if (!RotInfo.FromOemPartition) {
    SendFastbootInfoLine ("result: FAIL (using non-OEM fallback key)");
    FastbootFail ("OEM vbmeta partition key not found");
    return;
  }
  if (RotInfo.IsUnlocked) {
    SendFastbootInfoLine ("result: FAIL (device unlocked)");
    FastbootFail ("Device is unlocked; KeyMint RoT will not match locked stock");
    return;
  }

  SendFastbootInfoLine ("result: PASS (OEM RoT active)");
  FastbootOkay ("OEM RoT PASS");
}

STATIC VOID
CmdRebootBootloader (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  DEBUG ((EFI_D_INFO, "Rebooting the device into bootloader mode\n"));
  FastbootOkay ("");
  RebootDevice (FASTBOOT_MODE);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
CmdOemRebootPostAbl (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  EFI_STATUS Status;

  DEBUG ((EFI_D_INFO, "Rebooting the device into Post-ABL Fastboot\n"));
  Status = RequestPostAblFastbootOneShot ();
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to write Post-ABL reboot flag to misc");
    return;
  }

  FastbootOkay ("");
  RebootDevice (NORMAL_MODE);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
CmdOemRebootEdl (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  if ((arg != NULL) && (arg[0] != '\0')) {
    FastbootFail ("Unknown command");
    return;
  }

  DEBUG ((EFI_D_INFO, "Rebooting the device into EDL mode\n"));
  FastbootOkay ("");
  RebootDevice (EMERGENCY_DLOAD);

  // Shouldn't get here
  FastbootFail ("Failed to reboot");
}

STATIC VOID
LaunchTrailingBootFromOem (CONST CHAR8 *Arg, BOOLEAN IntoRecovery)
{
  EFI_STATUS              Status;
  CHAR16                  BootPartName[MAX_GPT_NAME_SIZE];
  PABL_TRAILING_BOOT_META Meta;

  if ((Arg != NULL) && (Arg[0] != '\0')) {
    FastbootFail ("Unknown command");
    return;
  }

  ZeroMem (BootPartName, sizeof (BootPartName));
  Status = ResolveBootPartitionForSlot (NULL, BootPartName,
                                        ARRAY_SIZE (BootPartName));
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to resolve active boot slot");
    return;
  }

  Status = ReadTrailingBootMeta (BootPartName, &Meta);
  if (Status == EFI_NOT_FOUND) {
    FastbootFail ("No trailing boot image flashed in active slot");
    return;
  }
  if (EFI_ERROR (Status)) {
    FastbootFail ("Trailing boot metadata invalid or corrupted");
    return;
  }

  ExitMenuKeysDetection ();
  FastbootOkay ("");
  WaitForTransferComplete ();
  if (IntoRecovery) {
    RequestBootToRecovery ();
  } else {
    RequestBootToAndroid ();
  }
  Finished = TRUE;
}

STATIC VOID
CmdOemBootAndroid (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  LaunchTrailingBootFromOem (Arg, FALSE);
}

STATIC VOID
CmdOemBootRecovery (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  LaunchTrailingBootFromOem (Arg, TRUE);
}

STATIC VOID
CmdOemToggleLogDisplay (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 ArgBuf[32];
  CONST CHAR8 *Ptr;
  BOOLEAN NewState;
  EFI_STATUS Status;

  if ((Arg != NULL) && (Arg[0] != '\0') && (Arg[0] != ' ')) {
    FastbootFail ("Unknown command");
    return;
  }

  if ((Arg == NULL) || (Arg[0] == '\0')) {
    FastbootOkay (IsScreenLogDisplayEnabled () ? "log-display: 1"
                                               : "log-display: 0");
    return;
  }

  Ptr = OemArgTrim (Arg, ArgBuf, sizeof (ArgBuf));
  if (*Ptr == '\0') {
    FastbootOkay (IsScreenLogDisplayEnabled () ? "log-display: 1"
                                               : "log-display: 0");
    return;
  }

  if (!AsciiStrCmp (Ptr, "1")) {
    NewState = TRUE;
  } else if (!AsciiStrCmp (Ptr, "0")) {
    NewState = FALSE;
  } else {
    FastbootFail ("Usage: fastboot oem toggle-log-display <0|1>");
    return;
  }

  Status = SetScreenLogDisplayEnabled (NewState);
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to persist log-display setting to misc");
    return;
  }

  AsciiStrCpyS (LogDisplayStr, sizeof (LogDisplayStr), NewState ? "yes" : "no");
  FastbootOkay (NewState ? "log-display: 1 (persistent)"
                         : "log-display: 0 (persistent)");
}

STATIC VOID
CmdOemRecordEarlyKlog (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 ArgBuf[32];
  CONST CHAR8 *Ptr;
  BOOLEAN NewState;
  EFI_STATUS Status;

  if ((Arg != NULL) && (Arg[0] != '\0') && (Arg[0] != ' ')) {
    FastbootFail ("Unknown command");
    return;
  }

  if ((Arg == NULL) || (Arg[0] == '\0')) {
    FastbootOkay (IsRecordEarlyKlogEnabled () ? "record-early-klog: 1"
                                              : "record-early-klog: 0");
    return;
  }

  Ptr = OemArgTrim (Arg, ArgBuf, sizeof (ArgBuf));
  if (*Ptr == '\0') {
    FastbootOkay (IsRecordEarlyKlogEnabled () ? "record-early-klog: 1"
                                              : "record-early-klog: 0");
    return;
  }

  if (!AsciiStrCmp (Ptr, "1")) {
    NewState = TRUE;
  } else if (!AsciiStrCmp (Ptr, "0")) {
    NewState = FALSE;
  } else {
    FastbootFail ("Usage: fastboot oem record-early-klog <0|1>");
    return;
  }

  Status = SetRecordEarlyKlogEnabled (NewState);
  if (EFI_ERROR (Status)) {
    FastbootFail ("Failed to persist record-early-klog setting to misc");
    return;
  }

  AsciiStrCpyS (RecordEarlyKlogStr, sizeof (RecordEarlyKlogStr), NewState ? "yes" : "no");
  FastbootOkay (NewState ? "record-early-klog: 1 (persistent)"
                         : "record-early-klog: 0 (persistent)");
}

#if (defined(ENABLE_DEVICE_CRITICAL_LOCK_UNLOCK_CMDS) ||                       \
     defined(ENABLE_UPDATE_PARTITIONS_CMDS))
STATIC UINT8
is_display_supported ( VOID )
{
  EFI_STATUS Status = EFI_SUCCESS;
  EfiQcomDisplayUtilsProtocol *pDisplayUtilProtocol;
  EFI_GUID DisplayUtilGUID = EFI_DISPLAYUTILS_PROTOCOL_GUID;
  EFI_DISPLAY_UTILS_PANEL_CONFIG_PARAMS PanelConfig;
  UINT32 Index = 0;
  UINT32 ParamSize = sizeof (PanelConfig);
  PanelConfig.uPanelIndex = Index;

  if (EFI_SUCCESS == gBS->LocateProtocol (&DisplayUtilGUID,
                                    NULL,
                                    (VOID **)&pDisplayUtilProtocol)) {
     Status = pDisplayUtilProtocol->DisplayUtilsGetProperty (
                                     EFI_DISPLAY_UTILS_PANEL_CONFIG,
                                    (VOID*)&PanelConfig, &ParamSize);
     if ( Status == EFI_NOT_FOUND ) {
       DEBUG ((EFI_D_VERBOSE, "Display is not supported\n"));
       return 0;
     }
   }
   DEBUG ((EFI_D_VERBOSE, "Display is enabled\n"));
   return 1;
}

STATIC VOID
SetDeviceUnlock (UINT32 Type, BOOLEAN State)
{
  BOOLEAN is_unlocked = FALSE;
  char response[MAX_RSP_SIZE] = {0};
  EFI_STATUS Status;

  if (Type == UNLOCK)
    is_unlocked = IsUnlocked ();
  else if (Type == UNLOCK_CRITICAL)
    is_unlocked = IsUnlockCritical ();
  if (State == is_unlocked) {
    AsciiSPrint (response, MAX_RSP_SIZE, "\tDevice already : %a",
                 (State ? "unlocked!" : "locked!"));
    FastbootFail (response);
    return;
  }

  /* If State is TRUE that means set the unlock to true */
  if (State && !IsAllowUnlock) {
    FastbootFail ("Flashing Unlock is not allowed\n");
    return;
  }

  if (GetAVBVersion () != AVB_LE &&
      is_display_supported () &&
      IsEnableDisplayMenuFlagSupported ()) {
    Status = DisplayUnlockMenu (Type, State);
    if (Status != EFI_SUCCESS) {
      FastbootFail ("Command not support: the display is not enabled");
      return;
    } else {
      FastbootOkay ("");
    }
  } else {
    Status = SetDeviceUnlockValue (Type, State);
    if (Status != EFI_SUCCESS) {
         AsciiSPrint (response, MAX_RSP_SIZE, "\tSet device %a failed: %r",
                  (State ? "unlocked!" : "locked!"), Status);
         FastbootFail (response);
         return;
    }
    FastbootOkay ("");
    if (GetAVBVersion () != AVB_LE &&
       !IsEnableDisplayMenuFlagSupported ()) {
      RebootDevice (RECOVERY_MODE);
    }
  }
}
#endif

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
STATIC VOID
CmdFlashingUnlock (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  SetDeviceUnlock (UNLOCK, TRUE);
}

STATIC VOID
CmdFlashingLock (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  SetDeviceUnlock (UNLOCK, FALSE);
}
#endif

#ifdef ENABLE_DEVICE_CRITICAL_LOCK_UNLOCK_CMDS
STATIC VOID
CmdFlashingLockCritical (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  SetDeviceUnlock (UNLOCK_CRITICAL, FALSE);
}

STATIC VOID
CmdFlashingUnLockCritical (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  SetDeviceUnlock (UNLOCK_CRITICAL, TRUE);
}
#endif

STATIC VOID
CmdOemEnableChargerScreen (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  EFI_STATUS Status;
  DEBUG ((EFI_D_INFO, "Enabling Charger Screen\n"));

  Status = EnableChargingScreen (TRUE);
  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to enable charger screen");
  } else {
    FastbootOkay ("");
  }
}

STATIC VOID
CmdOemDisableChargerScreen (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  EFI_STATUS Status;
  DEBUG ((EFI_D_INFO, "Disabling Charger Screen\n"));

  Status = EnableChargingScreen (FALSE);
  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to disable charger screen");
  } else {
    FastbootOkay ("");
  }
}

STATIC VOID
CmdOemOffModeCharger (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  CHAR8 *Ptr = NULL;
  CONST CHAR8 *Delim = " ";
  EFI_STATUS Status;
  BOOLEAN IsEnable = FALSE;
  CHAR8 Resp[MAX_RSP_SIZE] = "Set off mode charger: ";

  if (Arg) {
    Ptr = AsciiStrStr (Arg, Delim);
    if (Ptr) {
      Ptr++;
      if (!AsciiStrCmp (Ptr, "0"))
        IsEnable = FALSE;
      else if (!AsciiStrCmp (Ptr, "1"))
        IsEnable = TRUE;
      else {
        FastbootFail ("Invalid input entered");
        return;
      }
    } else {
      FastbootFail ("Enter fastboot oem off-mode-charge 0/1");
      return;
    }
  } else {
    FastbootFail ("Enter fastboot oem off-mode-charge 0/1");
    return;
  }

  AsciiStrnCatS (Resp, sizeof (Resp), Arg, AsciiStrLen (Arg));
  /* update charger_screen_enabled value for getvar command */
  Status = EnableChargingScreen (IsEnable);
  if (Status != EFI_SUCCESS) {
    AsciiStrnCatS (Resp, sizeof (Resp), ": failed", AsciiStrLen (": failed"));
    FastbootFail (Resp);
  } else {
    AsciiStrnCatS (Resp, sizeof (Resp), ": done", AsciiStrLen (": done"));
    FastbootOkay (Resp);
  }
}

STATIC EFI_STATUS
DisplaySetVariable (CHAR16 *VariableName, VOID *VariableValue, UINTN DataSize)
{
  EFI_STATUS Status = EFI_SUCCESS;
  BOOLEAN RTVariable = FALSE;
  EfiQcomDisplayUtilsProtocol *pDisplayUtilsProtocol = NULL;

  Status = gBS->LocateProtocol (&gQcomDisplayUtilsProtocolGuid,
                                NULL,
                                (VOID **)&pDisplayUtilsProtocol);
  if ((EFI_ERROR (Status)) ||
      (pDisplayUtilsProtocol == NULL)) {
    RTVariable = TRUE;
  } else if (pDisplayUtilsProtocol->Revision <  0x20000) {
    RTVariable = TRUE;
  } else {
    /* The display utils version for 0x20000 and above can support
       display protocol to get and set variable */
    Status = pDisplayUtilsProtocol->DisplayUtilsSetVariable (
          VariableName,
          (UINT8 *)VariableValue,
          DataSize,
          0);
  }

  if (RTVariable) {
    Status = gRT->SetVariable (VariableName,
                               &gQcomTokenSpaceGuid,
                               EFI_VARIABLE_RUNTIME_ACCESS |
                               EFI_VARIABLE_BOOTSERVICE_ACCESS |
                               EFI_VARIABLE_NON_VOLATILE,
                               DataSize,
                               (VOID *)VariableValue);
  }

  if (Status == EFI_NOT_FOUND) {
    // EFI_NOT_FOUND is not an error for retail case.
    Status = EFI_SUCCESS;
  } else if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_VERBOSE,
        "Display set variable failed with status(%d)!\n", Status));
  }

  return Status;
}

STATIC EFI_STATUS
DisplayGetVariable (CHAR16 *VariableName, VOID *VariableValue, UINTN *DataSize)
{
  EFI_STATUS Status = EFI_SUCCESS;
  BOOLEAN RTVariable = FALSE;
  EfiQcomDisplayUtilsProtocol *pDisplayUtilsProtocol = NULL;

  Status = gBS->LocateProtocol (&gQcomDisplayUtilsProtocolGuid,
                                NULL,
                                (VOID **)&pDisplayUtilsProtocol);
  if ((EFI_ERROR (Status)) ||
      (pDisplayUtilsProtocol == NULL)) {
    RTVariable = TRUE;
  } else if (pDisplayUtilsProtocol->Revision <  0x20000) {
    RTVariable = TRUE;
  } else {
    /* The display utils version for 0x20000 and above can support
       display protocol to get and set variable */
    Status = pDisplayUtilsProtocol->DisplayUtilsGetVariable (
          VariableName,
          (UINT8 *)VariableValue,
          DataSize,
          0);
  }

  if (RTVariable) {
    Status = gRT->GetVariable (VariableName,
                               &gQcomTokenSpaceGuid,
                               NULL,
                               DataSize,
                               (VOID *)VariableValue);
  }

  if (Status == EFI_NOT_FOUND) {
    // EFI_NOT_FOUND is not an error for retail case.
    Status = EFI_SUCCESS;
  } else if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_VERBOSE,
        "Display get variable failed with status(%d)!\n", Status));
  }

  return Status;
}

STATIC VOID
CmdOemSetHwFenceValue (CONST CHAR8 *arg, VOID *data, UINT32 Size)
{
  EFI_STATUS Status;
  CHAR8 Resp[MAX_RSP_SIZE] = "Set HW fence value: ";
  CHAR8 HwFenceValue[MAX_DISPLAY_PANEL_OVERRIDE] = " msm_hw_fence.enable=";
  INTN Pos = 0;

  for (Pos = 0; Pos < AsciiStrLen (arg); Pos++) {
    if (arg[Pos] == ' ') {
      arg++;
      Pos--;
    } else {
      break;
    }
  }

  AsciiStrnCatS (HwFenceValue,
                 MAX_DISPLAY_PANEL_OVERRIDE,
                 arg,
                 AsciiStrLen (arg));

  Status = gRT->SetVariable ((CHAR16 *)L"HwFenceConfiguration",
                               &gQcomTokenSpaceGuid,
                               EFI_VARIABLE_RUNTIME_ACCESS |
                               EFI_VARIABLE_BOOTSERVICE_ACCESS |
                               EFI_VARIABLE_NON_VOLATILE,
                               AsciiStrLen (HwFenceValue),
                               (VOID *)HwFenceValue);

  if (EFI_ERROR (Status)) {
    AsciiStrnCatS (Resp, sizeof (Resp), ": failed!", AsciiStrLen (": failed!"));
    FastbootFail (Resp);
  } else {
    AsciiStrnCatS (Resp, sizeof (Resp), ": done", AsciiStrLen (": done"));
    FastbootOkay (Resp);
  }
}

STATIC VOID
CmdOemSetGpuPreemptionValue (CONST CHAR8 *arg, VOID *data, UINT32 Size)
{
  EFI_STATUS Status;
  CHAR8 Resp[MAX_RSP_SIZE] = "Set GPU HW Preemption: ";
  CHAR8 GpuPreemptionValue[MAX_GPU_CONFIG_OVERRIDE] =
          " msm_kgsl.preempt_enable=";
  INTN Pos = 0;

  for (Pos = 0; Pos < AsciiStrLen (arg); Pos++) {
    if (arg[Pos] == ' ') {
      arg++;
      Pos--;
    } else {
      break;
    }
  }

  AsciiStrnCatS (GpuPreemptionValue,
                 MAX_GPU_CONFIG_OVERRIDE,
                 arg,
                 AsciiStrLen (arg));

  Status = gRT->SetVariable ((CHAR16 *)L"GpuConfiguration",
                               &gQcomTokenSpaceGuid,
                               EFI_VARIABLE_RUNTIME_ACCESS |
                               EFI_VARIABLE_BOOTSERVICE_ACCESS |
                               EFI_VARIABLE_NON_VOLATILE,
                               AsciiStrLen (GpuPreemptionValue),
                               (VOID *)GpuPreemptionValue);

  if (EFI_ERROR (Status)) {
    AsciiStrnCatS (Resp, sizeof (Resp), ": failed!", AsciiStrLen (": failed!"));
    FastbootFail (Resp);
  } else {
    AsciiStrnCatS (Resp, sizeof (Resp), ": done", AsciiStrLen (": done"));
    FastbootOkay (Resp);
  }
}

STATIC VOID
CmdOemAudioFrameWork (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  EFI_STATUS Status;

  if (Arg[0] == ' ') {
     Arg++;
  }

  Status = StoreAudioFrameWork (Arg, AsciiStrLen (Arg));
  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to store Audio framework");
  } else {
    FastbootOkay ("");
  }
}

STATIC VOID
CmdOemSelectDisplayPanel (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  EFI_STATUS Status;
  CHAR8 resp[MAX_RSP_SIZE] = "Selecting Panel: ";
  CHAR8 DisplayPanelStr[MAX_DISPLAY_PANEL_OVERRIDE] = "";
  CHAR8 DisplayPanelStrExist[MAX_DISPLAY_PANEL_OVERRIDE] = "";
  INTN Pos = 0;
  UINTN CurStrLen = 0;
  UINTN TotalStrLen = 0;
  BOOLEAN Append = FALSE;

  for (Pos = 0; Pos < AsciiStrLen (arg); Pos++) {
    if (arg[Pos] == ' ') {
      arg++;
      Pos--;
    } else if (arg[Pos] == ':') {
      Append = TRUE;
    } else {
      break;
    }
  }

  if (Append) {
    CurStrLen = sizeof (DisplayPanelStrExist) / sizeof (CHAR8);

    Status = DisplayGetVariable ((CHAR16 *)L"DisplayPanelOverride",
                                 (VOID *)DisplayPanelStrExist,
                                 &CurStrLen);
    TotalStrLen = CurStrLen + AsciiStrLen (arg);

    if ((EFI_SUCCESS == Status) &&
        (0 != CurStrLen) &&
        (TotalStrLen < MAX_DISPLAY_PANEL_OVERRIDE)) {
      AsciiStrnCatS (DisplayPanelStr,
                     MAX_DISPLAY_PANEL_OVERRIDE,
                     DisplayPanelStrExist,
                     CurStrLen);
      DEBUG ((EFI_D_INFO, "existing panel name (%a)\n", DisplayPanelStr));
    }
  }

  AsciiStrnCatS (DisplayPanelStr,
                 MAX_DISPLAY_PANEL_OVERRIDE,
                 arg,
                 AsciiStrLen (arg));

  /* Update the environment variable with the selected panel */
  Status = DisplaySetVariable ((CHAR16 *)L"DisplayPanelOverride",
                               (VOID *)DisplayPanelStr,
                               AsciiStrLen (DisplayPanelStr));

  if (EFI_ERROR (Status)) {
    AsciiStrnCatS (resp, sizeof (resp), ": failed", AsciiStrLen (": failed"));
    FastbootFail (resp);
  } else {
    AsciiStrnCatS (resp, sizeof (resp), ": done", AsciiStrLen (": done"));
    FastbootOkay (resp);
  }
}

#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
STATIC VOID
CmdFlashingGetUnlockAbility (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  CHAR8 UnlockAbilityInfo[MAX_RSP_SIZE];

  AsciiSPrint (UnlockAbilityInfo, sizeof (UnlockAbilityInfo),
               "get_unlock_ability: %d", IsAllowUnlock);
  FastbootInfo (UnlockAbilityInfo);
  WaitForTransferComplete ();
  AsciiSPrint (UnlockAbilityInfo, sizeof (UnlockAbilityInfo),
               "Allow RPMB operations: %a",
               mAllowRpmbOperations ? "true" : "false");
  FastbootInfo (UnlockAbilityInfo);
  WaitForTransferComplete ();
  FastbootOkay ("");
}
#endif

#if HIBERNATION_SUPPORT_NO_AES
STATIC VOID
CmdGoldenSnapshot (CONST CHAR8 *Arg, VOID *Data, UINT32 Size)
{
  EFI_STATUS Status;
  CHAR8 *Ptr = NULL;
  CONST CHAR8 *Delim = " ";

  if (Arg) {
    /* Expect a string "enable" or "disable" */
    if (((AsciiStrLen (Arg)) < 7)
        ||
        ((AsciiStrLen (Arg)) > 8) ) {
      FastbootFail ("Invalid input entered");
      return;
    }
    Ptr = AsciiStrStr (Arg, Delim);
    Ptr++;
  } else {
    FastbootFail ("Invalid input entered");
    return;
  }

  if (!AsciiStrCmp (Ptr, "enable")) {
    /* Set a magic value 200 to denote if it is golden image */
    Status = SetSnapshotGolden (200);
  }
  else if (!AsciiStrCmp (Ptr, "disable")) {
    Status = SetSnapshotGolden (0);
  }
  else {
    FastbootFail ("Invalid input entered");
    return;
  }

  if (Status != EFI_SUCCESS) {
    FastbootFail ("Failed to update golden-snapshot flag");
  }
  else {
    FastbootOkay ("Golden-snapshot flag updated");
  }
   return;
}
#endif

STATIC VOID
CmdOemDevinfo (CONST CHAR8 *arg, VOID *data, UINT32 sz)
{
  CHAR8 DeviceInfo[MAX_RSP_SIZE];

  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Verity mode: %a",
               IsEnforcing () ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();
  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Device unlocked: %a",
               IsUnlocked () ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();
  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Device critical unlocked: %a",
               IsUnlockCritical () ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();
  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Charger screen enabled: %a",
               IsChargingScreenEnable () ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();
  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "RPMB operations allowed: %a",
               mAllowRpmbOperations ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();
  AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Critical flash allowed: %a",
               mAllowCriticalFlash ? "true" : "false");
  FastbootInfo (DeviceInfo);
  WaitForTransferComplete ();

  if (IsHibernationEnabled ()) {
    AsciiSPrint (DeviceInfo, sizeof (DeviceInfo), "Erase swap on restore: %a",
                 IsSnapshotGolden () ? "true" : "false");
    FastbootInfo (DeviceInfo);
    WaitForTransferComplete ();
  }

  FastbootOkay ("");
}

STATIC EFI_STATUS
AcceptCmdTimerInit (IN UINT64 Size, IN CHAR8 *Data)
{
  EFI_STATUS Status = EFI_SUCCESS;
  CmdInfo *AcceptCmdInfo = NULL;
  EFI_EVENT CmdEvent = NULL;

  AcceptCmdInfo = AllocateZeroPool (sizeof (CmdInfo));
  if (!AcceptCmdInfo)
    return EFI_OUT_OF_RESOURCES;

  AcceptCmdInfo->Size = Size;
  AcceptCmdInfo->Data = Data;

  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                             AcceptCmdHandler, AcceptCmdInfo, &CmdEvent);

  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (CmdEvent, TimerRelative, 100000);
  }

  if (EFI_ERROR (Status)) {
    FreePool (AcceptCmdInfo);
    AcceptCmdInfo = NULL;
  }

  return Status;
}

STATIC VOID
AcceptCmdHandler (IN EFI_EVENT Event, IN VOID *Context)
{
  CmdInfo *AcceptCmdInfo = Context;

  if (Event) {
    gBS->SetTimer (Event, TimerCancel, 0);
    gBS->CloseEvent (Event);
  }

  AcceptCmd (AcceptCmdInfo->Size, AcceptCmdInfo->Data);
  FreePool (AcceptCmdInfo);
  AcceptCmdInfo = NULL;
}

STATIC VOID
AcceptCmd (IN UINT64 Size, IN CHAR8 *Data)
{
  EFI_STATUS Status = EFI_SUCCESS;
  FASTBOOT_CMD *cmd;
  UINT32 BatteryVoltage = 0;
  STATIC BOOLEAN IsFirstEraseFlash;
  CHAR8 FlashResultStr[MAX_RSP_SIZE] = "\0";

  if (!Data) {
    FastbootFail ("Invalid input command");
    return;
  }
  if (Size > MAX_FASTBOOT_COMMAND_SIZE)
    Size = MAX_FASTBOOT_COMMAND_SIZE;
  Data[Size] = '\0';

  DEBUG ((EFI_D_INFO, "Handling Cmd: %a\n", Data));

  if (!IsDisableParallelDownloadFlash ()) {
    /* Wait for flash finished before next command */
    if (AsciiStrnCmp (Data, "download", AsciiStrLen ("download"))) {
      StopUsbTimer ();
      if (!IsFlashComplete &&
          !IsUseMThreadParallel ()) {
        Status = AcceptCmdTimerInit (Size, Data);
        if (Status == EFI_SUCCESS) {
          return;
        }
      }
    }

    /* Check last flash result */
    if (FlashResult != EFI_SUCCESS) {
      AsciiSPrint (FlashResultStr, MAX_RSP_SIZE, "%a : %r",
                 "Error: Last flash failed", FlashResult);

      DEBUG ((EFI_D_ERROR, "%a\n", FlashResultStr));
      if (!AsciiStrnCmp (Data, "flash", AsciiStrLen ("flash")) ||
          !AsciiStrnCmp (Data, "download", AsciiStrLen ("download"))) {
        FastbootFail (FlashResultStr);
        FlashResult = EFI_SUCCESS;
        return;
      }
    }
  }

  if (FixedPcdGetBool (EnableBatteryVoltageCheck)) {
    /* Check battery voltage before erase or flash image
     * It gets partition type once when to flash or erase image,
     * for sparse image, it calls flash command more than once, it's
     * no need to check the battery voltage at every time, it's risky
     * to stop the update when the image is half-flashed.
     */
    if (IsFirstEraseFlash) {
      if (!AsciiStrnCmp (Data, "erase", AsciiStrLen ("erase")) ||
          !AsciiStrnCmp (Data, "flash", AsciiStrLen ("flash"))) {
        if (!TargetBatterySocOk (&BatteryVoltage)) {
          DEBUG ((EFI_D_VERBOSE, "fastboot: battery voltage: %d\n",
                  BatteryVoltage));
          FastbootFail ("Warning: battery's capacity is very low\n");
          return;
        }
        IsFirstEraseFlash = FALSE;
      }
    } else if (!AsciiStrnCmp (Data, "getvar:partition-type",
                              AsciiStrLen ("getvar:partition-type"))) {
      IsFirstEraseFlash = TRUE;
    }
  }

  for (cmd = cmdlist; cmd; cmd = cmd->next) {
    if (AsciiStrnCmp (Data, cmd->prefix, cmd->prefix_len))
      continue;

    cmd->handle ((CONST CHAR8 *)Data + cmd->prefix_len, (VOID *)mUsbDataBuffer,
                 (UINT32)mBytesReceivedSoFar);
    return;
  }
  DEBUG ((EFI_D_ERROR, "\nFastboot Send Fail\n"));
  FastbootFail ("unknown command");
}

STATIC VOID
CheckPartitionFsSignature (IN CHAR16 *PartName,
                           OUT FS_SIGNATURE *FsSignature)
{
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 BlkSz = 0;
  CHAR8 *FsSuperBlk = NULL;
  CHAR8 *FsSuperBlkBuffer = NULL;
  UINT32 SuperBlkLba = 0;

  *FsSignature = UNKNOWN_FS_SIGNATURE;

  Status = PartitionGetInfo (PartName, &BlockIo, &Handle);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to Info for %s partition\n", PartName));
    return;
  }
  if (!BlockIo) {
    DEBUG ((EFI_D_ERROR, "BlockIo for %s is corrupted\n", PartName));
    return;
  }

  BlkSz = BlockIo->Media->BlockSize;
  FsSuperBlkBuffer = AllocateZeroPool (BlkSz);
  if (!FsSuperBlkBuffer) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate buffer for superblock %s\n",
                            PartName));
    return;
  }
  FsSuperBlk = FsSuperBlkBuffer;
  SuperBlkLba = (FS_SUPERBLOCK_OFFSET / BlkSz);

  BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId,
                           SuperBlkLba,
                           BlkSz, FsSuperBlkBuffer);

  /* If superblklba is 0, it means super block is part of first block read */
  if (SuperBlkLba == 0) {
    FsSuperBlk += FS_SUPERBLOCK_OFFSET;
  }

  if (*((UINT16 *)&FsSuperBlk[EXT_MAGIC_OFFSET_SB]) == (UINT16)EXT_FS_MAGIC) {
    DEBUG ((EFI_D_VERBOSE, "%s Found EXT FS type\n", PartName));
    *FsSignature = EXT_FS_SIGNATURE;
  } else if (*((UINT32 *)&FsSuperBlk[F2FS_MAGIC_OFFSET_SB]) ==
              (UINT32)F2FS_FS_MAGIC) {
      DEBUG ((EFI_D_VERBOSE, "%s Found F2FS FS type\n", PartName));
      *FsSignature = F2FS_FS_SIGNATURE;
    } else {
        DEBUG ((EFI_D_VERBOSE, "%s No Known FS type Found\n", PartName));
  }

  if (FsSuperBlkBuffer) {
     FreePool (FsSuperBlkBuffer);
  }
  return;
}

STATIC EFI_STATUS
GetPartitionType (IN CHAR16 *PartName, OUT CHAR8 * PartType)
{
  UINT32 LoopCounter;
  CHAR8 AsciiPartName[MAX_GET_VAR_NAME_SIZE];
  FS_SIGNATURE FsSignature;

  if (PartName == NULL ||
      PartType == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid parameters to GetPartitionType\n"));
    return EFI_INVALID_PARAMETER;
  }

  /* By default copy raw to response */
  AsciiStrnCpyS (PartType, MAX_GET_VAR_NAME_SIZE,
                  RAW_FS_STR, AsciiStrLen (RAW_FS_STR));
  UnicodeStrToAsciiStrS (PartName, AsciiPartName, MAX_GET_VAR_NAME_SIZE);

  /* Mark partition type for hard-coded partitions only */
  for (LoopCounter = 0; LoopCounter < ARRAY_SIZE (part_info); LoopCounter++) {
    /* Check if its a hardcoded partition type */
    if (!AsciiStrnCmp ((CONST CHAR8 *) AsciiPartName,
                          part_info[LoopCounter].part_name,
                          AsciiStrLen (part_info[LoopCounter].part_name))) {
      /* Check filesystem type present on partition */
      CheckPartitionFsSignature (PartName, &FsSignature);
      switch (FsSignature) {
        case EXT_FS_SIGNATURE:
          AsciiStrnCpyS (PartType, MAX_GET_VAR_NAME_SIZE, EXT_FS_STR,
                          AsciiStrLen (EXT_FS_STR));
          break;
        case F2FS_FS_SIGNATURE:
          AsciiStrnCpyS (PartType, MAX_GET_VAR_NAME_SIZE, F2FS_FS_STR,
                          AsciiStrLen (F2FS_FS_STR));
          break;
        case UNKNOWN_FS_SIGNATURE:
          /* Copy default hardcoded type in case unknown partition type */
          AsciiStrnCpyS (PartType, MAX_GET_VAR_NAME_SIZE,
                          part_info[LoopCounter].type_response,
                          AsciiStrLen (part_info[LoopCounter].type_response));
      }
    }
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
GetPartitionSizeViaName (IN CHAR16 *PartName, OUT CHAR8 * PartSize)
{
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  UINT64 PartitionSize;

  Status = PartitionGetInfo (PartName, &BlockIo, &Handle);
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  if (!BlockIo) {
    DEBUG ((EFI_D_ERROR, "BlockIo for %s is corrupted\n", PartName));
    return EFI_VOLUME_CORRUPTED;
  }

  PartitionSize = GetPartitionSize (BlockIo);
  if (!PartitionSize) {
    return EFI_BAD_BUFFER_SIZE;
  }

  AsciiSPrint (PartSize, MAX_RSP_SIZE, "0x%llx", PartitionSize);
  return EFI_SUCCESS;

}

STATIC EFI_STATUS
PublishGetVarPartitionInfo (
                            IN struct GetVarPartitionInfo *PublishedPartInfo,
                            IN UINT32 NumParts)
{
  UINT32 PtnLoopCount;
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  EFI_STATUS RetStatus = EFI_SUCCESS;
  CHAR16 *PartitionNameUniCode = NULL;
  BOOLEAN PublishType;
  BOOLEAN PublishSize;

  /* Clear Published Partition Buffer */
  gBS->SetMem (PublishedPartInfo,
          sizeof (struct GetVarPartitionInfo) * MAX_NUM_PARTITIONS, 0);

  /* Loop will go through each partition entry
     and publish info for all partitions.*/
  for (PtnLoopCount = 0; PtnLoopCount < NumParts; PtnLoopCount++) {
    PublishType = FALSE;
    PublishSize = FALSE;
    PartitionNameUniCode = PtnEntries[PtnLoopCount].PartEntry.PartitionName;
    /* Skip Null/last partition */
    if (PartitionNameUniCode[0] == '\0') {
      continue;
    }
    Status = UnicodeStrToAsciiStrS (
        PtnEntries[PtnLoopCount].PartEntry.PartitionName,
        (CHAR8 *)PublishedPartInfo[PtnLoopCount].part_name,
        sizeof (PublishedPartInfo[PtnLoopCount].part_name));
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_VERBOSE,
              "Skipping static var publish for long partition name: %s\n",
              PartitionNameUniCode));
      continue;
    }

    /* Fill partition size variable and response string */
    AsciiStrnCpyS (PublishedPartInfo[PtnLoopCount].getvar_size_str,
                      sizeof (PublishedPartInfo[PtnLoopCount].getvar_size_str),
                      "partition-size:",
                      AsciiStrLen ("partition-size:"));
    Status = AsciiStrnCatS (
                            PublishedPartInfo[PtnLoopCount].getvar_size_str,
                            sizeof (PublishedPartInfo[PtnLoopCount].getvar_size_str),
                            PublishedPartInfo[PtnLoopCount].part_name,
                            AsciiStrLen (
                              PublishedPartInfo[PtnLoopCount].part_name));
    if (!EFI_ERROR (Status)) {
      Status = GetPartitionSizeViaName (
                            PartitionNameUniCode,
                            PublishedPartInfo[PtnLoopCount].size_response);
      if (Status == EFI_SUCCESS) {
        PublishSize = TRUE;
      }
    }

    /* Fill partition type variable and response string */
    AsciiStrnCpyS (PublishedPartInfo[PtnLoopCount].getvar_type_str,
                    sizeof (PublishedPartInfo[PtnLoopCount].getvar_type_str),
                    "partition-type:",
                    AsciiStrLen ("partition-type:"));
    Status = AsciiStrnCatS (
                              PublishedPartInfo[PtnLoopCount].getvar_type_str,
                              sizeof (PublishedPartInfo[PtnLoopCount].getvar_type_str),
                              PublishedPartInfo[PtnLoopCount].part_name,
                              AsciiStrLen (
                                PublishedPartInfo[PtnLoopCount].part_name));
    if (!EFI_ERROR (Status)) {
      Status = GetPartitionType (
                            PartitionNameUniCode,
                            PublishedPartInfo[PtnLoopCount].type_response);
      if (Status == EFI_SUCCESS) {
        PublishType = TRUE;
      }
    }

    if (PublishSize) {
      FastbootPublishVar (PublishedPartInfo[PtnLoopCount].getvar_size_str,
                              PublishedPartInfo[PtnLoopCount].size_response);
    } else {
        DEBUG ((EFI_D_ERROR, "Error Publishing size info for %s partition\n",
                                                        PartitionNameUniCode));
        RetStatus = EFI_INVALID_PARAMETER;
    }

    if (PublishType) {
      FastbootPublishVar (PublishedPartInfo[PtnLoopCount].getvar_type_str,
                              PublishedPartInfo[PtnLoopCount].type_response);
    } else {
        DEBUG ((EFI_D_ERROR, "Error Publishing type info for %s partition\n",
                                                        PartitionNameUniCode));
        RetStatus = EFI_INVALID_PARAMETER;
    }
  }
  return RetStatus;
}

STATIC EFI_STATUS
ReadAllowUnlockValue (UINT32 *IsAllowUnlock)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  EFI_HANDLE *Handle = NULL;
  UINT8 *Buffer;

  Status = PartitionGetInfo ((CHAR16 *)L"frp", &BlockIo, &Handle);
  if (Status != EFI_SUCCESS)
    return Status;

  if (!BlockIo)
    return EFI_NOT_FOUND;

  Buffer = AllocateZeroPool (BlockIo->Media->BlockSize);
  if (!Buffer) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate memory for unlock value \n"));
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId,
                                BlockIo->Media->LastBlock,
                                BlockIo->Media->BlockSize, Buffer);
  if (Status != EFI_SUCCESS)
    goto Exit;

  /* IsAllowUnlock value stored at the LSB of last byte*/
  *IsAllowUnlock = Buffer[BlockIo->Media->BlockSize - 1] & 0x01;

Exit:
  FreePool (Buffer);
  return Status;
}

/* Registers all Stock commands, Publishes all stock variables
 * and partitiion sizes. base and size are the respective parameters
 * to the Fastboot Buffer used to store the downloaded image for flashing
 */
STATIC EFI_STATUS
FastbootCommandSetup (IN VOID *Base, IN UINT64 Size)
{
  EFI_STATUS Status;
  CHAR8 HWPlatformBuf[MAX_RSP_SIZE] = "\0";
  CHAR8 DeviceType[MAX_RSP_SIZE] = "\0";
  BOOLEAN BatterySocOk = FALSE;
  UINT32 BatteryVoltage = 0;
  UINT32 PartitionCount = 0;
  BOOLEAN MultiSlotBoot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");
  MemCardType Type = UNKNOWN;
  VirtualAbMergeStatus SnapshotMergeStatus;

  mDataBuffer = Base;
  mNumDataBytes = Size;
  mFlashNumDataBytes = Size;
  mUsbDataBuffer = Base;

  mFlashDataBuffer = (CheckRootDeviceType () == NAND) ?
                           Base : (Base + MaxDownLoadSize);

  /* Find all Software Partitions in the User Partition */
  UINT32 i;
  UINT32 BlkSize = 0;
  DeviceInfo *DevInfoPtr = NULL;

  struct FastbootCmdDesc cmd_list[] = {
      /* By Default enable list is empty */
      {"", NULL},
/*CAUTION(High): Enabling these commands will allow changing the partitions
 *like system,userdata,cachec etc...
 */
#ifdef ENABLE_UPDATE_PARTITIONS_CMDS
      {"flash:", CmdFlash},
      {"erase:", CmdErase},
      {"set_active", CmdSetActive},
      {"flashing get_unlock_ability", CmdFlashingGetUnlockAbility},
      {"flashing unlock", CmdFlashingUnlock},
      {"flashing lock", CmdFlashingLock},
#endif
/*
 *CAUTION(CRITICAL): Enabling these commands will allow changes to bootimage.
 */
#ifdef ENABLE_DEVICE_CRITICAL_LOCK_UNLOCK_CMDS
      {"flashing unlock_critical", CmdFlashingUnLockCritical},
      {"flashing lock_critical", CmdFlashingLockCritical},
#endif
/*
 *CAUTION(CRITICAL): Enabling this command will allow boot with different
 *bootimage.
 */
#ifdef ENABLE_BOOT_CMD
      {"boot", CmdBoot},
#endif
      {"oem enable-charger-screen", CmdOemEnableChargerScreen},
      {"oem disable-charger-screen", CmdOemDisableChargerScreen},
      {"oem off-mode-charge", CmdOemOffModeCharger},
      {"oem select-display-panel", CmdOemSelectDisplayPanel},
      {"oem set-hw-fence-value", CmdOemSetHwFenceValue},
      {"oem set-gpu-preemption", CmdOemSetGpuPreemptionValue},
      {"oem device-info", CmdOemDevinfo},
      {"oem reboot-post-abl", CmdOemRebootPostAbl},
      {"oem reboot-edl", CmdOemRebootEdl},
      {"oem boot-android", CmdOemBootAndroid},
      {"oem boot-recovery", CmdOemBootRecovery},
      {"oem toggle-log-display", CmdOemToggleLogDisplay},
      {"oem record-early-klog", CmdOemRecordEarlyKlog},
      {"oem allow-rpmb-operations", CmdOemAllowRpmbOperations},
      {"oem allow-critical-flash", CmdOemAllowCriticalFlash},
      {"oem clearindex", CmdOemClearIndex},
      {"oem toggle-region", CmdOemToggleRegion},
      {"oem oemowninfo-get", CmdOemOwnInfoGet},
      {"oem verify-oem-rot", CmdOemVerifyOemRot},
#if HIBERNATION_SUPPORT_NO_AES
      {"oem golden-snapshot", CmdGoldenSnapshot},
#endif
      {"continue", CmdContinue},
      {"reboot", CmdReboot},
      {"reboot-bootloader", CmdRebootBootloader},
      {"getvar:", CmdGetVar},
      {"download:", CmdDownload},
      {"fetch:", CmdFetch},
      {"oem audio-framework", CmdOemAudioFrameWork},
  };

  /* Register the commands only for non-user builds */
  Status = BoardSerialNum (StrSerialNum, sizeof (StrSerialNum));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Finding board serial num: %x\n", Status));
    return Status;
  }
  /* Publish getvar variables */
  FastbootPublishVar ("kernel", "uefi");
  AsciiSPrint (MaxDownloadSizeStr,
                  sizeof (MaxDownloadSizeStr), "%ld", MaxDownLoadSize);
  FastbootPublishVar ("max-download-size", MaxDownloadSizeStr);
  AsciiSPrint (MaxFetchSizeStr,
                  sizeof (MaxFetchSizeStr), "0x%lx", (UINT64)MAX_FETCH_SIZE);
  FastbootPublishVar ("max-fetch-size", MaxFetchSizeStr);
  FastbootPublishVar ("allow-rpmb-operations", AllowRpmbOpsStr);
  FastbootPublishVar ("allow-critical-flash", AllowCriticalFlashStr);
  AsciiStrCpyS (LogDisplayStr, sizeof (LogDisplayStr),
                IsScreenLogDisplayEnabled () ? "yes" : "no");
  FastbootPublishVar ("log-display", LogDisplayStr);
  AsciiStrCpyS (RecordEarlyKlogStr, sizeof (RecordEarlyKlogStr),
                IsRecordEarlyKlogEnabled () ? "yes" : "no");
  FastbootPublishVar ("record-early-klog", RecordEarlyKlogStr);
  RefreshTrailingBootVars ();
  FastbootPublishVar ("trailing-boot", TrailingBootVarStr);
  FastbootPublishVar ("primary-boot-os", PrimaryBootOsVarStr);
  FastbootPublishVar ("oem-rot-status", OemRotStatusStr);
  FastbootPublishVar ("oem-rot-source", OemRotSourceStr);
  FastbootPublishVar ("oem-rot-pk-len", OemRotPkLenStr);
  FastbootPublishVar ("oem-rot-pk-sha256", OemRotPkSha256Str);
  FastbootPublishVar ("oem-rot-digest-sha256", OemRotDigestSha256Str);
  FastbootPublishVar ("oem-rot-os-ver", OemRotOsVerStr);
  FastbootPublishVar ("oem-rot-spl", OemRotSplStr);
  FastbootPublishVar ("oem-rot-frs", OemRotFrsStr);
  if (MultiSlotBoot) {
    FastbootPublishVar ("has-slot:kernel_boot", "yes");
    FastbootPublishVar ("partition-type:kernel_boot_a", "raw");
    FastbootPublishVar ("partition-type:kernel_boot_b", "raw");
    FastbootPublishVar ("has-slot:pabl_fb", "yes");
    FastbootPublishVar ("partition-type:pabl_fb_a", "raw");
    FastbootPublishVar ("partition-type:pabl_fb_b", "raw");
    FastbootPublishVar ("has-slot:raw_boot", "yes");
    FastbootPublishVar ("partition-type:raw_boot_a", "raw");
    FastbootPublishVar ("partition-type:raw_boot_b", "raw");
  } else {
    FastbootPublishVar ("has-slot:kernel_boot", "no");
    FastbootPublishVar ("partition-type:kernel_boot", "raw");
    FastbootPublishVar ("has-slot:pabl_fb", "no");
    FastbootPublishVar ("partition-type:pabl_fb", "raw");
    FastbootPublishVar ("has-slot:raw_boot", "no");
    FastbootPublishVar ("partition-type:raw_boot", "raw");
  }
  FastbootPublishVar ("is-userspace", "no");
  FastbootPublishVar ("serialno", StrSerialNum);
  FastbootPublishVar ("devinfo-source", GetDeviceInfoSourceString ());
  {
    INT32 RbIdx;
    UINT64 RollbackVal = 0;
    BOOLEAN IsRpmbSource = (GetDeviceInfoSource () == DEVICE_INFO_SOURCE_RPMB);

    for (RbIdx = MAX_VB_PARTITIONS - 1; RbIdx >= 0; RbIdx--) {
      AsciiSPrint (RollbackIndexVar[RbIdx], sizeof (RollbackIndexVar[RbIdx]),
                   "rollback-index:%u", (UINT32)RbIdx);
      if (IsRpmbSource &&
          !EFI_ERROR (ReadRollbackIndex ((UINT32)RbIdx, &RollbackVal))) {
        AsciiSPrint (RollbackIndexVal[RbIdx], sizeof (RollbackIndexVal[RbIdx]),
                     "%lu", RollbackVal);
      } else {
        AsciiStrCpyS (RollbackIndexVal[RbIdx], sizeof (RollbackIndexVal[RbIdx]),
                      "unavailable");
      }
      FastbootPublishVar (RollbackIndexVar[RbIdx], RollbackIndexVal[RbIdx]);
    }
  }
  FastbootPublishVar ("imei1", "NotSupport!");
  FastbootPublishVar ("imei2", "NotSupport!");
  FastbootPublishVar ("meid", "NotSupport!");

  AsciiSPrint (FullProduct, sizeof (FullProduct), "%a", PRODUCT_NAME);
  FastbootPublishVar ("product", FullProduct);
  FastbootPublishVar ("secure", IsSecureBootEnabled () ? "yes" : "no");
  if (MultiSlotBoot) {
    /*Find ActiveSlot, bydefault _a will be the active slot
     *Populate MultiSlotMeta data will publish fastboot variables
     *like slot_successful, slot_unbootable,slot_retry_count and
     *CurrenSlot, these can modified using fastboot set_active command
     */
    FindPtnActiveSlot ();
    PopulateMultislotMetadata ();
    DEBUG ((EFI_D_VERBOSE, "Multi Slot boot is supported\n"));
  }

  GetPartitionCount (&PartitionCount);
  Status = PublishGetVarPartitionInfo (PublishedPartInfo, PartitionCount);
  if (Status != EFI_SUCCESS)
    DEBUG ((EFI_D_ERROR, "Failed to publish part info for all partitions\n"));
  BoardHwPlatformName (HWPlatformBuf, sizeof (HWPlatformBuf));
  GetRootDeviceType (DeviceType, sizeof (DeviceType));
  AsciiSPrint (StrVariant, sizeof (StrVariant), "%a %a", HWPlatformBuf,
               DeviceType);
  FastbootPublishVar ("variant", StrVariant);
  GetPageSize (&BlkSize);
  AsciiSPrint (LogicalBlkSizeStr, sizeof (LogicalBlkSizeStr), " 0x%x", BlkSize);
  FastbootPublishVar ("logical-block-size", LogicalBlkSizeStr);
  Type = CheckRootDeviceType ();
  if (Type == NAND) {
    BlkSize = NAND_PAGES_PER_BLOCK * BlkSize;
  }

  AsciiSPrint (EraseBlkSizeStr, sizeof (EraseBlkSizeStr), " 0x%x", BlkSize);
  FastbootPublishVar ("erase-block-size", EraseBlkSizeStr);
  GetDevInfo (&DevInfoPtr);
  FastbootPublishVar ("version-bootloader", DevInfoPtr->bootloader_version);
  FastbootPublishVar ("version-baseband", DevInfoPtr->radio_version);
  FastbootPublishVar ("pabl-fb-version", PABL_FB_VERSION_NAME);
  FastbootPublishVar ("pabl-fb-version-code", PABL_FB_VERSION_CODE_STR);
  BatterySocOk = TargetBatterySocOk (&BatteryVoltage);
  AsciiSPrint (StrBatteryVoltage, sizeof (StrBatteryVoltage), "%d",
               BatteryVoltage);
  FastbootPublishVar ("battery-voltage", StrBatteryVoltage);
  AsciiSPrint (StrBatterySocOk, sizeof (StrBatterySocOk), "%a",
               BatterySocOk ? "yes" : "no");
  FastbootPublishVar ("battery-soc-ok", StrBatterySocOk);
  AsciiSPrint (ChargeScreenEnable, sizeof (ChargeScreenEnable), "%d",
               IsChargingScreenEnable ());
  FastbootPublishVar ("charger-screen-enabled", ChargeScreenEnable);
  AsciiSPrint (OffModeCharge, sizeof (OffModeCharge), "%d",
               IsChargingScreenEnable ());
  FastbootPublishVar ("off-mode-charge", ChargeScreenEnable);
  FastbootPublishVar ("unlocked", IsUnlocked () ? "yes" : "no");

  AsciiSPrint (StrSocVersion, sizeof (StrSocVersion), "%x",
                BoardPlatformChipVersion ());
  FastbootPublishVar ("hw-revision", StrSocVersion);

  if (IsDisableParallelDownloadFlash()) {
    FastbootPublishVar ("parallel-download-flash", "no");
  } else {
    FastbootPublishVar ("parallel-download-flash", "yes");
  }

  /* Register handlers for the supported commands*/
  UINT32 FastbootCmdCnt = sizeof (cmd_list) / sizeof (cmd_list[0]);
  for (i = 1; i < FastbootCmdCnt; i++)
    FastbootRegister (cmd_list[i].name, cmd_list[i].cb);

  if (IsDynamicPartitionSupport ()) {
    FastbootRegister ("reboot-recovery", CmdRebootRecovery);
    FastbootRegister ("reboot-fastboot", CmdRebootFastboot);
    FastbootRegister ("snapshot-update", CmdUpdateSnapshot);

    SnapshotMergeStatus = GetSnapshotMergeStatus ();

    switch (SnapshotMergeStatus) {
      case SNAPSHOTTED:
        SnapshotMergeStatus = SNAPSHOTTED;
        break;
      case MERGING:
        SnapshotMergeStatus = MERGING;
        break;
      default:
        SnapshotMergeStatus = NONE_MERGE_STATUS;
        break;
    }

    AsciiSPrint (SnapshotMergeState,
                  AsciiStrLen (VabSnapshotMergeStatus[SnapshotMergeStatus]) + 1,
                  "%a", VabSnapshotMergeStatus[SnapshotMergeStatus]);
    FastbootPublishVar ("snapshot-update-status", SnapshotMergeState);
  }

  // Read Allow Ulock Flag
  Status = ReadAllowUnlockValue (&IsAllowUnlock);
  DEBUG ((EFI_D_VERBOSE, "IsAllowUnlock is %d\n", IsAllowUnlock));

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Reading FRP partition: %r\n", Status));
    return Status;
  }

  return EFI_SUCCESS;
}

VOID *FastbootDloadBuffer (VOID)
{
  return (VOID *)mUsbDataBuffer;
}

ANDROID_FASTBOOT_STATE FastbootCurrentState (VOID)
{
  return mState;
}

VOID FastbootResetState (VOID)
{
  mState = ExpectCmdState;
  mBytesReceivedSoFar = 0;
}
