/* Copyright (c) 2016-2020, The Linux Foundation. All rights reserved.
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
 * Copyright (c) 2022-2023 Qualcomm Innovation Center, Inc. All rights reserved.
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

#include "AutoGen.h"
#include "FastbootVersionInfo.h"
#ifndef PABL_FB_VERSION_STR
#define PABL_FB_VERSION_STR __DATE__
#endif
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/FastbootMenu.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/PrintLib.h>
#include <Library/TrailingBoot.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/UpdateDeviceTree.h>
#include <Library/BootLinux.h>
#include <Protocol/EFIChargerEx.h>
#include <Protocol/EFIPmicRtc.h>
#include <Protocol/EFIVerifiedBoot.h>
#include <Uefi.h>

#define FASTBOOT_CURRENT_SLOT_INDEX 9
#define FASTBOOT_PRIMARY_BOOT_INDEX 10
#define FASTBOOT_TRAILING_BOOT_INDEX 11
#define FASTBOOT_BATTERY_INFO_INDEX 14
#define FASTBOOT_BATTERY_REFRESH_INTERVAL_MS 30000ULL

STATIC OPTION_MENU_INFO gMenuInfo;
STATIC CHAR8 mLastCurrentSlotRawMsg[MAX_MSG_SIZE];
STATIC CHAR8 mLastPrimaryBootRawMsg[MAX_MSG_SIZE];
STATIC CHAR8 mLastTrailingBootRawMsg[MAX_MSG_SIZE];
STATIC UINT32 mLastTrailingBootFgColor = BGR_WHITE;
STATIC BOOLEAN mTrailingBootRefreshInitialized;
STATIC CHAR8 mLastBatteryRawMsg[MAX_MSG_SIZE];
STATIC UINT32 mLastBatteryFgColor = BGR_WHITE;
STATIC UINT64 mLastBatteryRefreshMs;
STATIC BOOLEAN mBatteryRefreshInitialized;
STATIC MENU_MSG_INFO mFastbootLateNightMsgInfo = {
    {""},
    COMMON_FACTOR,
    BGR_LIGHTBLUE,
    BGR_BLACK,
    ALIGN_LEFT,
    0,
    NOACTION};
STATIC PABL_RTC_ANCHOR mRtcAnchor;
STATIC BOOLEAN mRtcAnchorLoaded;
STATIC BOOLEAN mRtcAnchorValid;
STATIC CHAR8 mLastLateNightRawMsg[MAX_MSG_SIZE];
STATIC BOOLEAN mLastLateNightShown;
STATIC BOOLEAN mLateNightRefreshInitialized;

STATIC MENU_MSG_INFO mFastbootOptionTitle[] = {
    {{"START"},
     BIG_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RESTART},
    {{"Boot to ESP"},
     BIG_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     BOOT_ESP},
    {{"Boot to Android"},
     BIG_FACTOR,
     BGR_GREEN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     BOOT_ANDROID},
    {{"Toggle Primary Boot OS"},
     BIG_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     TOGGLE_PRIMARY_OS},
    {{"Reboot to Post-ABL Fastboot"},
     BIG_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     REBOOT_POST_ABL_FASTBOOT},
    {{"Reboot to ABL"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     FASTBOOT},
    {{"Recovery mode"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     RECOVER},
    {{"Reboot to EDL"},
     BIG_FACTOR,
     BGR_RED,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     REBOOT_EDL},
    {{"Power off"},
     BIG_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     POWEROFF},
    {{"Boot to Alternate Slot"},
     BIG_FACTOR,
     BGR_YELLOW,
     BGR_BLACK,
     OPTION_ITEM,
     0,
     ALTERNATE_SLOT},
};

STATIC CONST MENU_COLOR_SPAN mFastbootPromptSpans[] = {
    {"Gemini", 0x4796E3U, 0x9177C7U},
    {"DeepSeek", 0x4D6BFEU, 0x4D6BFEU},
};

STATIC MENU_MSG_INFO mFastbootCommonMsgInfo[] = {
    {{"\nPost-ABL Fastboot (PABL-FB) for OnePlus Ace 5 Pro (hummer / 24811)\n"
      "Volume up/down to browse menu, Power to select\n\n"},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Device Info"},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Product Name - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Variant - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"PABL-FB Version - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"GSerialno - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"PSerialno - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Secure Boot - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Device State - "},
     COMMON_FACTOR,
     BGR_RED,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Current Slot - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     ALIGN_LEFT,
     0,
     NOACTION},
    {{"Primary Boot OS - "},
     COMMON_FACTOR,
     BGR_CYAN,
     BGR_BLACK,
     ALIGN_LEFT,
     0,
     NOACTION},
    {{"Trailing Boot - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     ALIGN_LEFT,
     0,
     NOACTION},
    {{"RPMB Region Info - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Oemowninfo Region Info - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     COMMON,
     0,
     NOACTION},
    {{"Battery Voltage - "},
     COMMON_FACTOR,
     BGR_WHITE,
     BGR_BLACK,
     ALIGN_LEFT,
     0,
     NOACTION},
};

STATIC VOID
FormatFastbootBatteryInfo (OUT CHAR8 *Msg,
                           IN UINTN MsgSize,
                           OUT UINT32 *FgColor)
{
  EFI_STATUS Status;
  EFI_CHARGER_EX_PROTOCOL *ChgDetectProtocol = NULL;
  EFI_CHARGER_EX_FLASH_INFO FlashInfo = {0};
  UINT32 BattVoltage = 0;

  AsciiSPrint (Msg, MsgSize, "Battery Voltage - unavailable");
  *FgColor = BGR_YELLOW;

  Status = gBS->LocateProtocol (&gChargerExProtocolGuid, NULL,
                                (VOID **)&ChgDetectProtocol);
  if (EFI_ERROR (Status) || (ChgDetectProtocol == NULL)) {
    return;
  }

  if (ChgDetectProtocol->Revision >= CHARGER_EX_REVISION) {
    Status = ChgDetectProtocol->IsPowerOk (
        EFI_CHARGER_EX_POWER_FLASH_BATTERY_VOLTAGE_TYPE, &FlashInfo);
    if (!EFI_ERROR (Status)) {
      BOOLEAN IsOk = FlashInfo.bCanFlash &&
                     (FlashInfo.BattCurrVoltage >= FlashInfo.BattRequiredVoltage);
      AsciiSPrint (
          Msg, MsgSize,
          "Battery Voltage - %u mV (Critical: %u mV, %a)",
          FlashInfo.BattCurrVoltage,
          FlashInfo.BattRequiredVoltage,
          IsOk ? "OK" : "LOW, use EDL or leave Stock Fastboot/PABL-FB mode immediately");
      *FgColor = IsOk ? BGR_GREEN : BGR_RED;
      return;
    }
  }

  Status = ChgDetectProtocol->GetBatteryVoltage (&BattVoltage);
  if (!EFI_ERROR (Status)) {
    AsciiSPrint (Msg, MsgSize, "Battery Voltage - %u mV", BattVoltage);
    *FgColor = BGR_WHITE;
  }
}

STATIC BOOLEAN
FormatFastbootLateNightTip (OUT CHAR8 *Msg, IN UINTN MsgSize)
{
  EFI_STATUS Status;
  EFI_QCOM_PMIC_RTC_PROTOCOL *PmicRtcProtocol = NULL;
  UINT32 CurRtcSec = 0U;
  UINT64 ElapsedRtcSec;
  INT64 CurLocalSec;
  UINT64 SecOfDay;
  UINT32 LocalHour;
  UINT32 LocalMin;

  if (Msg == NULL || MsgSize == 0) {
    return FALSE;
  }
  Msg[0] = '\0';

  if (!mRtcAnchorLoaded) {
    Status = ReadPostAblRtcAnchor (&mRtcAnchor);
    mRtcAnchorLoaded = TRUE;
    mRtcAnchorValid = !EFI_ERROR (Status);
  }
  if (!mRtcAnchorValid) {
    return FALSE;
  }

  Status = gBS->LocateProtocol (&gQcomPmicRtcProtocolGuid, NULL,
                                (VOID **)&PmicRtcProtocol);
  if (EFI_ERROR (Status) ||
      (PmicRtcProtocol == NULL) ||
      (PmicRtcProtocol->GetTimeValueRaw == NULL)) {
    return FALSE;
  }

  Status = PmicRtcProtocol->GetTimeValueRaw (0U, &CurRtcSec);
  if (EFI_ERROR (Status) ||
      (CurRtcSec == 0U) ||
      (CurRtcSec < mRtcAnchor.AnchorRtcRaw)) {
    return FALSE;
  }

  ElapsedRtcSec = (UINT64)(CurRtcSec - mRtcAnchor.AnchorRtcRaw);
  if (ElapsedRtcSec > (10ULL * 365ULL * 86400ULL)) {
    return FALSE;
  }

  CurLocalSec = mRtcAnchor.AnchorUtcSec +
                (INT64)ElapsedRtcSec +
                (INT64)mRtcAnchor.TzOffsetSec;
  if (CurLocalSec < 0) {
    return FALSE;
  }

  SecOfDay = ((UINT64)CurLocalSec) % 86400ULL;
  LocalHour = (UINT32)(SecOfDay / 3600ULL);
  LocalMin = (UINT32)((SecOfDay % 3600ULL) / 60ULL);
  if (LocalHour >= 6U) {
    return FALSE;
  }

  AsciiSPrint (
      Msg, MsgSize,
      "Late-night Tip (%02u:%02u) - Avoid flashing between 00:00 and 06:00!",
      LocalHour, LocalMin);
  return TRUE;
}

STATIC VOID
FormatFastbootTrailingBootInfo (OUT CHAR8 *Msg,
                                IN UINTN MsgSize,
                                OUT UINT32 *FgColor)
{
  typedef enum {
    TB_STATE_PRESENT = 0,
    TB_STATE_ABSENT,
    TB_STATE_CORRUPT,
    TB_STATE_UNAVAILABLE
  } TB_UI_STATE;

  EFI_STATUS Status;
  EFI_STATUS RotStatus;
  CHAR16 BootPartName[MAX_GPT_NAME_SIZE];
  PABL_TRAILING_BOOT_META Meta;
  NO_AVB_OEM_ROT_INFO RotInfo;
  TB_UI_STATE TbState = TB_STATE_UNAVAILABLE;
  CHAR8 SizeStr[32] = "";
  CONST CHAR8 *OemSrc = "unknown";
  BOOLEAN OemKeyOk = FALSE;

  ZeroMem (BootPartName, sizeof (BootPartName));
  ZeroMem (&Meta, sizeof (Meta));
  ZeroMem (&RotInfo, sizeof (RotInfo));

  Status = ResolveBootPartitionForSlot (NULL, BootPartName,
                                        ARRAY_SIZE (BootPartName));
  if (!EFI_ERROR (Status)) {
    Status = ReadTrailingBootMeta (BootPartName, &Meta);
    if (!EFI_ERROR (Status)) {
      TbState = TB_STATE_PRESENT;
      if (Meta.PayloadSize >= (1024ULL * 1024ULL)) {
        UINT64 MiB = Meta.PayloadSize / (1024ULL * 1024ULL);
        UINT64 Tenths = ((Meta.PayloadSize % (1024ULL * 1024ULL)) * 10ULL) /
                        (1024ULL * 1024ULL);
        AsciiSPrint (SizeStr, sizeof (SizeStr), "%lu.%lu MiB, v%u",
                     MiB, Tenths, Meta.HeaderVersion);
      } else {
        UINT64 KiB = (Meta.PayloadSize + 1023ULL) / 1024ULL;
        AsciiSPrint (SizeStr, sizeof (SizeStr), "%lu KiB, v%u",
                     KiB, Meta.HeaderVersion);
      }
    } else if (Status == EFI_NOT_FOUND) {
      TbState = TB_STATE_ABSENT;
    } else {
      TbState = TB_STATE_CORRUPT;
    }
  } else {
    TbState = TB_STATE_UNAVAILABLE;
  }

  RotStatus = InspectNoAvbOemRot (NULL, 0, &RotInfo);
  if (RotInfo.SourceName[0] != '\0') {
    OemSrc = RotInfo.SourceName;
  }
  OemKeyOk = (!EFI_ERROR (RotStatus) &&
              RotInfo.HasPublicKey &&
              RotInfo.FromOemPartition);

  switch (TbState) {
  case TB_STATE_PRESENT:
    if (!OemKeyOk) {
      if (EFI_ERROR (RotStatus) || !RotInfo.HasPublicKey) {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - present (%a), OEM Key: error",
                     SizeStr);
      } else {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - present (%a), OEM Key: fallback (%a)",
                     SizeStr, OemSrc);
      }
      *FgColor = BGR_RED;
    } else if (RotInfo.TrailingBootPkMatchesOem) {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - present (%a), OEM Key: match (%a)",
                   SizeStr, OemSrc);
      *FgColor = BGR_GREEN;
    } else if (RotInfo.HasTrailingBootAvb && (RotInfo.TrailingBootPkLen > 0)) {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - present (%a), OEM Key: mismatch (%a)",
                   SizeStr, OemSrc);
      *FgColor = BGR_RED;
    } else {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - present (%a), OEM Key: no-avb (%a)",
                   SizeStr, OemSrc);
      *FgColor = BGR_RED;
    }
    break;
  case TB_STATE_ABSENT:
    if (!OemKeyOk) {
      if (EFI_ERROR (RotStatus) || !RotInfo.HasPublicKey) {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - absent, OEM Key: error");
      } else {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - absent, OEM Key: fallback (%a)",
                     OemSrc);
      }
      *FgColor = BGR_RED;
    } else {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - absent, OEM Key: ready (%a)",
                   OemSrc);
      *FgColor = BGR_YELLOW;
    }
    break;
  case TB_STATE_CORRUPT:
    if (!OemKeyOk) {
      if (EFI_ERROR (RotStatus) || !RotInfo.HasPublicKey) {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - corrupt, OEM Key: error");
      } else {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - corrupt, OEM Key: fallback (%a)",
                     OemSrc);
      }
    } else {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - corrupt, OEM Key: ready (%a)",
                   OemSrc);
    }
    *FgColor = BGR_RED;
    break;
  case TB_STATE_UNAVAILABLE:
  default:
    if (!OemKeyOk) {
      if (EFI_ERROR (RotStatus) || !RotInfo.HasPublicKey) {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - unavailable, OEM Key: error");
      } else {
        AsciiSPrint (Msg, MsgSize,
                     "Trailing Boot - unavailable, OEM Key: fallback (%a)",
                     OemSrc);
      }
      *FgColor = BGR_RED;
    } else {
      AsciiSPrint (Msg, MsgSize,
                   "Trailing Boot - unavailable, OEM Key: ready (%a)",
                   OemSrc);
      *FgColor = BGR_YELLOW;
    }
    break;
  }
}

EFI_STATUS
UpdateFastbootOptionItem (UINT32 OptionItem, UINT32 *pLocation)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 Location = 0;
  UINT32 Height = 0;
  MENU_MSG_INFO *FastbootLineInfo = NULL;

  FastbootLineInfo = AllocateZeroPool (sizeof (MENU_MSG_INFO));
  if (FastbootLineInfo == NULL) {
    DEBUG ((EFI_D_ERROR, "Failed to allocate zero pool.\n"));
    return EFI_OUT_OF_RESOURCES;
  }

  SetMenuMsgInfo (FastbootLineInfo, "__________", COMMON_FACTOR,
                  mFastbootOptionTitle[OptionItem].FgColor,
                  mFastbootOptionTitle[OptionItem].BgColor, LINEATION, Location,
                  NOACTION);
  Status = DrawMenu (FastbootLineInfo, &Height);
  if (Status != EFI_SUCCESS)
    goto Exit;
  Location += Height;

  mFastbootOptionTitle[OptionItem].Location = Location;
  Status = DrawMenu (&mFastbootOptionTitle[OptionItem], &Height);
  if (Status != EFI_SUCCESS)
    goto Exit;
  Location += Height;

  FastbootLineInfo->Location = Location;
  Status = DrawMenu (FastbootLineInfo, &Height);
  if (Status != EFI_SUCCESS)
    goto Exit;
  Location += Height;

Exit:
  FreePool (FastbootLineInfo);
  FastbootLineInfo = NULL;

  if (pLocation != NULL)
    *pLocation = Location;

  return Status;
}

STATIC EFI_STATUS
FastbootMenuShowScreen (OPTION_MENU_INFO *OptionMenuInfo)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32 Location = 0;
  UINT32 OptionItem = 0;
  UINT32 Height = 0;
  UINT32 i = 0;
  CHAR8 StrTemp[MAX_RSP_SIZE] = "";
  CHAR8 StrTemp1[MAX_RSP_SIZE] = "";
  CHAR8 TrailingBootMsg[MAX_MSG_SIZE] = "";
  CHAR8 BatteryMsg[MAX_MSG_SIZE] = "";
  CHAR8 LateNightMsg[MAX_MSG_SIZE] = "";
  CHAR8 SlotSuffix[MAX_GPT_NAME_SIZE] = "";

  ZeroMem (&OptionMenuInfo->Info, sizeof (MENU_OPTION_ITEM_INFO));
  mRtcAnchorLoaded = FALSE;
  mRtcAnchorValid = FALSE;
  mLastLateNightRawMsg[0] = '\0';
  mLastLateNightShown = FALSE;
  mLateNightRefreshInitialized = FALSE;

  OptionMenuInfo->Info.MsgInfo = mFastbootOptionTitle;
  for (i = 0; i < ARRAY_SIZE (mFastbootOptionTitle); i++) {
    OptionMenuInfo->Info.OptionItems[i] = i;
  }
  OptionItem =
      OptionMenuInfo->Info.OptionItems[OptionMenuInfo->Info.OptionIndex];
  Status = UpdateFastbootOptionItem (OptionItem, &Location);
  if (Status != EFI_SUCCESS)
    return Status;

  for (i = 0; i < ARRAY_SIZE (mFastbootCommonMsgInfo); i++) {
    switch (i) {
    case 0:
    case 1:
      break;
    case 2:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Product Name - %a",
                   (CONST CHAR8 *)FixedPcdGetPtr (PcdABLProduct));
      break;
    case 3:
      ZeroMem (StrTemp, sizeof (StrTemp));
      ZeroMem (StrTemp1, sizeof (StrTemp1));
      BoardHwPlatformName (StrTemp, sizeof (StrTemp));
      GetRootDeviceType (StrTemp1, sizeof (StrTemp1));
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Variant - %a %a", StrTemp, StrTemp1);
      break;
    case 4:
      {
        CHAR8  UpdVerName[32] = "";
        UINT32 UpdVerCode = 0U;
        if (IsPostAblUpdateAvailable (UpdVerName, sizeof (UpdVerName), &UpdVerCode)) {
          AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                       sizeof (mFastbootCommonMsgInfo[i].Msg),
                       "PABL-FB Version - %a [Update: %a (#%u)]",
                       PABL_FB_VERSION_STR, UpdVerName, UpdVerCode);
          mFastbootCommonMsgInfo[i].FgColor = BGR_YELLOW;
        } else {
          AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                       sizeof (mFastbootCommonMsgInfo[i].Msg),
                       "PABL-FB Version - %a", PABL_FB_VERSION_STR);
          mFastbootCommonMsgInfo[i].FgColor = BGR_WHITE;
        }
      }
      break;
    case 5:
      ZeroMem (StrTemp, sizeof (StrTemp));
      BoardSerialNum (StrTemp, MAX_RSP_SIZE);
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Serialno - %a", StrTemp);
      break;
    case 6:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Target - OnePlus Ace 5 Pro (hummer / 24811)");
      break;
    case 7:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Secure Boot - %a",
                   IsSecureBootEnabled () ? "yes" : "no");
      break;
    case 8:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Device State - %a",
                   IsUnlocked () ? "unlocked" : "locked");
      break;
    case FASTBOOT_CURRENT_SLOT_INDEX:
      UnicodeStrToAsciiStrS (GetCurrentSlotSuffix ().Suffix,
                             SlotSuffix, sizeof (SlotSuffix));
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Current Slot - %a",
                   SlotSuffix[0] != '\0' ? SlotSuffix : "non-AB");
      AsciiStrCpyS (mLastCurrentSlotRawMsg, sizeof (mLastCurrentSlotRawMsg),
                    mFastbootCommonMsgInfo[i].Msg);
      break;
    case FASTBOOT_PRIMARY_BOOT_INDEX:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Primary Boot OS - %a",
                   GetPrimaryBootTargetName (GetPrimaryBootTarget ()));
      AsciiStrCpyS (mLastPrimaryBootRawMsg, sizeof (mLastPrimaryBootRawMsg),
                    mFastbootCommonMsgInfo[i].Msg);
      break;
    case FASTBOOT_TRAILING_BOOT_INDEX:
      FormatFastbootTrailingBootInfo (TrailingBootMsg, sizeof (TrailingBootMsg),
                                      &mFastbootCommonMsgInfo[i].FgColor);
      AsciiStrCpyS (mFastbootCommonMsgInfo[i].Msg,
                    sizeof (mFastbootCommonMsgInfo[i].Msg), TrailingBootMsg);
      AsciiStrCpyS (mLastTrailingBootRawMsg, sizeof (mLastTrailingBootRawMsg),
                    TrailingBootMsg);
      mLastTrailingBootFgColor = mFastbootCommonMsgInfo[i].FgColor;
      mTrailingBootRefreshInitialized = TRUE;
      break;
    case 12:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "RPMB Region Info - N/A (OnePlus)");
      break;
    case 13:
      AsciiSPrint (mFastbootCommonMsgInfo[i].Msg,
                   sizeof (mFastbootCommonMsgInfo[i].Msg),
                   "Display - 1264x2780");
      break;
    case FASTBOOT_BATTERY_INFO_INDEX:
      FormatFastbootBatteryInfo (BatteryMsg, sizeof (BatteryMsg),
                                 &mFastbootCommonMsgInfo[i].FgColor);
      AsciiStrCpyS (mFastbootCommonMsgInfo[i].Msg,
                    sizeof (mFastbootCommonMsgInfo[i].Msg), BatteryMsg);
      AsciiStrCpyS (mLastBatteryRawMsg, sizeof (mLastBatteryRawMsg), BatteryMsg);
      mLastBatteryFgColor = mFastbootCommonMsgInfo[i].FgColor;
      mLastBatteryRefreshMs = GetTimerCountms ();
      mBatteryRefreshInitialized = TRUE;
      break;
    }

    mFastbootCommonMsgInfo[i].Location = Location;
    if (i == 0) {
      Status = DrawMenuWithColorSpans (&mFastbootCommonMsgInfo[i],
                                       mFastbootPromptSpans,
                                       ARRAY_SIZE (mFastbootPromptSpans),
                                       &Height);
    } else {
      Status = DrawMenu (&mFastbootCommonMsgInfo[i], &Height);
    }
    if (Status != EFI_SUCCESS)
      return Status;
    Location += Height;
  }

  mFastbootLateNightMsgInfo.Location = Location;
  mFastbootLateNightMsgInfo.FgColor = BGR_LIGHTBLUE;
  mFastbootLateNightMsgInfo.BgColor = BGR_BLACK;
  mLateNightRefreshInitialized = TRUE;
  if (FormatFastbootLateNightTip (LateNightMsg, sizeof (LateNightMsg))) {
    AsciiStrCpyS (mFastbootLateNightMsgInfo.Msg,
                  sizeof (mFastbootLateNightMsgInfo.Msg), LateNightMsg);
    AsciiStrCpyS (mLastLateNightRawMsg, sizeof (mLastLateNightRawMsg),
                  LateNightMsg);
    mLastLateNightShown = TRUE;
    Status = DrawMenu (&mFastbootLateNightMsgInfo, &Height);
    if (Status != EFI_SUCCESS)
      return Status;
    Location += Height;
  }

  OptionMenuInfo->Info.MenuType = DISPLAY_MENU_FASTBOOT;
  OptionMenuInfo->Info.OptionNum = ARRAY_SIZE (mFastbootOptionTitle);

  return Status;
}

VOID RefreshFastbootDeviceInfo (VOID)
{
  EFI_STATUS Status;
  UINT64 NowMs;
  UINT32 Height = 0;
  UINT32 FgColor = BGR_WHITE;
  CHAR8 RawMsg[MAX_MSG_SIZE] = "";
  CHAR8 LateNightRawMsg[MAX_MSG_SIZE] = "";
  BOOLEAN ShowLateNightNow = FALSE;

  if (!IsEnableDisplayMenuFlagSupported () ||
      !mBatteryRefreshInitialized ||
      (gMenuInfo.Info.MenuType != DISPLAY_MENU_FASTBOOT) ||
      (mFastbootCommonMsgInfo[FASTBOOT_BATTERY_INFO_INDEX].Location == 0)) {
    return;
  }

  NowMs = GetTimerCountms ();
  if ((NowMs >= mLastBatteryRefreshMs) &&
      ((NowMs - mLastBatteryRefreshMs) < FASTBOOT_BATTERY_REFRESH_INTERVAL_MS)) {
    return;
  }
  mLastBatteryRefreshMs = NowMs;

  FormatFastbootBatteryInfo (RawMsg, sizeof (RawMsg), &FgColor);
  if ((AsciiStrCmp (RawMsg, mLastBatteryRawMsg) != 0) ||
      (FgColor != mLastBatteryFgColor)) {
    AsciiStrCpyS (mFastbootCommonMsgInfo[FASTBOOT_BATTERY_INFO_INDEX].Msg,
                  sizeof (mFastbootCommonMsgInfo[FASTBOOT_BATTERY_INFO_INDEX].Msg),
                  RawMsg);
    mFastbootCommonMsgInfo[FASTBOOT_BATTERY_INFO_INDEX].FgColor = FgColor;
    Status = DrawMenu (&mFastbootCommonMsgInfo[FASTBOOT_BATTERY_INFO_INDEX], &Height);
    if (!EFI_ERROR (Status)) {
      AsciiStrCpyS (mLastBatteryRawMsg, sizeof (mLastBatteryRawMsg), RawMsg);
      mLastBatteryFgColor = FgColor;
    }
  }

  if (mLateNightRefreshInitialized && (mFastbootLateNightMsgInfo.Location != 0)) {
    ShowLateNightNow = FormatFastbootLateNightTip (LateNightRawMsg,
                                                   sizeof (LateNightRawMsg));
    if ((ShowLateNightNow != mLastLateNightShown) ||
        (ShowLateNightNow &&
         (AsciiStrCmp (LateNightRawMsg, mLastLateNightRawMsg) != 0))) {
      AsciiStrCpyS (mFastbootLateNightMsgInfo.Msg,
                    sizeof (mFastbootLateNightMsgInfo.Msg), LateNightRawMsg);
      Status = DrawMenu (&mFastbootLateNightMsgInfo, &Height);
      if (!EFI_ERROR (Status)) {
        mLastLateNightShown = ShowLateNightNow;
        AsciiStrCpyS (mLastLateNightRawMsg, sizeof (mLastLateNightRawMsg),
                      LateNightRawMsg);
      }
    }
  }
}

VOID RefreshFastbootTrailingBootInfo (VOID)
{
  EFI_STATUS Status;
  UINT32 Height = 0;
  UINT32 FgColor = BGR_WHITE;
  CHAR8 RawMsg[MAX_MSG_SIZE] = "";
  CHAR8 SlotSuffix[MAX_GPT_NAME_SIZE] = "";

  if (!IsEnableDisplayMenuFlagSupported () ||
      !mTrailingBootRefreshInitialized ||
      (gMenuInfo.Info.MenuType != DISPLAY_MENU_FASTBOOT)) {
    return;
  }

  if (mFastbootCommonMsgInfo[FASTBOOT_CURRENT_SLOT_INDEX].Location != 0) {
    UnicodeStrToAsciiStrS (GetCurrentSlotSuffix ().Suffix,
                           SlotSuffix, sizeof (SlotSuffix));
    AsciiSPrint (RawMsg, sizeof (RawMsg), "Current Slot - %a",
                 SlotSuffix[0] != '\0' ? SlotSuffix : "non-AB");
    if (AsciiStrCmp (RawMsg, mLastCurrentSlotRawMsg) != 0) {
      AsciiStrCpyS (mFastbootCommonMsgInfo[FASTBOOT_CURRENT_SLOT_INDEX].Msg,
                    sizeof (mFastbootCommonMsgInfo[FASTBOOT_CURRENT_SLOT_INDEX].Msg),
                    RawMsg);
      Status = DrawMenu (&mFastbootCommonMsgInfo[FASTBOOT_CURRENT_SLOT_INDEX],
                         &Height);
      if (!EFI_ERROR (Status)) {
        AsciiStrCpyS (mLastCurrentSlotRawMsg, sizeof (mLastCurrentSlotRawMsg),
                      RawMsg);
      }
    }
  }

  if (mFastbootCommonMsgInfo[FASTBOOT_PRIMARY_BOOT_INDEX].Location != 0) {
    AsciiSPrint (RawMsg, sizeof (RawMsg), "Primary Boot OS - %a",
                 GetPrimaryBootTargetName (GetPrimaryBootTarget ()));
    if (AsciiStrCmp (RawMsg, mLastPrimaryBootRawMsg) != 0) {
      AsciiStrCpyS (mFastbootCommonMsgInfo[FASTBOOT_PRIMARY_BOOT_INDEX].Msg,
                    sizeof (mFastbootCommonMsgInfo[FASTBOOT_PRIMARY_BOOT_INDEX].Msg),
                    RawMsg);
      Status = DrawMenu (&mFastbootCommonMsgInfo[FASTBOOT_PRIMARY_BOOT_INDEX],
                         &Height);
      if (!EFI_ERROR (Status)) {
        AsciiStrCpyS (mLastPrimaryBootRawMsg, sizeof (mLastPrimaryBootRawMsg),
                      RawMsg);
      }
    }
  }

  if (mFastbootCommonMsgInfo[FASTBOOT_TRAILING_BOOT_INDEX].Location != 0) {
    FormatFastbootTrailingBootInfo (RawMsg, sizeof (RawMsg), &FgColor);
    if ((AsciiStrCmp (RawMsg, mLastTrailingBootRawMsg) != 0) ||
        (FgColor != mLastTrailingBootFgColor)) {
      AsciiStrCpyS (mFastbootCommonMsgInfo[FASTBOOT_TRAILING_BOOT_INDEX].Msg,
                    sizeof (mFastbootCommonMsgInfo[FASTBOOT_TRAILING_BOOT_INDEX].Msg),
                    RawMsg);
      mFastbootCommonMsgInfo[FASTBOOT_TRAILING_BOOT_INDEX].FgColor = FgColor;
      Status = DrawMenu (&mFastbootCommonMsgInfo[FASTBOOT_TRAILING_BOOT_INDEX],
                         &Height);
      if (!EFI_ERROR (Status)) {
        AsciiStrCpyS (mLastTrailingBootRawMsg, sizeof (mLastTrailingBootRawMsg),
                      RawMsg);
        mLastTrailingBootFgColor = FgColor;
      }
    }
  }
}

VOID DisplayFastbootMenu (VOID)
{
  EFI_STATUS Status;
  OPTION_MENU_INFO *OptionMenuInfo;

  if (IsEnableDisplayMenuFlagSupported ()) {
    OptionMenuInfo = &gMenuInfo;
    DrawMenuInit ();
    DEBUG ((EFI_D_WARN, "\v[Fastboot] Log output confined to bottom 1/3\n"));
    OptionMenuInfo->LastMenuType = OptionMenuInfo->Info.MenuType;

    Status = FastbootMenuShowScreen (OptionMenuInfo);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to show fastboot menu on screen: %r\n",
              Status));
      return;
    }

    MenuKeysDetectionInit (OptionMenuInfo);
    DEBUG ((EFI_D_VERBOSE, "Creating fastboot menu keys detect event\n"));
  }
}
