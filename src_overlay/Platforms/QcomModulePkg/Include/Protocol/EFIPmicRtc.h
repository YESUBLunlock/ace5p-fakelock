/* Copyright (c) 2016, The Linux Foundation. All rights reserved.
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
#ifndef __EFI_PMIC_RTC_H__
#define __EFI_PMIC_RTC_H__

#define PMIC_RTC_REVISION 0x0000000000010003ULL
#define EFI_QCOM_PMIC_RTC_PROTOCOL_GUID                                        \
  {                                                                            \
    0x1b596d0d, 0x481f, 0xcb9b,                                                \
    {                                                                          \
      0xa3, 0x05, 0x34, 0x82, 0x6d, 0x76, 0xc1, 0x53                           \
    }                                                                          \
  }

typedef struct _EFI_QCOM_PMIC_RTC_PROTOCOL EFI_QCOM_PMIC_RTC_PROTOCOL;

extern EFI_GUID gQcomPmicRtcProtocolGuid;

typedef enum {
  EFI_PM_RTC_12HR_MODE,
  EFI_PM_RTC_24HR_MODE,
  EFI_PM_RTC_INVALID_MODE
} EFI_PM_RTC_DISPLAY_TYPE;

typedef struct {
  UINT16 sec;
  UINT16 msec;
} EFI_PM_RTC_JULIAN_TYPE;

typedef EFI_STATUS (EFIAPI *EFI_PM_RTC_GET_DISPLAY_MODE) (
    IN UINT32 PmicDeviceIndex,
    OUT EFI_PM_RTC_DISPLAY_TYPE *ModePtr);

typedef EFI_STATUS (EFIAPI *EFI_PM_RTC_SET_DISPLAY_MODE) (
    IN UINT32 PmicDeviceIndex,
    IN EFI_PM_RTC_DISPLAY_TYPE Mode);

typedef EFI_STATUS (EFIAPI *EFI_PM_RTC_SET_TIME_VALUE) (
    IN UINT32 PmicDeviceIndex,
    IN EFI_PM_RTC_JULIAN_TYPE *CurrentTimePtr);

typedef EFI_STATUS (EFIAPI *EFI_PM_RTC_GET_TIME_VALUE_RAW) (
    IN UINT32 PmicDeviceIndex,
    OUT UINT32 *TimeValueRaw);

struct _EFI_QCOM_PMIC_RTC_PROTOCOL {
  UINT64 Revision;
  EFI_PM_RTC_GET_DISPLAY_MODE GetDisplayMode;
  EFI_PM_RTC_SET_DISPLAY_MODE SetDisplayMode;
  EFI_PM_RTC_SET_TIME_VALUE SetTimeValue;
  EFI_PM_RTC_GET_TIME_VALUE_RAW GetTimeValueRaw;
};

#endif /* __EFI_PMIC_RTC_H__ */
