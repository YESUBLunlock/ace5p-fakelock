/** @file
  Hardened AArch64 default exception handler with recursion guard, safe RAM
  validation, bounded backtrace/stack dump, and automatic warm reset.

  Copyright (c) 2008 - 2010, Apple Inc. All rights reserved.<BR>
  Copyright (c) 2011 - 2014, ARM Ltd. All rights reserved.<BR>

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Uefi.h>
#include <Library/ArmGenericTimerCounterLib.h>
#include <Library/ArmLib.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/PeCoffGetEntryPointLib.h>
#include <Library/PlatformMemoryMapLib.h>
#include <Library/PrintLib.h>
#include <Library/ResetSystemLib.h>
#include <Library/SerialPortLib.h>
#if defined(USE_SCREEN_FOR_SERIAL_OUTPUT) && (USE_SCREEN_FOR_SERIAL_OUTPUT == 1)
#include <Library/FrameBufferSerialPortLib.h>
#endif
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <Protocol/DebugSupport.h>

#define EXC_PRINT_BUF_SIZE   256
#define MAX_BACKTRACE_FRAMES 24

STATIC CONST CHAR8 *CONST gExceptionTypeString[] = {
  "Synchronous",
  "IRQ",
  "FIQ",
  "SError"
};

STATIC volatile UINT32 mExceptionDepth = 0;

CHAR8 *
GetImageName (
  IN  UINTN  FaultAddress,
  OUT UINTN  *ImageBase,
  OUT UINTN  *PeCoffSizeOfHeaders
  );

STATIC
VOID
EFIAPI
ExcPrint (
  IN CONST CHAR8  *Format,
  ...
  )
{
  CHAR8    Buffer[EXC_PRINT_BUF_SIZE];
  VA_LIST  Marker;
  UINTN    CharCount;

  VA_START (Marker, Format);
  CharCount = AsciiVSPrint (Buffer, sizeof (Buffer), Format, Marker);
  VA_END (Marker);

  if (CharCount > 0) {
#if defined(USE_SCREEN_FOR_SERIAL_OUTPUT) && (USE_SCREEN_FOR_SERIAL_OUTPUT == 1)
    SerialPortWriteCritical ((UINT8 *)Buffer, CharCount);
#else
    SerialPortWrite ((UINT8 *)Buffer, CharCount);
#endif
  }
}

STATIC
BOOLEAN
IsSafeRamPointer (
  IN UINT64  Addr,
  IN UINT64  Len
  )
{
  ARM_MEMORY_REGION_DESCRIPTOR_EX  *MemMap;
  UINT64                           End;

  if (Addr == 0 || Len == 0 || (Addr & 0x7ULL) != 0) {
    return FALSE;
  }

  End = Addr + Len;
  if (End < Addr) {
    return FALSE;
  }

  MemMap = GetPlatformMemoryMap ();
  if (MemMap == NULL) {
    return FALSE;
  }

  while (MemMap->Length != 0) {
    if (MemMap->HobOption != NoHob &&
        MemMap->ResourceType == EFI_RESOURCE_SYSTEM_MEMORY &&
        (MemMap->ArmAttributes == WRITE_BACK ||
         MemMap->ArmAttributes == WRITE_THROUGH) &&
        Addr >= MemMap->Address &&
        End <= (MemMap->Address + MemMap->Length)) {
      return TRUE;
    }
    MemMap++;
  }

  return FALSE;
}

STATIC
VOID
DescribeInstructionOrDataAbort (
  IN CONST CHAR8  *AbortType,
  IN UINTN        Iss
  )
{
  CONST CHAR8  *AbortCause;

  switch (Iss & 0x3f) {
    case 0x0: AbortCause = "Address size fault, zeroth level of translation or translation table base register";
      break;
    case 0x1: AbortCause = "Address size fault, first level";
      break;
    case 0x2: AbortCause = "Address size fault, second level";
      break;
    case 0x3: AbortCause = "Address size fault, third level";
      break;
    case 0x4: AbortCause = "Translation fault, zeroth level";
      break;
    case 0x5: AbortCause = "Translation fault, first level";
      break;
    case 0x6: AbortCause = "Translation fault, second level";
      break;
    case 0x7: AbortCause = "Translation fault, third level";
      break;
    case 0x9: AbortCause = "Access flag fault, first level";
      break;
    case 0xa: AbortCause = "Access flag fault, second level";
      break;
    case 0xb: AbortCause = "Access flag fault, third level";
      break;
    case 0xd: AbortCause = "Permission fault, first level";
      break;
    case 0xe: AbortCause = "Permission fault, second level";
      break;
    case 0xf: AbortCause = "Permission fault, third level";
      break;
    case 0x10: AbortCause = "Synchronous external abort";
      break;
    case 0x18: AbortCause = "Synchronous parity error on memory access";
      break;
    case 0x11: AbortCause = "Asynchronous external abort";
      break;
    case 0x19: AbortCause = "Asynchronous parity error on memory access";
      break;
    case 0x14: AbortCause = "Synchronous external abort on translation table walk, zeroth level";
      break;
    case 0x15: AbortCause = "Synchronous external abort on translation table walk, first level";
      break;
    case 0x16: AbortCause = "Synchronous external abort on translation table walk, second level";
      break;
    case 0x17: AbortCause = "Synchronous external abort on translation table walk, third level";
      break;
    case 0x1c: AbortCause = "Synchronous parity error on memory access on translation table walk, zeroth level";
      break;
    case 0x1d: AbortCause = "Synchronous parity error on memory access on translation table walk, first level";
      break;
    case 0x1e: AbortCause = "Synchronous parity error on memory access on translation table walk, second level";
      break;
    case 0x1f: AbortCause = "Synchronous parity error on memory access on translation table walk, third level";
      break;
    case 0x21: AbortCause = "Alignment fault";
      break;
    case 0x22: AbortCause = "Debug event";
      break;
    case 0x30: AbortCause = "TLB conflict abort";
      break;
    case 0x33:
    case 0x34: AbortCause = "IMPLEMENTATION DEFINED";
      break;
    case 0x35:
    case 0x36: AbortCause = "Domain fault";
      break;
    default: AbortCause = "Unknown";
      break;
  }

  ExcPrint ("%a: %a\n", AbortType, AbortCause);
}

STATIC
VOID
DescribeExceptionSyndrome (
  IN UINT64  Esr
  )
{
  CONST CHAR8  *Message;
  UINTN        Ec;
  UINTN        Iss;

  Ec  = (UINTN)(Esr >> 26);
  Iss = (UINTN)(Esr & 0x00ffffffULL);

  switch (Ec) {
    case 0x15: Message = "SVC executed in AArch64";
      break;
    case 0x20:
    case 0x21: DescribeInstructionOrDataAbort ("Instruction abort", Iss);
      return;
    case 0x22: Message = "PC alignment fault";
      break;
    case 0x23: Message = "SP alignment fault";
      break;
    case 0x24:
    case 0x25: DescribeInstructionOrDataAbort ("Data abort", Iss);
      return;
    default:
      return;
  }

  ExcPrint ("%a\n", Message);
}

STATIC
CONST CHAR8 *
BaseName (
  IN  CONST CHAR8  *FullName
  )
{
  CONST CHAR8  *Str;

  if (FullName == NULL || *FullName == '\0') {
    return "";
  }

  Str = FullName + AsciiStrLen (FullName);
  while (--Str > FullName) {
    if ((*Str == '/') || (*Str == '\\')) {
      return Str + 1;
    }
  }

  return Str;
}

STATIC
VOID
HoldBeforeWarmReset (
  IN UINT32  Seconds
  )
{
  UINTN   Freq;
  UINT64  StartCount;
  UINT64  TargetTicks;

  Freq = ArmGenericTimerGetTimerFreq ();
  if (Freq == 0) {
    volatile UINTN Spin;
    for (Spin = 0; Spin < (UINTN)Seconds * 50000000ULL; Spin++) {
    }
    return;
  }

  StartCount  = ArmGenericTimerGetSystemCount ();
  TargetTicks = (UINT64)Freq * (UINT64)Seconds;
  while ((ArmGenericTimerGetSystemCount () - StartCount) < TargetTicks) {
  }
}

STATIC
VOID
TriggerControlledReset (
  VOID
  )
{
  if (gRT != NULL && gRT->ResetSystem != NULL) {
    gRT->ResetSystem (EfiResetWarm, EFI_SUCCESS, 0, NULL);
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  }
  ResetWarm ();
  ResetCold ();
  CpuDeadLoop ();
}

/**
  This is the default action to take on an unexpected exception.

  Since this is exception context, avoid allocations, ConOut GOP calls, and
  unvalidated pointer dereferences.

  @param  ExceptionType    Type of the exception
  @param  SystemContext    Register state at the time of the Exception

**/
VOID
DefaultExceptionHandler (
  IN     EFI_EXCEPTION_TYPE  ExceptionType,
  IN OUT EFI_SYSTEM_CONTEXT  SystemContext
  )
{
  EFI_SYSTEM_CONTEXT_AARCH64  *Regs;
  UINT32                      Depth;
  CONST CHAR8                 *ExcName;
  CHAR8                       *Pdb;
  UINTN                       ImageBase;
  UINTN                       PeCoffSizeOfHeader;
  UINT64                      FpAddr;
  UINTN                       FrameIdx;
  INT32                       Offset;

  ArmDisableInterrupts ();
  ArmDisableAsynchronousAbort ();

  Depth = ++mExceptionDepth;
  MemoryFence ();

  Regs = SystemContext.SystemContextAArch64;
  if (Depth > 1U) {
    if (Depth == 2U) {
      ExcPrint (
        "\n[EXC] Recursive exception suppressed (ELR=0x%016lx ESR=0x%08lx FAR=0x%016lx)\n",
        (Regs != NULL) ? Regs->ELR : 0ULL,
        (Regs != NULL) ? Regs->ESR : 0ULL,
        (Regs != NULL) ? Regs->FAR : 0ULL
        );
      TriggerControlledReset ();
    }
    CpuDeadLoop ();
  }

  if (Regs == NULL) {
    ExcPrint ("\n[EXC] Null SystemContext\n");
    TriggerControlledReset ();
  }

  ExcName = ((UINTN)ExceptionType < ARRAY_SIZE (gExceptionTypeString))
            ? gExceptionTypeString[ExceptionType]
            : "Unknown";

  ExcPrint ("\n\n%a Exception at 0x%016lx\n", ExcName, Regs->ELR);

  Pdb = GetImageName ((UINTN)Regs->ELR, &ImageBase, &PeCoffSizeOfHeader);
  if (Pdb != NULL) {
    ExcPrint (
      "PC 0x%012lx (0x%012lx+0x%08x) [ 0] %a\n",
      Regs->ELR,
      (UINT64)ImageBase,
      (UINT32)(Regs->ELR - ImageBase),
      BaseName (Pdb)
      );
  } else {
    ExcPrint ("PC 0x%012lx\n", Regs->ELR);
  }

  ExcPrint (
    "SP 0x%016lx  FP 0x%016lx  LR 0x%016lx\n",
    Regs->SP,
    Regs->FP,
    Regs->LR
    );
  ExcPrint (
    "ELR 0x%016lx  SPSR 0x%08lx  ESR 0x%08lx  FAR 0x%016lx\n",
    Regs->ELR,
    Regs->SPSR,
    Regs->ESR,
    Regs->FAR
    );
  ExcPrint (
    "ESR : EC 0x%02x  IL 0x%x  ISS 0x%08x\n",
    (UINT32)((Regs->ESR & 0xFC000000ULL) >> 26),
    (UINT32)((Regs->ESR >> 25) & 0x1ULL),
    (UINT32)(Regs->ESR & 0x01FFFFFFULL)
    );
  DescribeExceptionSyndrome (Regs->ESR);

  ExcPrint ("\nRegisters:\n");
  ExcPrint ("  X0 0x%016lx   X1 0x%016lx\n", Regs->X0, Regs->X1);
  ExcPrint ("  X2 0x%016lx   X3 0x%016lx\n", Regs->X2, Regs->X3);
  ExcPrint ("  X4 0x%016lx   X5 0x%016lx\n", Regs->X4, Regs->X5);
  ExcPrint ("  X6 0x%016lx   X7 0x%016lx\n", Regs->X6, Regs->X7);
  ExcPrint ("  X8 0x%016lx   X9 0x%016lx\n", Regs->X8, Regs->X9);
  ExcPrint (" X10 0x%016lx  X11 0x%016lx\n", Regs->X10, Regs->X11);
  ExcPrint (" X12 0x%016lx  X13 0x%016lx\n", Regs->X12, Regs->X13);
  ExcPrint (" X14 0x%016lx  X15 0x%016lx\n", Regs->X14, Regs->X15);
  ExcPrint (" X16 0x%016lx  X17 0x%016lx\n", Regs->X16, Regs->X17);
  ExcPrint (" X18 0x%016lx  X19 0x%016lx\n", Regs->X18, Regs->X19);
  ExcPrint (" X20 0x%016lx  X21 0x%016lx\n", Regs->X20, Regs->X21);
  ExcPrint (" X22 0x%016lx  X23 0x%016lx\n", Regs->X22, Regs->X23);
  ExcPrint (" X24 0x%016lx  X25 0x%016lx\n", Regs->X24, Regs->X25);
  ExcPrint (" X26 0x%016lx  X27 0x%016lx\n", Regs->X26, Regs->X27);
  ExcPrint (" X28 0x%016lx  X29 0x%016lx\n", Regs->X28, Regs->FP);

  ExcPrint ("\nBacktrace:\n");
  FpAddr = Regs->FP;
  for (FrameIdx = 1; FrameIdx <= MAX_BACKTRACE_FRAMES; FrameIdx++) {
    UINT64  NextFp;
    UINT64  RetLr;

    if (!IsSafeRamPointer (FpAddr, 16ULL)) {
      break;
    }

    NextFp = ((CONST UINT64 *)(UINTN)FpAddr)[0];
    RetLr  = ((CONST UINT64 *)(UINTN)FpAddr)[1];
    Pdb    = GetImageName ((UINTN)RetLr, &ImageBase, &PeCoffSizeOfHeader);
    if (Pdb != NULL) {
      ExcPrint (
        " [%2d] PC 0x%012lx (0x%012lx+0x%08x) %a\n",
        (UINT32)FrameIdx,
        RetLr,
        (UINT64)ImageBase,
        (UINT32)(RetLr - ImageBase),
        BaseName (Pdb)
        );
    } else {
      ExcPrint (" [%2d] PC 0x%012lx\n", (UINT32)FrameIdx, RetLr);
    }

    if (NextFp <= FpAddr || (NextFp - FpAddr) >= 0x100000ULL) {
      break;
    }
    FpAddr = NextFp;
  }

  ExcPrint ("\nStack dump:\n");
  for (Offset = -64; Offset < 192; Offset += 32) {
    UINT64  Addr = Regs->SP + (UINT64)(INT64)Offset;
    if (!IsSafeRamPointer (Addr, 32ULL)) {
      continue;
    }
    ExcPrint (
      "%c %013lx: %016lx %016lx %016lx %016lx\n",
      (Offset == 0) ? '>' : ' ',
      Addr,
      ((CONST UINT64 *)(UINTN)Addr)[0],
      ((CONST UINT64 *)(UINTN)Addr)[1],
      ((CONST UINT64 *)(UINTN)Addr)[2],
      ((CONST UINT64 *)(UINTN)Addr)[3]
      );
  }

  ExcPrint ("\n[EXC] Holding 5s before warm reset (LIVE_RING preserved at 0xF3100000)...\n");
  HoldBeforeWarmReset (5U);

  TriggerControlledReset ();
}
