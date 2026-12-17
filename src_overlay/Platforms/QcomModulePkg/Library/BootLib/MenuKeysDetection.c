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
#ifndef PABL_FB_VERSION_CODE
#define PABL_FB_VERSION_CODE 0U
#endif
#ifndef PABL_FB_VERSION_NAME
#define PABL_FB_VERSION_NAME "v0.0.0-dev"
#endif
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Library/DeviceInfo.h>
#include <Library/DrawUI.h>
#include <Library/FastbootMenu.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Library/KeyPad.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MenuKeysDetection.h>
#include <Library/Recovery.h>
#include <Library/ShutdownServices.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UnlockMenu.h>
#include <Library/BootLinux.h>
#include <Library/VerifiedBootMenu.h>
#include <Library/Board.h>
#if defined(USE_SCREEN_FOR_SERIAL_OUTPUT) && (USE_SCREEN_FOR_SERIAL_OUTPUT == 1)
#include <Library/FrameBufferSerialPortLib.h>
#endif
#include <Uefi.h>

#include <Protocol/EFIVerifiedBoot.h>

STATIC UINT64 StartTimer;
STATIC EFI_EVENT CallbackKeyDetection;
STATIC BOOLEAN mBootToEspRequested = FALSE;
STATIC BOOLEAN mBootToAndroidRequested = FALSE;
STATIC BOOLEAN mBootToRecoveryRequested = FALSE;
STATIC BOOLEAN mPostAblCfgLoaded = FALSE;
STATIC UINT8   mPrimaryBootTargetCached = POST_ABL_PRIMARY_BOOT_FASTBOOT;
STATIC BOOLEAN mScreenLogDisplayCached = TRUE;
STATIC BOOLEAN mRecordEarlyKlogCached = FALSE;

#define POST_ABL_MISC_OFFSET   0x1000U
#define POST_ABL_MISC_MAGIC    0x4C424150U /* 'PABL' */
#define POST_ABL_MISC_VERSION  1U

typedef struct {
  UINT32 Magic;
  UINT16 Version;
  UINT8  PrimaryBootEsp;
  UINT8  OneShotAction;
  UINT8  DisableScreenLog;
  UINT8  RecordEarlyKlog;
  UINT8  Reserved[18];
  UINT32 Crc32;
} POST_ABL_MISC_CFG;

STATIC_ASSERT (sizeof (POST_ABL_MISC_CFG) == 32, "POST_ABL_MISC_CFG size mismatch");
STATIC_ASSERT (sizeof (PABL_UPDATE_HINT) == 128, "PABL_UPDATE_HINT size mismatch");
STATIC_ASSERT (OFFSET_OF (PABL_UPDATE_HINT, Crc32) == 124, "PABL_UPDATE_HINT Crc32 offset mismatch");

STATIC VOID
ApplyScreenLogDisplaySetting (
  IN BOOLEAN Enabled
  )
{
#if defined(USE_SCREEN_FOR_SERIAL_OUTPUT) && (USE_SCREEN_FOR_SERIAL_OUTPUT == 1)
  FbConSetScreenLogEnabled (Enabled);
#else
  (VOID)Enabled;
#endif
}

STATIC EFI_STATUS
LocateMiscPartitionBlkIo (
  OUT EFI_BLOCK_IO_PROTOCOL **OutBlkIo
  )
{
  EFI_STATUS        Status;
  PartiSelectFilter HandleFilter;
  HandleInfo        HandleInfoList[1];
  UINT32            MaxHandles;
  UINT32            BlkIOAttrib;
  CHAR16            MiscLabel[] = L"misc";
  EFI_GUID          MiscGuid = gEfiMiscPartitionGuid;

  if (OutBlkIo == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *OutBlkIo = NULL;

  BlkIOAttrib = BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                BLK_IO_SEL_PARTITIONED_GPT |
                BLK_IO_SEL_MATCH_PARTITION_LABEL;
  ZeroMem (&HandleFilter, sizeof (HandleFilter));
  HandleFilter.PartitionLabel = MiscLabel;
  MaxHandles = ARRAY_SIZE (HandleInfoList);

  Status = GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status) || MaxHandles == 0) {
    BlkIOAttrib = BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                  BLK_IO_SEL_PARTITIONED_GPT |
                  BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID;
    ZeroMem (&HandleFilter, sizeof (HandleFilter));
    HandleFilter.PartitionType = &MiscGuid;
    MaxHandles = ARRAY_SIZE (HandleInfoList);
    Status = GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);
  }

  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (MaxHandles == 0 || HandleInfoList[0].BlkIo == NULL ||
      HandleInfoList[0].BlkIo->Media == NULL ||
      HandleInfoList[0].BlkIo->Media->BlockSize == 0) {
    return EFI_NOT_FOUND;
  }

  *OutBlkIo = HandleInfoList[0].BlkIo;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ReadPostAblMiscCfg (
  OUT UINT8   *OutPrimaryBootTarget,
  OUT UINT8   *OutOneShotAction,
  OUT BOOLEAN *OutScreenLogDisplay,
  OUT BOOLEAN *OutRecordEarlyKlog
  )
{
  EFI_STATUS            Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  UINT32                BlockSize;
  EFI_LBA               Lba;
  UINTN                 OffsetInBlock;
  UINT8                 *Buf = NULL;
  POST_ABL_MISC_CFG     Cfg;
  UINT32                CalcCrc = 0;

  if (OutPrimaryBootTarget != NULL) {
    *OutPrimaryBootTarget = POST_ABL_PRIMARY_BOOT_FASTBOOT;
  }
  if (OutOneShotAction != NULL) {
    *OutOneShotAction = POST_ABL_ONESHOT_NONE;
  }
  if (OutScreenLogDisplay != NULL) {
    *OutScreenLogDisplay = TRUE;
  }
  if (OutRecordEarlyKlog != NULL) {
    *OutRecordEarlyKlog = FALSE;
  }

  Status = LocateMiscPartitionBlkIo (&BlkIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  Lba = POST_ABL_MISC_OFFSET / BlockSize;
  OffsetInBlock = POST_ABL_MISC_OFFSET % BlockSize;
  if (OffsetInBlock + sizeof (POST_ABL_MISC_CFG) > BlockSize ||
      Lba > BlkIo->Media->LastBlock) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Buf = AllocateZeroPool (BlockSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, Lba, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (&Cfg, Buf + OffsetInBlock, sizeof (Cfg));
  FreePool (Buf);

  if (Cfg.Magic != POST_ABL_MISC_MAGIC ||
      Cfg.Version != POST_ABL_MISC_VERSION) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->CalculateCrc32 (&Cfg, OFFSET_OF (POST_ABL_MISC_CFG, Crc32), &CalcCrc);
  if (EFI_ERROR (Status) || CalcCrc != Cfg.Crc32) {
    DEBUG ((EFI_D_ERROR,
            "Post-ABL misc cfg CRC mismatch (got 0x%08x, expected 0x%08x)\n",
            CalcCrc,
            Cfg.Crc32));
    return EFI_CRC_ERROR;
  }

  if (OutPrimaryBootTarget != NULL) {
    *OutPrimaryBootTarget = (Cfg.PrimaryBootEsp <= POST_ABL_PRIMARY_BOOT_ANDROID)
                                ? Cfg.PrimaryBootEsp
                                : POST_ABL_PRIMARY_BOOT_FASTBOOT;
  }
  if (OutOneShotAction != NULL) {
    *OutOneShotAction = Cfg.OneShotAction;
  }
  if (OutScreenLogDisplay != NULL) {
    *OutScreenLogDisplay = (Cfg.DisableScreenLog == 0U);
  }
  if (OutRecordEarlyKlog != NULL) {
    *OutRecordEarlyKlog = (Cfg.RecordEarlyKlog != 0U);
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
WritePostAblMiscCfg (
  IN UINT8   PrimaryBootTarget,
  IN UINT8   OneShotAction,
  IN BOOLEAN ScreenLogDisplay,
  IN BOOLEAN RecordEarlyKlog
  )
{
  EFI_STATUS            Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  UINT32                BlockSize;
  EFI_LBA               Lba;
  UINTN                 OffsetInBlock;
  UINT8                 *Buf = NULL;
  POST_ABL_MISC_CFG     Cfg;
  UINT8                 ClampedTarget;

  ClampedTarget = (PrimaryBootTarget <= POST_ABL_PRIMARY_BOOT_ANDROID)
                      ? PrimaryBootTarget
                      : POST_ABL_PRIMARY_BOOT_FASTBOOT;

  Status = LocateMiscPartitionBlkIo (&BlkIo);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "WritePostAblMiscCfg: locate misc failed: %r\n", Status));
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  Lba = POST_ABL_MISC_OFFSET / BlockSize;
  OffsetInBlock = POST_ABL_MISC_OFFSET % BlockSize;
  if (OffsetInBlock + sizeof (POST_ABL_MISC_CFG) > BlockSize ||
      Lba > BlkIo->Media->LastBlock) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Buf = AllocateZeroPool (BlockSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, Lba, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    ZeroMem (Buf, BlockSize);
  }

  ZeroMem (&Cfg, sizeof (Cfg));
  Cfg.Magic = POST_ABL_MISC_MAGIC;
  Cfg.Version = POST_ABL_MISC_VERSION;
  Cfg.PrimaryBootEsp = ClampedTarget;
  Cfg.OneShotAction = OneShotAction;
  Cfg.DisableScreenLog = ScreenLogDisplay ? 0U : 1U;
  Cfg.RecordEarlyKlog = RecordEarlyKlog ? 1U : 0U;
  Status = gBS->CalculateCrc32 (&Cfg, OFFSET_OF (POST_ABL_MISC_CFG, Crc32), &Cfg.Crc32);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (Buf + OffsetInBlock, &Cfg, sizeof (Cfg));
  Status = BlkIo->WriteBlocks (BlkIo, BlkIo->Media->MediaId, Lba, BlockSize, Buf);
  FreePool (Buf);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "WritePostAblMiscCfg: WriteBlocks failed: %r\n", Status));
    return Status;
  }

  if (BlkIo->FlushBlocks != NULL) {
    BlkIo->FlushBlocks (BlkIo);
  }

  mPrimaryBootTargetCached = ClampedTarget;
  mScreenLogDisplayCached = ScreenLogDisplay;
  mRecordEarlyKlogCached = RecordEarlyKlog;
  mPostAblCfgLoaded = TRUE;
  return EFI_SUCCESS;
}

BOOLEAN IsBootToEspRequested (VOID)
{
  return mBootToEspRequested;
}

VOID RequestBootToEsp (VOID)
{
  mBootToEspRequested = TRUE;
}

VOID ClearBootToEspRequest (VOID)
{
  mBootToEspRequested = FALSE;
}

BOOLEAN IsBootToAndroidRequested (VOID)
{
  return mBootToAndroidRequested;
}

VOID RequestBootToAndroid (VOID)
{
  mBootToAndroidRequested = TRUE;
}

VOID ClearBootToAndroidRequest (VOID)
{
  mBootToAndroidRequested = FALSE;
}

BOOLEAN IsBootToRecoveryRequested (VOID)
{
  return mBootToRecoveryRequested;
}

VOID RequestBootToRecovery (VOID)
{
  mBootToRecoveryRequested = TRUE;
}

VOID ClearBootToRecoveryRequest (VOID)
{
  mBootToRecoveryRequested = FALSE;
}

VOID
ConsumePostAblOneShotAndInitCfg (
  OUT UINT8 *OutOneShotAction
  )
{
  EFI_STATUS Status;
  UINT8      PrimaryBootTarget = POST_ABL_PRIMARY_BOOT_FASTBOOT;
  UINT8      OneShotAction = POST_ABL_ONESHOT_NONE;
  BOOLEAN    ScreenLogDisplay = TRUE;
  BOOLEAN    RecordEarlyKlog = FALSE;

  Status = ReadPostAblMiscCfg (&PrimaryBootTarget, &OneShotAction, &ScreenLogDisplay, &RecordEarlyKlog);
  if (EFI_ERROR (Status)) {
    mPrimaryBootTargetCached = POST_ABL_PRIMARY_BOOT_FASTBOOT;
    mScreenLogDisplayCached = TRUE;
    mRecordEarlyKlogCached = FALSE;
    mPostAblCfgLoaded = TRUE;
    BackUpBootLogoBltBuffer ();
    ApplyScreenLogDisplaySetting (TRUE);
    if (OutOneShotAction != NULL) {
      *OutOneShotAction = POST_ABL_ONESHOT_NONE;
    }
    return;
  }

  mPrimaryBootTargetCached = PrimaryBootTarget;
  mScreenLogDisplayCached = ScreenLogDisplay;
  mRecordEarlyKlogCached = RecordEarlyKlog;
  mPostAblCfgLoaded = TRUE;
  if (ScreenLogDisplay) {
    BackUpBootLogoBltBuffer ();
  }
  ApplyScreenLogDisplaySetting (ScreenLogDisplay);

  if (OneShotAction != POST_ABL_ONESHOT_NONE) {
    Status = WritePostAblMiscCfg (PrimaryBootTarget, POST_ABL_ONESHOT_NONE, ScreenLogDisplay, RecordEarlyKlog);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR,
              "Failed to clear Post-ABL one-shot flag (%u): %r\n",
              OneShotAction,
              Status));
    }
  }

  if (OutOneShotAction != NULL) {
    *OutOneShotAction = OneShotAction;
  }
}

STATIC VOID
EnsurePostAblMiscCfgLoaded (VOID)
{
  if (!mPostAblCfgLoaded) {
    UINT8   PrimaryBootTarget = POST_ABL_PRIMARY_BOOT_FASTBOOT;
    BOOLEAN ScreenLogDisplay = TRUE;
    BOOLEAN RecordEarlyKlog = FALSE;
    if (!EFI_ERROR (ReadPostAblMiscCfg (&PrimaryBootTarget, NULL, &ScreenLogDisplay, &RecordEarlyKlog))) {
      mPrimaryBootTargetCached = PrimaryBootTarget;
      mScreenLogDisplayCached = ScreenLogDisplay;
      mRecordEarlyKlogCached = RecordEarlyKlog;
    } else {
      mPrimaryBootTargetCached = POST_ABL_PRIMARY_BOOT_FASTBOOT;
      mScreenLogDisplayCached = TRUE;
      mRecordEarlyKlogCached = FALSE;
    }
    mPostAblCfgLoaded = TRUE;
  }
}

VOID
ReloadPostAblMiscCfg (VOID)
{
  mPostAblCfgLoaded = FALSE;
  EnsurePostAblMiscCfgLoaded ();
  ApplyScreenLogDisplaySetting (mScreenLogDisplayCached);
}

UINT8 GetPrimaryBootTarget (VOID)
{
  EnsurePostAblMiscCfgLoaded ();
  return mPrimaryBootTargetCached;
}

CONST CHAR8 *GetPrimaryBootTargetName (IN UINT8 Target)
{
  switch (Target) {
  case POST_ABL_PRIMARY_BOOT_ESP:
    return "UEFI ESP";
  case POST_ABL_PRIMARY_BOOT_ANDROID:
    return "Android (Trailing Boot)";
  case POST_ABL_PRIMARY_BOOT_FASTBOOT:
  default:
    return "Post-ABL Fastboot";
  }
}

BOOLEAN IsPrimaryBootEspEnabled (VOID)
{
  return (GetPrimaryBootTarget () == POST_ABL_PRIMARY_BOOT_ESP);
}

BOOLEAN IsScreenLogDisplayEnabled (VOID)
{
  EnsurePostAblMiscCfgLoaded ();
  return mScreenLogDisplayCached;
}

BOOLEAN IsRecordEarlyKlogEnabled (VOID)
{
  EnsurePostAblMiscCfgLoaded ();
  return mRecordEarlyKlogCached;
}

EFI_STATUS
SetScreenLogDisplayEnabled (
  IN BOOLEAN Enabled
  )
{
  EFI_STATUS Status;
  UINT8      PrimaryBootTarget = GetPrimaryBootTarget ();
  BOOLEAN    RecordEarlyKlog = IsRecordEarlyKlogEnabled ();

  Status = WritePostAblMiscCfg (PrimaryBootTarget, POST_ABL_ONESHOT_NONE, Enabled, RecordEarlyKlog);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "SetScreenLogDisplayEnabled: persist to misc failed: %r\n",
            Status));
    return Status;
  }

  ApplyScreenLogDisplaySetting (Enabled);
  return EFI_SUCCESS;
}

EFI_STATUS
SetRecordEarlyKlogEnabled (
  IN BOOLEAN Enabled
  )
{
  EFI_STATUS Status;
  UINT8      PrimaryBootTarget = GetPrimaryBootTarget ();
  BOOLEAN    ScreenLogDisplay = IsScreenLogDisplayEnabled ();

  Status = WritePostAblMiscCfg (PrimaryBootTarget, POST_ABL_ONESHOT_NONE, ScreenLogDisplay, Enabled);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "SetRecordEarlyKlogEnabled: persist to misc failed: %r\n",
            Status));
    return Status;
  }

  return EFI_SUCCESS;
}

STATIC VOID
SanitizeAsciiString (
  IN OUT CHAR8 *Str,
  IN UINTN      Size
  )
{
  UINTN i;

  if (Str == NULL || Size == 0) {
    return;
  }
  for (i = 0; i < Size - 1U; i++) {
    UINT8 Ch = (UINT8)Str[i];
    if (Ch == 0U) {
      break;
    }
    if (Ch < 0x20U || Ch > 0x7EU) {
      Str[i] = '\0';
      break;
    }
  }
  Str[Size - 1U] = '\0';
}

EFI_STATUS
ReadPostAblUpdateHint (
  OUT PABL_UPDATE_HINT *OutHint
  )
{
  EFI_STATUS            Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  UINT32                BlockSize;
  EFI_LBA               Lba;
  UINTN                 OffsetInBlock;
  UINT8                 *Buf = NULL;
  PABL_UPDATE_HINT      Hint;
  UINT32                CalcCrc = 0;

  if (OutHint == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (OutHint, sizeof (*OutHint));

  Status = LocateMiscPartitionBlkIo (&BlkIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  Lba = PABL_UPD_MISC_OFFSET / BlockSize;
  OffsetInBlock = PABL_UPD_MISC_OFFSET % BlockSize;
  if (OffsetInBlock + sizeof (PABL_UPDATE_HINT) > BlockSize ||
      Lba > BlkIo->Media->LastBlock) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Buf = AllocateZeroPool (BlockSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, Lba, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (&Hint, Buf + OffsetInBlock, sizeof (Hint));
  FreePool (Buf);

  if (Hint.Magic != PABL_UPD_MISC_MAGIC ||
      Hint.StructVersion != PABL_UPD_MISC_VERSION) {
    return EFI_NOT_FOUND;
  }

  Status = gBS->CalculateCrc32 (&Hint, OFFSET_OF (PABL_UPDATE_HINT, Crc32), &CalcCrc);
  if (EFI_ERROR (Status) || CalcCrc != Hint.Crc32) {
    DEBUG ((EFI_D_ERROR,
            "Post-ABL update hint CRC mismatch (got 0x%08x, expected 0x%08x)\n",
            CalcCrc,
            Hint.Crc32));
    return EFI_CRC_ERROR;
  }

  SanitizeAsciiString (Hint.LatestPablVerName, sizeof (Hint.LatestPablVerName));
  SanitizeAsciiString (Hint.LatestModVerName, sizeof (Hint.LatestModVerName));
  CopyMem (OutHint, &Hint, sizeof (Hint));
  return EFI_SUCCESS;
}

EFI_STATUS
ReadPostAblRtcAnchor (
  OUT PABL_RTC_ANCHOR *OutAnchor
  )
{
  EFI_STATUS             Status;
  EFI_BLOCK_IO_PROTOCOL  *BlkIo = NULL;
  UINT32                 BlockSize;
  EFI_LBA                Lba;
  UINTN                  OffsetInBlock;
  UINT8                  *Buf = NULL;
  PABL_RTC_ANCHOR        Anchor;
  UINT32                 CalcCrc = 0;

  if (OutAnchor == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (OutAnchor, sizeof (*OutAnchor));

  Status = LocateMiscPartitionBlkIo (&BlkIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  Lba = PABL_RTC_MISC_OFFSET / BlockSize;
  OffsetInBlock = PABL_RTC_MISC_OFFSET % BlockSize;
  if (OffsetInBlock + sizeof (PABL_RTC_ANCHOR) > BlockSize ||
      Lba > BlkIo->Media->LastBlock) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Buf = AllocateZeroPool (BlockSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, Lba, BlockSize, Buf);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (&Anchor, Buf + OffsetInBlock, sizeof (Anchor));
  FreePool (Buf);

  if (Anchor.Magic != PABL_RTC_MISC_MAGIC) {
    return EFI_NOT_FOUND;
  }
  if (Anchor.StructVersion != PABL_RTC_MISC_VERSION) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->CalculateCrc32 (&Anchor, OFFSET_OF (PABL_RTC_ANCHOR, Crc32), &CalcCrc);
  if (EFI_ERROR (Status) || CalcCrc != Anchor.Crc32) {
    DEBUG ((EFI_D_ERROR,
            "Post-ABL RTC anchor CRC mismatch (got 0x%08x, expected 0x%08x)\n",
            CalcCrc,
            Anchor.Crc32));
    return EFI_CRC_ERROR;
  }

  if ((Anchor.Flags & PABL_RTC_FLAG_VALID) == 0U ||
      Anchor.AnchorRtcRaw == 0U ||
      Anchor.AnchorUtcSec < PABL_RTC_MIN_UTC_SEC ||
      Anchor.TzOffsetSec < PABL_RTC_MIN_TZ_OFFSET_SEC ||
      Anchor.TzOffsetSec > PABL_RTC_MAX_TZ_OFFSET_SEC) {
    return EFI_COMPROMISED_DATA;
  }

  CopyMem (OutAnchor, &Anchor, sizeof (Anchor));
  return EFI_SUCCESS;
}

BOOLEAN
IsPostAblUpdateAvailable (
  OUT CHAR8  *OutVerName OPTIONAL,
  IN  UINTN   OutVerNameSize,
  OUT UINT32 *OutVerCode OPTIONAL
  )
{
  PABL_UPDATE_HINT Hint;

  if (OutVerName != NULL && OutVerNameSize > 0) {
    OutVerName[0] = '\0';
  }
  if (OutVerCode != NULL) {
    *OutVerCode = 0U;
  }

  if (EFI_ERROR (ReadPostAblUpdateHint (&Hint))) {
    return FALSE;
  }

  if ((Hint.Flags & PABL_UPD_FLAG_ENABLED) == 0U) {
    return FALSE;
  }

  if ((Hint.LatestPablVerCode <= PABL_FB_VERSION_CODE) ||
      (Hint.DismissedVerCode >= Hint.LatestPablVerCode)) {
    return FALSE;
  }

  if (OutVerName != NULL && OutVerNameSize > 0) {
    if (Hint.LatestPablVerName[0] != '\0') {
      AsciiStrCpyS (OutVerName, OutVerNameSize, Hint.LatestPablVerName);
    } else {
      AsciiSPrint (OutVerName, OutVerNameSize, "#%u", Hint.LatestPablVerCode);
    }
  }
  if (OutVerCode != NULL) {
    *OutVerCode = Hint.LatestPablVerCode;
  }
  return TRUE;
}

VOID
DisplayBootUpdateHintOverlay (VOID)
{
  CHAR8  VerName[32] = "";
  UINT32 VerCode = 0U;
  CHAR8  BannerMsg[MAX_MSG_SIZE] = "";
  UINT32 ActualY = 0U;
  EFI_STATUS Status;

  if (IsPostAblUpdateAvailable (VerName, sizeof (VerName), &VerCode)) {
    AsciiSPrint (BannerMsg, sizeof (BannerMsg),
                 "PABL-FB update available: %a (#%u)",
                 VerName, VerCode);
  } else if (PABL_FB_ALWAYS_SHOW_UPDATE_PROMPT) {
    AsciiSPrint (BannerMsg, sizeof (BannerMsg),
                 "PABL-FB update available: %a (#%u) [Y=%u%%]",
                 PABL_FB_VERSION_NAME,
                 (UINT32)PABL_FB_VERSION_CODE,
                 (UINT32)PABL_FB_UPDATE_BANNER_Y_PCT);
  } else {
    return;
  }

  Status = DrawCenteredBootBannerAtPct (BannerMsg,
                                        COMMON_FACTOR,
                                        BGR_YELLOW,
                                        BGR_BLACK,
                                        PABL_FB_UPDATE_BANNER_Y_PCT,
                                        &ActualY);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "BootUpdateHint: failed to draw banner (%r): %a\n",
            Status, BannerMsg));
  } else {
    DEBUG ((EFI_D_WARN,
            "BootUpdateHint: drew banner at Y=%u (%u%%): %a\n",
            ActualY, PABL_FB_UPDATE_BANNER_Y_PCT, BannerMsg));
  }
}

STATIC VOID
TogglePrimaryBootOs (VOID)
{
  EFI_STATUS Status;
  UINT8      CurrentTarget = GetPrimaryBootTarget ();
  UINT8      NewTarget = (UINT8)((CurrentTarget + 1U) % 3U);
  BOOLEAN    ScreenLogDisplay = IsScreenLogDisplayEnabled ();
  BOOLEAN    RecordEarlyKlog = IsRecordEarlyKlogEnabled ();

  Status = WritePostAblMiscCfg (NewTarget, POST_ABL_ONESHOT_NONE, ScreenLogDisplay, RecordEarlyKlog);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "TogglePrimaryBootOs: persist to misc failed: %r\n", Status));
    mPrimaryBootTargetCached = NewTarget;
    mPostAblCfgLoaded = TRUE;
  }
}

EFI_STATUS
RequestPostAblFastbootOneShot (VOID)
{
  return WritePostAblMiscCfg (GetPrimaryBootTarget (),
                              POST_ABL_ONESHOT_FASTBOOT_MENU,
                              IsScreenLogDisplayEnabled (),
                              IsRecordEarlyKlogEnabled ());
}

VOID
RebootToPostAblFastboot (VOID)
{
  EFI_STATUS Status = RequestPostAblFastbootOneShot ();
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "RebootToPostAblFastboot: failed to write misc flag: %r\n",
            Status));
  }
  RebootDevice (NORMAL_MODE);
}

STATIC VOID
SwitchToAlternateSlotAndReboot (VOID)
{
  Slot CurrentSlot = GetCurrentSlotSuffix ();
  Slot TargetSlot = {{L"_a"}};

  if (StrCmp (CurrentSlot.Suffix, L"_a") == 0) {
    StrnCpyS (TargetSlot.Suffix, ARRAY_SIZE (TargetSlot.Suffix), L"_b", 2);
  }
  if (EFI_ERROR (SetActiveSlot (&TargetSlot, TRUE))) {
    DEBUG ((EFI_D_ERROR, "Failed to switch active slot\n"));
    return;
  }
  RebootDevice (NORMAL_MODE);
}

typedef VOID (*Keys_Action_Func) (OPTION_MENU_INFO *gMsgInfo);

/* Device's action when the volume or power key is pressed
 * Up_Action_Func:   The device's action when the volume up key is pressed
 * Down_Action_Func: The device's action when the volume down key is pressed
 * Enter_Action_Func: The device's action when the power up key is pressed
 */
typedef struct {
  Keys_Action_Func Up_Action_Func;
  Keys_Action_Func Down_Action_Func;
  Keys_Action_Func Enter_Action_Func;
} PAGES_ACTION;

/* Exit the key's detection */
VOID ExitMenuKeysDetection (VOID)
{
  if (IsEnableDisplayMenuFlagSupported ()) {
    /* Close the timer and event */
    if (CallbackKeyDetection) {
      gBS->SetTimer (CallbackKeyDetection, TimerCancel, 0);
      gBS->CloseEvent (CallbackKeyDetection);
      CallbackKeyDetection = NULL;
    }
    DEBUG ((EFI_D_VERBOSE, "Exit key detection timer\n"));

    /* Clear the screen */
    gST->ConOut->ClearScreen (gST->ConOut);

    /* Show boot logo */
    RestoreBootLogoBitBuffer ();
  }
}

/* Waiting for exit the menu keys' detection
 * The CallbackKeyDetection would be null when the device is timeout
 * or the user chooses to exit keys' detection.
 * Clear the screen and show the penguin on the screen
 */
VOID WaitForExitKeysDetection (VOID)
{
  if (IsEnableDisplayMenuFlagSupported ()) {
    /* Waiting for exit menu keys detection if there is no any usr action
    * otherwise it will do the action base on the keys detection event
    */
    while (CallbackKeyDetection) {
      MicroSecondDelay (10000);
    }
  }
}

STATIC VOID
UpdateDeviceStatus (OPTION_MENU_INFO *MsgInfo, INTN Reason)
{
  CHAR8 FfbmPageBuffer[FFBM_MODE_BUF_SIZE] = "";
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_GUID Ptype = gEfiMiscPartitionGuid;
  MemCardType CardType = UNKNOWN;

  /* Clear the screen */
  gST->ConOut->ClearScreen (gST->ConOut);

  CardType = CheckRootDeviceType ();

  switch (Reason) {
  case RECOVER:
    if (MsgInfo->Info.MenuType == DISPLAY_MENU_UNLOCK ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_LOCK ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_LOCK_CRITICAL ||
        MsgInfo->Info.MenuType == DISPLAY_MENU_UNLOCK_CRITICAL) {
      ResetDeviceUnlockStatus (MsgInfo->Info.MenuType);
      RebootDevice (RECOVERY_MODE);
    } else {
      RequestBootToRecovery ();
      ExitMenuKeysDetection ();
    }
    break;
  case RESTART:
    if (GetPrimaryBootTarget () == POST_ABL_PRIMARY_BOOT_ESP) {
      RequestBootToEsp ();
      ExitMenuKeysDetection ();
    } else if (GetPrimaryBootTarget () == POST_ABL_PRIMARY_BOOT_ANDROID) {
      RequestBootToAndroid ();
      ExitMenuKeysDetection ();
    } else {
      DEBUG ((EFI_D_WARN,
              "[Fastboot] Primary Boot OS is Post-ABL Fastboot; staying in menu\n"));
      DisplayFastbootMenu ();
    }
    break;
  case POWEROFF:
    ShutdownDevice ();
    break;
  case FASTBOOT:
    RebootDevice (FASTBOOT_MODE);
    break;
  case REBOOT_POST_ABL_FASTBOOT:
    RebootToPostAblFastboot ();
    break;
  case REBOOT_EDL:
    RebootDevice (EMERGENCY_DLOAD);
    break;
  case CONTINUE:
    /* Continue boot, no need to detect the keys'status */
    ExitMenuKeysDetection ();
    break;
  case BACK:
    VerifiedBootMenuShowScreen (MsgInfo, MsgInfo->LastMenuType);
    StartTimer = GetTimerCountms ();
    break;
  case FFBM:
    AsciiSPrint (FfbmPageBuffer, sizeof (FfbmPageBuffer), "ffbm-00");
    if (CardType == NAND) {
      Status = GetNandMiscPartiGuid (&Ptype);
    }
    if (Status == EFI_SUCCESS) {
      WriteToPartition (&Ptype, FfbmPageBuffer, sizeof (FfbmPageBuffer));
    }
    RebootDevice (NORMAL_MODE);
    break;
  case QMMI:
    AsciiSPrint (FfbmPageBuffer, sizeof (FfbmPageBuffer), "qmmi");
    if (CardType == NAND) {
      Status = GetNandMiscPartiGuid (&Ptype);
    }
    if (Status == EFI_SUCCESS) {
      WriteToPartition (&Ptype, FfbmPageBuffer, sizeof (FfbmPageBuffer));
    }
    RebootDevice (NORMAL_MODE);
    break;
  case ALTERNATESLOT:
    /* Force to boot from alternate slot */
    Status = HandleActiveSlotUnbootable (TRUE);
    DEBUG ((EFI_D_WARN,
          "Reset unbootable slots failed enter fastboot mode\n"));
    break;
  case BOOT_ESP:
    RequestBootToEsp ();
    ExitMenuKeysDetection ();
    break;
  case BOOT_ANDROID:
    RequestBootToAndroid ();
    ExitMenuKeysDetection ();
    break;
  case TOGGLE_PRIMARY_OS:
    TogglePrimaryBootOs ();
    DisplayFastbootMenu ();
    break;
  case ALTERNATE_SLOT:
    SwitchToAlternateSlotAndReboot ();
    break;
  }
}

STATIC VOID
UpdateBackground (OPTION_MENU_INFO *MenuInfo,
                  UINT32 LastIndex,
                  UINT32 CurentIndex)
{
  EFI_STATUS Status, Status0;
  UINT32 LastOption = MenuInfo->Info.OptionItems[LastIndex];
  UINT32 CurrentOption = MenuInfo->Info.OptionItems[CurentIndex];

  Status =
      UpdateMsgBackground (&MenuInfo->Info.MsgInfo[CurrentOption], BGR_BLUE);
  Status0 = UpdateMsgBackground (&MenuInfo->Info.MsgInfo[LastOption],
                                 MenuInfo->Info.MsgInfo[LastOption].BgColor);
  if (Status != EFI_SUCCESS || Status0 != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to update option item's background\n"));
    return;
  }
}

/* Update select option's background when volume up key is pressed */
STATIC VOID
MenuVolumeUpFunc (OPTION_MENU_INFO *MenuInfo)
{
  EFI_STATUS Status;
  UINT32 OptionItem = 0;

  UINT32 LastIndex = MenuInfo->Info.OptionIndex;
  UINT32 CurentIndex = LastIndex - 1;

  if (LastIndex == 0 || LastIndex > MenuInfo->Info.OptionNum - 1) {
    CurentIndex = MenuInfo->Info.OptionNum - 1;
    LastIndex = 0;
  }

  MenuInfo->Info.OptionIndex = CurentIndex;
  OptionItem = MenuInfo->Info.OptionItems[CurentIndex];

  if (MenuInfo->Info.MenuType == DISPLAY_MENU_FASTBOOT) {
    Status = UpdateFastbootOptionItem (OptionItem, NULL);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Failed to update fastboot option item\n"));
      return;
    }
  } else {
    UpdateBackground (MenuInfo, LastIndex, CurentIndex);
  }
}

/* Update select option's background when volume down key is pressed */
STATIC VOID
MenuVolumeDownFunc (OPTION_MENU_INFO *MenuInfo)
{
  EFI_STATUS Status;
  UINT32 OptionItem = 0;

  UINT32 LastIndex = MenuInfo->Info.OptionIndex;
  UINT32 CurentIndex = LastIndex + 1;

  if (LastIndex >= MenuInfo->Info.OptionNum - 1) {
    CurentIndex = 0;
    LastIndex = MenuInfo->Info.OptionNum - 1;
  }

  MenuInfo->Info.OptionIndex = CurentIndex;
  OptionItem = MenuInfo->Info.OptionItems[CurentIndex];

  if (MenuInfo->Info.MenuType == DISPLAY_MENU_FASTBOOT) {
    Status = UpdateFastbootOptionItem (OptionItem, NULL);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Failed to update fastboot option item\n"));
      return;
    }
  } else {
    UpdateBackground (MenuInfo, LastIndex, CurentIndex);
  }
}

/* Update device's status via select option */
STATIC VOID
PowerKeyFunc (OPTION_MENU_INFO *MenuInfo)
{
  int Reason = -1;
  UINT32 OptionIndex = MenuInfo->Info.OptionIndex;
  UINT32 OptionItem = 0;
  STATIC BOOLEAN IsRefresh;

  switch (MenuInfo->Info.MenuType) {
  case DISPLAY_MENU_YELLOW:
  case DISPLAY_MENU_ORANGE:
    if (!IsRefresh) {
      /* If the power key is pressed for the first time:
       * Update the warning message and recalculate the timeout
       */
      StartTimer = GetTimerCountms ();
      VerifiedBootMenuUpdateShowScreen (MenuInfo);
      IsRefresh = TRUE;
    } else {
      Reason = CONTINUE;
    }
    break;
  case DISPLAY_MENU_EIO:
    Reason = CONTINUE;
    break;
  case DISPLAY_MENU_MORE_OPTION:
  case DISPLAY_MENU_UNLOCK:
  case DISPLAY_MENU_UNLOCK_CRITICAL:
  case DISPLAY_MENU_LOCK:
  case DISPLAY_MENU_LOCK_CRITICAL:
  case DISPLAY_MENU_FASTBOOT:
    if (OptionIndex < MenuInfo->Info.OptionNum) {
      OptionItem = MenuInfo->Info.OptionItems[OptionIndex];
      Reason = MenuInfo->Info.MsgInfo[OptionItem].Action;
    }
    break;
  default:
    DEBUG ((EFI_D_ERROR, "Unsupported menu type\n"));
    break;
  }

  if (Reason != -1) {
    UpdateDeviceStatus (MenuInfo, Reason);
  }
}

STATIC PAGES_ACTION MenuPagesAction[] = {
        [DISPLAY_MENU_UNLOCK] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_UNLOCK_CRITICAL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_LOCK] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_LOCK_CRITICAL] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_YELLOW] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_ORANGE] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_EIO] =
            {
                NULL, NULL, PowerKeyFunc,
            },
        [DISPLAY_MENU_MORE_OPTION] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
        [DISPLAY_MENU_FASTBOOT] =
            {
                MenuVolumeUpFunc, MenuVolumeDownFunc, PowerKeyFunc,
            },
};

/* Start key detection timer
 * The timer be signaled once after 50ms from the current time
 */
STATIC VOID
StartKeyDetectTimer ()
{
  EFI_STATUS Status;

  Status = gBS->SetTimer (CallbackKeyDetection, TimerRelative, 500000);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "ERROR: Failed to set keys detection Timer: %r\n",
            Status));
    ExitMenuKeysDetection ();
  }
}

/**
  Handle key detection's status
  @param[in] Event      The event of key's detection.
  @param[in] Context    The parameter of key's detection.
  @retval EFI_SUCCESS   The entry point is executed successfully.
  @retval other         Some error occurs when executing this entry point.
 **/
STATIC VOID EFIAPI
MenuKeysHandler (IN EFI_EVENT Event, IN VOID *Context)
{
  UINT64 TimerDiff;
  EFI_STATUS Status = EFI_SUCCESS;
  OPTION_MENU_INFO *MenuInfo = Context;
  UINT32 CurrentKey = SCAN_NULL;
  STATIC UINT32 LastKey = SCAN_NULL;
  STATIC UINT64 KeyPressStartTime;

  if (MenuInfo->Info.TimeoutTime > 0) {
    TimerDiff = GetTimerCountms () - StartTimer;
    if (TimerDiff > (MenuInfo->Info.TimeoutTime) * 1000) {
      ExitMenuKeysDetection ();
      if ((MenuInfo->Info.MenuType == DISPLAY_MENU_EIO) ||
          ((MenuInfo->Info.MsgInfo->Action == POWEROFF) &&
           ((MenuInfo->Info.MenuType == DISPLAY_MENU_YELLOW) ||
            (MenuInfo->Info.MenuType == DISPLAY_MENU_ORANGE))))
        ShutdownDevice ();
      return;
    }
  }

  Status = GetKeyPress (&CurrentKey);
  if (Status != EFI_SUCCESS && Status != EFI_NOT_READY) {
    DEBUG ((EFI_D_ERROR, "Error reading key status: %r\n", Status));
    goto Exit;
  }

  /* Initialize the key press start time when the key is pressed or released */
  if (LastKey != CurrentKey)
    KeyPressStartTime = GetTimerCountms ();

  /* Check whether there is user key action that needed to do.
   * There is key pressed currently. SCAN_NULL means there is no keystroke
   * data available. Treat SCAN_NULL as a special key.
   * If there is any key pressed above KEY_HOLD_TIME_MS time. Do action
   * If the current key is SCAN_NULL, it means the key is released. if the last
   * key is not NULL then do action or do nothing.
   */
  TimerDiff = GetTimerCountms () - KeyPressStartTime;
  if (TimerDiff > KEY_HOLD_TIME_MS || CurrentKey == SCAN_NULL) {
    switch (LastKey) {
    case SCAN_UP:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Up_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Up_Action_Func (MenuInfo);
      break;
    case SCAN_DOWN:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Down_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Down_Action_Func (MenuInfo);
      break;
    case SCAN_SUSPEND:
      if (MenuPagesAction[MenuInfo->Info.MenuType].Enter_Action_Func != NULL)
        MenuPagesAction[MenuInfo->Info.MenuType].Enter_Action_Func (MenuInfo);
      break;
    default:
      break;
    }
    KeyPressStartTime = GetTimerCountms ();
  }

  LastKey = CurrentKey;
  StartKeyDetectTimer ();
  return;

Exit:
  ExitMenuKeysDetection ();
  return;
}

/**
  Create a event and timer to detect key's status
  @param[in] mMenuInfo    The option menu info.
  @retval EFI_SUCCESS     The entry point is executed successfully.
  @retval other           Some error occurs when executing this entry point.
 **/
EFI_STATUS EFIAPI
MenuKeysDetectionInit (IN VOID *mMenuInfo)
{
  EFI_STATUS Status = EFI_SUCCESS;
  OPTION_MENU_INFO *MenuInfo = mMenuInfo;

  if (IsEnableDisplayMenuFlagSupported ()) {
    StartTimer = GetTimerCountms ();

    /* Close the timer and event firstly */
    if (CallbackKeyDetection) {
      gBS->SetTimer (CallbackKeyDetection, TimerCancel, 0);
      gBS->CloseEvent (CallbackKeyDetection);
    }

    /* Create event for handle key status */
    Status =
        gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK,
                          MenuKeysHandler, MenuInfo, &CallbackKeyDetection);
    DEBUG ((EFI_D_VERBOSE, "Create keys detection event: %r\n", Status));

    if (!EFI_ERROR (Status) && CallbackKeyDetection)
      StartKeyDetectTimer ();
  }
  return Status;
}
