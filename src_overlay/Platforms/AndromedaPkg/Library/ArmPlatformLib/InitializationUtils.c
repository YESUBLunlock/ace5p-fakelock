/** @file

  Copyright (c) 2022-2024 DuoWoA authors

  SPDX-License-Identifier: MIT

**/
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/SerialPortLib.h>

#include <Library/MemoryMapHelperLib.h>
#include <Library/PlatformPrePiLib.h>

#include "InitializationUtils.h"

VOID InitializeSharedUartBuffers(VOID)
{
#if USE_SCREEN_FOR_SERIAL_OUTPUT == 1
  ARM_MEMORY_REGION_DESCRIPTOR_EX DisplayMemoryRegion;
  LocateMemoryMapAreaByName("Display Reserved", &DisplayMemoryRegion);

  // Setup Position counter
  INTN *pFbConPosition =
      (INTN
           *)(DisplayMemoryRegion.Address + (FixedPcdGet32(PcdMipiFrameBufferWidth) * FixedPcdGet32(PcdMipiFrameBufferHeight) * FixedPcdGet32(PcdMipiFrameBufferPixelBpp) / 8));

  *(pFbConPosition + 0) = 0;
  *(pFbConPosition + 1) = 0;
  /* Shared FBCON_WINDOW struct right after FBCON_POSITION: Magic='FWIN', MinRow=0 */
  *(volatile UINT32 *)(pFbConPosition + 2) = 0x4E495746U;
  *((volatile UINT32 *)(pFbConPosition + 2) + 1) = 0U;
  *(pFbConPosition + 3) = 0;
  WriteBackInvalidateDataCacheRange((VOID *)pFbConPosition, 32);
#endif

  {
    ARM_MEMORY_REGION_DESCRIPTOR_EX KernelLogRegion;
    if (!EFI_ERROR(LocateMemoryMapAreaByName("Kernel Log", &KernelLogRegion)) &&
        KernelLogRegion.Address != 0 &&
        KernelLogRegion.Length >= 0x120000U) {
      volatile UINT32 *LiveHdr = (volatile UINT32 *)(UINTN)(KernelLogRegion.Address + 0x100000U);
      volatile UINT32 *PrevHdr = (volatile UINT32 *)(UINTN)(KernelLogRegion.Address + 0x110000U);

      InvalidateDataCacheRange((VOID *)(UINTN)LiveHdr, 0x20000U);

      /* Rotate surviving warm-reset live ring log into PREV before resetting live/RESV */
      if (LiveHdr[0] == 0x474C554DU &&
          LiveHdr[3] == 0xFFF0U &&
          LiveHdr[1] < 0xFFF0U &&
          LiveHdr[2] > 0U) {
        CONST volatile UINT8 *Src = (CONST volatile UINT8 *)LiveHdr;
        volatile UINT8 *Dst       = (volatile UINT8 *)PrevHdr;
        for (UINTN i = 0; i < 0x10000U; i++) {
          Dst[i] = Src[i];
        }
        PrevHdr[0] = 0x474F4C50U; /* 'PLOG' */
        WriteBackInvalidateDataCacheRange((VOID *)(UINTN)PrevHdr, 0x10000U);
      }

      LiveHdr[0] = 0x474C554DU; /* 'MULG' */
      LiveHdr[1] = 0U;
      LiveHdr[2] = 0U;
      LiveHdr[3] = 0xFFF0U;
      *((volatile UINT8 *)LiveHdr + 16) = 0;
      WriteBackInvalidateDataCacheRange((VOID *)(UINTN)LiveHdr, 64U);
    }
  }

  {
    ARM_MEMORY_REGION_DESCRIPTOR_EX ResvRegion;
    if (!EFI_ERROR(LocateMemoryMapAreaByName("UEFI RESV", &ResvRegion)) &&
        ResvRegion.Length >= 0x10000) {
      volatile UINT32 *RingHdr = (volatile UINT32 *)(UINTN)ResvRegion.Address;
      volatile UINT8  *RingData = (volatile UINT8 *)(UINTN)(ResvRegion.Address + 16);
      RingHdr[0] = 0x474C554DU; /* 'MULG' */
      RingHdr[1] = 0U;          /* WriteIdx */
      RingHdr[2] = 0U;          /* TotalWritten */
      RingHdr[3] = 0xFFF0U;     /* Capacity */
      RingData[0] = 0;
      WriteBackInvalidateDataCacheRange((VOID *)(UINTN)ResvRegion.Address, 64);
    }
  }

#if USE_MEMORY_FOR_SERIAL_OUTPUT == 1
  ARM_MEMORY_REGION_DESCRIPTOR_EX PStoreMemoryRegion;
  LocateMemoryMapAreaByName("PStore", &PStoreMemoryRegion);

  // Clear PStore area
  UINT8 *base = (UINT8 *)PStoreMemoryRegion.Address;
  for (UINTN i = 0; i < PStoreMemoryRegion.Length; i++) {
    base[i] = 0;
  }
#endif
}

VOID UartInit(VOID)
{
  SerialPortInitialize();
  InitializeSharedUartBuffers();

  DEBUG((EFI_D_INFO, "\nProject Mu on Surface Duo (AArch64)\n"));
  DEBUG(
      (EFI_D_INFO, "Firmware version %s built %a %a\n\n",
       (CHAR16 *)PcdGetPtr(PcdFirmwareVersionString), __TIME__, __DATE__));
}

VOID EarlyInitialization(VOID)
{
  // Initialize UART Serial
  UartInit();

  // Do platform specific initialization here
  PlatformInitialize();
}