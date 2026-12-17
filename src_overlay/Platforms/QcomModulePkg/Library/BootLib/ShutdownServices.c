/** @file
 *
 *  Copyright (c) 2011-2015, ARM Limited. All rights reserved.
 *
 *  This program and the accompanying materials
 *  are licensed and made available under the terms and conditions of the BSD
 *License
 *  which accompanies this distribution.  The full text of the license may be
 *found at
 *  http://opensource.org/licenses/bsd-license.php
 *
 *  THE PROGRAM IS DISTRIBUTED UNDER THE BSD LICENSE ON AN "AS IS" BASIS,
 *  WITHOUT WARRANTIES OR REPRESENTATIONS OF ANY KIND, EITHER EXPRESS OR
 *IMPLIED.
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

#include "ShutdownServices.h"

#include <FastbootLib/FastbootCmds.h>
#include <Guid/ArmMpCoreInfo.h>
#include <Guid/FileInfo.h>
#include <Guid/GlobalVariable.h>
#include <Library/ArmLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/HobLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#define PMK8550_PON_SOFT_SPARE_BUS_ID    0U
#define PMK8550_PON_SOFT_SPARE_SLAVE_ID  0U
#define PMK8550_SDAM2_RESTART_REG        0x7148U
#define PMK8550_PON_SOFT_SPARE_MASK      0xFEU

typedef struct _EFI_QCOM_SPMI_PROTOCOL EFI_QCOM_SPMI_PROTOCOL;

typedef
UINT32
(EFIAPI *EFI_SPMI_READ_LONG) (
  IN EFI_QCOM_SPMI_PROTOCOL *This,
  IN UINT32                  BusId,
  IN UINT32                  SlaveId,
  IN UINT32                  Priority,
  IN UINT32                  RegAddr,
  OUT UINT8                 *Data,
  IN UINT32                  DataLen,
  OUT UINT32                *TotalBytesRead OPTIONAL
  );

typedef
UINT32
(EFIAPI *EFI_SPMI_WRITE_LONG) (
  IN EFI_QCOM_SPMI_PROTOCOL *This,
  IN UINT32                  BusId,
  IN UINT32                  SlaveId,
  IN UINT32                  Priority,
  IN UINT32                  RegAddr,
  IN UINT8                  *Data,
  IN UINT32                  DataLen
  );

struct _EFI_QCOM_SPMI_PROTOCOL {
  UINT64              Revision;
  EFI_SPMI_READ_LONG  ReadLong;
  EFI_SPMI_WRITE_LONG WriteLong;
};

STATIC EFI_GUID mQcomSpmiProtocolGuid = {
  0xfa5f306b,
  0xf47d,
  0x4ac4,
  { 0xa4, 0x7d, 0x88, 0x2f, 0x82, 0x04, 0xec, 0x30 }
};

STATIC VOID
SyncPmicSoftSpareRebootReason (
  IN UINT8 RebootReason
  )
{
  EFI_STATUS             Status;
  EFI_QCOM_SPMI_PROTOCOL *Spmi = NULL;
  UINT8                  OldVal = 0;
  UINT8                  NewVal = 0;
  UINT32                 BytesRead = 0;
  UINT32                 SpmiRes;

  Status = gBS->LocateProtocol (&mQcomSpmiProtocolGuid, NULL, (VOID **)&Spmi);
  if (EFI_ERROR (Status) || Spmi == NULL ||
      Spmi->ReadLong == NULL || Spmi->WriteLong == NULL) {
    DEBUG ((EFI_D_ERROR,
            "PM_PON_SOFT_SPARE(0x7148): LocateProtocol(SPMI) failed: %r\n",
            Status));
    return;
  }

  SpmiRes = Spmi->ReadLong (Spmi,
                            PMK8550_PON_SOFT_SPARE_BUS_ID,
                            PMK8550_PON_SOFT_SPARE_SLAVE_ID,
                            0,
                            PMK8550_SDAM2_RESTART_REG,
                            &OldVal,
                            1,
                            &BytesRead);
  if (SpmiRes != 0) {
    DEBUG ((EFI_D_ERROR,
            "PM_PON_SOFT_SPARE(0x7148): ReadLong failed: res=0x%x\n",
            SpmiRes));
    return;
  }

  NewVal = (UINT8)((OldVal & 0x01U) |
                   (((UINT32)RebootReason << 1) & PMK8550_PON_SOFT_SPARE_MASK));
  if (NewVal != OldVal) {
    SpmiRes = Spmi->WriteLong (Spmi,
                               PMK8550_PON_SOFT_SPARE_BUS_ID,
                               PMK8550_PON_SOFT_SPARE_SLAVE_ID,
                               0,
                               PMK8550_SDAM2_RESTART_REG,
                               &NewVal,
                               1);
    if (SpmiRes != 0) {
      DEBUG ((EFI_D_ERROR,
              "PM_PON_SOFT_SPARE(0x7148): WriteLong(0x%02x) failed: res=0x%x\n",
              NewVal,
              SpmiRes));
      return;
    }
  }

  DEBUG ((EFI_D_WARN,
          "PM_PON_SOFT_SPARE(0x7148): 0x%02x -> 0x%02x (reason=%u)\n",
          OldVal,
          NewVal,
          RebootReason));
}

EFI_STATUS ShutdownUefiBootServices (VOID)
{
  EFI_STATUS Status;
  EFI_PHYSICAL_ADDRESS LiveRingAddr = 0;
  UINTN MemoryMapSize;
  EFI_MEMORY_DESCRIPTOR *MemoryMap;
  UINTN MapKey;
  UINTN DescriptorSize;
  UINT32 DescriptorVersion;
  UINTN Pages;

  WaitForFlashFinished ();
  FlushMuRingLogToLogFs ("exit-bs");
  LiveRingAddr = GetLiveMuRingLogAddress ();

  MemoryMap = NULL;
  MemoryMapSize = 0;
  Pages = 0;

  do {
    Status = gBS->GetMemoryMap (&MemoryMapSize, MemoryMap, &MapKey,
                                &DescriptorSize, &DescriptorVersion);
    if (Status == EFI_BUFFER_TOO_SMALL) {

      Pages = EFI_SIZE_TO_PAGES (MemoryMapSize) + 1;
      MemoryMap = AllocatePages (Pages);
      if (!MemoryMap) {
        DEBUG ((EFI_D_ERROR, "Failed to allocate pages for memory map\n"));
        return EFI_OUT_OF_RESOURCES;
      }

      //
      // Get System MemoryMap
      //
      Status = gBS->GetMemoryMap (&MemoryMapSize, MemoryMap, &MapKey,
                                  &DescriptorSize, &DescriptorVersion);
    }

    // Don't do anything between the GetMemoryMap() and ExitBootServices()
    if (!EFI_ERROR (Status)) {
      Status = gBS->ExitBootServices (gImageHandle, MapKey);
      if (EFI_ERROR (Status)) {
        FreePages (MemoryMap, Pages);
        MemoryMap = NULL;
        MemoryMapSize = 0;
      }
    }
  } while (EFI_ERROR (Status));

  SealLiveMuRingLogAt (LiveRingAddr);

  return Status;
}

#ifdef DISABLE_KERNEL_PROTOCOL
EFI_STATUS PreparePlatformHardware (VOID)
{
  volatile UINTN StackMarker = 0;

  ArmDisableBranchPrediction ();

  /* ArmDisableAllExceptions */
  ArmDisableInterrupts ();
  ArmDisableAsynchronousAbort ();

  WriteBackInvalidateDataCacheRange (
    (VOID *)(((UINTN)&StackMarker - 0x4000U) & ~(UINTN)0xFFFU),
    0x10000U);
  ArmInvalidateInstructionCache ();
  ArmDataSynchronizationBarrier ();

  ArmDisableDataCache ();
  ArmDisableInstructionCache ();
  ArmDisableMmu ();
  ArmInvalidateTlb ();
  ArmInvalidateInstructionCache ();
  ArmDataSynchronizationBarrier ();
  ArmInstructionSynchronizationBarrier ();
  return EFI_SUCCESS;
}
#else
EFI_STATUS PreparePlatformHardware (EFI_KERNEL_PROTOCOL *KernIntf,
    VOID *KernelLoadAddr, UINTN KernelSizeActual, VOID *RamdiskLoadAddr,
    UINTN RamdiskSizeActual, VOID *DeviceTreeLoadAddr,
    UINTN DeviceTreeSizeActual, VOID *CallerStackCurrent, UINTN CallerStackBase)
{
  Thread *ThreadNum = NULL;
  VOID *StackBase = NULL;
  VOID **StackCurrent = NULL;
  BOOLEAN HasThreadStack = FALSE;
  volatile UINTN StackMarker = 0;
  UINTN LocalSp = (UINTN)&StackMarker;

  if (KernIntf != NULL &&
      KernIntf->Version >= EFI_KERNEL_PROTOCOL_VERSION &&
      KernIntf->Thread != NULL) {
    ThreadNum = KernIntf->Thread->GetCurrentThread ();
    if (ThreadNum != NULL) {
      StackCurrent = KernIntf->Thread->ThreadGetUnsafeSPCurrent (ThreadNum);
      StackBase = KernIntf->Thread->ThreadGetUnsafeSPBase (ThreadNum);
      HasThreadStack = (StackCurrent != NULL && (UINTN)StackBase > (UINTN)StackCurrent);
    }
  }

  ArmDisableBranchPrediction ();

  /* ArmDisableAllExceptions */
  ArmDisableInterrupts ();
  ArmDisableAsynchronousAbort ();

  // Clean, invalidate, disable data cache
  if (KernelLoadAddr != NULL && KernelSizeActual > 0) {
    WriteBackInvalidateDataCacheRange (KernelLoadAddr, KernelSizeActual);
  }
  if (RamdiskLoadAddr != NULL && RamdiskSizeActual > 0) {
    WriteBackInvalidateDataCacheRange (RamdiskLoadAddr, RamdiskSizeActual);
  }
  if (DeviceTreeLoadAddr != NULL && DeviceTreeSizeActual > 0) {
    WriteBackInvalidateDataCacheRange (DeviceTreeLoadAddr, DeviceTreeSizeActual);
  }
  if (HasThreadStack) {
    WriteBackInvalidateDataCacheRange ((VOID *)StackCurrent,
                  (UINTN)StackBase - (UINTN)StackCurrent);
  }

  ArmInvalidateInstructionCache ();

  if (CallerStackCurrent != NULL && CallerStackBase > (UINTN)CallerStackCurrent) {
    WriteBackInvalidateDataCacheRange (CallerStackCurrent,
                  CallerStackBase - (UINTN)CallerStackCurrent);
  }
  if (CallerStackCurrent == NULL ||
      LocalSp < (UINTN)CallerStackCurrent ||
      LocalSp >= CallerStackBase) {
    WriteBackInvalidateDataCacheRange (
      (VOID *)((LocalSp - 0x4000U) & ~(UINTN)0xFFFU),
      0x10000U);
  }

  ArmDataSynchronizationBarrier ();
  ArmDisableDataCache ();
  ArmDisableInstructionCache ();
  ArmDisableMmu ();
  ArmInvalidateTlb ();
  ArmInvalidateInstructionCache ();
  ArmDataSynchronizationBarrier ();
  ArmInstructionSynchronizationBarrier ();
  return EFI_SUCCESS;
}
#endif

VOID
RebootDevice (UINT8 RebootReason)
{
  ResetDataType ResetData;
  EFI_STATUS Status = EFI_INVALID_PARAMETER;

  WaitForFlashFinished ();

  if (RebootReason != EMERGENCY_DLOAD) {
    SyncPmicSoftSpareRebootReason (RebootReason);
  }
  FlushMuRingLogToLogFs ("reboot");

  StrnCpyS (ResetData.DataBuffer, ARRAY_SIZE (ResetData.DataBuffer),
            (CONST CHAR16 *)STR_RESET_PARAM, ARRAY_SIZE (STR_RESET_PARAM) - 1);
  ResetData.Bdata = RebootReason;
  if (RebootReason == NORMAL_MODE)
    Status = EFI_SUCCESS;

  if (RebootReason == EMERGENCY_DLOAD)
    gRT->ResetSystem (EfiResetPlatformSpecific, EFI_SUCCESS,
                      StrSize ((CONST CHAR16 *)STR_RESET_PLAT_SPECIFIC_EDL),
                      STR_RESET_PLAT_SPECIFIC_EDL);

  gRT->ResetSystem (EfiResetCold, Status, sizeof (ResetDataType),
                    (VOID *)&ResetData);
}

VOID ShutdownDevice (VOID)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;

  WaitForFlashFinished ();
  FlushMuRingLogToLogFs ("shutdown");

  gRT->ResetSystem (EfiResetShutdown, Status, 0, NULL);

  /* Flow never comes here and is fatal if it comes here.*/
  ASSERT (0);
}
