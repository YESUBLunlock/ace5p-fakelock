/*
 * Copyright (c) 2015-2021, The Linux Foundation. All rights reserved.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions are met:
 *     * Redistributions of source code must retain the above copyright
 *       notice, this list of conditions and the following disclaimer.
 *     * Redistributions in binary form must reproduce the above copyright
 *       notice, this list of conditions and the following disclaimer in the
 *       documentation and/or other materials provided with the distribution.
 *     * Neither the name of The Linux Foundation nor
 *       the names of its contributors may be used to endorse or promote
 *       products derived from this software without specific prior written
 *       permission.
 *
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
 * AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
 * NON-INFRINGEMENT ARE DISCLAIMED.  IN NO EVENT SHALL THE COPYRIGHT OWNER OR
 * CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL,
 * EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO,
 * PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE, DATA, OR PROFITS;
 * OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
 * WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR
 * OTHERWISE) ARISING IN ANY WAY OUT OF THE USE OF THIS SOFTWARE, EVEN IF
 * ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
 *
 */

/*
 * Changes from Qualcomm Innovation Center are provided under the following license:
 *
 * Copyright (c) 2022-2025 Qualcomm Innovation Center, Inc. All rights reserved.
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

#include "PartitionTableUpdate.h"
#include "AutoGen.h"
#ifdef AUTO_VIRT_ABL
#include <Library/Recovery.h>
#endif
#include <Library/Board.h>
#include <Library/BootLinux.h>
#include <Library/LinuxLoaderLib.h>
#include <Library/UefiLib.h>
#include <Library/DebugLib.h>
#include <Library/Debug.h>
#include <Uefi.h>
#include <Uefi/UefiSpec.h>
#include <VerifiedBoot.h>

STATIC BOOLEAN FlashingGpt;
STATIC BOOLEAN ParseSecondaryGpt;
struct StoragePartInfo Ptable[MAX_LUNS];
struct PartitionEntry PtnEntries[MAX_NUM_PARTITIONS];
STATIC UINT32 MaxLuns;
STATIC UINT32 PartitionCount;
STATIC BOOLEAN FirstBoot;
STATIC struct PartitionEntry PtnEntriesBak[MAX_NUM_PARTITIONS];

STATIC struct BootPartsLinkedList *HeadNode;
STATIC EFI_STATUS
GetActiveSlot (Slot *ActiveSlot);
STATIC EFI_STATUS
GetAtomicABActiveSlot (Slot *ActiveSlot);

Slot GetCurrentSlotSuffix (VOID)
{
  Slot CurrentSlot = {{0}};
  BOOLEAN IsMultiSlot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");

  if (IsMultiSlot == FALSE) {
    return CurrentSlot;
  }

  GetActiveSlot (&CurrentSlot);
  return CurrentSlot;
}

UINT32 GetMaxLuns (VOID)
{
  return MaxLuns;
}

UINT32
GetPartitionLunFromIndex (UINT32 Index)
{
  return PtnEntries[Index].lun;
}

VOID
GetPartitionCount (UINT32 *Val)
{
  *Val = PartitionCount;
  return;
}

INT32
GetPartitionIdxInLun (CHAR16 *Pname, UINT32 Lun)
{
  UINT32 n;
  UINT32 RelativeIndex = 0;

  for (n = 0; n < PartitionCount; n++) {
    if (Lun == PtnEntries[n].lun) {
      if (!StrnCmp (Pname, PtnEntries[n].PartEntry.PartitionName,
                    ARRAY_SIZE (PtnEntries[n].PartEntry.PartitionName))) {
        return RelativeIndex;
      }
      RelativeIndex++;
    }
  }
  return INVALID_PTN;
}

VOID UpdatePartitionEntries (VOID)
{
  UINT32 i;
  UINT32 j;
  UINT32 Index = 0;
  EFI_STATUS Status;
  EFI_PARTITION_ENTRY *PartEntry;

  PartitionCount = 0;
  /*Nullify the PtnEntries array before using it*/
  gBS->SetMem ((VOID *)PtnEntries,
               (sizeof (PtnEntries[0]) * MAX_NUM_PARTITIONS), 0);

  for (i = 0; i < MaxLuns; i++) {
    for (j = 0; (j < Ptable[i].MaxHandles) && (Index < MAX_NUM_PARTITIONS);
         j++, Index++) {
      Status =
          gBS->HandleProtocol (Ptable[i].HandleInfoList[j].Handle,
                               &gEfiPartitionRecordGuid, (VOID **)&PartEntry);
      PartitionCount++;
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_VERBOSE, "Selected Lun : %d, handle: %d does not have "
                               "partition record, ignore\n",
                i, j));
        PtnEntries[Index].lun = i;
        continue;
      }

      gBS->CopyMem ((&PtnEntries[Index]), PartEntry, sizeof (PartEntry[0]));
      DEBUG ((EFI_D_VERBOSE, "[%a] Partition name is %s\n",
                    __func__, PartEntry->PartitionName));
      PtnEntries[Index].lun = i;
    }
  }
  /* Back up the ptn entries */
  gBS->CopyMem (PtnEntriesBak, PtnEntries, sizeof (PtnEntries));
}

INT32
GetPartitionIndex (CHAR16 *Pname)
{
  INT32 i;

  for (i = 0; i < PartitionCount; i++) {
    if (!StrnCmp (PtnEntries[i].PartEntry.PartitionName, Pname,
                  ARRAY_SIZE (PtnEntries[i].PartEntry.PartitionName))) {
      return i;
    }
  }

  return INVALID_PTN;
}

STATIC EFI_STATUS
GetStorageHandle (INT32 Lun, HandleInfo *BlockIoHandle, UINT32 *MaxHandles)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  UINT32 Attribs = 0;
  PartiSelectFilter HandleFilter;
  // UFS LUN GUIDs
  EFI_GUID LunGuids[] = {
      gEfiUfsLU0Guid, gEfiUfsLU1Guid, gEfiUfsLU2Guid, gEfiUfsLU3Guid,
      gEfiUfsLU4Guid, gEfiUfsLU5Guid, gEfiUfsLU6Guid, gEfiUfsLU7Guid,
  };

  Attribs |= BLK_IO_SEL_SELECT_ROOT_DEVICE_ONLY;
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;

  if (Lun == NO_LUN) {
    HandleFilter.RootDeviceType = &gEfiEmmcUserPartitionGuid;
    Status =
        GetBlkIOHandles (Attribs, &HandleFilter, BlockIoHandle, MaxHandles);
    if (EFI_ERROR (Status)) {
      HandleFilter.RootDeviceType = &gEfiNvme0Guid;
      Status =
        GetBlkIOHandles (Attribs, &HandleFilter, BlockIoHandle, MaxHandles);
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR,
               "Error getting block IO handle for Emmc and Nvme\n"));
        return Status;
      }
    }
  } else {
    HandleFilter.RootDeviceType = &LunGuids[Lun];
    Status =
        GetBlkIOHandles (Attribs, &HandleFilter, BlockIoHandle, MaxHandles);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Error getting block IO handle for Lun:%x\n", Lun));
      return Status;
    }
  }

  return Status;
}

STATIC BOOLEAN IsUpdatePartitionAttributes ()
{
  if (CompareMem (PtnEntries, PtnEntriesBak, sizeof (PtnEntries))) {
    return TRUE;
  }
  return FALSE;
}

UINT64 GetPartitionSize (EFI_BLOCK_IO_PROTOCOL *BlockIo)
{
  UINT64 PartitionSize;

  if (!BlockIo) {
    DEBUG ((EFI_D_ERROR, "Invalid parameter, pleae check BlockIo info!!!\n"));
    return 0;
  }

  if (CHECK_ADD64 (BlockIo->Media->LastBlock, 1)) {
    DEBUG ((EFI_D_ERROR, "Integer overflow while adding LastBlock and 1\n"));
    return 0;
  }

  if ((MAX_UINT64 / (BlockIo->Media->LastBlock + 1)) <
    (UINT64)BlockIo->Media->BlockSize) {
    DEBUG ((EFI_D_ERROR,
     "Integer overflow while multiplying LastBlock and BlockSize\n"));
    return 0;
  }

  PartitionSize = (BlockIo->Media->LastBlock + 1) * BlockIo->Media->BlockSize;
  return  PartitionSize;
}

STATIC UINT8 *
FindMatchingGptEntry (UINT8 *PtnEntriesBuf,
                      UINT32 MaxPtnCount,
                      UINT32 PtnEntrySz,
                      CONST EFI_PARTITION_ENTRY *Target,
                      UINT32 *HintIdx)
{
  UINT32 Step;
  UINT32 DiskIdx;
  EFI_PARTITION_ENTRY *DiskEnt;

  if (PtnEntriesBuf == NULL || Target == NULL || HintIdx == NULL ||
      MaxPtnCount == 0 || PtnEntrySz < PARTITION_ENTRY_SIZE) {
    return NULL;
  }

  for (Step = 0; Step < MaxPtnCount; Step++) {
    DiskIdx = (*HintIdx + Step) % MaxPtnCount;
    DiskEnt = (EFI_PARTITION_ENTRY *)(PtnEntriesBuf + ((UINTN)DiskIdx * PtnEntrySz));

    /* Skip unused/zeroed GPT slots (holes) */
    if (IsZeroGuid (&DiskEnt->PartitionTypeGUID)) {
      continue;
    }

    if (!CompareMem (&DiskEnt->UniquePartitionGUID,
                     &Target->UniquePartitionGUID,
                     sizeof (EFI_GUID)) &&
        (DiskEnt->StartingLBA == Target->StartingLBA) &&
        (DiskEnt->EndingLBA == Target->EndingLBA) &&
        !CompareMem (DiskEnt->PartitionName,
                     Target->PartitionName,
                     sizeof (DiskEnt->PartitionName))) {
      *HintIdx = (DiskIdx + 1) % MaxPtnCount;
      return (UINT8 *)DiskEnt;
    }
  }

  return NULL;
}

VOID UpdatePartitionAttributes (UINT32 UpdateType)
{
  UINT32 BlkSz;
  UINT8 *GptHdr = NULL;
  UINT8 *GptHdrPtr = NULL;
  UINTN MaxGptPartEntrySzBytes;
  UINT32 Offset;
  UINT32 MaxPtnCount = 0;
  UINT32 PtnEntrySz = 0;
  UINT32 i = 0;
  UINT8 *PtnEntriesPtr;
  UINT8 *Ptn_Entries;
  UINT32 CrcVal = 0;
  UINT32 Iter;
  UINT32 HdrSz = GPT_HEADER_SIZE;
  UINT64 DeviceDensity;
  UINT64 CardSizeSec;
  EFI_STATUS Status;
  INT32 Lun;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  HandleInfo BlockIoHandle[MAX_HANDLEINF_LST_SIZE];
  UINT32 MaxHandles = MAX_HANDLEINF_LST_SIZE;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];
  UINT32 PartEntriesblocks = 0;
  BOOLEAN SkipUpdation;
  UINT64 Attr;
  struct PartitionEntry *InMemPtnEnt;
  UINT32 DiskHintIdx = 0;

  /* The PtnEntries is the same as PtnEntriesBak by default
   *  It needs to update attributes or GUID when PtnEntries is changed
   */
  if (!IsUpdatePartitionAttributes ()) {
    return;
  }

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);
  for (Lun = 0; Lun < MaxLuns; Lun++) {
    MaxHandles = MAX_HANDLEINF_LST_SIZE;

    if (!AsciiStrnCmp (BootDeviceType, "EMMC", AsciiStrLen ("EMMC")) ||
        !AsciiStrnCmp (BootDeviceType, "NVME", AsciiStrLen ("NVME"))) {
      Status = GetStorageHandle (NO_LUN, BlockIoHandle, &MaxHandles);
    } else if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
      Status = GetStorageHandle (Lun, BlockIoHandle, &MaxHandles);
    } else if (!AsciiStrnCmp (BootDeviceType, "NAND", AsciiStrLen ("NAND"))) {
      DEBUG ((EFI_D_ERROR, "Skip setting if boot device type is NAND\n"));
      return;
    } else {
      DEBUG ((EFI_D_ERROR, "Unsupported  boot device type\n"));
      return;
    }

    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR,
              "Failed to get BlkIo for device. MaxHandles:%d - %r\n",
              MaxHandles, Status));
      return;
    }
    if (MaxHandles != 1) {
      DEBUG ((EFI_D_VERBOSE,
              "Failed to get the BlockIo for device. MaxHandle:%d, %r\n",
              MaxHandles, Status));
      continue;
    }

    BlockIo = BlockIoHandle[0].BlkIo;
    DeviceDensity = GetPartitionSize (BlockIo);
    if (!DeviceDensity) {
      return;
    }
    BlkSz = BlockIo->Media->BlockSize;
    PartEntriesblocks = MAX_PARTITION_ENTRIES_SZ / BlkSz;
    MaxGptPartEntrySzBytes = (GPT_HDR_BLOCKS + PartEntriesblocks) * BlkSz;
    CardSizeSec = (DeviceDensity) / BlkSz;
    Offset = PRIMARY_HDR_LBA;
    GptHdr = AllocateZeroPool (MaxGptPartEntrySzBytes);
    if (!GptHdr) {
      DEBUG ((EFI_D_ERROR, "Unable to Allocate Memory for GptHdr \n"));
      return;
    }

    GptHdrPtr = GptHdr;

    /* This loop iterates twice to update both primary and backup Gpt*/
    for (Iter = 0; Iter < 2;
         Iter++, (Offset = CardSizeSec - MaxGptPartEntrySzBytes / BlkSz)) {
      SkipUpdation = TRUE;
      Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, Offset,
                                    MaxGptPartEntrySzBytes, GptHdr);

      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "Unable to read the media \n"));
        goto Exit;
      }

      if (Iter == 0x1) {
        /* This is the back up GPT */
        Ptn_Entries = GptHdr;
        GptHdr = GptHdr + ((PartEntriesblocks)*BlkSz);
      } else
        /* otherwise we are at the primary gpt */
        Ptn_Entries = GptHdr + BlkSz;

      MaxPtnCount = GET_LWORD_FROM_BYTE (&GptHdr[PARTITION_COUNT_OFFSET]);
      PtnEntrySz = GET_LWORD_FROM_BYTE (&GptHdr[PENTRY_SIZE_OFFSET]);

      if ((PtnEntrySz < PARTITION_ENTRY_SIZE) ||
          (((UINT64)MaxPtnCount * PtnEntrySz) > MAX_PARTITION_ENTRIES_SZ)) {
        DEBUG ((EFI_D_ERROR,
                "Invalid GPT header fields MaxPtnCount = %x, PtnEntrySz = %x\n",
                MaxPtnCount, PtnEntrySz));
        goto Exit;
      }

      DiskHintIdx = 0;

      for (i = 0; i < PartitionCount; i++) {
        /*If GUID is not present, then it is BlkIo Handle of the Lun. Skip*/
        if (!(PtnEntries[i].PartEntry.PartitionTypeGUID.Data1)) {
          DEBUG ((EFI_D_VERBOSE, " Skipping Lun:%d, i=%d\n", Lun, i));
          continue;
        }

        if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
          /* Partition table is populated with entries from lun 0 to max lun.
           * break out of the loop once we see the partition lun is > current
           * lun */
          if (PtnEntries[i].lun > Lun)
            break;
          /* Find the entry where the partition table for 'lun' starts and then
           * update the attributes */
          if (PtnEntries[i].lun != Lun)
            continue;
        }

        PtnEntriesPtr = FindMatchingGptEntry (Ptn_Entries,
                                              MaxPtnCount,
                                              PtnEntrySz,
                                              &PtnEntries[i].PartEntry,
                                              &DiskHintIdx);
        if (PtnEntriesPtr == NULL) {
          DEBUG ((EFI_D_ERROR,
                  "GPT entry not found on Lun:%d for partition %s, skipping\n",
                  Lun, PtnEntries[i].PartEntry.PartitionName));
          continue;
        }

        InMemPtnEnt = (struct PartitionEntry *)PtnEntriesPtr;
        Attr = GET_LLWORD_FROM_BYTE (&PtnEntriesPtr[ATTRIBUTE_FLAG_OFFSET]);
        if (UpdateType & PARTITION_GUID_MASK) {
          if (CompareMem (&InMemPtnEnt->PartEntry.PartitionTypeGUID,
              &PtnEntries[i].PartEntry.PartitionTypeGUID,
              sizeof (EFI_GUID))) {
            /* Update the partition GUID values */
            gBS->CopyMem ((VOID *)PtnEntriesPtr,
                          (VOID *)&PtnEntries[i].PartEntry.PartitionTypeGUID,
                          GUID_SIZE);
            /* Update the PtnEntriesBak for next comparison */
            gBS->CopyMem (
                        (VOID *)&PtnEntriesBak[i].PartEntry.PartitionTypeGUID,
                        (VOID *)&PtnEntries[i].PartEntry.PartitionTypeGUID,
                        GUID_SIZE);
            SkipUpdation = FALSE;
          }
        }

        if (UpdateType & PARTITION_ATTRIBUTES_MASK) {
          if (!CompareMem (&InMemPtnEnt->PartEntry.PartitionTypeGUID,
              &PtnEntries[i].PartEntry.PartitionTypeGUID,
              sizeof (EFI_GUID))) {
            if (Attr != PtnEntries[i].PartEntry.Attributes) {
              /* Update the partition attributes */
              PUT_LONG_LONG (&PtnEntriesPtr[ATTRIBUTE_FLAG_OFFSET],
                              PtnEntries[i].PartEntry.Attributes);
              /* Update the PtnEntriesBak for next comparison */
              PtnEntriesBak[i].PartEntry.Attributes =
                              PtnEntries[i].PartEntry.Attributes;
              SkipUpdation = FALSE;
            }
          } else {
            DEBUG ((EFI_D_ERROR,
                    "Error in GPT header, GUID is not match for %s!\n",
                    PtnEntries[i].PartEntry.PartitionName));
            continue;
          }
        }
      }

      if (SkipUpdation)
        continue;

      Status = gBS->CalculateCrc32 (Ptn_Entries, ((MaxPtnCount) * (PtnEntrySz)),
                                    &CrcVal);
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Error Calculating CRC32 on the Gpt header: %x\n",
                Status));
        goto Exit;
      }

      PUT_LONG (&GptHdr[PARTITION_CRC_OFFSET], CrcVal);

      /*Write CRC to 0 before we calculate the crc of the GPT header*/
      CrcVal = 0;
      PUT_LONG (&GptHdr[HEADER_CRC_OFFSET], CrcVal);

      Status = gBS->CalculateCrc32 (GptHdr, HdrSz, &CrcVal);
      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Error Calculating CRC32 on the Gpt header: %x\n",
                Status));
        goto Exit;
      }

      PUT_LONG (&GptHdr[HEADER_CRC_OFFSET], CrcVal);

      if (Iter == 0x1)
        /* Write the backup GPT header, which is at an offset of CardSizeSec -
         * MaxGptPartEntrySzBytes/BlkSz in blocks*/
        Status =
            BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Offset,
                                  MaxGptPartEntrySzBytes, (VOID *)Ptn_Entries);
      else
        /* Write the primary GPT header, which is at an offset of BlkSz */
        Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, Offset,
                                       MaxGptPartEntrySzBytes, (VOID *)GptHdr);

      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR, "Error writing primary GPT header: %r\n", Status));
        goto Exit;
      }
    }

    Status = BlockIo->FlushBlocks (BlockIo);
    if (EFI_ERROR (Status)) {
      DEBUG ((EFI_D_ERROR, "Error flushing blocks primary GPT header: %r\n",
              Status));
      goto Exit;
    }
    FreePool (GptHdrPtr);
    GptHdrPtr = NULL;
  }

Exit:
  if (GptHdrPtr) {
    FreePool (GptHdrPtr);
    GptHdrPtr = NULL;
  }
}

STATIC BOOLEAN IsSubStrPresentAtLast (
  IN      CONST CHAR16              *String,
  IN      CONST CHAR16              *SearchString
  )
{
  UINT32 SrcLen = StrLen (String);
  UINT32 SearchStrLen = StrLen (SearchString);

  if (SrcLen < SearchStrLen) {
    return FALSE;
  }

  if (!StrnCmp (String + SrcLen - SearchStrLen, SearchString, SearchStrLen)) {
    return TRUE;
  } else {
    return FALSE;
  }
}

STATIC VOID
MarkPtnActive (CHAR16 *ActiveSlot)
{
  UINT32 i;
  for (i = 0; i < PartitionCount; i++) {
    /* Mark all the slots with current ActiveSlot as active */
    if (IsSubStrPresentAtLast (PtnEntries[i].PartEntry.PartitionName,
         ActiveSlot)) {
      PtnEntries[i].PartEntry.Attributes |= PART_ATT_ACTIVE_VAL;
    } else {
      PtnEntries[i].PartEntry.Attributes &= ~PART_ATT_ACTIVE_VAL;
    }
  }

  /* Update the partition table */
  UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
}

STATIC VOID
SwapPtnGuid (EFI_PARTITION_ENTRY *p1, EFI_PARTITION_ENTRY *p2)
{
  EFI_GUID Temp;

  if (p1 == NULL || p2 == NULL)
    return;
  gBS->CopyMem ((VOID *)&Temp, (VOID *)&p1->PartitionTypeGUID,
                sizeof (EFI_GUID));
  gBS->CopyMem ((VOID *)&p1->PartitionTypeGUID, (VOID *)&p2->PartitionTypeGUID,
                sizeof (EFI_GUID));
  gBS->CopyMem ((VOID *)&p2->PartitionTypeGUID, (VOID *)&Temp,
                sizeof (EFI_GUID));
}

STATIC EFI_STATUS GetMultiSlotPartsList (VOID)
{
  UINT32 i = 0;
  UINT32 j = 0;
  UINT32 Len = 0;
  UINT32 PtnLen = 0;
  CHAR16 *SearchString = NULL;
  struct BootPartsLinkedList *TempNode = NULL;

  for (i = 0; i < PartitionCount; i++) {
    SearchString = PtnEntries[i].PartEntry.PartitionName;
    if (!SearchString[0])
      continue;

    for (j = i + 1; j < PartitionCount; j++) {
      if (!PtnEntries[j].PartEntry.PartitionName[0])
        continue;
      Len = StrLen (SearchString);
      PtnLen = StrLen (PtnEntries[j].PartEntry.PartitionName);

      /*Need to compare till "boot_"a hence skip last Char from StrLen value*/
      if ((PtnLen == Len) &&
          !StrnCmp (PtnEntries[j].PartEntry.PartitionName,
          SearchString, Len - 1) &&
          (StrStr (SearchString, (CONST CHAR16 *)L"_a") ||
          StrStr (SearchString, (CONST CHAR16 *)L"_b"))) {
        TempNode = AllocateZeroPool (sizeof (struct BootPartsLinkedList));
        if (TempNode) {
          /*Skip _a/_b from partition name*/
          StrnCpyS (TempNode->PartName, sizeof (TempNode->PartName),
                    SearchString, Len - 2);
          TempNode->Next = HeadNode;
          HeadNode = TempNode;
        } else {
          DEBUG ((EFI_D_ERROR,
                  "Unable to Allocate Memory for MultiSlot Partition list\n"));
          return EFI_OUT_OF_RESOURCES;
        }
        break;
      }
    }
  }
  return EFI_SUCCESS;
}

STATIC VOID
SwitchPtnSlots (CONST CHAR16 *SetActive)
{
  UINT32 i;
  struct PartitionEntry *PtnCurrent = NULL;
  struct PartitionEntry *PtnNew = NULL;
  CHAR16 CurSlot[BOOT_PART_SIZE];
  CHAR16 NewSlot[BOOT_PART_SIZE];
  CHAR16 SetInactive[MAX_SLOT_SUFFIX_SZ];
  UINT32 UfsBootLun = 0;
  BOOLEAN UfsGet = TRUE;
  BOOLEAN UfsSet = FALSE;
  struct BootPartsLinkedList *TempNode = NULL;
  EFI_STATUS Status;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];

  /* Create the partition name string for active and non active slots*/
  if (!StrnCmp (SetActive, (CONST CHAR16 *)L"_a",
                StrLen ((CONST CHAR16 *)L"_a")))
    StrnCpyS (SetInactive, MAX_SLOT_SUFFIX_SZ, (CONST CHAR16 *)L"_b",
              StrLen ((CONST CHAR16 *)L"_b"));
  else
    StrnCpyS (SetInactive, MAX_SLOT_SUFFIX_SZ, (CONST CHAR16 *)L"_a",
              StrLen ((CONST CHAR16 *)L"_a"));

  if (!HeadNode) {
    Status = GetMultiSlotPartsList ();
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_INFO, "Unable to get GetMultiSlotPartsList\n"));
      return;
    }
  }

  for (TempNode = HeadNode; TempNode; TempNode = TempNode->Next) {
    gBS->SetMem (CurSlot, BOOT_PART_SIZE, 0);
    gBS->SetMem (NewSlot, BOOT_PART_SIZE, 0);

    StrnCpyS (CurSlot, BOOT_PART_SIZE, TempNode->PartName,
              StrLen (TempNode->PartName));
    StrnCatS (CurSlot, BOOT_PART_SIZE, SetInactive, StrLen (SetInactive));

    StrnCpyS (NewSlot, BOOT_PART_SIZE, TempNode->PartName,
              StrLen (TempNode->PartName));
    StrnCatS (NewSlot, BOOT_PART_SIZE, SetActive, StrLen (SetActive));

    /* Find the pointer to partition table entry for active and non-active
     * slots*/
    for (i = 0; i < PartitionCount; i++) {
      if (!StrnCmp (PtnEntries[i].PartEntry.PartitionName, CurSlot,
                    StrLen (CurSlot))) {
        PtnCurrent = &PtnEntries[i];
      } else if (!StrnCmp (PtnEntries[i].PartEntry.PartitionName, NewSlot,
                           StrLen (NewSlot))) {
        PtnNew = &PtnEntries[i];
      }
    }
    /* Swap the guids for the slots */
    SwapPtnGuid (&PtnCurrent->PartEntry, &PtnNew->PartEntry);
    PtnCurrent = PtnNew = NULL;
  }

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);
  if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
    UfsGetSetBootLun (&UfsBootLun, UfsGet);
    // Special case for XBL is to change the bootlun instead of swapping the
    // guid
    if (UfsBootLun == 0x1 &&
        !StrnCmp (SetActive, (CONST CHAR16 *)L"_b",
                  StrLen ((CONST CHAR16 *)L"_b"))) {
      DEBUG ((EFI_D_INFO, "Switching the boot lun from 1 to 2\n"));
      UfsBootLun = 0x2;
    } else if (UfsBootLun == 0x2 &&
               !StrnCmp (SetActive, (CONST CHAR16 *)L"_a",
                         StrLen ((CONST CHAR16 *)L"_a"))) {
      DEBUG ((EFI_D_INFO, "Switching the boot lun from 2 to 1\n"));
      UfsBootLun = 0x1;
    }
    UfsGetSetBootLun (&UfsBootLun, UfsSet);
  }

  UpdatePartitionAttributes (PARTITION_GUID);
}

EFI_STATUS
EnumeratePartitions (VOID)
{
  EFI_STATUS Status;
  PartiSelectFilter HandleFilter;
  UINT32 Attribs = 0;
  UINT32 i;
  // UFS LUN GUIDs
  EFI_GUID LunGuids[] = {
      gEfiUfsLU0Guid, gEfiUfsLU1Guid, gEfiUfsLU2Guid, gEfiUfsLU3Guid,
      gEfiUfsLU4Guid, gEfiUfsLU5Guid, gEfiUfsLU6Guid, gEfiUfsLU7Guid,
  };

  gBS->SetMem ((VOID *)Ptable, (sizeof (struct StoragePartInfo) * MAX_LUNS), 0);

  /* By default look for emmc partitions if not found look for UFS */
  Attribs |= BLK_IO_SEL_MATCH_ROOT_DEVICE;

  Ptable[0].MaxHandles = ARRAY_SIZE (Ptable[0].HandleInfoList);
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;
#ifdef AUTO_VIRT_ABL
  HandleFilter.RootDeviceType = &gVirtioMmioTransportGuid;
#else
  HandleFilter.RootDeviceType = &gEfiNandUserPartitionGuid;
#endif

  Status =
      GetBlkIOHandles (Attribs, &HandleFilter, &Ptable[0].HandleInfoList[0],
                       &Ptable[0].MaxHandles);
  /* For Emmc/NAND devices the Lun concept does not exist, we will always one
   * lun and the lun number is '0'
   * to have the partition selection implementation same acros
   */
  if (Status == EFI_SUCCESS &&
      Ptable[0].MaxHandles > 0) {
    MaxLuns = 1;
    return Status;
  }

  Ptable[0].MaxHandles = ARRAY_SIZE (Ptable[0].HandleInfoList);
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;
  HandleFilter.RootDeviceType = &gEfiEmmcUserPartitionGuid;

  Status =
      GetBlkIOHandles (Attribs, &HandleFilter, &Ptable[0].HandleInfoList[0],
                       &Ptable[0].MaxHandles);
  if (Status == EFI_SUCCESS &&
      Ptable[0].MaxHandles > 0) {
    MaxLuns = 1;
    return Status;
  }

  Ptable[0].MaxHandles = ARRAY_SIZE (Ptable[0].HandleInfoList);
  HandleFilter.PartitionType = NULL;
  HandleFilter.VolumeName = NULL;
  HandleFilter.RootDeviceType = &gEfiNvme0Guid;

  Status =
      GetBlkIOHandles (Attribs, &HandleFilter, &Ptable[0].HandleInfoList[0],
                       &Ptable[0].MaxHandles);
  if (Status == EFI_SUCCESS &&
      Ptable[0].MaxHandles > 0) {
    MaxLuns = 1;
    return Status;
  }
  /* If the media is not emmc/nvme/spinor then look for UFS */
  else if (EFI_ERROR (Status) || Ptable[0].MaxHandles == 0) {
    /* By default max 8 luns are supported but HW could be configured to use
     * only few of them or all of them
     * Based on the information read update the MaxLuns to reflect the max
     * supported luns */
    for (i = 0; i < MAX_LUNS; i++) {
      Ptable[i].MaxHandles = ARRAY_SIZE (Ptable[i].HandleInfoList);
      HandleFilter.PartitionType = NULL;
      HandleFilter.VolumeName = NULL;
      HandleFilter.RootDeviceType = &LunGuids[i];

      Status =
          GetBlkIOHandles (Attribs, &HandleFilter, &Ptable[i].HandleInfoList[0],
                           &Ptable[i].MaxHandles);
      /* If we fail to get block for a lun that means the lun is not configured
       * and unsed, ignore the error
       * and continue with the next Lun */
      if (EFI_ERROR (Status)) {
        DEBUG ((EFI_D_ERROR,
                "Error getting block IO handle for %d lun, Lun may be unused\n",
                i));
        continue;
      }
    }
    MaxLuns = i;
  } else {
    DEBUG ((EFI_D_ERROR, "Error populating block IO handles\n"));
    return EFI_NOT_FOUND;
  }

  return Status;
}

/*Function to provide has-slot info
 *Pname: the partition name
 *return: 1 or 0.
 */
BOOLEAN
PartitionHasMultiSlot (CONST CHAR16 *Pname)
{
  UINT32 i;
  UINT32 SlotCount = 0;
  UINT32 Len = StrLen (Pname);

  for (i = 0; i < PartitionCount; i++) {
    if (!(StrnCmp (PtnEntries[i].PartEntry.PartitionName, Pname, Len))) {
      if (PtnEntries[i].PartEntry.PartitionName[Len] == L'_' &&
          (PtnEntries[i].PartEntry.PartitionName[Len + 1] == L'a' ||
           PtnEntries[i].PartEntry.PartitionName[Len + 1] == L'b'))
        if (++SlotCount > MIN_SLOTS) {
          return TRUE;
        }
    }
  }
  return FALSE;
}

VOID FindPtnActiveSlot (VOID)
{
  Slot ActiveSlot = {{0}};

  GetActiveSlot (&ActiveSlot);
  return;
}

STATIC UINT32
PartitionVerifyMbrSignature (UINT32 Sz, UINT8 *Gpt)
{
  if ((MBR_SIGNATURE + 1) >= Sz) {
    DEBUG ((EFI_D_ERROR, "Gpt Image size is invalid\n"));
    return FAILURE;
  }

  /* Check for the signature */
  if ((Gpt[MBR_SIGNATURE] != MBR_SIGNATURE_BYTE_0) ||
      (Gpt[MBR_SIGNATURE + 1] != MBR_SIGNATURE_BYTE_1)) {
    DEBUG ((EFI_D_ERROR, "MBR signature do not match\n"));
    return FAILURE;
  }
  return SUCCESS;
}

UINT32
PartitionVerifyMibibImage (UINT8 *Image)
{

  /* Check for the MIBIB Magic */
  if ((((UINT32 *)Image)[0] != MIBIB_MAGIC1) ||
      (((UINT32 *)Image)[1] != MIBIB_MAGIC2)) {
    DEBUG ((EFI_D_ERROR, "Mibib Magic do not match\n"));
    return FAILURE;
  }
  return SUCCESS;
}

STATIC UINT32
MbrGetPartitionType (UINT32 Sz, UINT8 *Gpt, UINT32 *Ptype)
{
  UINT32 PtypeOffset = MBR_PARTITION_RECORD + OS_TYPE;

  if (Sz <= PtypeOffset) {
    DEBUG ((EFI_D_ERROR,
            "Input gpt image does not have gpt partition record data\n"));
    return FAILURE;
  }

  *Ptype = Gpt[PtypeOffset];

  return SUCCESS;
}

STATIC VOID
SetGptErrMsg (CHAR8 *ErrMsg, UINTN ErrMsgSize, CONST CHAR8 *Msg)
{
  UINTN CopyLen;

  if ((ErrMsg == NULL) || (ErrMsgSize == 0) || (Msg == NULL)) {
    return;
  }

  CopyLen = AsciiStrLen (Msg);
  if (CopyLen >= ErrMsgSize) {
    CopyLen = ErrMsgSize - 1;
  }
  gBS->CopyMem (ErrMsg, (VOID *)Msg, CopyLen);
  ErrMsg[CopyLen] = '\0';
}

STATIC UINT32
VerifyGptEntryArrayCrc (CONST UINT8 *Entries,
                        CONST struct GptHeaderData *Hdr)
{
  UINT32 CrcVal = 0;
  EFI_STATUS Status;

  if ((Entries == NULL) || (Hdr == NULL) || (Hdr->MaxPtCnt == 0) ||
      (Hdr->PartEntrySz != GPT_PART_ENTRY_SIZE)) {
    return FAILURE;
  }

  Status = gBS->CalculateCrc32 ((VOID *)Entries,
                                Hdr->MaxPtCnt * Hdr->PartEntrySz, &CrcVal);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error calculating CRC32 on GPT entries: %r\n",
            Status));
    return FAILURE;
  }

  if (CrcVal != Hdr->PartEntryCrc) {
    DEBUG ((EFI_D_ERROR,
            "GPT partition entry CRC mismatch calc=0x%x hdr=0x%x\n",
            CrcVal, Hdr->PartEntryCrc));
    return FAILURE;
  }

  return SUCCESS;
}

STATIC VOID
InitProtectiveMbr (OUT UINT8 *MbrBuf, IN UINT32 BlkSz)
{
  STATIC CONST UINT8 ProtectiveMbrEntry[16] = {
      0x00, 0x00, 0x01, 0x00, GPT_PROTECTIVE, 0xFF, 0xFF, 0xFF,
      0x01, 0x00, 0x00, 0x00, 0xFF,           0xFF, 0xFF, 0xFF,
  };

  if ((MbrBuf == NULL) || (BlkSz < 512)) {
    return;
  }

  gBS->SetMem (MbrBuf, BlkSz, 0);
  gBS->CopyMem (MbrBuf + MBR_PARTITION_RECORD, (VOID *)ProtectiveMbrEntry,
                sizeof (ProtectiveMbrEntry));
  MbrBuf[MBR_SIGNATURE] = MBR_SIGNATURE_BYTE_0;
  MbrBuf[MBR_SIGNATURE + 1] = MBR_SIGNATURE_BYTE_1;
}

STATIC UINT32
ParseGptHeader (struct GptHeaderData *GptHeader,
                UINT8 *GptBuffer,
                UINT64 DeviceDensity,
                UINT32 BlkSz)
{
  UINT32 CrcOrig;
  UINT32 CrcVal;
  UINT32 Revision;
  UINT32 Reserved;
  UINT64 NumSectors;
  EFI_STATUS Status;

  if ((GptHeader == NULL) || (GptBuffer == NULL) || (BlkSz < 512) ||
      (DeviceDensity < BlkSz)) {
    return FAILURE;
  }

  if (((UINT32 *)GptBuffer)[0] != GPT_SIGNATURE_2 ||
      ((UINT32 *)GptBuffer)[1] != GPT_SIGNATURE_1) {
    DEBUG ((EFI_D_ERROR, "Gpt signature is not correct\n"));
    return FAILURE;
  }

  Revision = GET_LWORD_FROM_BYTE (&GptBuffer[GPT_REVISION_OFFSET]);
  if (Revision != GPT_REVISION_1_0) {
    DEBUG ((EFI_D_ERROR, "Unsupported GPT revision: 0x%x\n", Revision));
    return FAILURE;
  }

  GptHeader->HeaderSz = GET_LWORD_FROM_BYTE (&GptBuffer[HEADER_SIZE_OFFSET]);
  /* Validate the header size */
  if (GptHeader->HeaderSz < GPT_HEADER_SIZE) {
    DEBUG ((EFI_D_ERROR, "GPT Header size is too small: %u\n",
            GptHeader->HeaderSz));
    return FAILURE;
  }

  if (GptHeader->HeaderSz > BlkSz) {
    DEBUG ((EFI_D_ERROR, "GPT Header is too large: %u\n", GptHeader->HeaderSz));
    return FAILURE;
  }

  Reserved = GET_LWORD_FROM_BYTE (&GptBuffer[GPT_RESERVED_OFFSET]);
  if (Reserved != 0) {
    DEBUG ((EFI_D_ERROR, "GPT Header reserved field is non-zero: 0x%x\n",
            Reserved));
    return FAILURE;
  }

  CrcOrig = GET_LWORD_FROM_BYTE (&GptBuffer[HEADER_CRC_OFFSET]);
  /* CRC value is computed by setting this field to 0, and computing the 32-bit
   * CRC for HeaderSize bytes */
  CrcVal = 0;
  PUT_LONG (&GptBuffer[HEADER_CRC_OFFSET], CrcVal);

  Status = gBS->CalculateCrc32 (GptBuffer, GptHeader->HeaderSz, &CrcVal);
  PUT_LONG (&GptBuffer[HEADER_CRC_OFFSET], CrcOrig);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Calculating CRC32 on the Gpt header: %x\n",
            Status));
    return FAILURE;
  }

  if (CrcVal != CrcOrig) {
    DEBUG ((EFI_D_ERROR, "Header CRC mismatch CrcVal = %u and CrcOrig = %u\n",
            CrcVal, CrcOrig));
    return FAILURE;
  }

  GptHeader->MyLba = GET_LLWORD_FROM_BYTE (&GptBuffer[PRIMARY_HEADER_OFFSET]);
  GptHeader->AlternateLba =
      GET_LLWORD_FROM_BYTE (&GptBuffer[BACKUP_HEADER_OFFSET]);
  GptHeader->FirstUsableLba =
      GET_LLWORD_FROM_BYTE (&GptBuffer[FIRST_USABLE_LBA_OFFSET]);
  GptHeader->LastUsableLba =
      GET_LLWORD_FROM_BYTE (&GptBuffer[LAST_USABLE_LBA_OFFSET]);
  GptHeader->PartitionEntryLba =
      GET_LLWORD_FROM_BYTE (&GptBuffer[PARTITION_ENTRIES_OFFSET]);
  GptHeader->MaxPtCnt =
      GET_LWORD_FROM_BYTE (&GptBuffer[PARTITION_COUNT_OFFSET]);
  GptHeader->PartEntrySz = GET_LWORD_FROM_BYTE (&GptBuffer[PENTRY_SIZE_OFFSET]);
  GptHeader->PartEntryCrc =
      GET_LWORD_FROM_BYTE (&GptBuffer[PARTITION_CRC_OFFSET]);

  if (GptHeader->PartEntrySz != GPT_PART_ENTRY_SIZE) {
    DEBUG ((EFI_D_ERROR, "Invalid partition entry size: %u\n",
            GptHeader->PartEntrySz));
    return FAILURE;
  }

  if ((GptHeader->MaxPtCnt == 0) ||
      (GptHeader->MaxPtCnt >
       (MIN_PARTITION_ARRAY_SIZE / GptHeader->PartEntrySz))) {
    DEBUG ((EFI_D_ERROR, "Invalid Max Partition Count: %u\n",
            GptHeader->MaxPtCnt));
    return FAILURE;
  }

  NumSectors = DeviceDensity / BlkSz;
  if ((GptHeader->FirstUsableLba < (GPT_LBA + GPT_HDR_BLOCKS + 1)) ||
      (GptHeader->FirstUsableLba >= NumSectors)) {
    DEBUG ((EFI_D_ERROR, "FirstUsableLba: %lu out of Device capacity\n",
            GptHeader->FirstUsableLba));
    return FAILURE;
  }

  if ((GptHeader->LastUsableLba != 0) &&
      ((GptHeader->LastUsableLba < GptHeader->FirstUsableLba) ||
       (GptHeader->LastUsableLba >= NumSectors))) {
    DEBUG ((EFI_D_ERROR, "LastUsableLba: %lu out of device capacity\n",
            GptHeader->LastUsableLba));
    return FAILURE;
  }

  if (!ParseSecondaryGpt) {
    if ((GptHeader->MyLba != GPT_LBA) ||
        (GptHeader->AlternateLba == GPT_LBA) ||
        (GptHeader->PartitionEntryLba != (GPT_LBA + GPT_HDR_BLOCKS))) {
      DEBUG ((EFI_D_ERROR,
              "GPT primary header LBA mismatch (my=%lu alt=%lu pe=%lu)\n",
              GptHeader->MyLba, GptHeader->AlternateLba,
              GptHeader->PartitionEntryLba));
      return FAILURE;
    }
  } else {
    if ((GptHeader->MyLba <= (GPT_LBA + GPT_HDR_BLOCKS)) ||
        (GptHeader->AlternateLba != GPT_LBA) ||
        (GptHeader->PartitionEntryLba <= GPT_LBA) ||
        (GptHeader->PartitionEntryLba >= GptHeader->MyLba) ||
        ((GptHeader->LastUsableLba != 0) &&
         (GptHeader->PartitionEntryLba <= GptHeader->LastUsableLba))) {
      DEBUG ((EFI_D_ERROR,
              "GPT backup header LBA mismatch (my=%lu alt=%lu pe=%lu last=%lu)\n",
              GptHeader->MyLba, GptHeader->AlternateLba,
              GptHeader->PartitionEntryLba, GptHeader->LastUsableLba));
      return FAILURE;
    }
  }

  return SUCCESS;
}

STATIC BOOLEAN
IsGptEntryUnused (CONST UINT8 *Entry)
{
  return (GET_LLWORD_FROM_BYTE (Entry) == 0) &&
         (GET_LLWORD_FROM_BYTE (Entry + 8) == 0);
}

STATIC UINT32
PatchGpt (UINT8 *Gpt,
          UINT64 DeviceDensity,
          UINT32 PartEntryArrSz,
          struct GptHeaderData *GptHeader,
          UINT32 BlkSz)
{
  UINT8 *PrimaryGptHeader;
  UINT8 *SecondaryGptHeader;
  UINT8 *PrimaryEntries;
  UINT8 *SecondaryEntries;
  UINT64 NumSectors;
  UINT32 EntryBlks;
  UINT64 BackupHeaderLba;
  UINT64 BackupEntryLba;
  UINT64 LastUsableLba;
  UINT64 PrimaryEntryLba;
  UINT64 OrigLastUsableLba;
  UINT32 i;
  UINT32 j;
  BOOLEAN HasValidPart = FALSE;
  BOOLEAN ShouldExtendLast = FALSE;
  UINT32 LastIdx = 0;
  UINT64 LastStartLba = 0;
  UINT64 LastEndLba = 0;
  UINT32 CrcVal;
  EFI_STATUS Status;

  if ((Gpt == NULL) || (GptHeader == NULL) || (BlkSz == 0) ||
      (PartEntryArrSz == 0) ||
      (GptHeader->PartEntrySz != PARTITION_ENTRY_SIZE) ||
      (GptHeader->HeaderSz < GPT_HEADER_SIZE) ||
      (GptHeader->HeaderSz > BlkSz) ||
      (((UINT64)GptHeader->MaxPtCnt * GptHeader->PartEntrySz) >
       PartEntryArrSz)) {
    DEBUG ((EFI_D_ERROR, "PatchGpt: invalid GPT geometry\n"));
    return FAILURE;
  }

  NumSectors = DeviceDensity / BlkSz;
  EntryBlks = (PartEntryArrSz + BlkSz - 1) / BlkSz;
  if (NumSectors <= (UINT64)EntryBlks + GPT_HDR_BLOCKS + 1) {
    DEBUG ((EFI_D_ERROR, "PatchGpt: LUN too small (%lu sectors)\n", NumSectors));
    return FAILURE;
  }

  BackupHeaderLba = NumSectors - 1;
  BackupEntryLba = NumSectors - GPT_HDR_BLOCKS - EntryBlks;
  LastUsableLba = BackupEntryLba - 1;

  PrimaryGptHeader = (Gpt + BlkSz);
  PrimaryEntries = PrimaryGptHeader + BlkSz;
  SecondaryEntries = PrimaryEntries + PartEntryArrSz;
  SecondaryGptHeader = PrimaryEntries + (2 * PartEntryArrSz);

  PrimaryEntryLba =
      GET_LLWORD_FROM_BYTE (PrimaryGptHeader + PARTITION_ENTRIES_OFFSET);
  if ((PrimaryEntryLba < (GPT_LBA + GPT_HDR_BLOCKS)) ||
      (PrimaryEntryLba + EntryBlks > GptHeader->FirstUsableLba) ||
      (LastUsableLba < GptHeader->FirstUsableLba)) {
    DEBUG ((EFI_D_ERROR,
            "PatchGpt: invalid usable/entry geometry (pe=%lu first=%lu last=%lu)\n",
            PrimaryEntryLba, GptHeader->FirstUsableLba, LastUsableLba));
    return FAILURE;
  }

  OrigLastUsableLba =
      GET_LLWORD_FROM_BYTE (PrimaryGptHeader + LAST_USABLE_LBA_OFFSET);

  /* Scan all entries so internal zeroed holes never truncate the search, and
   * identify the trailing partition by highest StartingLBA. */
  for (i = 0; i < GptHeader->MaxPtCnt; i++) {
    CONST UINT8 *Entry = PrimaryEntries + (i * GptHeader->PartEntrySz);
    UINT64 StartLba;
    UINT64 EndLba;

    if (IsGptEntryUnused (Entry)) {
      continue;
    }

    StartLba = GET_LLWORD_FROM_BYTE (Entry + PARTITION_ENTRY_FIRST_LBA);
    EndLba = GET_LLWORD_FROM_BYTE (Entry + PARTITION_ENTRY_LAST_LBA);
    if (!HasValidPart || (StartLba > LastStartLba) ||
        ((StartLba == LastStartLba) && (EndLba >= LastEndLba))) {
      HasValidPart = TRUE;
      LastIdx = i;
      LastStartLba = StartLba;
      LastEndLba = EndLba;
    }
  }

  if (HasValidPart) {
    ShouldExtendLast = (LastEndLba < LastStartLba) ||
                       (OrigLastUsableLba == 0) ||
                       (LastEndLba >= OrigLastUsableLba);
    if (ShouldExtendLast) {
      if (LastStartLba > LastUsableLba) {
        DEBUG ((EFI_D_ERROR,
                "PatchGpt: trailing entry %u start (%lu) exceeds last usable (%lu)\n",
                LastIdx, LastStartLba, LastUsableLba));
        return FAILURE;
      }
      PUT_LONG_LONG (PrimaryEntries + (LastIdx * GptHeader->PartEntrySz) +
                         PARTITION_ENTRY_LAST_LBA,
                     LastUsableLba);
    }
  }

  /* Validate LBA bounds and pairwise non-overlap before touching storage. */
  for (i = 0; i < GptHeader->MaxPtCnt; i++) {
    CONST UINT8 *EntryI = PrimaryEntries + (i * GptHeader->PartEntrySz);
    UINT64 StartI;
    UINT64 EndI;

    if (IsGptEntryUnused (EntryI)) {
      continue;
    }

    StartI = GET_LLWORD_FROM_BYTE (EntryI + PARTITION_ENTRY_FIRST_LBA);
    EndI = GET_LLWORD_FROM_BYTE (EntryI + PARTITION_ENTRY_LAST_LBA);
    if ((EndI < StartI) ||
        (StartI < GptHeader->FirstUsableLba) ||
        (EndI > LastUsableLba)) {
      DEBUG ((EFI_D_ERROR,
              "PatchGpt: entry %u out of range [%lu..%lu] vs usable [%lu..%lu]\n",
              i, StartI, EndI, GptHeader->FirstUsableLba, LastUsableLba));
      return FAILURE;
    }

    for (j = i + 1; j < GptHeader->MaxPtCnt; j++) {
      CONST UINT8 *EntryJ = PrimaryEntries + (j * GptHeader->PartEntrySz);
      UINT64 StartJ;
      UINT64 EndJ;

      if (IsGptEntryUnused (EntryJ)) {
        continue;
      }

      StartJ = GET_LLWORD_FROM_BYTE (EntryJ + PARTITION_ENTRY_FIRST_LBA);
      EndJ = GET_LLWORD_FROM_BYTE (EntryJ + PARTITION_ENTRY_LAST_LBA);
      if ((EndJ >= StartI) && (StartJ <= EndI)) {
        DEBUG ((EFI_D_ERROR,
                "PatchGpt: entry %u [%lu..%lu] overlaps entry %u [%lu..%lu]\n",
                i, StartI, EndI, j, StartJ, EndJ));
        return FAILURE;
      }
    }
  }

  gBS->CopyMem (SecondaryEntries, PrimaryEntries, PartEntryArrSz);

  /* Update primary GPT header locations for target LUN geometry. */
  PUT_LONG_LONG (PrimaryGptHeader + PRIMARY_HEADER_OFFSET, (UINT64)GPT_LBA);
  PUT_LONG_LONG (PrimaryGptHeader + BACKUP_HEADER_OFFSET, BackupHeaderLba);
  PUT_LONG_LONG (PrimaryGptHeader + LAST_USABLE_LBA_OFFSET, LastUsableLba);
  PUT_LONG_LONG (PrimaryGptHeader + PARTITION_ENTRIES_OFFSET,
                 (UINT64)(GPT_LBA + GPT_HDR_BLOCKS));

  /* Update backup GPT header locations (MyLBA != 1). */
  PUT_LONG_LONG (SecondaryGptHeader + PRIMARY_HEADER_OFFSET, BackupHeaderLba);
  PUT_LONG_LONG (SecondaryGptHeader + BACKUP_HEADER_OFFSET, (UINT64)GPT_LBA);
  PUT_LONG_LONG (SecondaryGptHeader + LAST_USABLE_LBA_OFFSET, LastUsableLba);
  PUT_LONG_LONG (SecondaryGptHeader + PARTITION_ENTRIES_OFFSET, BackupEntryLba);

  /* Update CRC of the partition entry array for both headers */
  Status = gBS->CalculateCrc32 (PrimaryEntries,
                                (GptHeader->MaxPtCnt * GptHeader->PartEntrySz),
                                &CrcVal);
  if (EFI_ERROR (Status)) {
    DEBUG (
        (EFI_D_ERROR, "Error calculating CRC for primary partition entry\n"));
    return FAILURE;
  }
  PUT_LONG (PrimaryGptHeader + PARTITION_CRC_OFFSET, CrcVal);

  Status = gBS->CalculateCrc32 (SecondaryEntries,
                                (GptHeader->MaxPtCnt * GptHeader->PartEntrySz),
                                &CrcVal);
  if (EFI_ERROR (Status)) {
    DEBUG (
        (EFI_D_ERROR, "Error calculating CRC for secondary partition entry\n"));
    return FAILURE;
  }
  PUT_LONG (SecondaryGptHeader + PARTITION_CRC_OFFSET, CrcVal);

  /* Clear Header CRC field values & recalculate */
  PUT_LONG (PrimaryGptHeader + HEADER_CRC_OFFSET, 0);
  Status = gBS->CalculateCrc32 (PrimaryGptHeader, GptHeader->HeaderSz, &CrcVal);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error calculating CRC for primary gpt header\n"));
    return FAILURE;
  }
  PUT_LONG (PrimaryGptHeader + HEADER_CRC_OFFSET, CrcVal);

  PUT_LONG (SecondaryGptHeader + HEADER_CRC_OFFSET, 0);
  Status = gBS->CalculateCrc32 (SecondaryGptHeader, GptHeader->HeaderSz, &CrcVal);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error calculating CRC for secondary gpt header\n"));
    return FAILURE;
  }
  PUT_LONG (SecondaryGptHeader + HEADER_CRC_OFFSET, CrcVal);

  DEBUG ((EFI_D_INFO,
          "PatchGpt: backup=0x%lx entries=0x%lx last=0x%lx trail=%u extend=%u\n",
          BackupHeaderLba, BackupEntryLba, LastUsableLba,
          HasValidPart ? LastIdx : 0, ShouldExtendLast ? 1 : 0));

  return SUCCESS;
}

STATIC EFI_STATUS
WriteGpt (INT32 Lun,
          UINT32 Sz,
          UINT8 *Gpt,
          BOOLEAN EraseLun,
          BOOLEAN AllowSingleSidedGpt,
          GPT_IMAGE_KIND *DetectedKind OPTIONAL,
          GPT_UPDATE_INFO_CB InfoCb OPTIONAL,
          CHAR8 *ErrMsg OPTIONAL,
          UINTN ErrMsgSize)
{
  UINT32 Ret;
  struct GptHeaderData PrimaryHeaderData;
  struct GptHeaderData SecondaryHeaderData;
  UINT32 RawEntryBytes;
  UINT32 RawEntryBlks;
  UINT32 PartEntryArrSz = 0;
  UINT32 BothTotalSz = 0;
  UINT32 MainPaddedSz;
  UINT32 MainCompactSz;
  UINT32 BackupPaddedSz;
  UINT32 BackupCompactSz;
  UINT32 MbrOsType = 0;
  UINT64 DeviceDensity;
  UINT32 BlkSz;
  UINT8 *WorkBuf = NULL;
  UINT8 *PrimaryGptHdr;
  UINT8 *PrimaryEntries;
  UINT8 *SecondaryEntries;
  UINT8 *SecondaryGptHdr;
  EFI_STATUS Status = EFI_VOLUME_CORRUPTED;
  UINTN BackUpGptLba;
  UINTN BackupEntryLba;
  UINTN PrimaryEntryLba;
  EFI_BLOCK_IO_PROTOCOL *BlockIo = NULL;
  HandleInfo BlockIoHandle[MAX_HANDLEINF_LST_SIZE];
  UINT32 MaxHandles = MAX_HANDLEINF_LST_SIZE;
  GPT_IMAGE_KIND Kind = GPT_IMAGE_KIND_INVALID;

  if (DetectedKind != NULL) {
    *DetectedKind = GPT_IMAGE_KIND_INVALID;
  }

  if ((Gpt == NULL) || (Sz == 0)) {
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Empty GPT image buffer");
    return EFI_INVALID_PARAMETER;
  }

  Ret = GetStorageHandle (Lun, BlockIoHandle, &MaxHandles);
  if (Ret || (MaxHandles != 1)) {
    DEBUG ((EFI_D_ERROR, "Failed to get the BlockIo for the device\n"));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid LUN or BlockIo unavailable");
    return EFI_NOT_FOUND;
  }

  BlockIo = BlockIoHandle[0].BlkIo;
  DeviceDensity = GetPartitionSize (BlockIo);
  if (!DeviceDensity) {
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid target LUN capacity");
    return EFI_DEVICE_ERROR;
  }
  BlkSz = BlockIo->Media->BlockSize;
  if ((BlkSz < 512) || ((BlkSz & (BlkSz - 1)) != 0)) {
    DEBUG ((EFI_D_ERROR, "WriteGpt: invalid block size %u\n", BlkSz));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid target LUN block size");
    return EFI_DEVICE_ERROR;
  }

  if ((Sz > (BlkSz * 2)) && (PartitionVerifyMbrSignature (Sz, Gpt) == SUCCESS)) {
    Ret = MbrGetPartitionType (Sz, Gpt, &MbrOsType);
    if (Ret != SUCCESS) {
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid MBR partition record");
      return EFI_VOLUME_CORRUPTED;
    }
    if (MbrOsType != GPT_PROTECTIVE) {
      DEBUG ((EFI_D_ERROR, "Unsupported MBR partition type: 0x%x\n",
              MbrOsType));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Unsupported MBR (non-GPT) image");
      return EFI_UNSUPPORTED;
    }

    PrimaryGptHdr = Gpt + BlkSz;
    ParseSecondaryGpt = FALSE;
    Ret = ParseGptHeader (&PrimaryHeaderData, PrimaryGptHdr, DeviceDensity,
                          BlkSz);
    if (Ret != SUCCESS) {
      DEBUG ((EFI_D_ERROR, "GPT: Error processing primary GPT header\n"));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid primary GPT header");
      return EFI_VOLUME_CORRUPTED;
    }

    RawEntryBytes = PrimaryHeaderData.PartEntrySz * PrimaryHeaderData.MaxPtCnt;
    RawEntryBlks = (RawEntryBytes + BlkSz - 1) / BlkSz;
    PartEntryArrSz = RawEntryBlks * BlkSz;
    if (PartEntryArrSz < MIN_PARTITION_ARRAY_SIZE) {
      PartEntryArrSz = MIN_PARTITION_ARRAY_SIZE;
    }

    BothTotalSz = (3 * BlkSz) + (2 * PartEntryArrSz);
    MainPaddedSz = (2 * BlkSz) + PartEntryArrSz;
    MainCompactSz = (2 * BlkSz) + (RawEntryBlks * BlkSz);

    if (Sz == BothTotalSz) {
      Kind = GPT_IMAGE_KIND_BOTH;

      if (VerifyGptEntryArrayCrc (Gpt + (2 * BlkSz), &PrimaryHeaderData) !=
          SUCCESS) {
        DEBUG ((EFI_D_ERROR, "GPT primary entry array CRC mismatch\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize,
                      "GPT primary entry array CRC mismatch");
        return EFI_VOLUME_CORRUPTED;
      }

      SecondaryGptHdr = Gpt + (2 * BlkSz) + (2 * PartEntryArrSz);
      ParseSecondaryGpt = TRUE;
      Ret = ParseGptHeader (&SecondaryHeaderData, SecondaryGptHdr,
                            DeviceDensity, BlkSz);
      ParseSecondaryGpt = FALSE;
      if (Ret != SUCCESS) {
        DEBUG ((EFI_D_ERROR, "GPT: Error processing backup GPT header\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid backup GPT header");
        return EFI_VOLUME_CORRUPTED;
      }

      if ((PrimaryHeaderData.MaxPtCnt != SecondaryHeaderData.MaxPtCnt) ||
          (PrimaryHeaderData.PartEntrySz != SecondaryHeaderData.PartEntrySz) ||
          (PrimaryHeaderData.HeaderSz != SecondaryHeaderData.HeaderSz) ||
          (PrimaryHeaderData.FirstUsableLba !=
           SecondaryHeaderData.FirstUsableLba) ||
          (PrimaryHeaderData.LastUsableLba !=
           SecondaryHeaderData.LastUsableLba) ||
          (PrimaryHeaderData.PartEntryCrc !=
           SecondaryHeaderData.PartEntryCrc) ||
          (CompareMem (PrimaryGptHdr + GPT_DISK_GUID_OFFSET,
                       SecondaryGptHdr + GPT_DISK_GUID_OFFSET,
                       GUID_SIZE) != 0)) {
        DEBUG ((EFI_D_ERROR, "GPT: Primary and backup header geometry mismatch\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize, "GPT primary/backup header mismatch");
        return EFI_VOLUME_CORRUPTED;
      }

      if (VerifyGptEntryArrayCrc (Gpt + (2 * BlkSz) + PartEntryArrSz,
                                  &SecondaryHeaderData) != SUCCESS) {
        DEBUG ((EFI_D_ERROR, "GPT backup entry array CRC mismatch\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize, "GPT backup entry array CRC mismatch");
        return EFI_VOLUME_CORRUPTED;
      }

      if (CompareMem (Gpt + (2 * BlkSz),
                      Gpt + (2 * BlkSz) + PartEntryArrSz,
                      RawEntryBytes) != 0) {
        DEBUG ((EFI_D_ERROR, "GPT primary/backup entries mismatch\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize, "GPT primary/backup entries mismatch");
        return EFI_VOLUME_CORRUPTED;
      }

      WorkBuf = AllocateZeroPool (BothTotalSz);
      if (WorkBuf == NULL) {
        SetGptErrMsg (ErrMsg, ErrMsgSize, "Out of memory for GPT buffer");
        return EFI_OUT_OF_RESOURCES;
      }

      gBS->CopyMem (WorkBuf, Gpt, BlkSz);
      gBS->CopyMem (WorkBuf + BlkSz, PrimaryGptHdr, PrimaryHeaderData.HeaderSz);
      gBS->CopyMem (WorkBuf + (2 * BlkSz), Gpt + (2 * BlkSz), RawEntryBytes);
      gBS->CopyMem (WorkBuf + (2 * BlkSz) + PartEntryArrSz,
                    Gpt + (2 * BlkSz) + PartEntryArrSz, RawEntryBytes);
      gBS->CopyMem (WorkBuf + (2 * BlkSz) + (2 * PartEntryArrSz),
                    SecondaryGptHdr, SecondaryHeaderData.HeaderSz);
    } else if ((Sz == MainPaddedSz) || (Sz == MainCompactSz)) {
      Kind = GPT_IMAGE_KIND_MAIN_ONLY;

      if (VerifyGptEntryArrayCrc (Gpt + (2 * BlkSz), &PrimaryHeaderData) !=
          SUCCESS) {
        DEBUG ((EFI_D_ERROR, "GPT primary entry array CRC mismatch\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize,
                      "GPT primary entry array CRC mismatch");
        return EFI_VOLUME_CORRUPTED;
      }

      if (!AllowSingleSidedGpt) {
        DEBUG ((EFI_D_WARN,
                "WriteGpt: rejecting primary-only GPT without unlock_critical\n"));
        SetGptErrMsg (ErrMsg, ErrMsgSize,
                      "Single-sided GPT requires unlock_critical");
        return EFI_ACCESS_DENIED;
      }

      WorkBuf = AllocateZeroPool (BothTotalSz);
      if (WorkBuf == NULL) {
        SetGptErrMsg (ErrMsg, ErrMsgSize, "Out of memory for GPT buffer");
        return EFI_OUT_OF_RESOURCES;
      }

      gBS->CopyMem (WorkBuf, Gpt, BlkSz);
      gBS->CopyMem (WorkBuf + BlkSz, PrimaryGptHdr, PrimaryHeaderData.HeaderSz);
      gBS->CopyMem (WorkBuf + (2 * BlkSz), Gpt + (2 * BlkSz), RawEntryBytes);
      gBS->CopyMem (WorkBuf + (2 * BlkSz) + PartEntryArrSz, Gpt + (2 * BlkSz),
                    RawEntryBytes);
      gBS->CopyMem (WorkBuf + (2 * BlkSz) + (2 * PartEntryArrSz),
                    PrimaryGptHdr, PrimaryHeaderData.HeaderSz);
    } else {
      DEBUG ((EFI_D_ERROR,
              "Gpt Image size is invalid!! (sz=%u expected both=%u main=%u/%u)\n",
              Sz, BothTotalSz, MainPaddedSz, MainCompactSz));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid GPT image size");
      return EFI_VOLUME_CORRUPTED;
    }
  } else {
    UINT8 *CandidateHdr;
    UINT64 HdrSpanBlks;

    if ((Sz < (2 * BlkSz)) || ((Sz % BlkSz) != 0) ||
        (Sz > (BlkSz + MIN_PARTITION_ARRAY_SIZE))) {
      DEBUG ((EFI_D_ERROR, "Gpt Image size is invalid!\n"));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid GPT image format or size");
      return EFI_VOLUME_CORRUPTED;
    }

    CandidateHdr = Gpt + (Sz - BlkSz);
    ParseSecondaryGpt = TRUE;
    Ret = ParseGptHeader (&SecondaryHeaderData, CandidateHdr, DeviceDensity,
                          BlkSz);
    ParseSecondaryGpt = FALSE;
    if (Ret != SUCCESS) {
      DEBUG ((EFI_D_ERROR, "GPT: Error processing backup GPT header\n"));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid GPT image format or header");
      return EFI_VOLUME_CORRUPTED;
    }

    RawEntryBytes =
        SecondaryHeaderData.PartEntrySz * SecondaryHeaderData.MaxPtCnt;
    RawEntryBlks = (RawEntryBytes + BlkSz - 1) / BlkSz;
    PartEntryArrSz = RawEntryBlks * BlkSz;
    if (PartEntryArrSz < MIN_PARTITION_ARRAY_SIZE) {
      PartEntryArrSz = MIN_PARTITION_ARRAY_SIZE;
    }

    BothTotalSz = (3 * BlkSz) + (2 * PartEntryArrSz);
    BackupPaddedSz = PartEntryArrSz + BlkSz;
    BackupCompactSz = (RawEntryBlks * BlkSz) + BlkSz;
    HdrSpanBlks = SecondaryHeaderData.MyLba - SecondaryHeaderData.PartitionEntryLba;

    if ((HdrSpanBlks < RawEntryBlks) ||
        (HdrSpanBlks > (PartEntryArrSz / BlkSz)) ||
        ((Sz != BackupPaddedSz) && (Sz != BackupCompactSz) &&
         (Sz != (((UINT32)HdrSpanBlks * BlkSz) + BlkSz)))) {
      DEBUG ((EFI_D_ERROR,
              "Gpt Image size is invalid!! (backup sz=%u span=%lu expected=%u/%u)\n",
              Sz, HdrSpanBlks, BackupPaddedSz, BackupCompactSz));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Invalid backup GPT image size");
      return EFI_VOLUME_CORRUPTED;
    }

    if (VerifyGptEntryArrayCrc (Gpt, &SecondaryHeaderData) != SUCCESS) {
      DEBUG ((EFI_D_ERROR, "GPT backup entry array CRC mismatch\n"));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "GPT backup entry array CRC mismatch");
      return EFI_VOLUME_CORRUPTED;
    }

    Kind = GPT_IMAGE_KIND_BACKUP_ONLY;
    if (!AllowSingleSidedGpt) {
      DEBUG ((EFI_D_WARN,
              "WriteGpt: rejecting backup-only GPT without unlock_critical\n"));
      SetGptErrMsg (ErrMsg, ErrMsgSize,
                    "Single-sided GPT requires unlock_critical");
      return EFI_ACCESS_DENIED;
    }

    WorkBuf = AllocateZeroPool (BothTotalSz);
    if (WorkBuf == NULL) {
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Out of memory for GPT buffer");
      return EFI_OUT_OF_RESOURCES;
    }

    if (!EraseLun) {
      Status = BlockIo->ReadBlocks (BlockIo, BlockIo->Media->MediaId, 0, BlkSz,
                                    (VOID *)WorkBuf);
      if (EFI_ERROR (Status) ||
          (PartitionVerifyMbrSignature (BlkSz, WorkBuf) != SUCCESS) ||
          (WorkBuf[MBR_PARTITION_RECORD + OS_TYPE] != GPT_PROTECTIVE)) {
        InitProtectiveMbr (WorkBuf, BlkSz);
      }
    } else {
      InitProtectiveMbr (WorkBuf, BlkSz);
    }

    PrimaryGptHdr = WorkBuf + BlkSz;
    SecondaryGptHdr = WorkBuf + (2 * BlkSz) + (2 * PartEntryArrSz);
    gBS->CopyMem (PrimaryGptHdr, CandidateHdr, SecondaryHeaderData.HeaderSz);
    gBS->CopyMem (SecondaryGptHdr, CandidateHdr, SecondaryHeaderData.HeaderSz);
    PUT_LONG_LONG (PrimaryGptHdr + PRIMARY_HEADER_OFFSET, (UINT64)GPT_LBA);
    PUT_LONG_LONG (PrimaryGptHdr + PARTITION_ENTRIES_OFFSET,
                   (UINT64)(GPT_LBA + GPT_HDR_BLOCKS));

    gBS->CopyMem (WorkBuf + (2 * BlkSz), Gpt, RawEntryBytes);
    gBS->CopyMem (WorkBuf + (2 * BlkSz) + PartEntryArrSz, Gpt, RawEntryBytes);

    PrimaryHeaderData = SecondaryHeaderData;
    PrimaryHeaderData.MyLba = GPT_LBA;
    PrimaryHeaderData.PartitionEntryLba = GPT_LBA + GPT_HDR_BLOCKS;
  }

  if (DetectedKind != NULL) {
    *DetectedKind = Kind;
  }

  Ret = PatchGpt (WorkBuf, DeviceDensity, PartEntryArrSz, &PrimaryHeaderData,
                  BlkSz);
  if (Ret != SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Failed to patch GPT\n"));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "GPT patch or bounds/overlap check failed");
    Status = EFI_VOLUME_CORRUPTED;
    goto Exit;
  }

  if (Kind == GPT_IMAGE_KIND_MAIN_ONLY) {
    DEBUG ((EFI_D_WARN,
            "WriteGpt: primary-only GPT (%u B); synthesizing backup GPT for LUN %d\n",
            Sz, Lun));
    if (InfoCb != NULL) {
      InfoCb ("PABL-FB: primary-only GPT; synthesizing backup GPT");
    }
  } else if (Kind == GPT_IMAGE_KIND_BACKUP_ONLY) {
    DEBUG ((EFI_D_WARN,
            "WriteGpt: backup-only GPT (%u B); synthesizing primary GPT for LUN %d\n",
            Sz, Lun));
    if (InfoCb != NULL) {
      InfoCb ("PABL-FB: backup-only GPT; synthesizing primary GPT");
    }
  }

  /* Optionally erase the entire card before writing the GPT. Xiaomi-style
   * `flash partition:<LUN>` keeps LUN data intact; only the explicit
   * `partition-erase:<LUN>` target erases the whole LUN. */
  if (EraseLun) {
    Status = ErasePartition (BlockIo, BlockIoHandle[0].Handle);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Error erasing the storage device: %r\n", Status));
      SetGptErrMsg (ErrMsg, ErrMsgSize, "Failed to erase LUN before GPT update");
      goto Exit;
    }
  } else {
    DEBUG ((EFI_D_INFO, "Skipping LUN erase before GPT update\n"));
  }

  PrimaryGptHdr = WorkBuf + BlkSz;
  PrimaryEntries = PrimaryGptHdr + BlkSz;
  SecondaryEntries = PrimaryEntries + PartEntryArrSz;
  SecondaryGptHdr = PrimaryEntries + (2 * PartEntryArrSz);

  BackUpGptLba = GET_LLWORD_FROM_BYTE (&PrimaryGptHdr[BACKUP_HEADER_OFFSET]);
  PrimaryEntryLba =
      GET_LLWORD_FROM_BYTE (&PrimaryGptHdr[PARTITION_ENTRIES_OFFSET]);
  BackupEntryLba =
      GET_LLWORD_FROM_BYTE (&SecondaryGptHdr[PARTITION_ENTRIES_OFFSET]);

  /* Phase 1: write and flush the backup GPT first so a valid backup exists
   * before touching primary GPT structures. */
  Status =
      BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, BackupEntryLba,
                            PartEntryArrSz, (VOID *)SecondaryEntries);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "Error writing partition entries array for Secondary Table: %x\n",
            Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error writing backup GPT entries");
    goto Exit;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, BackUpGptLba,
                                 BlkSz, (VOID *)SecondaryGptHdr);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error writing secondary GPT header: %x\n", Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error writing backup GPT header");
    goto Exit;
  }

  Status = BlockIo->FlushBlocks (BlockIo);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "Error flushing partition entries array for Secondary Table: %x\n",
            Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error flushing backup GPT");
    goto Exit;
  }

  DEBUG ((EFI_D_INFO,
          "WriteGpt: Phase 1 backup GPT flushed (hdr=0x%lx entries=0x%lx)\n",
          (UINT64)BackUpGptLba, (UINT64)BackupEntryLba));

  /* Phase 2: write primary entries, primary header, and protective MBR, then
   * flush. */
  Status =
      BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, PrimaryEntryLba,
                            PartEntryArrSz, (VOID *)PrimaryEntries);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "Error writing partition entries array for Primary Table: %x\n",
            Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error writing primary GPT entries");
    goto Exit;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, GPT_LBA,
                                 BlkSz, (VOID *)PrimaryGptHdr);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error writing primary GPT header: %r\n", Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error writing primary GPT header");
    goto Exit;
  }

  Status = BlockIo->WriteBlocks (BlockIo, BlockIo->Media->MediaId, 0, BlkSz,
                                 (VOID *)WorkBuf);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error writing protective MBR: %x\n", Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error writing protective MBR");
    goto Exit;
  }

  Status = BlockIo->FlushBlocks (BlockIo);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Error flushing primary GPT blocks: %r\n", Status));
    SetGptErrMsg (ErrMsg, ErrMsgSize, "Error flushing primary GPT");
    goto Exit;
  }

  gBS->SetMem ((VOID *)Gpt, Sz, 0x0);
  DEBUG ((EFI_D_ERROR, "Updated Partition Table Successfully\n"));
  Status = EFI_SUCCESS;

Exit:
  if (WorkBuf != NULL) {
    gBS->SetMem ((VOID *)WorkBuf, BothTotalSz, 0x0);
    FreePool (WorkBuf);
  }
  return Status;
}

EFI_STATUS
UpdatePartitionTable (UINT8 *GptImage,
                      UINT32 Sz,
                      INT32 Lun,
                      struct StoragePartInfo *Ptable,
                      BOOLEAN EraseLun,
                      BOOLEAN AllowSingleSidedGpt,
                      GPT_IMAGE_KIND *DetectedKind OPTIONAL,
                      GPT_UPDATE_INFO_CB InfoCb OPTIONAL,
                      CHAR8 *ErrMsg OPTIONAL,
                      UINTN ErrMsgSize)
{
  EFI_STATUS Status;

  (VOID)Ptable;

  DEBUG ((EFI_D_INFO, "Updating GPT partition\n"));
  FlashingGpt = TRUE;
  Status = WriteGpt (Lun, Sz, GptImage, EraseLun, AllowSingleSidedGpt,
                     DetectedKind, InfoCb, ErrMsg, ErrMsgSize);
  FlashingGpt = FALSE;
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to write Gpt partition: %r\n", Status));
  }

  return Status;
}

STATIC CONST struct PartitionEntry *
GetPartitionEntry (CHAR16 *Partition)
{
  INT32 Index = GetPartitionIndex (Partition);

  if (Index == INVALID_PTN) {
    DEBUG ((EFI_D_ERROR, "GetPartitionEntry: No partition entry for "
                         "%s, invalid index\n",
            Partition));
    return NULL;
  }
  return &PtnEntries[Index];
}

STATIC struct PartitionEntry *
GetBootPartitionEntry (Slot *BootSlot)
{
  INT32 Index = INVALID_PTN;

  if (StrnCmp ((CONST CHAR16 *)L"_a", BootSlot->Suffix,
               StrLen (BootSlot->Suffix)) == 0) {
    Index = GetPartitionIndex ((CHAR16 *)L"boot_a");
  } else if (StrnCmp ((CONST CHAR16 *)L"_b", BootSlot->Suffix,
                      StrLen (BootSlot->Suffix)) == 0) {
    Index = GetPartitionIndex ((CHAR16 *)L"boot_b");
  } else {
    DEBUG ((EFI_D_ERROR, "GetBootPartitionEntry: No boot partition "
                         "entry for slot %s\n",
            BootSlot->Suffix));
    return NULL;
  }

  if (Index == INVALID_PTN) {
    DEBUG ((EFI_D_ERROR, "GetBootPartitionEntry: No boot partition entry "
                         "for slot %s, invalid index\n",
            BootSlot->Suffix));
    return NULL;
  }
  return &PtnEntries[Index];
}

BOOLEAN IsCurrentSlotBootable (VOID)
{
  Slot CurrentSlot = {{0}};
#ifdef AUTO_VIRT_ABL
  BOOLEAN Ret = FALSE;
  struct RecoveryMessage *Msg = NULL;
  EFI_GUID Ptype = gEfiMiscPartitionGuid;
  VOID *PartitionData = NULL;
  UINT32 PageSize;
#else
  struct PartitionEntry *BootPartition = NULL;
#endif
  EFI_STATUS Status = GetActiveSlot (&CurrentSlot);

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "IsCurrentSlotBootable: no active slots found!\n"));
    return FALSE;
  }

#ifdef AUTO_VIRT_ABL
  GetPageSize (&PageSize);
  Status = ReadFromPartition (&Ptype, (VOID **)&PartitionData, (PageSize * 4));
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Reading from misc partition: %r\n", Status));
    return FALSE;
  }

  if (!PartitionData) {
    DEBUG ((EFI_D_ERROR, "Error in loading Data from misc partition\n"));
    return FALSE;
  }

  Msg = (struct RecoveryMessage *) PartitionData;
  if (Msg->Reserved[3] == 'y') {
    Ret = TRUE;
  } else if (Msg->Reserved[5] == 'y') {
    Ret = TRUE;
  }

  FreePool (PartitionData);
  PartitionData = NULL;
  Msg = NULL;

  if (Ret) {
    DEBUG ((EFI_D_VERBOSE, "Slot %s is bootable\n", CurrentSlot.Suffix));
    return TRUE;
  }
#else
  BootPartition = GetBootPartitionEntry (&CurrentSlot);
  if (BootPartition == NULL) {
    DEBUG ((EFI_D_ERROR, "IsCurrentSlotBootable: No boot partition "
                         "entry for slot %s\n",
            CurrentSlot.Suffix));
    return FALSE;
  }
  DEBUG ((EFI_D_VERBOSE, "Slot suffix %s Part Attr 0x%lx\n", CurrentSlot.Suffix,
          BootPartition->PartEntry.Attributes));

  if (!(BootPartition->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL) &&
      BootPartition->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL) {
    DEBUG ((EFI_D_VERBOSE, "Slot %s is bootable\n", CurrentSlot.Suffix));
    return TRUE;
  }
#endif

  DEBUG ((EFI_D_VERBOSE, "Slot %s is unbootable \n", CurrentSlot.Suffix));
  return FALSE;
}

BOOLEAN
IsSuffixEmpty (Slot *CheckSlot)
{
  if (CheckSlot == NULL) {
    return TRUE;
  }

  if (StrLen (CheckSlot->Suffix) == 0) {
    return TRUE;
  }
  return FALSE;
}

BOOLEAN IsSlotsUbootable (VOID)
{
  Slot Slots[] = {{L"_a"}, {L"_b"}};
  struct PartitionEntry *BootEntry = NULL;
  UINT32 Count = 0;
  UINT32 UnbootableCount = 0;
  BOOLEAN IsMultiSlot = PartitionHasMultiSlot ((CONST CHAR16 *)L"boot");

  if (IsMultiSlot == FALSE) {
    return FALSE;
  }

  for (Count = 0; Count < ARRAY_SIZE (Slots); Count++) {
    BootEntry = GetBootPartitionEntry (&Slots[Count]);
    if (BootEntry == NULL) {
      DEBUG ((EFI_D_ERROR, "CheckBootableSlot: No boot partition "
                           "entry for slot %s\n", Slots[Count].Suffix));
      return FALSE;
    }
    if (BootEntry->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL) {
      UnbootableCount += 1;
    }
  }

  if (UnbootableCount < ARRAY_SIZE (Slots)) {
    return FALSE;
  }
  return TRUE;
}

STATIC EFI_STATUS
GetAtomicABActiveSlot (Slot *ActiveSlot)
{
  EFI_STATUS Status = EFI_SUCCESS;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];
  UINT32 UfsBootLun = 0;
  Slot Slots[] = {{L"_a"}, {L"_b"}};

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);
  if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
    GUARD (UfsGetSetBootLun (&UfsBootLun, TRUE));
    if (UfsBootLun == 0x1) {
      GUARD (StrnCpyS (ActiveSlot->Suffix, ARRAY_SIZE (ActiveSlot->Suffix),
                       Slots[0].Suffix,
                       StrLen (Slots[0].Suffix)));
      DEBUG ((EFI_D_INFO, "GetACtiveSlot: ufs device boot lun is %x, "
                          " select active slot %s\n",
                          UfsBootLun, ActiveSlot->Suffix));
    } else if (UfsBootLun == 0x2) {
      GUARD (StrnCpyS (ActiveSlot->Suffix, ARRAY_SIZE (ActiveSlot->Suffix),
                       Slots[1].Suffix,
                       StrLen (Slots[1].Suffix)));
      DEBUG ((EFI_D_INFO, "GetACtiveSlot: ufs device boot lun is %x, "
                          " select active slot %s\n",
                          UfsBootLun, ActiveSlot->Suffix));
    } else {
      DEBUG ((EFI_D_ERROR, "Boot lun: %x invalid\n", UfsBootLun));
      return EFI_DEVICE_ERROR;
    }
    return EFI_SUCCESS;
  }

  else {
    return EFI_UNSUPPORTED;
  }
}

#if ENABLE_LV_ATOMIC_AB
STATIC BOOLEAN
AtomicABEnabled (VOID)
{
  return TRUE;
}
#else
STATIC BOOLEAN
AtomicABEnabled (VOID)
{
  return FALSE;
}
#endif

STATIC EFI_STATUS
GetActiveSlot (Slot *ActiveSlot)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Slot Slots[] = {{L"_a"}, {L"_b"}};
  UINT64 Priority = 0;

#ifdef AUTO_VIRT_ABL
  UINTN DataSize = 0;
  CHAR16 TempActiveSlot[] = L"_x";

  DataSize = sizeof (TempActiveSlot);
  Status = gRT->GetVariable ((CHAR16 *)L"ActiveSlot", &gQcomTokenSpaceGuid,
                          NULL, &DataSize, TempActiveSlot);
  GUARD (StrnCpyS (ActiveSlot->Suffix, ARRAY_SIZE (ActiveSlot->Suffix),
                  TempActiveSlot, StrLen (TempActiveSlot)));

  return Status;
#endif

  if (ActiveSlot == NULL) {
    DEBUG ((EFI_D_ERROR, "GetActiveSlot: bad parameter\n"));
    return EFI_INVALID_PARAMETER;
  }

  for (UINTN SlotIndex = 0; SlotIndex < ARRAY_SIZE (Slots); SlotIndex++) {
    struct PartitionEntry *BootPartition =
        GetBootPartitionEntry (&Slots[SlotIndex]);
    UINT64 BootPriority = 0;
    if (BootPartition == NULL) {
      DEBUG ((EFI_D_ERROR, "GetActiveSlot: No boot partition "
                           "entry for slot %s\n",
              Slots[SlotIndex].Suffix));
      return EFI_NOT_FOUND;
    }

    BootPriority =
        (BootPartition->PartEntry.Attributes & PART_ATT_PRIORITY_VAL) >>
        PART_ATT_PRIORITY_BIT;

    if ((BootPartition->PartEntry.Attributes & PART_ATT_ACTIVE_VAL) &&
        (BootPriority > Priority)) {
      GUARD (StrnCpyS (ActiveSlot->Suffix, ARRAY_SIZE (ActiveSlot->Suffix),
                       Slots[SlotIndex].Suffix,
                       StrLen (Slots[SlotIndex].Suffix)));
      Priority = BootPriority;
    }
  }

  DEBUG ((EFI_D_VERBOSE, "GetActiveSlot: found active slot %s, priority %d\n",
          ActiveSlot->Suffix, Priority));

  if (AtomicABEnabled ()) {
    return GetAtomicABActiveSlot (ActiveSlot);
  }

  if (IsSuffixEmpty (ActiveSlot) == TRUE) {
    /* Check for first boot and set default slot */
    /* For First boot all A/B attributes for the slot would be 0 */
    UINT64 BootPriority = 0;
    UINT64 RetryCount = 0;
    struct PartitionEntry *SlotA = GetBootPartitionEntry (&Slots[0]);
    if (SlotA == NULL) {
      DEBUG ((EFI_D_ERROR, "GetActiveSlot: First Boot: No boot partition "
                           "entry for slot %s\n",
              Slots[0].Suffix));
      return EFI_NOT_FOUND;
    }

    BootPriority = (SlotA->PartEntry.Attributes & PART_ATT_PRIORITY_VAL) >>
                   PART_ATT_PRIORITY_BIT;
    RetryCount = (SlotA->PartEntry.Attributes & PART_ATT_MAX_RETRY_COUNT_VAL) >>
                 PART_ATT_MAX_RETRY_CNT_BIT;

    if ((SlotA->PartEntry.Attributes & PART_ATT_ACTIVE_VAL) == 0 &&
        (SlotA->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL) == 0 &&
        (SlotA->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL) == 0 &&
        BootPriority == 0) {

      DEBUG ((EFI_D_INFO, "GetActiveSlot: First boot: set "
                          "default slot _a\n"));
      SlotA->PartEntry.Attributes &=
          (~PART_ATT_SUCCESSFUL_VAL & ~PART_ATT_UNBOOTABLE_VAL);
      SlotA->PartEntry.Attributes |=
          (PART_ATT_PRIORITY_VAL | PART_ATT_ACTIVE_VAL |
           PART_ATT_MAX_RETRY_COUNT_VAL);

      GUARD (StrnCpyS (ActiveSlot->Suffix, ARRAY_SIZE (ActiveSlot->Suffix),
                       Slots[0].Suffix, StrLen (Slots[0].Suffix)));
      UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
      FirstBoot = TRUE;
      return EFI_SUCCESS;
    }

    DEBUG ((EFI_D_ERROR, "GetActiveSlot: No active slot found\n"));
    DEBUG ((EFI_D_ERROR, "GetActiveSlot: Slot attr: Priority %ld, Retry "
                         "%ld, Active %ld, Success %ld, unboot %ld\n",
            BootPriority, RetryCount,
            (SlotA->PartEntry.Attributes & PART_ATT_ACTIVE_VAL) >>
                PART_ATT_ACTIVE_BIT,
            (SlotA->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL),
            (SlotA->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL)));

    return EFI_NOT_FOUND;
  }

  return EFI_SUCCESS;
}

EFI_STATUS
SetActiveSlot (Slot *NewSlot, BOOLEAN ResetSuccessBit)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Slot CurrentSlot = {{0}};
  Slot *AlternateSlot = NULL;
  Slot Slots[] = {{L"_a"}, {L"_b"}};
  BOOLEAN UfsGet = TRUE;
  BOOLEAN UfsSet = FALSE;
  UINT32 UfsBootLun = 0;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];
  struct PartitionEntry *BootEntry = NULL;

  if (NewSlot == NULL) {
    DEBUG ((EFI_D_ERROR, "SetActiveSlot: input parameter invalid\n"));
    return EFI_INVALID_PARAMETER;
  }

  GUARD (GetActiveSlot (&CurrentSlot));

  if (StrnCmp (NewSlot->Suffix, Slots[0].Suffix, StrLen (Slots[0].Suffix)) ==
      0) {
    AlternateSlot = &Slots[1];
  } else {
    AlternateSlot = &Slots[0];
  }

  BootEntry = GetBootPartitionEntry (NewSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "SetActiveSlot: No boot partition entry for slot %s\n",
            NewSlot->Suffix));
    return EFI_NOT_FOUND;
  }

  BootEntry->PartEntry.Attributes |=
      (PART_ATT_PRIORITY_VAL | PART_ATT_ACTIVE_VAL |
       PART_ATT_MAX_RETRY_COUNT_VAL);

  BootEntry->PartEntry.Attributes &= (~PART_ATT_UNBOOTABLE_VAL);

  if (ResetSuccessBit &&
      (BootEntry->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL)) {
    BootEntry->PartEntry.Attributes &= (~PART_ATT_SUCCESSFUL_VAL);
  }

  /* Reduce the priority and clear the active flag for alternate slot*/
  BootEntry = GetBootPartitionEntry (AlternateSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "SetActiveSlot: No boot partition entry for slot %s\n",
            AlternateSlot->Suffix));
    return EFI_NOT_FOUND;
  }

  BootEntry->PartEntry.Attributes &=
      (~PART_ATT_PRIORITY_VAL & ~PART_ATT_ACTIVE_VAL);
  BootEntry->PartEntry.Attributes |=
      (((UINT64)MAX_PRIORITY - 1) << PART_ATT_PRIORITY_BIT);

  UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
  if (StrnCmp (CurrentSlot.Suffix, NewSlot->Suffix,
               StrLen (CurrentSlot.Suffix)) == 0) {
    DEBUG ((EFI_D_INFO, "SetActiveSlot: %s already active slot\n",
            NewSlot->Suffix));

    /* Check if BootLun is matching with Slot */
    GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);
    if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
      UfsGetSetBootLun (&UfsBootLun, UfsGet);
      if (UfsBootLun == 0x1 &&
          !StrnCmp (CurrentSlot.Suffix, (CONST CHAR16 *)L"_b",
          StrLen ((CONST CHAR16 *)L"_b"))) {
        DEBUG ((EFI_D_INFO, "Boot lun mismatch switch from 1 to 2\n"));
        DEBUG ((EFI_D_INFO, "Reboot Required\n"));
        UfsBootLun = 0x2;
        UfsGetSetBootLun (&UfsBootLun, UfsSet);
      } else if (UfsBootLun == 0x2 &&
               !StrnCmp (CurrentSlot.Suffix, (CONST CHAR16 *)L"_a",
               StrLen ((CONST CHAR16 *)L"_a"))) {
        DEBUG ((EFI_D_INFO, "Boot lun mismatch switch from 2 to 1\n"));
        DEBUG ((EFI_D_INFO, "Reboot Required\n"));
        UfsBootLun = 0x1;
        UfsGetSetBootLun (&UfsBootLun, UfsSet);
      }
    }
  } else {
    DEBUG ((EFI_D_INFO, "Alternate slot %s, New slot %s\n",
            AlternateSlot->Suffix, NewSlot->Suffix));
    SwitchPtnSlots (NewSlot->Suffix);
    MarkPtnActive (NewSlot->Suffix);
  }
  return EFI_SUCCESS;
}

EFI_STATUS HandleActiveSlotUnbootable (BOOLEAN ForceBootAlternateSlot)
{
  EFI_STATUS Status = EFI_SUCCESS;
  struct PartitionEntry *BootEntry = NULL;
  Slot ActiveSlot = {{0}};
  Slot *AlternateSlot = NULL;
  Slot Slots[] = {{L"_a"}, {L"_b"}};
  UINT64 Unbootable = 0;
  UINT64 BootSuccess = 0;

  /* Mark current Slot as unbootable */
  GUARD (GetActiveSlot (&ActiveSlot));
  BootEntry = GetBootPartitionEntry (&ActiveSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "HandleActiveSlotUnbootable: No boot "
                         "partition entry for slot %s\n",
            ActiveSlot.Suffix));
    return EFI_NOT_FOUND;
  }

  if (FirstBoot && !TargetBuildVariantUser ()) {
    DEBUG ((EFI_D_VERBOSE, "FirstBoot, skipping slot Unbootable\n"));
    FirstBoot = FALSE;
  } else {
    BootEntry->PartEntry.Attributes |=
        (PART_ATT_UNBOOTABLE_VAL) & (~PART_ATT_SUCCESSFUL_VAL);
    UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
  }

  if (StrnCmp (ActiveSlot.Suffix, Slots[0].Suffix, StrLen (Slots[0].Suffix)) ==
      0) {
    AlternateSlot = &Slots[1];
  } else {
    AlternateSlot = &Slots[0];
  }

  /* Validate Aternate Slot is bootable */
  BootEntry = GetBootPartitionEntry (AlternateSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "HandleActiveSlotUnbootable: No boot "
                         "partition entry for slot %s\n",
            AlternateSlot->Suffix));
    return EFI_NOT_FOUND;
  }

  Unbootable = (BootEntry->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL) >>
               PART_ATT_UNBOOTABLE_BIT;
  BootSuccess = (BootEntry->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL) >>
                PART_ATT_SUCCESS_BIT;

  if ((Unbootable == 0 &&
       BootSuccess == 1) ||
       ForceBootAlternateSlot) {
    DEBUG (
        (EFI_D_INFO, "Alternate Slot %s is bootable\n", AlternateSlot->Suffix));
    GUARD (SetActiveSlot (AlternateSlot, FALSE));

    DEBUG ((EFI_D_INFO, "HandleActiveSlotUnbootable: Rebooting\n"));
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);

    // Shouldn't get here
    DEBUG ((EFI_D_ERROR, "HandleActiveSlotUnbootable: "
                         "gRT->Resetystem didn't work\n"));
    return EFI_LOAD_ERROR;
  }

  return EFI_LOAD_ERROR;
}

EFI_STATUS ClearUnbootable (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Slot ActiveSlot = {{0}};
  struct PartitionEntry *BootEntry = NULL;

  Status = GetActiveSlot (&ActiveSlot);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "ClearUnbootable: GetActiveSlot failed.\n"));
    return Status;
  }
  BootEntry = GetBootPartitionEntry (&ActiveSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR,
            "ClearUnbootable: No boot partition entry for slot %s\n",
            ActiveSlot.Suffix));
    return EFI_NOT_FOUND;
  }
  BootEntry->PartEntry.Attributes &= ~PART_ATT_UNBOOTABLE_VAL;
  UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
  return EFI_SUCCESS;
}

EFI_STATUS
MarkCurrentSlotSuccessful (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  Slot CurrentSlot = {{0}};
  struct PartitionEntry *BootEntry = NULL;
  UINT64 OldAttr;
  UINT64 NewAttr;

  Status = GetActiveSlot (&CurrentSlot);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR,
            "MarkCurrentSlotSuccessful: GetActiveSlot failed: %r\n",
            Status));
    return Status;
  }

  BootEntry = GetBootPartitionEntry (&CurrentSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR,
            "MarkCurrentSlotSuccessful: No boot partition entry for slot %s\n",
            CurrentSlot.Suffix));
    return EFI_NOT_FOUND;
  }

  OldAttr = BootEntry->PartEntry.Attributes;
  if ((OldAttr & PART_ATT_SUCCESSFUL_VAL) == 0ULL) {
    DEBUG ((EFI_D_WARN,
            "MarkCurrentSlotSuccessful: Slot %s is pending OTA verification (Successful=0, attr=0x%lx); preserving state for Virtual A/B\n",
            CurrentSlot.Suffix, OldAttr));
    return EFI_SUCCESS;
  }

  NewAttr = (OldAttr & ~PART_ATT_UNBOOTABLE_VAL) |
            PART_ATT_SUCCESSFUL_VAL |
            PART_ATT_MAX_RETRY_COUNT_VAL;

  if (NewAttr != OldAttr) {
    BootEntry->PartEntry.Attributes = NewAttr;
    UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
    DEBUG ((EFI_D_WARN,
            "MarkCurrentSlotSuccessful: Slot %s attr 0x%lx -> 0x%lx\n",
            CurrentSlot.Suffix, OldAttr, NewAttr));
  } else {
    DEBUG ((EFI_D_INFO,
            "MarkCurrentSlotSuccessful: Slot %s already marked successful (0x%lx)\n",
            CurrentSlot.Suffix, OldAttr));
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS
ValidateSlotGuids (Slot *BootableSlot)
{
  EFI_STATUS Status = EFI_SUCCESS;
  struct PartitionEntry *BootEntry = NULL;
  CHAR16 PartitionName[] = L"abl_x";
  CONST struct PartitionEntry *PartEntry = NULL;
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];
  UINT32 UfsBootLun = 0;

  BootEntry = GetBootPartitionEntry (BootableSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "ValidateSlotGuids: No boot partition "
                         "entry for slot %s\n",
            BootableSlot->Suffix));
    return EFI_NOT_FOUND;
  }

  PartitionName[StrLen (PartitionName) - 1] =
      BootableSlot->Suffix[StrLen (BootableSlot->Suffix) - 1];
  PartEntry = GetPartitionEntry (PartitionName);
  if (PartEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "ValidateSlotGuids: No partition entry for %s\n",
            PartitionName));
    return EFI_NOT_FOUND;
  }

  if (CompareMem (&BootEntry->PartEntry.PartitionTypeGUID,
                  &PartEntry->PartEntry.PartitionTypeGUID,
                  sizeof (EFI_GUID)) == 0) {
    DEBUG ((EFI_D_ERROR, "ValidateSlotGuids: BootableSlot %s does "
                         "not have valid guids\n",
            BootableSlot->Suffix));
    DEBUG ((EFI_D_INFO, "Boot GUID %g\n",
            &BootEntry->PartEntry.PartitionTypeGUID));
    DEBUG ((EFI_D_INFO, "%s GUID %g\n",
            PartitionName, &PartEntry->PartEntry.PartitionTypeGUID));
    return EFI_DEVICE_ERROR;
  }

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);
  if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
    GUARD (UfsGetSetBootLun (&UfsBootLun, TRUE));
    if (UfsBootLun == 0x1 &&
        !StrCmp (BootableSlot->Suffix, (CONST CHAR16 *)L"_a")) {
    } else if (UfsBootLun == 0x2 &&
               !StrCmp (BootableSlot->Suffix, (CONST CHAR16 *)L"_b")) {
    } else {
      DEBUG ((EFI_D_ERROR, "Boot lun: %x and BootableSlot: %s "
                           "do not match\n",
              UfsBootLun, BootableSlot->Suffix));
      return EFI_DEVICE_ERROR;
    }
  } else if (!AsciiStrnCmp (BootDeviceType, "EMMC", AsciiStrLen ("EMMC")) ||
           !AsciiStrnCmp (BootDeviceType, "NVME", AsciiStrLen ("NVME"))) {
  } else {
    DEBUG ((EFI_D_ERROR, "Unsupported Device Type\n"));
    return EFI_DEVICE_ERROR;
  }

  DEBUG ((EFI_D_INFO, "Booting from slot (%s)\n", BootableSlot->Suffix));
  return EFI_SUCCESS;
}

EFI_STATUS
FindBootableSlot (Slot *BootableSlot)
{
  EFI_STATUS Status = EFI_SUCCESS;
  struct PartitionEntry *BootEntry = NULL;
  UINT64 Unbootable = 0;
  UINT64 BootSuccess = 0;
  UINT64 RetryCount = 0;

  if (BootableSlot == NULL) {
    DEBUG ((EFI_D_ERROR, "FindBootableSlot: input parameter invalid\n"));
    return EFI_INVALID_PARAMETER;
  }

  GUARD (GetActiveSlot (BootableSlot));

#ifdef AUTO_VIRT_ABL
  return Status;
#endif
  /* Validate Active Slot is bootable */
  BootEntry = GetBootPartitionEntry (BootableSlot);
  if (BootEntry == NULL) {
    DEBUG ((EFI_D_ERROR, "FindBootableSlot: No boot partition entry "
                         "for slot %s\n",
            BootableSlot->Suffix));
    return EFI_NOT_FOUND;
  }

  Unbootable = (BootEntry->PartEntry.Attributes & PART_ATT_UNBOOTABLE_VAL) >>
               PART_ATT_UNBOOTABLE_BIT;
  BootSuccess = (BootEntry->PartEntry.Attributes & PART_ATT_SUCCESSFUL_VAL) >>
                PART_ATT_SUCCESS_BIT;
  RetryCount =
      (BootEntry->PartEntry.Attributes & PART_ATT_MAX_RETRY_COUNT_VAL) >>
      PART_ATT_MAX_RETRY_CNT_BIT;

  if (Unbootable == 0 && BootSuccess == 1) {
    DEBUG (
        (EFI_D_VERBOSE, "Active Slot %s is bootable\n", BootableSlot->Suffix));
  } else if (Unbootable == 0 && BootSuccess == 0 && RetryCount > 0) {
    if ((!IsABRetryCountDisabled () &&
        !IsBootDevImage ()) &&
      IsABRetryCountUpdateRequired ()) {
      RetryCount--;
      BootEntry->PartEntry.Attributes &= ~PART_ATT_MAX_RETRY_COUNT_VAL;
      BootEntry->PartEntry.Attributes |= RetryCount
                                         << PART_ATT_MAX_RETRY_CNT_BIT;
      UpdatePartitionAttributes (PARTITION_ATTRIBUTES);
      DEBUG ((EFI_D_INFO, "Active Slot %s is bootable, retry count %ld\n",
              BootableSlot->Suffix, RetryCount));
    } else {
      DEBUG ((EFI_D_INFO, "A/B retry count NOT decremented\n"));
    }
  } else {
    DEBUG ((EFI_D_INFO, "Slot %s is unbootable, trying alternate slot\n",
            BootableSlot->Suffix));
    GUARD_OUT (HandleActiveSlotUnbootable (FALSE));
  }

  /* Validate slot suffix and partition guids */
  if ((Status == EFI_SUCCESS) &&
      (NAND != CheckRootDeviceType ())) {
    GUARD_OUT (ValidateSlotGuids (BootableSlot));
  }
  MarkPtnActive (BootableSlot->Suffix);
out:
  if (Status != EFI_SUCCESS) {
    /* clear bootable slot */
    BootableSlot->Suffix[0] = '\0';
  }
  return Status;
}

/* This functions should be called only if header revision > 0 */
STATIC EFI_STATUS GetRecoveryDtboInfo (BootInfo *Info,
                                       BootParamlist *BootParamlistPtr,
                                       UINT64 *DtboImageSize)
{
  UINT32 HeaderVersion = 0;
  UINT64 RecoveryDtboOffset = 0;
  UINT32 RecoveryDtboSize = 0;
  UINT32 ImageHeaderSize = 0;
  struct boot_img_hdr_v1 *BootImgHdrV1Addr;

  if (Info == NULL ||
    BootParamlistPtr == NULL ||
    DtboImageSize == NULL) {
    DEBUG ((EFI_D_ERROR, "Invalid input parameters\n"));
    return EFI_INVALID_PARAMETER;
  }

  HeaderVersion = Info->HeaderVersion;

  /* Finds out the location of recovery dtbo size and offset */
  BootImgHdrV1Addr = (struct boot_img_hdr_v1 *)
                     ((UINT64) BootParamlistPtr->ImageBuffer +
                     BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET);

  if (HeaderVersion == BOOT_HEADER_VERSION_ONE) {
    ImageHeaderSize = BootImgHdrV1Addr->header_size;

    if ((ImageHeaderSize != (sizeof (struct boot_img_hdr_v1) +
         BOOT_IMAGE_HEADER_V1_RECOVERY_DTBO_SIZE_OFFSET)) ||
         ImageHeaderSize > BootParamlistPtr->PageSize) {
      DEBUG ((EFI_D_ERROR,
             "Invalid boot image header: %d\n", ImageHeaderSize));
      return EFI_BAD_BUFFER_SIZE;
    }
  }

  RecoveryDtboOffset = BootImgHdrV1Addr->recovery_dtbo_offset;
  RecoveryDtboSize = ROUND_TO_PAGE (BootImgHdrV1Addr->recovery_dtbo_size,
                     BootParamlistPtr->PageSize - 1);

  if (CHECK_ADD64 (RecoveryDtboOffset, RecoveryDtboSize)) {
    DEBUG ((EFI_D_ERROR, "Integer Overflow: RecoveryDtboOffset=%u "
           "RecoveryDtboSize=%u\n", RecoveryDtboOffset, RecoveryDtboSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  if (RecoveryDtboOffset + RecoveryDtboSize >
      BootParamlistPtr->ImageSize) {
    DEBUG ((EFI_D_ERROR, "Invalid recovery dtbo: RecoveryDtboOffset=%u,"
            " RecoveryDtboSize=%u, ImageSize=%u\n",
            RecoveryDtboOffset, RecoveryDtboSize,
            BootParamlistPtr->ImageSize));
    return EFI_BAD_BUFFER_SIZE;
  }

  BootParamlistPtr->DtboImgBuffer = (VOID *)
                   ((UINT64) BootParamlistPtr->ImageBuffer +
                    RecoveryDtboOffset);

  *DtboImageSize = RecoveryDtboSize;

  DEBUG ((EFI_D_VERBOSE, "Image Header Version: 0x%x\n", HeaderVersion));
  DEBUG ((EFI_D_VERBOSE, "Recovery Dtbo Offset: 0x%x\n",
          RecoveryDtboOffset));
  DEBUG ((EFI_D_VERBOSE, "Recovery Dtbo Size: 0x%x\n", *DtboImageSize));

  return EFI_SUCCESS;
}

/*Function to provide Dtbo Present info
 *return: TRUE or FALSE.
 */
BOOLEAN
LoadAndValidateDtboImg (BootInfo *Info,
                         BootParamlist *BootParamlistPtr)
{
  UINT64 DtboImgSize = 0;
  EFI_STATUS Status = EFI_SUCCESS;
  struct DtboTableHdr *DtboTableHdr = NULL;

  if ((!Info->MultiSlotBoot ||
      IsDynamicPartitionSupport ()) &&
      Info->BootIntoRecovery &&
      Info->HeaderVersion > BOOT_HEADER_VERSION_ZERO &&
      Info->HeaderVersion < BOOT_HEADER_VERSION_THREE) {
    Status = GetRecoveryDtboInfo (Info, BootParamlistPtr, &DtboImgSize);
  } else {
    Status = GetImage (Info, &BootParamlistPtr->DtboImgBuffer,
                       (UINTN *)&DtboImgSize, "dtbo");
  }

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "BootLinux: failed to get dtbo image\n"));
    return FALSE;
  }

  if (!BootParamlistPtr->DtboImgBuffer) {
    DEBUG ((EFI_D_ERROR, "DtboImgBuffer is NULL"));
    return FALSE;
  }

  DtboTableHdr = BootParamlistPtr->DtboImgBuffer;
  if (fdt32_to_cpu (DtboTableHdr->Magic) != DTBO_TABLE_MAGIC) {
    DEBUG ((EFI_D_ERROR, "Dtbo hdr magic mismatch %x, with %x\n",
            DtboTableHdr->Magic, DTBO_TABLE_MAGIC));
    return FALSE;
  }

  if (DtboImgSize > DTBO_MAX_SIZE_ALLOWED) {
    DEBUG ((EFI_D_ERROR, "Dtbo Size too big %x, Allowed size %x\n", DtboImgSize,
            DTBO_MAX_SIZE_ALLOWED));
    return FALSE;
  }

  /*Check for TotalSize of Dtbo image*/
  if ((fdt32_to_cpu (DtboTableHdr->TotalSize) > DTBO_MAX_SIZE_ALLOWED) ||
      (fdt32_to_cpu (DtboTableHdr->TotalSize) == 0)) {
    DEBUG ((EFI_D_ERROR, "Dtbo Table TotalSize got corrupted\n"));
    return FALSE;
  }

  /*Check for HeaderSize of Dtbo image*/
  if (fdt32_to_cpu (DtboTableHdr->HeaderSize) != sizeof (struct DtboTableHdr)) {
    DEBUG ((EFI_D_ERROR, "Dtbo Table HeaderSize got corrupted\n"));
    return FALSE;
  }

  /*Check for DtEntrySize of Dtbo image*/
  if (fdt32_to_cpu (DtboTableHdr->DtEntrySize) !=
      sizeof (struct DtboTableEntry)) {
    DEBUG ((EFI_D_ERROR, "Dtbo Table DtEntrySize got corrupted\n"));
    return FALSE;
  }

  /*Check for DtEntryOffset of Dtbo image*/
  if (fdt32_to_cpu (DtboTableHdr->DtEntryOffset) > DTBO_MAX_SIZE_ALLOWED) {
    DEBUG ((EFI_D_ERROR, "Dtbo Table DtEntryOffset got corrupted\n"));
    return FALSE;
  }

  if ((UINT64)fdt32_to_cpu (DtboTableHdr->DtEntryCount) *
          fdt32_to_cpu (DtboTableHdr->DtEntrySize) > DtboImgSize) {
      DEBUG ((EFI_D_ERROR,
              "DTB header is corrupted, DtEntryCount %x, DtEntrySize %x,"
              " DtboImgSize %x\n", fdt32_to_cpu (DtboTableHdr->DtEntryCount),
              fdt32_to_cpu (DtboTableHdr->DtEntrySize), DtboImgSize));
      return FALSE;
  }

  if (fdt32_to_cpu (DtboTableHdr->DtEntryOffset) +
          (UINT64)fdt32_to_cpu (DtboTableHdr->DtEntryCount) *
          fdt32_to_cpu (DtboTableHdr->DtEntrySize) > DtboImgSize) {
      DEBUG ((EFI_D_ERROR,
              "DTB header is corrupted, DtEntryOffset %x, DtEntryCount %x,"
              "DtEntrySize %x, DtboImgSize %x\n",
              fdt32_to_cpu (DtboTableHdr->DtEntryOffset),
              fdt32_to_cpu (DtboTableHdr->DtEntryCount),
              fdt32_to_cpu (DtboTableHdr->DtEntrySize), DtboImgSize));
      return FALSE;
  }

  return TRUE;
}
