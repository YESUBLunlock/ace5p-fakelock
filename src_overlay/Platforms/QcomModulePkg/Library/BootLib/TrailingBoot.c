/*
 * Copyright (c) 2026, Project Mu / Pakala Post-ABL Fastboot contributors.
 * SPDX-License-Identifier: BSD-2-Clause-Patent
 */

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PartitionTableUpdate.h>
#include <Library/PrintLib.h>
#include <Library/TrailingBoot.h>
#include <Library/UefiBootServicesTableLib.h>

#include "BootImage.h"
#include "zlib/zlib.h"

#define TRAILING_BOOT_IO_CHUNK_SIZE  (4U * 1024U * 1024U)
#define AVB_FOOTER_SIZE              64U
#define AVB_FOOTER_MAGIC             "AVBf"
#define AVB_VBMETA_MAGIC             "AVB0"
#define AVB_GKI_MAX_EXTRA_SIZE       0x10000ULL
#define UEFI_SHIM_PROBE_BYTES        512U
#define UEFI_GZIP_PROBE_IN_LIMIT     65536ULL

STATIC voidpf
TrailingBootZlibAlloc (
  IN voidpf Opaque,
  IN uInt   Items,
  IN uInt   Size
  )
{
  UINTN TotalBytes;

  (VOID)Opaque;
  if ((Items == 0) || (Size == 0)) {
    return Z_NULL;
  }
  if ((UINTN)Items > (MAX_UINTN / (UINTN)Size)) {
    return Z_NULL;
  }
  TotalBytes = (UINTN)Items * (UINTN)Size;
  return (voidpf)AllocateZeroPool (TotalBytes);
}

STATIC void
TrailingBootZlibFree (
  IN voidpf Opaque,
  IN voidpf Addr
  )
{
  (VOID)Opaque;
  if (Addr != Z_NULL) {
    FreePool (Addr);
  }
}

STATIC BOOLEAN
IsUefiBootShimImage (
  IN CONST UINT8 *Data,
  IN UINT64      Size,
  IN UINT64      PurePayloadEnd,
  IN UINT32      HeaderVersion
  )
{
  STATIC CONST UINT8 Ffs2Guid[16] = {
    0x78, 0xE5, 0x8C, 0x8C, 0x3D, 0x8A, 0x1C, 0x4F,
    0x99, 0x35, 0x89, 0x61, 0x85, 0xC3, 0x2D, 0xD3
  };
  STATIC CONST UINT8 Ffs3Guid[16] = {
    0x7A, 0xC0, 0x73, 0x54, 0xCB, 0x3D, 0xCA, 0x4D,
    0xBD, 0x6F, 0x1E, 0x96, 0x89, 0xE7, 0x34, 0x9A
  };
  UINT64      KernelOff = 0;
  UINT64      KernelSize = 0;
  CONST UINT8 *KernelData;
  UINT8       ProbeBuf[UEFI_SHIM_PROBE_BYTES];
  UINTN       ProbeLen = 0;
  UINTN       FvBase;

  if ((Data == NULL) || (PurePayloadEnd > PABL_BOOT_META_OFFSET)) {
    return FALSE;
  }

  if (HeaderVersion <= BOOT_HEADER_VERSION_TWO) {
    CONST boot_img_hdr *Hdr0 = (CONST boot_img_hdr *)Data;
    KernelOff = Hdr0->page_size;
    KernelSize = Hdr0->kernel_size;
  } else if (HeaderVersion <= BOOT_HEADER_VERSION_FOUR) {
    CONST boot_img_hdr_v3 *Hdr3 = (CONST boot_img_hdr_v3 *)Data;
    KernelOff = BOOT_IMG_MAX_PAGE_SIZE;
    KernelSize = Hdr3->kernel_size;
  } else {
    return FALSE;
  }

  if ((KernelSize < 0x48ULL) || (KernelOff > Size) ||
      (KernelSize > (Size - KernelOff))) {
    return FALSE;
  }

  KernelData = Data + KernelOff;
  ZeroMem (ProbeBuf, sizeof (ProbeBuf));

  if ((KernelSize > 10ULL) && (KernelData[0] == 0x1FU) &&
      (KernelData[1] == 0x8BU) && (KernelData[2] == 0x08U)) {
    UINT8    Flags = KernelData[3];
    UINT64   Pos = 10ULL;
    z_stream Stream;
    int      ZRet;
    UINT64   Rem;

    if ((Flags & 0x04U) != 0) {
      UINT16 XLen;
      if ((Pos + 2ULL) > KernelSize) {
        return FALSE;
      }
      XLen = (UINT16)KernelData[Pos] | ((UINT16)KernelData[Pos + 1ULL] << 8);
      Pos += 2ULL;
      if ((UINT64)XLen > (KernelSize - Pos)) {
        return FALSE;
      }
      Pos += XLen;
    }

    if ((Flags & 0x08U) != 0) {
      while ((Pos < KernelSize) && (KernelData[Pos] != 0)) {
        Pos++;
      }
      if (Pos >= KernelSize) {
        return FALSE;
      }
      Pos++;
    }

    if ((Flags & 0x10U) != 0) {
      while ((Pos < KernelSize) && (KernelData[Pos] != 0)) {
        Pos++;
      }
      if (Pos >= KernelSize) {
        return FALSE;
      }
      Pos++;
    }

    if ((Flags & 0x02U) != 0) {
      if ((Pos + 2ULL) > KernelSize) {
        return FALSE;
      }
      Pos += 2ULL;
    }

    if (Pos >= KernelSize) {
      return FALSE;
    }

    Rem = KernelSize - Pos;
    ZeroMem (&Stream, sizeof (Stream));
    Stream.zalloc = TrailingBootZlibAlloc;
    Stream.zfree = TrailingBootZlibFree;
    Stream.opaque = Z_NULL;
    Stream.next_in = (Bytef *)(UINTN)(KernelData + Pos);
    Stream.avail_in = (uInt)((Rem > UEFI_GZIP_PROBE_IN_LIMIT)
                                 ? UEFI_GZIP_PROBE_IN_LIMIT
                                 : Rem);
    Stream.next_out = (Bytef *)ProbeBuf;
    Stream.avail_out = (uInt)sizeof (ProbeBuf);

    ZRet = inflateInit2 (&Stream, -MAX_WBITS);
    if (ZRet != Z_OK) {
      return FALSE;
    }

    ZRet = inflate (&Stream, Z_NO_FLUSH);
    if ((ZRet == Z_OK) || (ZRet == Z_STREAM_END)) {
      ProbeLen = (UINTN)Stream.total_out;
    }
    inflateEnd (&Stream);
  } else {
    ProbeLen = (UINTN)((KernelSize < sizeof (ProbeBuf)) ? KernelSize
                                                        : sizeof (ProbeBuf));
    CopyMem (ProbeBuf, KernelData, ProbeLen);
  }

  for (FvBase = 0; (FvBase + 0x38U) <= ProbeLen; FvBase += 4U) {
    if ((CompareMem (ProbeBuf + FvBase + 0x28U, "_FVH", 4) == 0) &&
        (ProbeBuf[FvBase + 0x37U] == 0x02U) &&
        ((CompareMem (ProbeBuf + FvBase + 0x10U, Ffs2Guid, sizeof (Ffs2Guid)) == 0) ||
         (CompareMem (ProbeBuf + FvBase + 0x10U, Ffs3Guid, sizeof (Ffs3Guid)) == 0))) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC VOID
SetErrMsg (
  OUT CHAR8      *ErrMsg OPTIONAL,
  IN  UINTN      ErrMsgSize,
  IN  CONST CHAR8 *Format,
  ...
  )
{
  VA_LIST Marker;

  if ((ErrMsg == NULL) || (ErrMsgSize == 0)) {
    return;
  }

  VA_START (Marker, Format);
  AsciiVSPrint (ErrMsg, ErrMsgSize, Format, Marker);
  VA_END (Marker);
}

STATIC BOOLEAN
SafeAddU64 (
  IN  UINT64 A,
  IN  UINT64 B,
  OUT UINT64 *Out
  )
{
  if (A > (MAX_UINT64 - B)) {
    return FALSE;
  }
  *Out = A + B;
  return TRUE;
}

STATIC BOOLEAN
SafeAlignUpU64 (
  IN  UINT64 Value,
  IN  UINT64 Align,
  OUT UINT64 *Out
  )
{
  UINT64 Rem;

  if ((Align == 0) || ((Align & (Align - 1ULL)) != 0)) {
    return FALSE;
  }
  Rem = Value & (Align - 1ULL);
  if (Rem == 0) {
    *Out = Value;
    return TRUE;
  }
  return SafeAddU64 (Value, Align - Rem, Out);
}

STATIC BOOLEAN
FindFirstNonZeroByte (
  IN  CONST UINT8 *Buf,
  IN  UINT64      Len,
  OUT UINT64      *OutOffset
  )
{
  UINT64 Index = 0;

  while ((Index < Len) && ((((UINTN)(Buf + Index)) & 7U) != 0)) {
    if (Buf[Index] != 0) {
      *OutOffset = Index;
      return TRUE;
    }
    Index++;
  }

  while ((Index + 64ULL) <= Len) {
    CONST UINT64 *P = (CONST UINT64 *)(UINTN)(Buf + Index);
    UINT64 Acc = (P[0] | P[1] | P[2] | P[3]) | (P[4] | P[5] | P[6] | P[7]);
    if (Acc != 0) {
      for (UINT64 Sub = 0; Sub < 64ULL; Sub++) {
        if (Buf[Index + Sub] != 0) {
          *OutOffset = Index + Sub;
          return TRUE;
        }
      }
    }
    Index += 64ULL;
  }

  while ((Index + 8ULL) <= Len) {
    CONST UINT64 *Ptr64 = (CONST UINT64 *)(UINTN)(Buf + Index);
    if (*Ptr64 != 0) {
      for (UINT64 Sub = 0; Sub < 8ULL; Sub++) {
        if (Buf[Index + Sub] != 0) {
          *OutOffset = Index + Sub;
          return TRUE;
        }
      }
    }
    Index += 8ULL;
  }

  while (Index < Len) {
    if (Buf[Index] != 0) {
      *OutOffset = Index;
      return TRUE;
    }
    Index++;
  }

  return FALSE;
}

STATIC UINT32
Crc32StreamUpdate (
  IN UINT32     PrevCrc,
  IN CONST VOID *Data,
  IN UINTN      Len
  )
{
  CONST UINT8 *Bytes = (CONST UINT8 *)Data;
  UINT32      Crc = ~PrevCrc;

  if ((Data == NULL) || (Len == 0)) {
    return PrevCrc;
  }

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
  while ((Len > 0) && ((((UINTN)Bytes) & 7U) != 0)) {
    UINT32 ByteVal = *Bytes++;
    __asm__ ("crc32b %w0, %w0, %w1" : "+r" (Crc) : "r" (ByteVal));
    Len--;
  }

  while (Len >= 32U) {
    CONST UINT64 *P = (CONST UINT64 *)(UINTN)Bytes;
    UINT64 W0 = P[0];
    UINT64 W1 = P[1];
    UINT64 W2 = P[2];
    UINT64 W3 = P[3];
    __asm__ (
      "crc32x %w0, %w0, %x1\n\t"
      "crc32x %w0, %w0, %x2\n\t"
      "crc32x %w0, %w0, %x3\n\t"
      "crc32x %w0, %w0, %x4"
      : "+r" (Crc)
      : "r" (W0), "r" (W1), "r" (W2), "r" (W3)
    );
    Bytes += 32U;
    Len -= 32U;
  }

  while (Len >= 8U) {
    UINT64 W0 = *(CONST UINT64 *)(UINTN)Bytes;
    __asm__ ("crc32x %w0, %w0, %x1" : "+r" (Crc) : "r" (W0));
    Bytes += 8U;
    Len -= 8U;
  }

  while (Len > 0) {
    UINT32 ByteVal = *Bytes++;
    __asm__ ("crc32b %w0, %w0, %w1" : "+r" (Crc) : "r" (ByteVal));
    Len--;
  }
#else
  {
    STATIC BOOLEAN TableInit = FALSE;
    STATIC UINT32  Table[256];

    if (!TableInit) {
      UINT32 Entry;
      UINT32 Bit;
      for (Entry = 0; Entry < 256U; Entry++) {
        UINT32 Val = Entry;
        for (Bit = 0; Bit < 8U; Bit++) {
          Val = (Val & 1U) ? ((Val >> 1) ^ 0xEDB88320U) : (Val >> 1);
        }
        Table[Entry] = Val;
      }
      TableInit = TRUE;
    }

    while ((Len > 0) && ((((UINTN)Bytes) & 7U) != 0)) {
      Crc = (Crc >> 8) ^ Table[(Crc ^ *Bytes++) & 0xFFU];
      Len--;
    }

    while (Len >= 8U) {
      UINT64 W0 = *(CONST UINT64 *)(UINTN)Bytes;
      UINT32 Shift;
      for (Shift = 0; Shift < 8U; Shift++) {
        Crc = (Crc >> 8) ^ Table[(Crc ^ (UINT32)(W0 & 0xFFU)) & 0xFFU];
        W0 >>= 8;
      }
      Bytes += 8U;
      Len -= 8U;
    }

    while (Len > 0) {
      Crc = (Crc >> 8) ^ Table[(Crc ^ *Bytes++) & 0xFFU];
      Len--;
    }
  }
#endif
  return ~Crc;
}

STATIC EFI_STATUS
ComputeAndroidBootPayloadEnd (
  IN  CONST UINT8 *Data,
  IN  UINT64      Size,
  OUT UINT64      *OutPayloadEnd,
  OUT UINT32      *OutHeaderVersion,
  OUT CHAR8       *ErrMsg OPTIONAL,
  IN  UINTN       ErrMsgSize
  )
{
  CONST boot_img_hdr *Hdr0;
  UINT32 HeaderVersion;
  UINT64 Total = 0;
  UINT64 Aligned = 0;

  if ((Data == NULL) || (OutPayloadEnd == NULL) || (OutHeaderVersion == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (Size < BOOT_IMG_MAX_PAGE_SIZE) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Image smaller than 4096 bytes");
    return EFI_BAD_BUFFER_SIZE;
  }

  if (CompareMem (Data, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Missing ANDROID! boot magic");
    return EFI_COMPROMISED_DATA;
  }

  Hdr0 = (CONST boot_img_hdr *)Data;
  HeaderVersion = Hdr0->header_version;
  if (HeaderVersion > BOOT_HEADER_VERSION_FOUR) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Unsupported boot header_version %u",
               HeaderVersion);
    return EFI_UNSUPPORTED;
  }

  if (HeaderVersion <= BOOT_HEADER_VERSION_TWO) {
    UINT64 PageSize = Hdr0->page_size;

    if ((PageSize < 2048ULL) || (PageSize > 65536ULL) ||
        ((PageSize & (PageSize - 1ULL)) != 0)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Invalid v0-v2 page_size %lu", PageSize);
      return EFI_COMPROMISED_DATA;
    }
    if (Size < PageSize) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Image smaller than v0-v2 page_size");
      return EFI_BAD_BUFFER_SIZE;
    }
    if (Hdr0->kernel_size == 0) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Boot image kernel_size is 0");
      return EFI_COMPROMISED_DATA;
    }

    Total = PageSize;
    if (!SafeAlignUpU64 (Hdr0->kernel_size, PageSize, &Aligned) ||
        !SafeAddU64 (Total, Aligned, &Total) ||
        !SafeAlignUpU64 (Hdr0->ramdisk_size, PageSize, &Aligned) ||
        !SafeAddU64 (Total, Aligned, &Total) ||
        !SafeAlignUpU64 (Hdr0->second_size, PageSize, &Aligned) ||
        !SafeAddU64 (Total, Aligned, &Total)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Boot v0-v2 section size overflow");
      return EFI_BAD_BUFFER_SIZE;
    }

    if (HeaderVersion >= BOOT_HEADER_VERSION_ONE) {
      CONST struct boot_img_hdr_v1 *Hdr1 =
          (CONST struct boot_img_hdr_v1 *)(Data + BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET);
      if (!SafeAlignUpU64 (Hdr1->recovery_dtbo_size, PageSize, &Aligned) ||
          !SafeAddU64 (Total, Aligned, &Total)) {
        SetErrMsg (ErrMsg, ErrMsgSize, "Boot v1 recovery_dtbo overflow");
        return EFI_BAD_BUFFER_SIZE;
      }
    }

    if (HeaderVersion == BOOT_HEADER_VERSION_TWO) {
      CONST struct boot_img_hdr_v2 *Hdr2 =
          (CONST struct boot_img_hdr_v2 *)(Data + BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET +
                                           BOOT_IMAGE_HEADER_V2_OFFSET);
      if (!SafeAlignUpU64 (Hdr2->dtb_size, PageSize, &Aligned) ||
          !SafeAddU64 (Total, Aligned, &Total)) {
        SetErrMsg (ErrMsg, ErrMsgSize, "Boot v2 dtb_size overflow");
        return EFI_BAD_BUFFER_SIZE;
      }
    }
  } else {
    CONST boot_img_hdr_v3 *Hdr3 = (CONST boot_img_hdr_v3 *)Data;
    UINT64 PageSize = BOOT_IMG_MAX_PAGE_SIZE;

    if (Hdr3->kernel_size == 0) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Boot v3/v4 kernel_size is 0");
      return EFI_COMPROMISED_DATA;
    }

    Total = PageSize;
    if (!SafeAlignUpU64 (Hdr3->kernel_size, PageSize, &Aligned) ||
        !SafeAddU64 (Total, Aligned, &Total) ||
        !SafeAlignUpU64 (Hdr3->ramdisk_size, PageSize, &Aligned) ||
        !SafeAddU64 (Total, Aligned, &Total)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Boot v3/v4 section size overflow");
      return EFI_BAD_BUFFER_SIZE;
    }

    if (HeaderVersion == BOOT_HEADER_VERSION_FOUR) {
      UINT32 SignatureSize = 0;

      if (Hdr3->header_size < (sizeof (boot_img_hdr_v3) + sizeof (UINT32))) {
        SetErrMsg (ErrMsg, ErrMsgSize, "Invalid v4 header_size %u",
                   Hdr3->header_size);
        return EFI_COMPROMISED_DATA;
      }
      CopyMem (&SignatureSize, Data + sizeof (boot_img_hdr_v3),
               sizeof (SignatureSize));
      if (!SafeAlignUpU64 (SignatureSize, PageSize, &Aligned) ||
          !SafeAddU64 (Total, Aligned, &Total)) {
        SetErrMsg (ErrMsg, ErrMsgSize, "Boot v4 signature_size overflow");
        return EFI_BAD_BUFFER_SIZE;
      }
    }
  }

  if (Total > Size) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "Truncated boot image: need 0x%lx bytes, got 0x%lx", Total, Size);
    return EFI_BAD_BUFFER_SIZE;
  }

  *OutPayloadEnd = Total;
  *OutHeaderVersion = HeaderVersion;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
LocateGptPartitionBlkIo (
  IN  CONST CHAR16          *PartitionName,
  OUT EFI_BLOCK_IO_PROTOCOL **OutBlkIo
  )
{
  EFI_STATUS        Status;
  PartiSelectFilter HandleFilter;
  HandleInfo        HandleInfoList[2];
  UINT32            MaxHandles;
  UINT32            BlkIOAttrib;

  if ((PartitionName == NULL) || (PartitionName[0] == L'\0') || (OutBlkIo == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *OutBlkIo = NULL;

  BlkIOAttrib = BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                BLK_IO_SEL_PARTITIONED_GPT |
                BLK_IO_SEL_MATCH_PARTITION_LABEL;
  ZeroMem (&HandleFilter, sizeof (HandleFilter));
  HandleFilter.PartitionLabel = (CHAR16 *)PartitionName;
  MaxHandles = ARRAY_SIZE (HandleInfoList);

  Status = GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);
  if (EFI_ERROR (Status)) {
    return Status;
  }
  if (MaxHandles == 0) {
    return EFI_NOT_FOUND;
  }
  if (MaxHandles != 1) {
    return EFI_LOAD_ERROR;
  }
  if ((HandleInfoList[0].BlkIo == NULL) ||
      (HandleInfoList[0].BlkIo->Media == NULL) ||
      (HandleInfoList[0].BlkIo->Media->BlockSize == 0)) {
    return EFI_VOLUME_CORRUPTED;
  }

  *OutBlkIo = HandleInfoList[0].BlkIo;
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
WriteBlocksInChunks (
  IN EFI_BLOCK_IO_PROTOCOL *BlkIo,
  IN UINT64                ByteOffset,
  IN CONST VOID            *Buffer,
  IN UINT64                ByteSize
  )
{
  EFI_STATUS  Status = EFI_SUCCESS;
  UINT32      BlockSize;
  EFI_LBA     CurLba;
  UINT64      Remaining;
  CONST UINT8 *Ptr;

  if ((BlkIo == NULL) || (Buffer == NULL) || (BlkIo->Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  BlockSize = BlkIo->Media->BlockSize;
  if ((BlockSize == 0) || ((ByteOffset % BlockSize) != 0) ||
      ((ByteSize % BlockSize) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  CurLba = ByteOffset / BlockSize;
  Remaining = ByteSize;
  Ptr = (CONST UINT8 *)Buffer;

  while (Remaining > 0) {
    UINTN Chunk = (Remaining > TRAILING_BOOT_IO_CHUNK_SIZE)
                      ? TRAILING_BOOT_IO_CHUNK_SIZE
                      : (UINTN)Remaining;

    Chunk = (Chunk / BlockSize) * BlockSize;
    if (Chunk == 0) {
      Chunk = BlockSize;
    }

    Status = BlkIo->WriteBlocks (BlkIo, BlkIo->Media->MediaId, CurLba, Chunk,
                                 (VOID *)Ptr);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    CurLba += Chunk / BlockSize;
    Ptr += Chunk;
    Remaining -= Chunk;
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ReadBlocksInChunks (
  IN  EFI_BLOCK_IO_PROTOCOL *BlkIo,
  IN  UINT64                ByteOffset,
  OUT VOID                  *Buffer,
  IN  UINT64                ByteSize
  )
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32     BlockSize;
  EFI_LBA    CurLba;
  UINT64     Remaining;
  UINT8      *Ptr;

  if ((BlkIo == NULL) || (Buffer == NULL) || (BlkIo->Media == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  BlockSize = BlkIo->Media->BlockSize;
  if ((BlockSize == 0) || ((ByteOffset % BlockSize) != 0) ||
      ((ByteSize % BlockSize) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  CurLba = ByteOffset / BlockSize;
  Remaining = ByteSize;
  Ptr = (UINT8 *)Buffer;

  while (Remaining > 0) {
    UINTN Chunk = (Remaining > TRAILING_BOOT_IO_CHUNK_SIZE)
                      ? TRAILING_BOOT_IO_CHUNK_SIZE
                      : (UINTN)Remaining;

    Chunk = (Chunk / BlockSize) * BlockSize;
    if (Chunk == 0) {
      Chunk = BlockSize;
    }

    Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, CurLba, Chunk, Ptr);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    CurLba += Chunk / BlockSize;
    Ptr += Chunk;
    Remaining -= Chunk;
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
VerifyFrontSlotHostsPabl (
  IN  EFI_BLOCK_IO_PROTOCOL *BlkIo,
  IN  CONST CHAR16          *BootPartitionName,
  OUT CHAR8                 *ErrMsg OPTIONAL,
  IN  UINTN                 ErrMsgSize
  )
{
  EFI_STATUS Status;
  UINT32     BlockSize = BlkIo->Media->BlockSize;
  UINT64     PartitionSize = GetPartitionSize (BlkIo);
  UINTN      ReadSize = (BlockSize >= BOOT_IMG_MAX_PAGE_SIZE)
                            ? BlockSize
                            : BOOT_IMG_MAX_PAGE_SIZE;
  UINT8      *HdrBuf;
  CONST boot_img_hdr *Hdr0;
  UINT64     FrontPayloadEnd = 0;
  UINT64     Aligned = 0;

  if ((PartitionSize <= PABL_BOOT_PAYLOAD_OFFSET) ||
      ((PABL_BOOT_META_OFFSET % BlockSize) != 0) ||
      ((PABL_BOOT_PAYLOAD_OFFSET % BlockSize) != 0) ||
      ((ReadSize % BlockSize) != 0)) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "%s geometry incompatible with trailing boot", BootPartitionName);
    return EFI_UNSUPPORTED;
  }

  HdrBuf = AllocateZeroPool (ReadSize);
  if (HdrBuf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = BlkIo->ReadBlocks (BlkIo, BlkIo->Media->MediaId, 0, ReadSize, HdrBuf);
  if (EFI_ERROR (Status)) {
    FreePool (HdrBuf);
    SetErrMsg (ErrMsg, ErrMsgSize, "Failed reading header of %s: %r",
               BootPartitionName, Status);
    return Status;
  }

  if (CompareMem (HdrBuf, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0) {
    FreePool (HdrBuf);
    SetErrMsg (ErrMsg, ErrMsgSize,
               "%s has no PABL-FB; flash pabl_fb or raw_boot",
               BootPartitionName);
    return EFI_COMPROMISED_DATA;
  }

  Hdr0 = (CONST boot_img_hdr *)HdrBuf;
  if (Hdr0->header_version <= BOOT_HEADER_VERSION_TWO) {
    UINT64 PageSize = Hdr0->page_size;
    if ((PageSize < 2048ULL) || (PageSize > 65536ULL) ||
        ((PageSize & (PageSize - 1ULL)) != 0) || (Hdr0->kernel_size == 0)) {
      FreePool (HdrBuf);
      SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot header is invalid",
                 BootPartitionName);
      return EFI_COMPROMISED_DATA;
    }
    FrontPayloadEnd = PageSize;
    if (!SafeAlignUpU64 (Hdr0->kernel_size, PageSize, &Aligned) ||
        !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd) ||
        !SafeAlignUpU64 (Hdr0->ramdisk_size, PageSize, &Aligned) ||
        !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd) ||
        !SafeAlignUpU64 (Hdr0->second_size, PageSize, &Aligned) ||
        !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd)) {
      FreePool (HdrBuf);
      SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot sizes overflow",
                 BootPartitionName);
      return EFI_COMPROMISED_DATA;
    }
  } else if (Hdr0->header_version <= BOOT_HEADER_VERSION_FOUR) {
    CONST boot_img_hdr_v3 *Hdr3 = (CONST boot_img_hdr_v3 *)HdrBuf;
    if (Hdr3->kernel_size == 0) {
      FreePool (HdrBuf);
      SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot kernel_size is 0",
                 BootPartitionName);
      return EFI_COMPROMISED_DATA;
    }
    FrontPayloadEnd = BOOT_IMG_MAX_PAGE_SIZE;
    if (!SafeAlignUpU64 (Hdr3->kernel_size, BOOT_IMG_MAX_PAGE_SIZE, &Aligned) ||
        !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd) ||
        !SafeAlignUpU64 (Hdr3->ramdisk_size, BOOT_IMG_MAX_PAGE_SIZE, &Aligned) ||
        !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd)) {
      FreePool (HdrBuf);
      SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot sizes overflow",
                 BootPartitionName);
      return EFI_COMPROMISED_DATA;
    }
    if (Hdr0->header_version == BOOT_HEADER_VERSION_FOUR) {
      UINT32 SigSz = 0;
      CopyMem (&SigSz, HdrBuf + sizeof (boot_img_hdr_v3), sizeof (SigSz));
      if (!SafeAlignUpU64 (SigSz, BOOT_IMG_MAX_PAGE_SIZE, &Aligned) ||
          !SafeAddU64 (FrontPayloadEnd, Aligned, &FrontPayloadEnd)) {
        FreePool (HdrBuf);
        SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot sig size overflow",
                   BootPartitionName);
        return EFI_COMPROMISED_DATA;
      }
    }
  } else {
    FreePool (HdrBuf);
    SetErrMsg (ErrMsg, ErrMsgSize, "%s front boot version %u unsupported",
               BootPartitionName, Hdr0->header_version);
    return EFI_UNSUPPORTED;
  }

  FreePool (HdrBuf);

  if (FrontPayloadEnd > PABL_BOOT_META_OFFSET) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "%s lacks PABL-FB; flash pabl_fb or raw_boot",
               BootPartitionName);
    return EFI_VOLUME_FULL;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ResolveBootPartitionForSlot (
  IN  CONST CHAR16 *SlotSuffix OPTIONAL,
  OUT CHAR16       *BootPartName,
  IN  UINTN        BootPartNameMaxChars
  )
{
  CONST CHAR16 *EffectiveSuffix = SlotSuffix;

  if ((BootPartName == NULL) || (BootPartNameMaxChars < 8)) {
    return EFI_INVALID_PARAMETER;
  }

  if (!PartitionHasMultiSlot ((CONST CHAR16 *)L"boot")) {
    return StrCpyS (BootPartName, BootPartNameMaxChars, L"boot");
  }

  if ((EffectiveSuffix == NULL) || (EffectiveSuffix[0] == L'\0')) {
    Slot CurSlot = GetCurrentSlotSuffix ();
    if (CurSlot.Suffix[0] == L'\0') {
      return EFI_NOT_FOUND;
    }
    UnicodeSPrint (BootPartName, BootPartNameMaxChars * sizeof (CHAR16),
                   L"boot%s", CurSlot.Suffix);
    return EFI_SUCCESS;
  }

  if (EffectiveSuffix[0] == L'_') {
    UnicodeSPrint (BootPartName, BootPartNameMaxChars * sizeof (CHAR16),
                   L"boot%s", EffectiveSuffix);
  } else {
    UnicodeSPrint (BootPartName, BootPartNameMaxChars * sizeof (CHAR16),
                   L"boot_%s", EffectiveSuffix);
  }
  return EFI_SUCCESS;
}

EFI_STATUS
ValidateAndPlanTrailingBootImage (
  IN  CONST VOID              *ImageData,
  IN  UINT64                  ImageSize,
  OUT PABL_TRAILING_BOOT_PLAN *OutPlan,
  OUT CHAR8                   *ErrMsg OPTIONAL,
  IN  UINTN                   ErrMsgSize
  )
{
  EFI_STATUS  Status;
  CONST UINT8 *Data = (CONST UINT8 *)ImageData;
  UINT64      PurePayloadEnd = 0;
  UINT32      HeaderVersion = 0;
  UINT64      BadOffset = 0;

  if ((ImageData == NULL) || (OutPlan == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (OutPlan, sizeof (*OutPlan));

  Status = ComputeAndroidBootPayloadEnd (Data, ImageSize, &PurePayloadEnd,
                                         &HeaderVersion, ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (IsUefiBootShimImage (Data, ImageSize, PurePayloadEnd, HeaderVersion)) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "UEFI/PABL-FB image detected; use 'flash pabl_fb'");
    return EFI_UNSUPPORTED;
  }

  OutPlan->PurePayloadEnd = PurePayloadEnd;
  OutPlan->StoredSize = PurePayloadEnd;
  OutPlan->HeaderVersion = HeaderVersion;

  if (ImageSize == PurePayloadEnd) {
    OutPlan->Flags = 0;
    return EFI_SUCCESS;
  }

  /* Check AVB footer first so AVB-wrapped images only scan zero padding once. */
  if ((ImageSize >= (PurePayloadEnd + AVB_FOOTER_SIZE)) &&
      (CompareMem (Data + ImageSize - AVB_FOOTER_SIZE, AVB_FOOTER_MAGIC, 4) == 0)) {
    CONST UINT8 *Footer = Data + ImageSize - AVB_FOOTER_SIZE;
    UINT32      VerMajorBe = 0;
    UINT64      OrigSizeBe = 0;
    UINT64      VbmetaOffBe = 0;
    UINT64      VbmetaSzBe = 0;
    UINT32      VerMajor;
    UINT64      OrigSize;
    UINT64      VbmetaOff;
    UINT64      VbmetaSz;
    UINT64      FooterStart = ImageSize - AVB_FOOTER_SIZE;
    UINT64      VbmetaEnd = 0;
    UINT64      CompactSize = 0;
    UINT64      NewOrigSizeBe = 0;
    UINT64      NewVbmetaOffBe = 0;

    CopyMem (&VerMajorBe, Footer + 4, sizeof (VerMajorBe));
    CopyMem (&OrigSizeBe, Footer + 12, sizeof (OrigSizeBe));
    CopyMem (&VbmetaOffBe, Footer + 20, sizeof (VbmetaOffBe));
    CopyMem (&VbmetaSzBe, Footer + 28, sizeof (VbmetaSzBe));

    VerMajor = SwapBytes32 (VerMajorBe);
    OrigSize = SwapBytes64 (OrigSizeBe);
    VbmetaOff = SwapBytes64 (VbmetaOffBe);
    VbmetaSz = SwapBytes64 (VbmetaSzBe);

    if ((VerMajor != 1U) ||
        (OrigSize < PurePayloadEnd) ||
        (VbmetaOff < OrigSize) ||
        (VbmetaSz < 256ULL) ||
        (VbmetaSz > PABL_TB_MAX_VBMETA_SIZE) ||
        (VbmetaOff > FooterStart) ||
        (VbmetaSz > (FooterStart - VbmetaOff)) ||
        (CompareMem (Data + VbmetaOff, AVB_VBMETA_MAGIC, 4) != 0)) {
      SetErrMsg (ErrMsg, ErrMsgSize,
                 "Invalid AVB footer metadata (orig=0x%lx vb=0x%lx+0x%lx)",
                 OrigSize, VbmetaOff, VbmetaSz);
      return EFI_COMPROMISED_DATA;
    }

    VbmetaEnd = VbmetaOff + VbmetaSz;
    if (OrigSize > PurePayloadEnd) {
      UINT64 GapLen = OrigSize - PurePayloadEnd;
      if (FindFirstNonZeroByte (Data + PurePayloadEnd, GapLen, &BadOffset)) {
        /* Stock GKI v4 boot images place a 4K-aligned AVB0 cert block right after kernel. */
        if ((GapLen > AVB_GKI_MAX_EXTRA_SIZE) ||
            ((GapLen & 0xFFFULL) != 0) ||
            (CompareMem (Data + PurePayloadEnd, AVB_VBMETA_MAGIC, 4) != 0)) {
          SetErrMsg (ErrMsg, ErrMsgSize,
                     "Non-zero pre-AVB data at 0x%lx (payload end 0x%lx)",
                     PurePayloadEnd + BadOffset, PurePayloadEnd);
          return EFI_COMPROMISED_DATA;
        }
      }
    }

    if (FindFirstNonZeroByte (Data + OrigSize, VbmetaOff - OrigSize, &BadOffset)) {
      SetErrMsg (ErrMsg, ErrMsgSize,
                 "Non-zero padding before vbmeta at 0x%lx", OrigSize + BadOffset);
      return EFI_COMPROMISED_DATA;
    }

    if (FindFirstNonZeroByte (Data + VbmetaEnd, FooterStart - VbmetaEnd, &BadOffset)) {
      SetErrMsg (ErrMsg, ErrMsgSize,
                 "Non-zero padding after vbmeta at 0x%lx", VbmetaEnd + BadOffset);
      return EFI_COMPROMISED_DATA;
    }

    if (!SafeAddU64 (OrigSize, VbmetaSz, &CompactSize) ||
        !SafeAddU64 (CompactSize, AVB_FOOTER_SIZE, &CompactSize) ||
        (CompactSize > MAX_UINT32)) {
      SetErrMsg (ErrMsg, ErrMsgSize,
                 "Compacted boot+AVB size overflow (orig=0x%lx vb=0x%lx)",
                 OrigSize, VbmetaSz);
      return EFI_BAD_BUFFER_SIZE;
    }

    OutPlan->StoredSize = CompactSize;
    OutPlan->Flags = PABL_TB_FLAG_AVB_COMPACTED |
                     PABL_TB_FLAG_ZERO_TRIMMED |
                     PABL_TB_FLAG_LOSSLESS_AVB;
    OutPlan->HasCompactedAvb = TRUE;
    OutPlan->OrigImageSize = OrigSize;
    OutPlan->OrigVbmetaOffset = VbmetaOff;
    OutPlan->OrigPartitionSize = ImageSize;
    OutPlan->VbmetaSize = VbmetaSz;
    CopyMem (OutPlan->RewrittenFooter, Footer, AVB_FOOTER_SIZE);
    NewOrigSizeBe = SwapBytes64 (OrigSize);
    NewVbmetaOffBe = SwapBytes64 (OrigSize);
    CopyMem (OutPlan->RewrittenFooter + 12, &NewOrigSizeBe, sizeof (NewOrigSizeBe));
    CopyMem (OutPlan->RewrittenFooter + 20, &NewVbmetaOffBe, sizeof (NewVbmetaOffBe));
    return EFI_SUCCESS;
  }

  if (!FindFirstNonZeroByte (Data + PurePayloadEnd, ImageSize - PurePayloadEnd,
                             &BadOffset)) {
    OutPlan->Flags = PABL_TB_FLAG_ZERO_TRIMMED;
    return EFI_SUCCESS;
  }

  SetErrMsg (ErrMsg, ErrMsgSize,
             "Trailing non-zero data at 0x%lx after payload (0x%lx)",
             PurePayloadEnd + BadOffset, PurePayloadEnd);
  return EFI_COMPROMISED_DATA;
}

EFI_STATUS
ValidateAndTrimTrailingBootImage (
  IN  CONST VOID *ImageData,
  IN  UINT64     ImageSize,
  OUT UINT64     *OutStrippedSize,
  OUT UINT32     *OutHeaderVersion,
  OUT UINT32     *OutFlags,
  OUT CHAR8      *ErrMsg OPTIONAL,
  IN  UINTN      ErrMsgSize
  )
{
  EFI_STATUS              Status;
  PABL_TRAILING_BOOT_PLAN Plan;

  if ((OutStrippedSize == NULL) || (OutHeaderVersion == NULL) ||
      (OutFlags == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  *OutStrippedSize = 0;
  *OutHeaderVersion = 0;
  *OutFlags = 0;

  Status = ValidateAndPlanTrailingBootImage (ImageData, ImageSize, &Plan,
                                             ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *OutStrippedSize = Plan.StoredSize;
  *OutHeaderVersion = Plan.HeaderVersion;
  *OutFlags = Plan.Flags;
  return EFI_SUCCESS;
}

EFI_STATUS
CheckTrailingBootTargetSlot (
  IN  CONST CHAR16 *BootPartitionName,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  )
{
  EFI_STATUS            Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;

  if (BootPartitionName == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Partition %s not found (%r)",
               BootPartitionName, Status);
    return Status;
  }

  return VerifyFrontSlotHostsPabl (BlkIo, BootPartitionName, ErrMsg, ErrMsgSize);
}

EFI_STATUS
FlashTrailingBootImageValidated (
  IN  CONST CHAR16                  *BootPartitionName,
  IN  CONST VOID                    *ImageData,
  IN  UINT64                        ImageSize,
  IN  CONST PABL_TRAILING_BOOT_PLAN *Plan,
  OUT PABL_TRAILING_BOOT_META       *OutMeta OPTIONAL,
  OUT CHAR8                         *ErrMsg OPTIONAL,
  IN  UINTN                         ErrMsgSize
  )
{
  EFI_STATUS              Status;
  EFI_BLOCK_IO_PROTOCOL   *BlkIo = NULL;
  UINT32                  BlockSize;
  UINT64                  PartitionSize;
  UINT64                  BaseDataEnd;
  UINT64                  FullBlockBytes;
  UINT64                  RemPayloadBytes;
  UINT64                  TrailerSize;
  UINT64                  AlignedTrailerSize = 0;
  UINT64                  AlignedPayloadSize = 0;
  UINT8                   *TrailerBuf = NULL;
  UINT8                   *ScratchBlock = NULL;
  PABL_TRAILING_BOOT_META Meta;
  UINT32                  PayloadCrc = 0;
  UINT32                  MetaCrc = 0;
  UINT64                  T0;
  UINT64                  TCrcEnd;
  UINT64                  TWriteEnd;
  UINT64                  TFlushEnd;

  if ((BootPartitionName == NULL) || (ImageData == NULL) ||
      (ImageSize == 0) || (Plan == NULL) ||
      (Plan->PurePayloadEnd == 0) ||
      (Plan->StoredSize < Plan->PurePayloadEnd) ||
      (ImageSize < Plan->PurePayloadEnd)) {
    return EFI_INVALID_PARAMETER;
  }

  BaseDataEnd = Plan->HasCompactedAvb ? Plan->OrigImageSize : Plan->PurePayloadEnd;
  if (Plan->HasCompactedAvb) {
    if ((BaseDataEnd < Plan->PurePayloadEnd) ||
        (BaseDataEnd > ImageSize) ||
        (Plan->VbmetaSize < 256ULL) ||
        (Plan->VbmetaSize > PABL_TB_MAX_VBMETA_SIZE) ||
        (Plan->OrigVbmetaOffset > ImageSize) ||
        (Plan->VbmetaSize > (ImageSize - Plan->OrigVbmetaOffset)) ||
        (Plan->StoredSize !=
         (BaseDataEnd + Plan->VbmetaSize + AVB_FOOTER_SIZE))) {
      return EFI_INVALID_PARAMETER;
    }
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Partition %s not found (%r)",
               BootPartitionName, Status);
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  PartitionSize = GetPartitionSize (BlkIo);

  Status = VerifyFrontSlotHostsPabl (BlkIo, BootPartitionName, ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (!SafeAlignUpU64 (Plan->StoredSize, BlockSize, &AlignedPayloadSize) ||
      (AlignedPayloadSize > (PartitionSize - PABL_BOOT_PAYLOAD_OFFSET))) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "Payload 0x%lx B exceeds trailing capacity 0x%lx B on %s",
               Plan->StoredSize, PartitionSize - PABL_BOOT_PAYLOAD_OFFSET,
               BootPartitionName);
    return EFI_VOLUME_FULL;
  }

  T0 = GetTimerCountms ();
  PayloadCrc = Crc32StreamUpdate (0U, ImageData, (UINTN)BaseDataEnd);
  if (Plan->HasCompactedAvb) {
    PayloadCrc = Crc32StreamUpdate (
        PayloadCrc, (CONST UINT8 *)ImageData + Plan->OrigVbmetaOffset,
        (UINTN)Plan->VbmetaSize);
    PayloadCrc = Crc32StreamUpdate (PayloadCrc, Plan->RewrittenFooter,
                                    AVB_FOOTER_SIZE);
  }
  TCrcEnd = GetTimerCountms ();

  ScratchBlock = AllocateZeroPool (BlockSize);
  if (ScratchBlock == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  FullBlockBytes = (BaseDataEnd / BlockSize) * BlockSize;
  RemPayloadBytes = BaseDataEnd - FullBlockBytes;

  if (FullBlockBytes > 0) {
    Status = WriteBlocksInChunks (BlkIo, PABL_BOOT_PAYLOAD_OFFSET, ImageData,
                                  FullBlockBytes);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Write payload failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  TrailerSize = Plan->StoredSize - FullBlockBytes;
  if (TrailerSize > 0) {
    if (!SafeAlignUpU64 (TrailerSize, BlockSize, &AlignedTrailerSize) ||
        (AlignedTrailerSize > MAX_UINTN)) {
      FreePool (ScratchBlock);
      return EFI_BAD_BUFFER_SIZE;
    }
    TrailerBuf = AllocateZeroPool ((UINTN)AlignedTrailerSize);
    if (TrailerBuf == NULL) {
      FreePool (ScratchBlock);
      return EFI_OUT_OF_RESOURCES;
    }

    if (RemPayloadBytes > 0) {
      CopyMem (TrailerBuf, (CONST UINT8 *)ImageData + FullBlockBytes,
               (UINTN)RemPayloadBytes);
    }
    if (Plan->HasCompactedAvb) {
      CopyMem (TrailerBuf + RemPayloadBytes,
               (CONST UINT8 *)ImageData + Plan->OrigVbmetaOffset,
               (UINTN)Plan->VbmetaSize);
      CopyMem (TrailerBuf + RemPayloadBytes + Plan->VbmetaSize,
               Plan->RewrittenFooter, AVB_FOOTER_SIZE);
    }

    Status = WriteBlocksInChunks (BlkIo,
                                  PABL_BOOT_PAYLOAD_OFFSET + FullBlockBytes,
                                  TrailerBuf, AlignedTrailerSize);
    FreePool (TrailerBuf);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Write tail block failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  /* Clear the block right after payload and the partition tail block (stale AVBf). */
  ZeroMem (ScratchBlock, BlockSize);
  if ((PABL_BOOT_PAYLOAD_OFFSET + AlignedPayloadSize + BlockSize) <= PartitionSize) {
    Status = WriteBlocksInChunks (BlkIo,
                                  PABL_BOOT_PAYLOAD_OFFSET + AlignedPayloadSize,
                                  ScratchBlock, BlockSize);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Clear post-payload block failed: %r", Status);
      return Status;
    }
  }

  if ((PartitionSize >= BlockSize) &&
      ((PartitionSize - BlockSize) > (PABL_BOOT_PAYLOAD_OFFSET + AlignedPayloadSize))) {
    Status = WriteBlocksInChunks (BlkIo, PartitionSize - BlockSize, ScratchBlock,
                                  BlockSize);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Clear partition tail block failed: %r", Status);
      return Status;
    }
  }

  /* Commit metadata block last for power-loss safety. */
  ZeroMem (&Meta, sizeof (Meta));
  Meta.Magic = PABL_TRAILING_BOOT_MAGIC;
  Meta.Version = PABL_TRAILING_BOOT_VERSION;
  Meta.HeaderSize = (UINT16)sizeof (Meta);
  Meta.PayloadOffset = PABL_BOOT_PAYLOAD_OFFSET;
  Meta.PayloadSize = Plan->StoredSize;
  Meta.HeaderVersion = Plan->HeaderVersion;
  Meta.Flags = Plan->Flags;
  Meta.PayloadCrc32 = PayloadCrc;
  Meta.OrigImageSize = Plan->OrigImageSize;
  Meta.OrigVbmetaOffset = Plan->OrigVbmetaOffset;
  Meta.OrigPartitionSize = Plan->OrigPartitionSize;
  Status = gBS->CalculateCrc32 (&Meta, OFFSET_OF (PABL_TRAILING_BOOT_META, MetaCrc32),
                                &MetaCrc);
  if (EFI_ERROR (Status)) {
    FreePool (ScratchBlock);
    return Status;
  }
  Meta.MetaCrc32 = MetaCrc;

  ZeroMem (ScratchBlock, BlockSize);
  CopyMem (ScratchBlock, &Meta, sizeof (Meta));
  Status = WriteBlocksInChunks (BlkIo, PABL_BOOT_META_OFFSET, ScratchBlock,
                                BlockSize);
  FreePool (ScratchBlock);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Write metadata block failed on %s: %r",
               BootPartitionName, Status);
    return Status;
  }

  TWriteEnd = GetTimerCountms ();
  if (BlkIo->FlushBlocks != NULL) {
    Status = BlkIo->FlushBlocks (BlkIo);
    if (EFI_ERROR (Status)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "FlushBlocks failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }
  TFlushEnd = GetTimerCountms ();

  DEBUG ((EFI_D_WARN,
          "TrailingBoot flash %s: crc=%llums write=%llums flush=%llums\n",
          BootPartitionName,
          (UINT64)(TCrcEnd - T0),
          (UINT64)(TWriteEnd - TCrcEnd),
          (UINT64)(TFlushEnd - TWriteEnd)));

  if (OutMeta != NULL) {
    CopyMem (OutMeta, &Meta, sizeof (Meta));
  }
  return EFI_SUCCESS;
}

EFI_STATUS
FlashTrailingBootImage (
  IN  CONST CHAR16            *BootPartitionName,
  IN  CONST VOID              *ImageData,
  IN  UINT64                  ImageSize,
  OUT PABL_TRAILING_BOOT_META *OutMeta OPTIONAL,
  OUT CHAR8                   *ErrMsg OPTIONAL,
  IN  UINTN                   ErrMsgSize
  )
{
  EFI_STATUS              Status;
  PABL_TRAILING_BOOT_PLAN Plan;

  Status = ValidateAndPlanTrailingBootImage (ImageData, ImageSize, &Plan,
                                             ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return FlashTrailingBootImageValidated (BootPartitionName, ImageData,
                                          ImageSize, &Plan, OutMeta,
                                          ErrMsg, ErrMsgSize);
}

EFI_STATUS
ReadTrailingBootMeta (
  IN  CONST CHAR16            *BootPartitionName,
  OUT PABL_TRAILING_BOOT_META *OutMeta
  )
{
  EFI_STATUS              Status;
  EFI_BLOCK_IO_PROTOCOL   *BlkIo = NULL;
  UINT32                  BlockSize;
  UINT64                  PartitionSize;
  UINT8                   *Buf;
  PABL_TRAILING_BOOT_META Meta;
  UINT32                  CalcCrc = 0;
  UINT64                  AlignedSize = 0;

  if ((BootPartitionName == NULL) || (OutMeta == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  ZeroMem (OutMeta, sizeof (*OutMeta));

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  PartitionSize = GetPartitionSize (BlkIo);
  if (((PABL_BOOT_META_OFFSET % BlockSize) != 0) ||
      (PartitionSize <= PABL_BOOT_PAYLOAD_OFFSET) ||
      (sizeof (PABL_TRAILING_BOOT_META) > BlockSize)) {
    return EFI_UNSUPPORTED;
  }

  Buf = AllocateZeroPool (BlockSize);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = ReadBlocksInChunks (BlkIo, PABL_BOOT_META_OFFSET, Buf, BlockSize);
  if (EFI_ERROR (Status)) {
    FreePool (Buf);
    return Status;
  }

  CopyMem (&Meta, Buf, sizeof (Meta));
  FreePool (Buf);

  if (Meta.Magic != PABL_TRAILING_BOOT_MAGIC) {
    return EFI_NOT_FOUND;
  }

  if ((Meta.Version != PABL_TRAILING_BOOT_VERSION) ||
      (Meta.HeaderSize != sizeof (Meta))) {
    return EFI_CRC_ERROR;
  }

  Status = gBS->CalculateCrc32 (&Meta, OFFSET_OF (PABL_TRAILING_BOOT_META, MetaCrc32),
                                &CalcCrc);
  if (EFI_ERROR (Status) || (CalcCrc != Meta.MetaCrc32)) {
    DEBUG ((EFI_D_ERROR,
            "TrailingBoot meta CRC mismatch on %s (got 0x%08x, exp 0x%08x)\n",
            BootPartitionName, CalcCrc, Meta.MetaCrc32));
    return EFI_CRC_ERROR;
  }

  if ((Meta.PayloadOffset != PABL_BOOT_PAYLOAD_OFFSET) ||
      ((Meta.PayloadOffset % BlockSize) != 0) ||
      (Meta.PayloadSize < BOOT_IMG_MAX_PAGE_SIZE) ||
      (Meta.PayloadSize > MAX_UINT32) ||
      !SafeAlignUpU64 (Meta.PayloadSize, BlockSize, &AlignedSize) ||
      (AlignedSize > (PartitionSize - Meta.PayloadOffset))) {
    DEBUG ((EFI_D_ERROR,
            "TrailingBoot meta out of bounds on %s (off=0x%lx sz=0x%lx part=0x%lx)\n",
            BootPartitionName, Meta.PayloadOffset, Meta.PayloadSize, PartitionSize));
    return EFI_CRC_ERROR;
  }

  CopyMem (OutMeta, &Meta, sizeof (Meta));
  return EFI_SUCCESS;
}

EFI_STATUS
EraseTrailingBootImage (
  IN  CONST CHAR16 *BootPartitionName,
  OUT BOOLEAN      *OutHadTrailing OPTIONAL,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  )
{
  EFI_STATUS              Status;
  EFI_BLOCK_IO_PROTOCOL   *BlkIo = NULL;
  UINT32                  BlockSize;
  UINT64                  PartitionSize;
  UINT64                  MetaRegionSize;
  UINT64                  TrailingSize;
  UINT8                   *ZeroBuf = NULL;
  UINTN                   ZeroBufSize = 0;
  UINT64                  CurOffset;
  UINT64                  Remaining;
  PABL_TRAILING_BOOT_META ExistingMeta;
  UINT64                  T0;
  UINT64                  TEnd;

  if (OutHadTrailing != NULL) {
    *OutHadTrailing = FALSE;
  }

  if (BootPartitionName == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Partition %s not found (%r)",
               BootPartitionName, Status);
    return Status;
  }

  Status = VerifyFrontSlotHostsPabl (BlkIo, BootPartitionName, ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (!EFI_ERROR (ReadTrailingBootMeta (BootPartitionName, &ExistingMeta))) {
    if (OutHadTrailing != NULL) {
      *OutHadTrailing = TRUE;
    }
  }

  BlockSize = BlkIo->Media->BlockSize;
  PartitionSize = GetPartitionSize (BlkIo);
  MetaRegionSize = PABL_BOOT_PAYLOAD_OFFSET - PABL_BOOT_META_OFFSET;
  TrailingSize = ((PartitionSize - PABL_BOOT_PAYLOAD_OFFSET) / BlockSize) *
                 BlockSize;

  T0 = GetTimerCountms ();

  /* Clear and flush the metadata block first so power loss never leaves stale metadata. */
  ZeroBuf = AllocateZeroPool ((UINTN)MetaRegionSize);
  if (ZeroBuf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }
  Status = WriteBlocksInChunks (BlkIo, PABL_BOOT_META_OFFSET, ZeroBuf,
                                MetaRegionSize);
  FreePool (ZeroBuf);
  ZeroBuf = NULL;
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Clear trailing meta failed on %s: %r",
               BootPartitionName, Status);
    return Status;
  }

  if (BlkIo->FlushBlocks != NULL) {
    Status = BlkIo->FlushBlocks (BlkIo);
    if (EFI_ERROR (Status)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Flush meta clear failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  if (TrailingSize > 0) {
    UINTN CandidateSizes[3];
    UINTN Idx;

    CandidateSizes[0] = TRAILING_BOOT_IO_CHUNK_SIZE;
    CandidateSizes[1] = 1U * 1024U * 1024U;
    CandidateSizes[2] = BlockSize;

    for (Idx = 0; Idx < ARRAY_SIZE (CandidateSizes); Idx++) {
      UINTN TrySize = CandidateSizes[Idx];
      if ((UINT64)TrySize > TrailingSize) {
        TrySize = (UINTN)TrailingSize;
      }
      TrySize = (TrySize / BlockSize) * BlockSize;
      if (TrySize == 0) {
        TrySize = BlockSize;
      }
      ZeroBuf = AllocateZeroPool (TrySize);
      if (ZeroBuf != NULL) {
        ZeroBufSize = TrySize;
        break;
      }
    }

    if (ZeroBuf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }

    CurOffset = PABL_BOOT_PAYLOAD_OFFSET;
    Remaining = TrailingSize;
    while (Remaining > 0) {
      UINT64 Step = (Remaining > ZeroBufSize) ? ZeroBufSize : Remaining;
      Status = WriteBlocksInChunks (BlkIo, CurOffset, ZeroBuf, Step);
      if (EFI_ERROR (Status)) {
        FreePool (ZeroBuf);
        SetErrMsg (ErrMsg, ErrMsgSize, "Clear trailing region failed on %s: %r",
                   BootPartitionName, Status);
        return Status;
      }
      CurOffset += Step;
      Remaining -= Step;
    }
    FreePool (ZeroBuf);
  }

  if (BlkIo->FlushBlocks != NULL) {
    Status = BlkIo->FlushBlocks (BlkIo);
    if (EFI_ERROR (Status)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "Flush trailing erase failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  TEnd = GetTimerCountms ();
  DEBUG ((EFI_D_WARN, "TrailingBoot erase %s: bytes=%lu time=%llums\n",
          BootPartitionName, TrailingSize, (UINT64)(TEnd - T0)));
  return EFI_SUCCESS;
}

EFI_STATUS
LoadTrailingBootImage (
  IN  CONST CHAR16            *BootPartitionName,
  OUT VOID                    **OutImageBuffer,
  OUT UINT32                  *OutImageSize,
  OUT PABL_TRAILING_BOOT_META *OutMeta OPTIONAL
  )
{
  EFI_STATUS              Status;
  EFI_BLOCK_IO_PROTOCOL   *BlkIo = NULL;
  PABL_TRAILING_BOOT_META Meta;
  UINT32                  BlockSize;
  UINT64                  ReadBytes = 0;
  UINTN                   AllocPages;
  VOID                    *Buf = NULL;
  UINT32                  CalcCrc = 0;
  boot_img_hdr            *Hdr0;
  boot_img_hdr_v3         *Hdr3;

  if ((BootPartitionName == NULL) || (OutImageBuffer == NULL) ||
      (OutImageSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }
  *OutImageBuffer = NULL;
  *OutImageSize = 0;

  Status = ReadTrailingBootMeta (BootPartitionName, &Meta);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  if (!SafeAlignUpU64 (Meta.PayloadSize, BlockSize, &ReadBytes) ||
      (ReadBytes > MAX_UINTN)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  AllocPages = EFI_SIZE_TO_PAGES ((UINTN)ReadBytes);
  Buf = AllocatePages (AllocPages);
  if (Buf == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Status = ReadBlocksInChunks (BlkIo, Meta.PayloadOffset, Buf, ReadBytes);
  if (EFI_ERROR (Status)) {
    FreePages (Buf, AllocPages);
    return Status;
  }

  CalcCrc = Crc32StreamUpdate (0U, Buf, (UINTN)Meta.PayloadSize);
  if (CalcCrc != Meta.PayloadCrc32) {
    DEBUG ((EFI_D_ERROR,
            "TrailingBoot payload CRC mismatch on %s (got 0x%08x, exp 0x%08x)\n",
            BootPartitionName, CalcCrc, Meta.PayloadCrc32));
    FreePages (Buf, AllocPages);
    return EFI_CRC_ERROR;
  }

  if (CompareMem (Buf, BOOT_MAGIC, BOOT_MAGIC_SIZE) != 0) {
    FreePages (Buf, AllocPages);
    return EFI_COMPROMISED_DATA;
  }

  Hdr0 = (boot_img_hdr *)Buf;
  Hdr3 = (boot_img_hdr_v3 *)Buf;
  if (Hdr0->header_version <= BOOT_HEADER_VERSION_TWO) {
    Hdr0->cmdline[BOOT_ARGS_SIZE - 1] = '\0';
  } else {
    Hdr3->cmdline[BOOT_ARGS_SIZE + BOOT_EXTRA_ARGS_SIZE - 1] = '\0';
  }

  *OutImageBuffer = Buf;
  *OutImageSize = (UINT32)Meta.PayloadSize;
  if (OutMeta != NULL) {
    CopyMem (OutMeta, &Meta, sizeof (Meta));
  }
  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ValidateFrontSlotGeometry (
  IN  EFI_BLOCK_IO_PROTOCOL *BlkIo,
  IN  CONST CHAR16          *BootPartitionName,
  OUT CHAR8                 *ErrMsg OPTIONAL,
  IN  UINTN                 ErrMsgSize
  )
{
  UINT32 BlockSize;
  UINT64 PartitionSize;

  if ((BlkIo == NULL) || (BlkIo->Media == NULL)) {
    return EFI_VOLUME_CORRUPTED;
  }

  BlockSize = BlkIo->Media->BlockSize;
  PartitionSize = GetPartitionSize (BlkIo);
  if ((BlockSize == 0) ||
      (PartitionSize <= PABL_BOOT_PAYLOAD_OFFSET) ||
      ((PABL_BOOT_META_OFFSET % BlockSize) != 0) ||
      ((PABL_BOOT_PAYLOAD_OFFSET % BlockSize) != 0) ||
      (sizeof (PABL_TRAILING_BOOT_META) > BlockSize)) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "%s geometry incompatible with PABL-FB", BootPartitionName);
    return EFI_UNSUPPORTED;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
ValidateAndPlanFrontPablImage (
  IN  CONST VOID           *ImageData,
  IN  UINT64               ImageSize,
  OUT PABL_FRONT_BOOT_PLAN *OutPlan,
  OUT CHAR8                *ErrMsg OPTIONAL,
  IN  UINTN                ErrMsgSize
  )
{
  EFI_STATUS  Status;
  CONST UINT8 *Data = (CONST UINT8 *)ImageData;
  UINT64      PurePayloadEnd = 0;
  UINT32      HeaderVersion = 0;
  UINT32      Flags = 0;
  UINT64      BadOffset = 0;

  if ((ImageData == NULL) || (OutPlan == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  ZeroMem (OutPlan, sizeof (*OutPlan));

  Status = ComputeAndroidBootPayloadEnd (Data, ImageSize, &PurePayloadEnd,
                                         &HeaderVersion, ErrMsg, ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (PurePayloadEnd > PABL_BOOT_META_OFFSET) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "PABL-FB payload 0x%lx exceeds front slot 0x%lx",
               PurePayloadEnd, PABL_BOOT_META_OFFSET);
    return EFI_VOLUME_FULL;
  }

  if (ImageSize > PurePayloadEnd) {
    if (FindFirstNonZeroByte (Data + PurePayloadEnd, ImageSize - PurePayloadEnd,
                              &BadOffset)) {
      SetErrMsg (ErrMsg, ErrMsgSize,
                 "Non-zero data at 0x%lx after PABL-FB payload (0x%lx)",
                 PurePayloadEnd + BadOffset, PurePayloadEnd);
      return EFI_COMPROMISED_DATA;
    }
    Flags = PABL_TB_FLAG_ZERO_TRIMMED;
  }

  OutPlan->PurePayloadEnd = PurePayloadEnd;
  OutPlan->HeaderVersion = HeaderVersion;
  OutPlan->Flags = Flags;
  return EFI_SUCCESS;
}

EFI_STATUS
CheckFrontPablTargetSlot (
  IN  CONST CHAR16 *BootPartitionName,
  OUT CHAR8        *ErrMsg OPTIONAL,
  IN  UINTN        ErrMsgSize
  )
{
  EFI_STATUS            Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;

  if (BootPartitionName == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Partition %s not found (%r)",
               BootPartitionName, Status);
    return Status;
  }

  return ValidateFrontSlotGeometry (BlkIo, BootPartitionName, ErrMsg,
                                    ErrMsgSize);
}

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
  )
{
  EFI_STATUS              Status;
  EFI_BLOCK_IO_PROTOCOL   *BlkIo = NULL;
  UINT32                  BlockSize;
  UINT64                  AlignedSize = 0;
  UINT64                  FullBlockBytes;
  UINT64                  TailBytes;
  UINT8                   *ScratchBlock = NULL;
  PABL_TRAILING_BOOT_META ExistingMeta;
  PABL_TRAILING_BOOT_META AfterMeta;
  BOOLEAN                 HadTrailing = FALSE;
  UINT64                  T0;
  UINT64                  TWriteEnd;
  UINT64                  TFlushEnd;

  if (OutTrailingPreserved != NULL) {
    *OutTrailingPreserved = FALSE;
  }
  if (OutTrailingSize != NULL) {
    *OutTrailingSize = 0;
  }

  if ((BootPartitionName == NULL) || (ImageData == NULL) ||
      (ImageSize == 0) || (Plan == NULL) ||
      (Plan->PurePayloadEnd == 0) ||
      (Plan->PurePayloadEnd > PABL_BOOT_META_OFFSET) ||
      (ImageSize < Plan->PurePayloadEnd)) {
    return EFI_INVALID_PARAMETER;
  }

  Status = LocateGptPartitionBlkIo (BootPartitionName, &BlkIo);
  if (EFI_ERROR (Status)) {
    SetErrMsg (ErrMsg, ErrMsgSize, "Partition %s not found (%r)",
               BootPartitionName, Status);
    return Status;
  }

  Status = ValidateFrontSlotGeometry (BlkIo, BootPartitionName, ErrMsg,
                                      ErrMsgSize);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  BlockSize = BlkIo->Media->BlockSize;
  if (!SafeAlignUpU64 (Plan->PurePayloadEnd, BlockSize, &AlignedSize) ||
      (AlignedSize > PABL_BOOT_META_OFFSET)) {
    SetErrMsg (ErrMsg, ErrMsgSize,
               "PABL-FB aligned size 0x%lx exceeds front slot 0x%lx on %s",
               AlignedSize, PABL_BOOT_META_OFFSET, BootPartitionName);
    return EFI_VOLUME_FULL;
  }

  HadTrailing = !EFI_ERROR (ReadTrailingBootMeta (BootPartitionName, &ExistingMeta));

  ScratchBlock = AllocateZeroPool (BlockSize);
  if (ScratchBlock == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  FullBlockBytes = (Plan->PurePayloadEnd / BlockSize) * BlockSize;
  TailBytes = Plan->PurePayloadEnd - FullBlockBytes;
  T0 = GetTimerCountms ();

  if (FullBlockBytes > 0) {
    Status = WriteBlocksInChunks (BlkIo, 0ULL, ImageData, FullBlockBytes);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Write PABL-FB failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  if (TailBytes > 0) {
    ZeroMem (ScratchBlock, BlockSize);
    CopyMem (ScratchBlock, (CONST UINT8 *)ImageData + FullBlockBytes,
             (UINTN)TailBytes);
    Status = WriteBlocksInChunks (BlkIo, FullBlockBytes, ScratchBlock, BlockSize);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Write PABL-FB tail failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }

  /* Clear one boundary block strictly inside the front region if space remains. */
  if ((AlignedSize + BlockSize) <= PABL_BOOT_META_OFFSET) {
    ZeroMem (ScratchBlock, BlockSize);
    Status = WriteBlocksInChunks (BlkIo, AlignedSize, ScratchBlock, BlockSize);
    if (EFI_ERROR (Status)) {
      FreePool (ScratchBlock);
      SetErrMsg (ErrMsg, ErrMsgSize, "Clear PABL-FB boundary failed: %r", Status);
      return Status;
    }
  }

  FreePool (ScratchBlock);
  TWriteEnd = GetTimerCountms ();

  if (BlkIo->FlushBlocks != NULL) {
    Status = BlkIo->FlushBlocks (BlkIo);
    if (EFI_ERROR (Status)) {
      SetErrMsg (ErrMsg, ErrMsgSize, "FlushBlocks failed on %s: %r",
                 BootPartitionName, Status);
      return Status;
    }
  }
  TFlushEnd = GetTimerCountms ();

  DEBUG ((EFI_D_WARN,
          "FrontPabl flash %s: bytes=%lu write=%llums flush=%llums\n",
          BootPartitionName,
          Plan->PurePayloadEnd,
          (UINT64)(TWriteEnd - T0),
          (UINT64)(TFlushEnd - TWriteEnd)));

  if (HadTrailing) {
    Status = ReadTrailingBootMeta (BootPartitionName, &AfterMeta);
    if (!EFI_ERROR (Status) &&
        (AfterMeta.PayloadSize == ExistingMeta.PayloadSize) &&
        (AfterMeta.PayloadCrc32 == ExistingMeta.PayloadCrc32)) {
      if (OutTrailingPreserved != NULL) {
        *OutTrailingPreserved = TRUE;
      }
      if (OutTrailingSize != NULL) {
        *OutTrailingSize = AfterMeta.PayloadSize;
      }
    } else {
      DEBUG ((EFI_D_ERROR,
              "FrontPabl flash %s: trailing boot meta verification failed (%r)\n",
              BootPartitionName, Status));
    }
  }

  return EFI_SUCCESS;
}
