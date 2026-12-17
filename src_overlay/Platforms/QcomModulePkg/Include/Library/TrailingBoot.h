/*
 * Copyright (c) 2026, Project Mu / Pakala Post-ABL Fastboot contributors.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#ifndef _TRAILING_BOOT_H_
#define _TRAILING_BOOT_H_

#include <Uefi.h>
#include <Library/PartitionTableUpdate.h>

#define PABL_BOOT_RESERVED_SIZE     0x00800000ULL /* 8 MiB front slot for PABL-FB */
#define PABL_BOOT_META_OFFSET       0x007FF000ULL /* Last 4 KiB block of reserved region */
#define PABL_BOOT_PAYLOAD_OFFSET    0x00800000ULL /* Trailing Android/Linux boot offset */

#define PABL_TRAILING_BOOT_MAGIC    0x54424150U   /* 'PABT' little-endian */
#define PABL_TRAILING_BOOT_VERSION  1U

#define PABL_TB_FLAG_AVB_STRIPPED   0x00000001U
#define PABL_TB_FLAG_ZERO_TRIMMED   0x00000002U
#define PABL_TB_FLAG_AVB_COMPACTED  0x00000004U
#define PABL_TB_FLAG_LOSSLESS_AVB   0x00000008U

#define AVB_FOOTER_SIZE_CONST       64ULL
#define PABL_TB_MAX_VBMETA_SIZE     0x00100000ULL /* 1 MiB max compact AVB meta */

typedef struct {
  UINT64  PurePayloadEnd;
  UINT64  StoredSize;
  UINT32  HeaderVersion;
  UINT32  Flags;
  BOOLEAN HasCompactedAvb;
  UINT64  OrigImageSize;
  UINT64  OrigVbmetaOffset;
  UINT64  OrigPartitionSize;
  UINT64  VbmetaSize;
  UINT8   RewrittenFooter[AVB_FOOTER_SIZE_CONST];
} PABL_TRAILING_BOOT_PLAN;

typedef struct {
  UINT64 PurePayloadEnd;
  UINT32 HeaderVersion;
  UINT32 Flags;
} PABL_FRONT_BOOT_PLAN;

#pragma pack(1)
typedef struct {
  UINT32 Magic;
  UINT16 Version;
  UINT16 HeaderSize;
  UINT64 PayloadOffset;
  UINT64 PayloadSize;
  UINT32 HeaderVersion;
  UINT32 Flags;
  UINT32 PayloadCrc32;
  UINT64 OrigImageSize;
  UINT64 OrigVbmetaOffset;
  UINT64 OrigPartitionSize;
  UINT32 MetaCrc32;
} PABL_TRAILING_BOOT_META;
#pragma pack()

STATIC_ASSERT (sizeof (PABL_TRAILING_BOOT_META) == 64,
               "PABL_TRAILING_BOOT_META size mismatch");

EFI_STATUS
ResolveBootPartitionForSlot (
  IN  CONST CHAR16 *SlotSuffix OPTIONAL,
  OUT CHAR16       *BootPartName,
  IN  UINTN        BootPartNameMaxChars
  );

EFI_STATUS
ValidateAndPlanTrailingBootImage (
  IN  CONST VOID              *ImageData,
  IN  UINT64                  ImageSize,
  OUT PABL_TRAILING_BOOT_PLAN *OutPlan,
  OUT CHAR8                   *ErrMsg OPTIONAL,
  IN  UINTN                   ErrMsgSize
  );

EFI_STATUS
ValidateAndTrimTrailingBootImage (
  IN  CONST VOID *ImageData,
  IN  UINT64     ImageSize,
  OUT UINT64     *OutStrippedSize,
  OUT UINT32     *OutHeaderVersion,
  OUT UINT32     *OutFlags,
  OUT CHAR8      *ErrMsg OPTIONAL,
  IN  UINTN      ErrMsgSize
  );

EFI_STATUS
CheckTrailingBootTargetSlot (
  IN  CONST CHAR16 *BootPartitionName,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  );

EFI_STATUS
FlashTrailingBootImageValidated (
  IN  CONST CHAR16                  *BootPartitionName,
  IN  CONST VOID                    *ImageData,
  IN  UINT64                        ImageSize,
  IN  CONST PABL_TRAILING_BOOT_PLAN *Plan,
  OUT PABL_TRAILING_BOOT_META       *OutMeta OPTIONAL,
  OUT CHAR8                         *ErrMsg OPTIONAL,
  IN  UINTN                         ErrMsgSize
  );

EFI_STATUS
FlashTrailingBootImage (
  IN  CONST CHAR16           *BootPartitionName,
  IN  CONST VOID             *ImageData,
  IN  UINT64                 ImageSize,
  OUT PABL_TRAILING_BOOT_META *OutMeta OPTIONAL,
  OUT CHAR8                  *ErrMsg OPTIONAL,
  IN  UINTN                  ErrMsgSize
  );

EFI_STATUS
ValidateAndPlanFrontPablImage (
  IN  CONST VOID           *ImageData,
  IN  UINT64               ImageSize,
  OUT PABL_FRONT_BOOT_PLAN *OutPlan,
  OUT CHAR8                *ErrMsg OPTIONAL,
  IN  UINTN                ErrMsgSize
  );

EFI_STATUS
CheckFrontPablTargetSlot (
  IN  CONST CHAR16 *BootPartitionName,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  );

EFI_STATUS
FlashFrontPablImageValidated (
  IN  CONST CHAR16               *BootPartitionName,
  IN  CONST VOID                 *ImageData,
  IN  UINT64                     ImageSize,
  IN  CONST PABL_FRONT_BOOT_PLAN *Plan,
  OUT BOOLEAN                    *OutTrailingPreserved OPTIONAL,
  OUT UINT64                     *OutTrailingSize OPTIONAL,
  OUT CHAR8                      *ErrMsg OPTIONAL,
  IN  UINTN                      ErrMsgSize
  );

EFI_STATUS
ReadTrailingBootMeta (
  IN  CONST CHAR16            *BootPartitionName,
  OUT PABL_TRAILING_BOOT_META *OutMeta
  );

EFI_STATUS
EraseTrailingBootImage (
  IN  CONST CHAR16 *BootPartitionName,
  OUT BOOLEAN      *OutHadTrailing OPTIONAL,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  );

EFI_STATUS
LoadTrailingBootImage (
  IN  CONST CHAR16            *BootPartitionName,
  OUT VOID                    **OutImageBuffer,
  OUT UINT32                  *OutImageSize,
  OUT PABL_TRAILING_BOOT_META *OutMeta OPTIONAL
  );

#endif
