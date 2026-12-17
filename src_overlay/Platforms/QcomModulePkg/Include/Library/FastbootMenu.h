/* Copyright (c) 2016-2017, The Linux Foundation. All rights reserved.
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

#ifndef _FASTBOOTMENU_H_
#define _FASTBOOTMENU_H_

#define POST_ABL_ONESHOT_NONE           0U
#define POST_ABL_ONESHOT_FASTBOOT_MENU  1U

#define POST_ABL_PRIMARY_BOOT_FASTBOOT  0U
#define POST_ABL_PRIMARY_BOOT_ESP       1U
#define POST_ABL_PRIMARY_BOOT_ANDROID   2U

#define PABL_UPD_MISC_OFFSET            0x2000U
#define PABL_UPD_MISC_MAGIC             0x55424150U /* 'PABU' */
#define PABL_UPD_MISC_VERSION           1U
#define PABL_UPD_FLAG_ENABLED           0x0001U
#define PABL_UPD_FLAG_MODULE_UPD        0x0002U

#define PABL_FB_ALWAYS_SHOW_UPDATE_PROMPT 0
#define PABL_FB_UPDATE_BANNER_Y_PCT     76U

#define PABL_RTC_MISC_OFFSET            0x2100U
#define PABL_RTC_MISC_MAGIC             0x52424150U /* 'PABR' */
#define PABL_RTC_MISC_VERSION           1U
#define PABL_RTC_FLAG_VALID             0x0001U
#define PABL_RTC_MIN_UTC_SEC            1700000000LL
#define PABL_RTC_MIN_TZ_OFFSET_SEC      (-43200)
#define PABL_RTC_MAX_TZ_OFFSET_SEC      50400

#pragma pack(1)
typedef struct {
  UINT32 Magic;
  UINT16 StructVersion;
  UINT16 Flags;
  UINT32 LatestPablVerCode;
  UINT32 DismissedVerCode;
  UINT32 LatestModVerCode;
  UINT32 CheckedUnixTime;
  CHAR8  LatestPablVerName[32];
  CHAR8  LatestModVerName[32];
  UINT8  Reserved[36];
  UINT32 Crc32;
} PABL_UPDATE_HINT;

typedef struct {
  UINT32 Magic;
  UINT16 StructVersion;
  UINT16 Flags;
  UINT32 AnchorRtcRaw;
  INT32  TzOffsetSec;
  INT64  AnchorUtcSec;
  UINT8  Reserved[36];
  UINT32 Crc32;
} PABL_RTC_ANCHOR;
#pragma pack()

VOID DisplayFastbootMenu (VOID);
VOID RefreshFastbootDeviceInfo (VOID);
VOID RefreshFastbootTrailingBootInfo (VOID);
EFI_STATUS
UpdateFastbootOptionItem (UINT32 OptionItem, UINT32 *pLocation);
BOOLEAN IsBootToEspRequested (VOID);
VOID RequestBootToEsp (VOID);
VOID ClearBootToEspRequest (VOID);
BOOLEAN IsBootToAndroidRequested (VOID);
VOID RequestBootToAndroid (VOID);
VOID ClearBootToAndroidRequest (VOID);
BOOLEAN IsBootToRecoveryRequested (VOID);
VOID RequestBootToRecovery (VOID);
VOID ClearBootToRecoveryRequest (VOID);
VOID ConsumePostAblOneShotAndInitCfg (OUT UINT8 *OutOneShotAction);
VOID ReloadPostAblMiscCfg (VOID);
UINT8 GetPrimaryBootTarget (VOID);
CONST CHAR8 *GetPrimaryBootTargetName (IN UINT8 Target);
BOOLEAN IsPrimaryBootEspEnabled (VOID);
BOOLEAN IsScreenLogDisplayEnabled (VOID);
EFI_STATUS SetScreenLogDisplayEnabled (IN BOOLEAN Enabled);
BOOLEAN IsRecordEarlyKlogEnabled (VOID);
EFI_STATUS SetRecordEarlyKlogEnabled (IN BOOLEAN Enabled);
EFI_STATUS RequestPostAblFastbootOneShot (VOID);
VOID RebootToPostAblFastboot (VOID);
EFI_STATUS ReadPostAblUpdateHint (OUT PABL_UPDATE_HINT *OutHint);
EFI_STATUS ReadPostAblRtcAnchor (OUT PABL_RTC_ANCHOR *OutAnchor);
BOOLEAN IsPostAblUpdateAvailable (OUT CHAR8 *OutVerName OPTIONAL,
                                    IN UINTN OutVerNameSize,
                                    OUT UINT32 *OutVerCode OPTIONAL);
VOID DisplayBootUpdateHintOverlay (VOID);
#endif
