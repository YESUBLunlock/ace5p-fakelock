/* Copyright (c) 2015-2018, 2020, The Linux Foundation. All rights reserved.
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
 * Copyright (c) 2022-2024 Qualcomm Innovation Center, Inc. All rights reserved.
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

#include "LinuxLoaderLib.h"
#include "AutoGen.h"
#include <Guid/FileInfo.h>
#include <Guid/FileSystemInfo.h>
#include <Library/ArmLib.h>
#include <Library/BootLinux.h>
#include <Library/MemoryMapHelperLib.h>
#include <FastbootLib/FastbootCmds.h>

/* Volume Label size 11 chars, round off to 16 */
#define VOLUME_LABEL_SIZE 16

/* List of all the filters that need device path protocol in the handle to
 * filter */
#define FILTERS_NEEDING_DEVICEPATH                                             \
  (BLK_IO_SEL_PARTITIONED_MBR | BLK_IO_SEL_PARTITIONED_GPT |                   \
   BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID | BLK_IO_SEL_SELECT_ROOT_DEVICE_ONLY | \
   BLK_IO_SEL_MATCH_ROOT_DEVICE)

/* FileInfo-size = SIZE_OF_EFI_FILE_INFO + sizeof(name of directory entry)
   Since we don't know the sizeof(name of directory entry),
   we can set FileInfo-size = SIZE_OF_EFI_FILE_INFO + 256*/
#define FILE_INFO_SIZE (SIZE_OF_EFI_FILE_INFO + 256)

STATIC UINT32 TimerFreq, FactormS;
STATIC MemCardType RootDeviceType = UNKNOWN;

/* Returns 0 if the volume label matches otherwise non zero */
STATIC UINTN
CompareVolumeLabel (IN EFI_SIMPLE_FILE_SYSTEM_PROTOCOL*   Fs,
                    IN CHAR8*                             ReqVolumeName)
{
  INT32 CmpResult;
  UINT32 j;
  UINT16 VolumeLabel[VOLUME_LABEL_SIZE];
  EFI_FILE_PROTOCOL  *FsVolume = NULL;
  EFI_STATUS         Status;
  UINTN                               Size;
  EFI_FILE_SYSTEM_INFO                *FsInfo;

  // Get information about the volume
  Status = Fs->OpenVolume (Fs, &FsVolume);

  if (Status != EFI_SUCCESS) {
    return 1;
  }

  /* Get the Volume name */
  Size = 0;
  FsInfo = NULL;
  Status = FsVolume->GetInfo (FsVolume, &gEfiFileSystemInfoGuid, &Size, FsInfo);
  if (Status == EFI_BUFFER_TOO_SMALL) {
    FsInfo = AllocateZeroPool (Size);
    Status = FsVolume->GetInfo (FsVolume,
                                &gEfiFileSystemInfoGuid, &Size, FsInfo);
    if (Status != EFI_SUCCESS) {
      FreePool (FsInfo);
      return 1;
    }
  }

  if (FsInfo == NULL) {
    return 1;
  }

  /* Convert the passed in Volume name to Wide char and upper case */
  for (j = 0; (j < VOLUME_LABEL_SIZE - 1) && ReqVolumeName[j]; ++j) {
    VolumeLabel[j] = ReqVolumeName[j];

    if ((VolumeLabel[j] >= 'a') &&
        (VolumeLabel[j] <= 'z')) {
      VolumeLabel[j] -= ('a' - 'A');
    }
  }

  /* Null termination */
  VolumeLabel[j] = 0;

  /* Change any lower chars in volume name to upper
   * (ideally this is not needed) */
  for (j = 0; (j < VOLUME_LABEL_SIZE - 1) && FsInfo->VolumeLabel[j]; ++j) {
    if ((FsInfo->VolumeLabel[j] >= 'a') &&
          (FsInfo->VolumeLabel[j] <= 'z')) {
      FsInfo->VolumeLabel[j] -= ('a' - 'A');
    }
  }

  CmpResult = StrnCmp (FsInfo->VolumeLabel, VolumeLabel, VOLUME_LABEL_SIZE);

  FreePool (FsInfo);
  FsVolume->Close (FsVolume);

  return CmpResult;
}

/**
  Returns a list of BlkIo handles based on required criteria
SelectionAttrib : Bitmask representing the conditions that need
to be met for the handles returned. Based on the
selections filter members should have valid values.
FilterData      : Instance of Partition Select Filter structure that
needs extended data for certain type flags. For example
Partition type and/or Volume name can be specified.
HandleInfoPtr   : Pointer to array of HandleInfo structures in which the
output is returned.
MaxBlkIopCnt    : On input, max number of handle structures the buffer can hold,
On output, the number of handle structures returned.

@retval EFI_SUCCESS if the operation was successful
*/
EFI_STATUS
EFIAPI
GetBlkIOHandles (IN UINT32 SelectionAttrib,
                 IN PartiSelectFilter *FilterData,
                 OUT HandleInfo *HandleInfoPtr,
                 IN OUT UINT32* MaxBlkIopCnt)
{
  EFI_BLOCK_IO_PROTOCOL *BlkIo;
  EFI_HANDLE *BlkIoHandles;
  UINTN BlkIoHandleCount;
  UINTN i;
  UINTN DevicePathDepth;
  HARDDRIVE_DEVICE_PATH *Partition, *PartitionOut;
  EFI_STATUS Status;
  EFI_DEVICE_PATH_PROTOCOL *DevPathInst;
  EFI_DEVICE_PATH_PROTOCOL *TempDevicePath;
  VENDOR_DEVICE_PATH *RootDevicePath;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL     *Fs;
  UINT32 BlkIoCnt = 0;
  EFI_PARTITION_ENTRY *PartEntry;

  if ((MaxBlkIopCnt == NULL) || (HandleInfoPtr == NULL))
    return EFI_INVALID_PARAMETER;

  /* Adjust some defaults first */
  if ((SelectionAttrib & (BLK_IO_SEL_MEDIA_TYPE_REMOVABLE |
                          BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE)) == 0)
    SelectionAttrib |=
        (BLK_IO_SEL_MEDIA_TYPE_REMOVABLE | BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE);

  if (((BLK_IO_SEL_PARTITIONED_GPT | BLK_IO_SEL_PARTITIONED_MBR) &
       SelectionAttrib) == 0)
    SelectionAttrib |=
        (BLK_IO_SEL_PARTITIONED_GPT | BLK_IO_SEL_PARTITIONED_MBR);

  /* If we need Filesystem handle then search based on that its narrower search
   * than BlkIo */
  if (SelectionAttrib & (BLK_IO_SEL_SELECT_MOUNTED_FILESYSTEM |
                         BLK_IO_SEL_SELECT_BY_VOLUME_NAME)) {
    Status =
        gBS->LocateHandleBuffer (ByProtocol, &gEfiSimpleFileSystemProtocolGuid,
                                 NULL, &BlkIoHandleCount, &BlkIoHandles);
  } else {
    Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiBlockIoProtocolGuid,
                                      NULL, &BlkIoHandleCount, &BlkIoHandles);
  }

  if (Status != EFI_SUCCESS) {
    DEBUG (
        (EFI_D_ERROR, "Unable to get Filesystem Handle buffer %r\n", Status));
    return Status;
  }

  /* Loop through to search for the ones we are interested in. */
  for (i = 0; i < BlkIoHandleCount; i++) {

    Status = gBS->HandleProtocol (BlkIoHandles[i], &gEfiBlockIoProtocolGuid,
                                  (VOID **)&BlkIo);
    /* Fv volumes will not support Blk I/O protocol */
    if (Status == EFI_UNSUPPORTED) {
      continue;
    }

    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to get Filesystem Handle %r\n", Status));
      return Status;
    }

    /* Check if the media type criteria (for removable/not) satisfies */
    if (BlkIo->Media->RemovableMedia) {
      if ((SelectionAttrib & BLK_IO_SEL_MEDIA_TYPE_REMOVABLE) == 0)
        continue;
    } else {
      if ((SelectionAttrib & BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE) == 0)
        continue;
    }

    /* Clear the pointer, we can get it if the filter is set */
    PartitionOut = NULL;

    /* Check if partition related criteria satisfies */
    if ((SelectionAttrib & FILTERS_NEEDING_DEVICEPATH) != 0) {
      Status = gBS->HandleProtocol (
          BlkIoHandles[i], &gEfiDevicePathProtocolGuid, (VOID **)&DevPathInst);

      /* If we didn't get the DevicePath Protocol then this handle
       * cannot be used */
      if (EFI_ERROR (Status))
        continue;

      DevicePathDepth = 0;

      /* Get the device path */
      TempDevicePath = DevPathInst;
      RootDevicePath = (VENDOR_DEVICE_PATH *)DevPathInst;
      Partition = (HARDDRIVE_DEVICE_PATH *)TempDevicePath;

      if ((SelectionAttrib & (BLK_IO_SEL_SELECT_ROOT_DEVICE_ONLY |
                              BLK_IO_SEL_MATCH_ROOT_DEVICE)) != 0) {
        if (!FilterData) {
          return EFI_INVALID_PARAMETER;
        }
        /* If this is not the root device that we are looking for, ignore this
         * handle */
        if (RootDevicePath->Header.Type != HARDWARE_DEVICE_PATH ||
            RootDevicePath->Header.SubType != HW_VENDOR_DP ||
            (RootDevicePath->Header.Length[0] |
             (RootDevicePath->Header.Length[1] << 8)) !=
#ifdef AUTO_VIRT_ABL
                (sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64)) ||
#else
                sizeof (VENDOR_DEVICE_PATH) ||
#endif
            ((FilterData->RootDeviceType != NULL) &&
             (CompareGuid (FilterData->RootDeviceType,
                           &RootDevicePath->Guid) == FALSE)))
          continue;
      }

      /* Locate the last Device Path Node */
      while (!IsDevicePathEnd (TempDevicePath)) {
        DevicePathDepth++;
        Partition = (HARDDRIVE_DEVICE_PATH *)TempDevicePath;
        TempDevicePath = NextDevicePathNode (TempDevicePath);
      }

      /* If we need the handle for root device only and if this is representing
       * a sub partition in the root device then ignore this handle */
      if (SelectionAttrib & BLK_IO_SEL_SELECT_ROOT_DEVICE_ONLY)
        if (DevicePathDepth > 1)
          continue;

      /* Check if the last node is Harddrive Device path that contains the
       * Partition information */
#ifndef AUTO_VIRT_ABL
      if (Partition->Header.Type == MEDIA_DEVICE_PATH &&
          Partition->Header.SubType == MEDIA_HARDDRIVE_DP &&
          (Partition->Header.Length[0] | (Partition->Header.Length[1] << 8)) ==
              sizeof (*Partition)) {
#else
      if (Partition->Header.Type == HARDWARE_DEVICE_PATH &&
          Partition->Header.SubType == HW_VENDOR_DP &&
          (Partition->Header.Length[0] | (Partition->Header.Length[1] << 8)) ==
              (sizeof (VENDOR_DEVICE_PATH) + sizeof (UINT64))) {
#endif

        PartitionOut = Partition;

        if ((SelectionAttrib & BLK_IO_SEL_PARTITIONED_GPT) == 0)
          if (Partition->MBRType == PARTITIONED_TYPE_GPT)
            continue;

        if ((SelectionAttrib & BLK_IO_SEL_PARTITIONED_MBR) == 0)
          if (Partition->MBRType == PARTITIONED_TYPE_MBR)
            continue;

        /* PartitionDxe implementation should return partition type also */
        if ((SelectionAttrib & BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID) != 0) {
          GUID *PartiType;
          VOID *Interface;

          if (!FilterData ||
                FilterData->PartitionType == NULL) {
            return EFI_INVALID_PARAMETER;
          }

          Status = gBS->HandleProtocol (BlkIoHandles[i],
                                        FilterData->PartitionType,
                                        (VOID**)&Interface);
          if (EFI_ERROR (Status)) {
              Status = gBS->HandleProtocol (BlkIoHandles[i],
                              &gEfiPartitionTypeGuid,
                              (VOID **)&PartiType);
              if (EFI_ERROR (Status)) {
                continue;
              }

              if (CompareGuid (PartiType, FilterData->PartitionType) == FALSE) {
                continue;
              }
          }
        }
      }
      /* If we wanted a particular partition and didn't get the HDD DP,
         then this handle is probably not the interested ones */
      else if ((SelectionAttrib & BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID) != 0)
          continue;
    }

    /* Check if the Filesystem related criteria satisfies */
    if ((SelectionAttrib & BLK_IO_SEL_SELECT_MOUNTED_FILESYSTEM) != 0) {
      Status = gBS->HandleProtocol (BlkIoHandles[i],
                               &gEfiSimpleFileSystemProtocolGuid, (VOID **)&Fs);
      if (EFI_ERROR (Status)) {
        continue;
      }

      if ((SelectionAttrib & BLK_IO_SEL_SELECT_BY_VOLUME_NAME) != 0) {
        if (!FilterData ||
             FilterData->VolumeName == NULL) {
          return EFI_INVALID_PARAMETER;
        }
        if (CompareVolumeLabel (Fs, FilterData->VolumeName) != 0) {
          continue;
        }
      }
    }

    /* Check if the Partition name related criteria satisfies */
    if ((SelectionAttrib & BLK_IO_SEL_MATCH_PARTITION_LABEL) != 0) {
      Status = gBS->HandleProtocol (BlkIoHandles[i], &gEfiPartitionRecordGuid,
                                    (VOID **)&PartEntry);
      if (Status != EFI_SUCCESS)
        continue;
      if (StrnCmp (PartEntry->PartitionName, FilterData->PartitionLabel,
                   MAX (StrLen (PartEntry->PartitionName),
                        StrLen (FilterData->PartitionLabel))))
        continue;
    }
    /* We came here means, this handle satisfies all the conditions needed,
     * Add it into the list */
    HandleInfoPtr[BlkIoCnt].Handle = BlkIoHandles[i];
    HandleInfoPtr[BlkIoCnt].BlkIo = BlkIo;
    HandleInfoPtr[BlkIoCnt].PartitionInfo = PartitionOut;
    BlkIoCnt++;
    if (BlkIoCnt >= *MaxBlkIopCnt)
      break;
  }

  *MaxBlkIopCnt = BlkIoCnt;

  /* Free the handle buffer */
  if (BlkIoHandles != NULL) {
    FreePool (BlkIoHandles);
    BlkIoHandles = NULL;
  }

  return EFI_SUCCESS;
}

VOID
ToLower (CHAR8 *Str)
{
  UINT32 Index;
  for (Index = 0; Str[Index] != '\0'; Index++) {
    if (Str[Index] >= 'A' && Str[Index] <= 'Z')
      Str[Index] += ('a' - 'A');
  }
}

/* Load image from partition to buffer */
EFI_STATUS
LoadImageFromPartition (VOID *ImageBuffer, UINT32 *ImageSize, CHAR16 *Pname)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo;
  PartiSelectFilter HandleFilter;
  HandleInfo HandleInfoList[1];
  STATIC UINT32 MaxHandles;
  STATIC UINT32 BlkIOAttrib = 0;
  UINT64 LoadImageStartTime = GetTimerCountms ();

  BlkIOAttrib = BLK_IO_SEL_PARTITIONED_MBR;
  BlkIOAttrib |= BLK_IO_SEL_PARTITIONED_GPT;
  BlkIOAttrib |= BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE;
  BlkIOAttrib |= BLK_IO_SEL_MATCH_PARTITION_LABEL;

  HandleFilter.RootDeviceType = NULL;
  HandleFilter.PartitionLabel = Pname;
  HandleFilter.VolumeName = NULL;

  MaxHandles = sizeof (HandleInfoList) / sizeof (*HandleInfoList);

  Status =
      GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);

  if (Status == EFI_SUCCESS) {
    if (MaxHandles == 0)
      return EFI_NO_MEDIA;

    if (MaxHandles != 1) {
      // Unable to deterministically load from single partition
      DEBUG (
          (EFI_D_INFO, "ExecImgFromVolume(): multiple partitions found.\r\n"));
      return EFI_LOAD_ERROR;
    }
  } else {
    DEBUG ((EFI_D_ERROR,
            "%s: GetBlkIOHandles failed: %r\n", __func__, Status));
    return Status;
  }

  BlkIo = HandleInfoList[0].BlkIo;

  Status = BlkIo->ReadBlocks (
      BlkIo, BlkIo->Media->MediaId, 0,
      ROUND_TO_PAGE (*ImageSize, BlkIo->Media->BlockSize - 1), ImageBuffer);

  if (Status == EFI_SUCCESS) {
    DEBUG ((DEBUG_INFO, "Loading Image %s Done : "
          "%lu ms, Image size : %d Bytes\n",
           Pname, GetTimerCountms () - LoadImageStartTime, *ImageSize));
  }

  return Status;
}

UINT64 GetTimerCountms (VOID)
{
  UINT64 TempFreq, StartVal, EndVal;
  UINT64 TimerCount, Ms;

  if (!TimerFreq && !FactormS) {
    TempFreq = GetPerformanceCounterProperties (&StartVal, &EndVal);

    if (StartVal > EndVal) {
      DEBUG ((EFI_D_ERROR, "Error getting counter property\n"));
      return 0;
    }

    TimerFreq = (UINT32) (TempFreq & 0xFFFFFFFFULL);
    FactormS = TimerFreq / 1000;
  }

  TimerCount = GetPerformanceCounter ();
  Ms = TimerCount / FactormS;
  return Ms;
}

EFI_STATUS
ReadWriteDeviceInfo (vb_device_state_op_t Mode, void *DevInfo, UINT32 Sz)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  QCOM_VERIFIEDBOOT_PROTOCOL *VbIntf;

  Status = gBS->LocateProtocol (&gEfiQcomVerifiedBootProtocolGuid, NULL,
                                (VOID **)&VbIntf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to locate VB protocol: %r\n", Status));
    return Status;
  }

  Status = VbIntf->VBRwDeviceState (VbIntf, Mode, DevInfo, Sz);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "VBRwDevice failed with: %r\n", Status));
    return Status;
  }

  return Status;
}

EFI_STATUS
GetNandMiscPartiGuid (EFI_GUID *Ptype)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  EFI_NAND_PARTI_GUID_PROTOCOL *NandPartiGuid;

  Status = gBS->LocateProtocol (&gEfiNandPartiGuidProtocolGuid, NULL,
                                (VOID **)&NandPartiGuid);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to locate NandPartiGuid protocol: %r\n",
                                Status));
    return Status;
  }

  Status = NandPartiGuid->GenGuid (NandPartiGuid, (CONST CHAR16 *)L"misc",
                                StrLen ((CONST CHAR16 *)L"misc"), Ptype);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "NandPartiGuid GenGuid failed with: %r\n", Status));
    return Status;
  }

  return Status;
}

VOID StoreRootDeviceType (VOID)
{
    if (RootDeviceType == UNKNOWN) {
        RootDeviceType = CheckRootDeviceType ();
    }
}

EFI_STATUS
WriteBlockToPartitionNoFlush (EFI_BLOCK_IO_PROTOCOL *BlockIo,
                   IN EFI_HANDLE *Handle,
                   IN UINT64 Offset,
                   IN UINT64 Size,
                   IN VOID *Image)
{
  EFI_STATUS Status = EFI_SUCCESS;
  CHAR8 *ImageBuffer = NULL;
  UINT32 DivMsgBufSize;
  UINT32 WriteBlockSize;
  UINT64 WriteUnitSize = MAX_WRITE_SIZE;
  INT64 LeftSize = 0;
  UINT32 WriteSize = 0;

  if ((BlockIo == NULL) ||
    (Image == NULL)) {
    DEBUG ((EFI_D_ERROR, "NUll BlockIo or Image\n"));
    return EFI_INVALID_PARAMETER;
  }

  WriteBlockSize = BlockIo->Media->BlockSize;

  /* If the Size is not divisible by BlockSize.
    * Write the Image data to partition in twice.
    * First, write the divisible Image buffer size to partition
    * Second, malloc 1 BlockSize buffer for the rest Image data
    * and then write.
    *
    * NOTE: For NAND Targets, BlockSize would be EraseLengthGranularity
    * aligned which is available in EFI_ERASE_BLOCK_PROTOCOL.
    */
  if (RootDeviceType == NAND) {
    if (Handle == NULL) {
      DEBUG ((EFI_D_ERROR, "WriteBlockToPartition: Input Handle is Null.\n"));
      return EFI_INVALID_PARAMETER;
    }
    EFI_ERASE_BLOCK_PROTOCOL *EraseProt = NULL;
    Status = gBS->HandleProtocol (Handle, &gEfiEraseBlockProtocolGuid,
                                  (VOID **)&EraseProt);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Unable to locate Erase block protocol handle:%r\n",
              Status));
      return Status;
    }

    WriteBlockSize = EraseProt->EraseLengthGranularity;
  }

  DivMsgBufSize = (Size / WriteBlockSize) * WriteBlockSize;
  WriteUnitSize = ROUND_TO_PAGE (WriteUnitSize, WriteBlockSize - 1);
  if (DivMsgBufSize) {
    /* The big image buffer may take a long flashing time which will block
       parallel usb image download. It will cause the fastboot  protocol host
       side timeout. So split the image into small writing units  to let usb
       have chance to champ in and doing work in parallel.
      */

    if (!IsFlashSplitNeeded ()) {
      WriteUnitSize = DivMsgBufSize;
    }

    LeftSize = DivMsgBufSize;
    while (LeftSize > 0) {
      WriteSize = LeftSize > WriteUnitSize? WriteUnitSize : LeftSize;
      Status = BlockIo->WriteBlocks (BlockIo,
                                     BlockIo->Media->MediaId,
                                     Offset,
                                     WriteSize,
                                     Image + DivMsgBufSize - LeftSize);

      if (Status != EFI_SUCCESS) {
        DEBUG ((EFI_D_ERROR, "Write the divisible Image failed :%r\n", Status));
        return Status;
      }
      Offset += WriteSize / BlockIo->Media->BlockSize;
      LeftSize -= WriteSize;
    }
  }

  if (Size - DivMsgBufSize > 0) {
    ImageBuffer = AllocateZeroPool (WriteBlockSize);
    if (ImageBuffer == NULL) {
      DEBUG ((EFI_D_ERROR, "Failed to allocate zero pool for ImageBuffer\n"));
      return EFI_OUT_OF_RESOURCES;
    }

    /* Read firstly to ensure the final write is not to change data
     * in this Block other than "Size - DivMsgBufSize"
     */
    Status = BlockIo->ReadBlocks (BlockIo,
                                 BlockIo->Media->MediaId,
                                 Offset,
                                 WriteBlockSize,
                                 ImageBuffer);

    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Reading block failed :%r\n", Status));
      FreePool (ImageBuffer);
      ImageBuffer = NULL;
      return Status;
    }

    gBS->CopyMem (ImageBuffer, Image + DivMsgBufSize, Size - DivMsgBufSize);
    Status = BlockIo->WriteBlocks (BlockIo,
                                 BlockIo->Media->MediaId,
                                 Offset,
                                 WriteBlockSize,
                                 ImageBuffer);

    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_ERROR, "Writing single block failed :%r\n", Status));
    }

    FreePool (ImageBuffer);
    ImageBuffer = NULL;
  }

  return Status;
}

EFI_STATUS
WriteBlockToPartition (EFI_BLOCK_IO_PROTOCOL *BlockIo,
                   IN EFI_HANDLE *Handle,
                   IN UINT64 Offset,
                   IN UINT64 Size,
                   IN VOID *Image) {


  EFI_STATUS Status = EFI_SUCCESS;
  Status = WriteBlockToPartitionNoFlush (BlockIo, Handle, Offset, Size, Image);
  if (Status != EFI_SUCCESS) {
    return Status;
  }

  Status = BlockIo->FlushBlocks (BlockIo);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Flushing single block failed :%r\n", Status));
  }
    return Status;
}


EFI_STATUS
WriteToPartition (EFI_GUID *Ptype, VOID *Msg, UINT32 MsgSize)
{
  EFI_STATUS Status;
  EFI_BLOCK_IO_PROTOCOL *BlkIo = NULL;
  PartiSelectFilter HandleFilter;
  HandleInfo HandleInfoList[1];
  UINT32 MaxHandles;
  UINT32 BlkIOAttrib = 0;
  EFI_HANDLE *Handle = NULL;

  if (Msg == NULL)
    return EFI_INVALID_PARAMETER;

  BlkIOAttrib = BLK_IO_SEL_PARTITIONED_GPT;
  BlkIOAttrib |= BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE;
  BlkIOAttrib |= BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID;

  HandleFilter.RootDeviceType = NULL;
  HandleFilter.PartitionType = Ptype;
  HandleFilter.VolumeName = NULL;

  MaxHandles = ARRAY_SIZE (HandleInfoList);
  Status =
      GetBlkIOHandles (BlkIOAttrib, &HandleFilter, HandleInfoList, &MaxHandles);

  if (Status == EFI_SUCCESS) {
    if (MaxHandles == 0)
      return EFI_NO_MEDIA;

    if (MaxHandles != 1) {
      // Unable to deterministically load from single partition
      DEBUG ((EFI_D_INFO, "%s: multiple partitions found.\r\n", __func__));
      return EFI_LOAD_ERROR;
    }
  } else {
    DEBUG ((EFI_D_ERROR,
            "%s: GetBlkIOHandles failed: %r\n", __func__, Status));
    return Status;
  }

  BlkIo = HandleInfoList[0].BlkIo;
  Handle = HandleInfoList[0].Handle;
  Status = WriteBlockToPartition (BlkIo, Handle, 0, MsgSize, Msg);

  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR,
          "Write the Msg failed :%r\n", Status));
  }

  return Status;
}

BOOLEAN IsSecureBootEnabled (VOID)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  QCOM_VERIFIEDBOOT_PROTOCOL *VbIntf;
  BOOLEAN IsSecure = FALSE;

  // Initialize verified boot & Read Device Info
  Status = gBS->LocateProtocol (&gEfiQcomVerifiedBootProtocolGuid, NULL,
                                (VOID **)&VbIntf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to locate VB protocol: %r\n", Status));
    return FALSE;
  }

  Status = VbIntf->VBIsDeviceSecure (VbIntf, &IsSecure);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Reading the secure state: %r\n", Status));
    return FALSE;
  }

  return IsSecure;
}

EFI_STATUS
ResetDeviceState (VOID)
{
  EFI_STATUS Status = EFI_INVALID_PARAMETER;
  QCOM_VERIFIEDBOOT_PROTOCOL *VbIntf;

  /* If verified boot is not enabled, return SUCCESS */
  if (!VerifiedBootEnbled () ||
     (GetAVBVersion () == AVB_LE )) {
    return EFI_SUCCESS;
  }

  Status = gBS->LocateProtocol (&gEfiQcomVerifiedBootProtocolGuid, NULL,
                                (VOID **)&VbIntf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Unable to locate VB protocol: %r\n", Status));
    return Status;
  }

  Status = VbIntf->VBDeviceResetState (VbIntf);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_ERROR, "Error Reseting device state: %r\n", Status));
    return Status;
  }

  return Status;
}

STATIC EFI_STATUS
ZeroPartitionRegion (
  IN EFI_BLOCK_IO_PROTOCOL *BlockIo,
  IN UINT64                OffsetBytes,
  IN UINT64                LengthBytes
  )
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT32     BlockSize;
  UINT64     ChunkBytes;
  UINT64     Remaining;
  UINT64     CurOffset;
  VOID       *ZeroBuf;

  if ((BlockIo == NULL) || (BlockIo->Media == NULL) ||
      (BlockIo->Media->BlockSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }
  if (LengthBytes == 0) {
    return EFI_SUCCESS;
  }

  BlockSize = BlockIo->Media->BlockSize;
  if (((OffsetBytes % BlockSize) != 0) || ((LengthBytes % BlockSize) != 0)) {
    return EFI_INVALID_PARAMETER;
  }

  ChunkBytes = 1024ULL * 1024ULL;
  if (LengthBytes < ChunkBytes) {
    ChunkBytes = LengthBytes;
  }
  ChunkBytes = (ChunkBytes / BlockSize) * BlockSize;
  if (ChunkBytes < BlockSize) {
    ChunkBytes = BlockSize;
  }

  ZeroBuf = AllocateZeroPool ((UINTN)ChunkBytes);
  if (ZeroBuf == NULL) {
    ChunkBytes = BlockSize;
    ZeroBuf = AllocateZeroPool ((UINTN)ChunkBytes);
    if (ZeroBuf == NULL) {
      return EFI_OUT_OF_RESOURCES;
    }
  }

  Remaining = LengthBytes;
  CurOffset = OffsetBytes;
  while (Remaining > 0) {
    UINTN WriteLen = (Remaining < ChunkBytes) ? (UINTN)Remaining : (UINTN)ChunkBytes;
    WriteLen = (WriteLen / BlockSize) * BlockSize;
    if (WriteLen == 0) {
      break;
    }
    Status = BlockIo->WriteBlocks (BlockIo,
                                   BlockIo->Media->MediaId,
                                   CurOffset / BlockSize,
                                   WriteLen,
                                   ZeroBuf);
    if (EFI_ERROR (Status)) {
      break;
    }
    CurOffset += WriteLen;
    Remaining -= WriteLen;
  }

  FreePool (ZeroBuf);
  return Status;
}

EFI_STATUS
ErasePartition (EFI_BLOCK_IO_PROTOCOL *BlockIo, EFI_HANDLE *Handle)
{
  EFI_STATUS Status;
  EFI_ERASE_BLOCK_TOKEN EraseToken;
  EFI_ERASE_BLOCK_PROTOCOL *EraseProt = NULL;
  UINT64 PartitionSize;
  UINT32 BlockSize;
  UINT64 HeadBytes = 0;
  UINT64 TailBytes = 0;
  UINT64 TailOffset = 0;
  UINTN TokenIndex;

  if ((BlockIo == NULL) || (BlockIo->Media == NULL) ||
      (BlockIo->Media->BlockSize == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  BlockSize = BlockIo->Media->BlockSize;
  PartitionSize = GetPartitionSize (BlockIo);
  if (!PartitionSize) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Status = gBS->HandleProtocol (Handle, &gEfiEraseBlockProtocolGuid,
                                (VOID **)&EraseProt);
  if (Status != EFI_SUCCESS) {
    DEBUG ((EFI_D_WARN,
            "ErasePartition: EraseBlockProtocol unavailable (%r), falling back to zero-wipe\n",
            Status));
  } else {
    gBS->SetMem ((VOID *)&EraseToken, sizeof (EraseToken), 0);
    Status = EraseProt->EraseBlocks (BlockIo, BlockIo->Media->MediaId, 0,
                                     &EraseToken, PartitionSize);
    if (Status != EFI_SUCCESS) {
      DEBUG ((EFI_D_WARN,
              "ErasePartition: EraseBlocks returned %r, continuing with zero-wipe\n",
              Status));
    } else if (EraseToken.Event != NULL) {
      DEBUG ((EFI_D_INFO,
              "Waiting for the erase event to signal the completion\n"));
      gBS->WaitForEvent (1, &EraseToken.Event, &TokenIndex);
    }
  }

  HeadBytes = MIN (4ULL * 1024ULL * 1024ULL, PartitionSize);
  HeadBytes = (HeadBytes / BlockSize) * BlockSize;
  if ((HeadBytes == 0) && (PartitionSize >= BlockSize)) {
    HeadBytes = BlockSize;
  }
  Status = ZeroPartitionRegion (BlockIo, 0, HeadBytes);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "ErasePartition: head zero-wipe failed: %r\n", Status));
    return Status;
  }

  if (PartitionSize > HeadBytes) {
    TailBytes = MIN (1ULL * 1024ULL * 1024ULL, PartitionSize - HeadBytes);
    TailBytes = (TailBytes / BlockSize) * BlockSize;
    if (TailBytes > 0) {
      TailOffset = (PartitionSize - TailBytes) & ~((UINT64)BlockSize - 1ULL);
      if (TailOffset >= HeadBytes) {
        Status = ZeroPartitionRegion (BlockIo, TailOffset, TailBytes);
        if (EFI_ERROR (Status)) {
          DEBUG ((EFI_D_ERROR, "ErasePartition: tail zero-wipe failed: %r\n", Status));
          return Status;
        }
      } else {
        TailBytes = 0;
      }
    }
  }

  if (BlockIo->FlushBlocks != NULL) {
    BlockIo->FlushBlocks (BlockIo);
  }

  DEBUG ((EFI_D_INFO,
          "ErasePartition: zeroed head=0x%lx tail=0x%lx (part=0x%lx)\n",
          HeadBytes, TailBytes, PartitionSize));
  return EFI_SUCCESS;
}

EFI_STATUS
GetBootDevice (CHAR8 *BootDevBuf, UINT32 Len)
{
  EFI_STATUS Status = EFI_SUCCESS;
  UINT64 BootDevAddr;
  UINTN DataSize = sizeof (BootDevAddr);
  CHAR8 BootDeviceType[BOOT_DEV_NAME_SIZE_MAX];

  Status =
      gRT->GetVariable ((CHAR16 *)L"BootDeviceBaseAddr", &gQcomTokenSpaceGuid,
                        NULL, &DataSize, &BootDevAddr);

  if (Status != EFI_SUCCESS) {
    DEBUG (
        (EFI_D_ERROR, "Failed to get Boot Device Base address, %r\n", Status));
    return Status;
  }

  GetRootDeviceType (BootDeviceType, BOOT_DEV_NAME_SIZE_MAX);

  if (!AsciiStrnCmp (BootDeviceType, "UFS", AsciiStrLen ("UFS"))) {
    AsciiSPrint (BootDevBuf, Len, "%x.ufshc", BootDevAddr);
  } else if (!AsciiStrnCmp (BootDeviceType, "EMMC", AsciiStrLen ("EMMC"))) {
    AsciiSPrint (BootDevBuf, Len, "%x.sdhci", BootDevAddr);
  } else if (!AsciiStrnCmp (BootDeviceType, "NVME", AsciiStrLen ("NVME"))) {
    AsciiSPrint (BootDevBuf, Len, "%x.pcie", BootDevAddr);
  } else if (!AsciiStrnCmp (BootDeviceType, "VBLK", AsciiStrLen ("VBLK"))) {
    DEBUG ((EFI_D_ERROR, "Virtio Block Device is not"
                         " supported as Boot Device\n"));
    return EFI_NOT_FOUND;
  } else {
    DEBUG ((EFI_D_ERROR, "Unknown Boot Device type detected \n"));
    return EFI_NOT_FOUND;
  }

  ToLower (BootDevBuf);

  return Status;
}

/* Returns whether MDTP is active or not,
 * or whether it should be considered active for
 * bootloader flows. */
EFI_STATUS
IsMdtpActive (BOOLEAN *MdtpActive)
{
  EFI_STATUS Status = EFI_SUCCESS;
  QCOM_MDTP_PROTOCOL *MdtpProtocol = NULL;
  MDTP_SYSTEM_STATE MdtpState = MDTP_STATE_ACTIVE;

  // Default value of MdtpActive is set to False
  *MdtpActive = FALSE;

  Status = gBS->LocateProtocol (&gQcomMdtpProtocolGuid, NULL,
                                (VOID **)&MdtpProtocol);

  if (EFI_ERROR (Status)) {
    DEBUG (
        (EFI_D_ERROR, "Failed to locate MDTP protocol, Status=%r\n", Status));
    return Status;
  }

  Status = MdtpProtocol->MdtpGetState (MdtpProtocol, &MdtpState);
  if (EFI_ERROR (Status)) {
    DEBUG ((EFI_D_ERROR, "Failed to get mdtp state, Status=%r\n", Status));
    return Status;
  }

  *MdtpActive = ((MdtpState != MDTP_STATE_DISABLED) &&
                 (MdtpState != MDTP_STATE_INACTIVE));

  return Status;
}

#define LOGFS_MU_RING_LOG_MAGIC     0x474C554DU /* 'MULG' */
#define LOGFS_PREV_RING_LOG_MAGIC   0x474F4C50U /* 'PLOG' */
#define LOGFS_MU_RING_LOG_SEALED_MAGIC 0x444C534DU /* 'MSLD' */
#define LOGFS_MU_RING_LOG_CAPACITY  0xFFF0U
#define LOGFS_FASTBOOT_DIR          L"FASTBOOT"
#define LOGFS_INDEX_FILE            L"INDEX.TXT"
#define LOGFS_SLOT_NAME_FMT         L"FBLOG%u.TXT"
#define LOGFS_PREVLOG_FILE          L"PREVLOG.TXT"
#define LOGFS_MAX_SLOTS             8U
#define LOGFS_MIN_FREE_RESERVE      (1024ULL * 1024ULL)
#define LOGFS_HEADER_MAX_BYTES      160U

#define LOGFS_LIVE_RING_OFFSET      0x00100000U
#define LOGFS_PREV_RING_OFFSET      0x00110000U
#define LOGFS_KERNEL_LOG_MIN_SIZE   0x00120000U
#define LOGFS_RAMOOPS_SIG           0x43474244U /* 'DBGC' */
#define LOGFS_RAMOOPS_MEM_SIZE      0x00100000U
#define LOGFS_RAMOOPS_RECORD_SIZE   0x00020000U
#define LOGFS_RAMOOPS_RECORD_COUNT  6U
#define LOGFS_RAMOOPS_CONSOLE_OFF   0x000C0000U
#define LOGFS_RAMOOPS_CONSOLE_SIZE  0x00040000U
#define LOGFS_KERNEL_DIR            L"KERNEL"
#define LOGFS_KLOG_NAME_FMT         L"KLOG%u.TXT"
#define LOGFS_KPANIC_FILE           L"KPANIC.TXT"
#define LOGFS_KLOG_MAX_SLOTS        4U

typedef struct {
  UINT32 Magic;
  UINT32 WriteIdx;
  UINT32 TotalWritten;
  UINT32 Capacity;
  UINT8  Data[LOGFS_MU_RING_LOG_CAPACITY];
} LOGFS_MU_RING_LOG;

typedef struct {
  UINT32 Sig;
  UINT32 Start;
  UINT32 Size;
  UINT8  Data[];
} RAMOOPS_PERSISTENT_BUFFER;

STATIC BOOLEAN mLogFsFlushing = FALSE;
STATIC INT32   mLogFsBootSlot = -1;
STATIC UINT32  mLogFsLastTotalWritten = 0;

STATIC EFI_STATUS
LocateLogFsVolume (IN BOOLEAN AllowConnect,
                   OUT EFI_SIMPLE_FILE_SYSTEM_PROTOCOL **OutFs)
{
  EFI_STATUS Status;
  PartiSelectFilter FilterData;
  HandleInfo HandleInfoList[1];
  UINT32 MaxHandles = 1;
  UINT32 BaseAttrib = BLK_IO_SEL_MEDIA_TYPE_NON_REMOVABLE |
                      BLK_IO_SEL_PARTITIONED_GPT |
                      BLK_IO_SEL_MATCH_PARTITION_TYPE_GUID |
                      BLK_IO_SEL_MATCH_PARTITION_LABEL;

  if (OutFs == NULL) {
    return EFI_INVALID_PARAMETER;
  }
  *OutFs = NULL;

  ZeroMem (&FilterData, sizeof (FilterData));
  FilterData.PartitionType = &gEfiLogFSPartitionGuid;
  FilterData.PartitionLabel = (CHAR16 *)L"logfs";

  Status = GetBlkIOHandles (BaseAttrib | BLK_IO_SEL_SELECT_MOUNTED_FILESYSTEM,
                            &FilterData, HandleInfoList, &MaxHandles);
  if ((EFI_ERROR (Status) || MaxHandles == 0) && AllowConnect) {
    MaxHandles = 1;
    Status = GetBlkIOHandles (BaseAttrib, &FilterData, HandleInfoList, &MaxHandles);
    if (!EFI_ERROR (Status) && MaxHandles > 0 && HandleInfoList[0].Handle != NULL) {
      gBS->ConnectController ((EFI_HANDLE)HandleInfoList[0].Handle, NULL, NULL, TRUE);
    }
  }

  if (EFI_ERROR (Status) || MaxHandles == 0 || HandleInfoList[0].Handle == NULL) {
    return EFI_NOT_FOUND;
  }

  return gBS->HandleProtocol ((EFI_HANDLE)HandleInfoList[0].Handle,
                              &gEfiSimpleFileSystemProtocolGuid,
                              (VOID **)OutFs);
}

STATIC EFI_STATUS
WriteTruncatedLogFsFile (IN EFI_FILE_PROTOCOL *Dir,
                         IN CHAR16 *FileName,
                         IN CONST VOID *Data,
                         IN UINTN DataSize,
                         IN OUT UINT64 *FreeSpace)
{
  EFI_STATUS Status;
  EFI_FILE_PROTOCOL *File = NULL;
  EFI_FILE_INFO *FileInfo = NULL;
  UINTN InfoSize = 0;
  UINT64 ExistingSize = 0;
  UINTN Offset = 0;

  if (Dir == NULL || FileName == NULL || Data == NULL || FreeSpace == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = Dir->Open (Dir, &File, FileName,
                      EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE, 0);
  if (!EFI_ERROR (Status) && File != NULL) {
    Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, NULL);
    if (Status == EFI_BUFFER_TOO_SMALL && InfoSize >= sizeof (EFI_FILE_INFO)) {
      FileInfo = AllocateZeroPool (InfoSize);
      if (FileInfo != NULL) {
        Status = File->GetInfo (File, &gEfiFileInfoGuid, &InfoSize, FileInfo);
      } else {
        Status = EFI_OUT_OF_RESOURCES;
      }
    } else if (!EFI_ERROR (Status)) {
      Status = EFI_DEVICE_ERROR;
    }

    if (EFI_ERROR (Status) || FileInfo == NULL) {
      if (FileInfo != NULL) {
        FreePool (FileInfo);
      }
      File->Close (File);
      return Status;
    }

    ExistingSize = FileInfo->FileSize;
    if (*FreeSpace + ExistingSize < (UINT64)DataSize + LOGFS_MIN_FREE_RESERVE) {
      FreePool (FileInfo);
      File->Close (File);
      return EFI_VOLUME_FULL;
    }

    if (ExistingSize != 0) {
      FileInfo->Attribute &= (EFI_FILE_VALID_ATTR & ~((UINT64)EFI_FILE_READ_ONLY));
      FileInfo->FileSize = 0;
      ZeroMem (&FileInfo->CreateTime, sizeof (FileInfo->CreateTime));
      ZeroMem (&FileInfo->LastAccessTime, sizeof (FileInfo->LastAccessTime));
      ZeroMem (&FileInfo->ModificationTime, sizeof (FileInfo->ModificationTime));
      Status = File->SetInfo (File, &gEfiFileInfoGuid, InfoSize, FileInfo);
      if (EFI_ERROR (Status)) {
        FreePool (FileInfo);
        File->Close (File);
        return Status;
      }
      Status = File->SetPosition (File, 0);
      if (EFI_ERROR (Status)) {
        FreePool (FileInfo);
        File->Close (File);
        return Status;
      }
    }
    FreePool (FileInfo);
  } else if (Status == EFI_NOT_FOUND) {
    if (*FreeSpace < (UINT64)DataSize + LOGFS_MIN_FREE_RESERVE) {
      return EFI_VOLUME_FULL;
    }
    Status = Dir->Open (Dir, &File, FileName,
                        EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                        0);
    if (EFI_ERROR (Status) || File == NULL) {
      return EFI_ERROR (Status) ? Status : EFI_DEVICE_ERROR;
    }
  } else {
    return Status;
  }

  while (Offset < DataSize) {
    UINTN Chunk = DataSize - Offset;
    Status = File->Write (File, &Chunk, (VOID *)((CONST UINT8 *)Data + Offset));
    if (EFI_ERROR (Status) || Chunk == 0) {
      if (!EFI_ERROR (Status)) {
        Status = EFI_DEVICE_ERROR;
      }
      File->Close (File);
      return Status;
    }
    Offset += Chunk;
  }

  File->Flush (File);
  File->Close (File);

  if ((UINT64)DataSize > ExistingSize) {
    UINT64 Delta = (UINT64)DataSize - ExistingSize;
    *FreeSpace = (*FreeSpace > Delta) ? (*FreeSpace - Delta) : 0ULL;
  }

  return EFI_SUCCESS;
}

STATIC VOID
ReadLogFsLastSlot (IN EFI_FILE_PROTOCOL *Dir,
                   IN UINT32 MaxSlots,
                   OUT UINT32 *LastSlot)
{
  EFI_STATUS Status;
  EFI_FILE_PROTOCOL *File = NULL;
  CHAR8 Buf[16];
  UINTN ReadSize = sizeof (Buf) - 1;
  UINT32 Val = 0;
  BOOLEAN HasDigit = FALSE;

  if (MaxSlots == 0 || LastSlot == NULL) {
    return;
  }

  *LastSlot = MaxSlots - 1U;
  Status = Dir->Open (Dir, &File, LOGFS_INDEX_FILE, EFI_FILE_MODE_READ, 0);
  if (EFI_ERROR (Status) || File == NULL) {
    return;
  }

  ZeroMem (Buf, sizeof (Buf));
  Status = File->Read (File, &ReadSize, Buf);
  File->Close (File);
  if (EFI_ERROR (Status) || ReadSize == 0) {
    return;
  }

  for (UINTN i = 0; i < ReadSize; i++) {
    if (Buf[i] >= '0' && Buf[i] <= '9') {
      HasDigit = TRUE;
      Val = Val * 10U + (UINT32)(Buf[i] - '0');
      if (Val >= MaxSlots) {
        return;
      }
    } else {
      break;
    }
  }

  if (HasDigit && Val < MaxSlots) {
    *LastSlot = Val;
  }
}

STATIC VOID
ReconstructMuRingLog (IN CONST volatile LOGFS_MU_RING_LOG *Ring,
                      OUT UINT8 *PayloadBuf,
                      OUT UINTN *OutLen,
                      OUT UINT32 *OutTotalWritten,
                      OUT BOOLEAN *OutWrapped)
{
  UINT32 TotalWritten = Ring->TotalWritten;
  UINT32 WriteIdx = Ring->WriteIdx;

  *OutTotalWritten = TotalWritten;
  if (TotalWritten <= LOGFS_MU_RING_LOG_CAPACITY) {
    *OutLen = (UINTN)TotalWritten;
    *OutWrapped = FALSE;
    CopyMem (PayloadBuf, (CONST VOID *)(UINTN)Ring->Data, *OutLen);
  } else {
    UINTN TailLen = (UINTN)LOGFS_MU_RING_LOG_CAPACITY - (UINTN)WriteIdx;
    *OutWrapped = TRUE;
    CopyMem (PayloadBuf, (CONST VOID *)(UINTN)&Ring->Data[WriteIdx], TailLen);
    if (WriteIdx > 0) {
      CopyMem (PayloadBuf + TailLen, (CONST VOID *)(UINTN)Ring->Data, (UINTN)WriteIdx);
    }
    *OutLen = LOGFS_MU_RING_LOG_CAPACITY;
  }
}

STATIC VOID
ReconstructRamoopsBuffer (IN CONST RAMOOPS_PERSISTENT_BUFFER *Buf,
                          IN UINT32 SlotSize,
                          OUT UINT8 *PayloadBuf,
                          OUT UINTN *OutLen)
{
  UINT32 MaxData = SlotSize - (UINT32)sizeof (RAMOOPS_PERSISTENT_BUFFER);
  UINT32 Size = Buf->Size;
  UINT32 Start = Buf->Start;

  if (Size < MaxData) {
    *OutLen = (UINTN)Size;
    CopyMem (PayloadBuf, Buf->Data, (UINTN)Size);
  } else {
    UINT32 StartIdx = (Start < MaxData) ? Start : 0U;
    UINTN TailLen = (UINTN)(MaxData - StartIdx);
    CopyMem (PayloadBuf, &Buf->Data[StartIdx], TailLen);
    if (StartIdx > 0) {
      CopyMem (PayloadBuf + TailLen, Buf->Data, (UINTN)StartIdx);
    }
    *OutLen = (UINTN)MaxData;
  }
}

EFI_PHYSICAL_ADDRESS
GetLiveMuRingLogAddress (VOID)
{
  ARM_MEMORY_REGION_DESCRIPTOR_EX KernelLogRegion;
  if (!EFI_ERROR (LocateMemoryMapAreaByName ("Kernel Log", &KernelLogRegion)) &&
      KernelLogRegion.Address != 0 &&
      KernelLogRegion.Length >= LOGFS_KERNEL_LOG_MIN_SIZE) {
    return KernelLogRegion.Address + LOGFS_LIVE_RING_OFFSET;
  }
  return 0;
}

VOID
SealLiveMuRingLogAt (IN EFI_PHYSICAL_ADDRESS LiveRingAddr)
{
  if (LiveRingAddr != 0) {
    volatile LOGFS_MU_RING_LOG *LiveRing =
        (volatile LOGFS_MU_RING_LOG *)(UINTN)LiveRingAddr;
    LiveRing->Magic = LOGFS_MU_RING_LOG_SEALED_MAGIC;
    WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)LiveRing, 64U);
  }
}

EFI_STATUS
FlushMuRingLogToLogFs (IN CONST CHAR8 *StageTag OPTIONAL)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_TPL CurrentTpl;
  BOOLEAN AllowConnect;
  ARM_MEMORY_REGION_DESCRIPTOR_EX ResvRegion;
  CONST volatile LOGFS_MU_RING_LOG *Ring;
  UINT8 *SnapBuf = NULL;
  UINT8 *PayloadBuf = NULL;
  UINTN PayloadLen = 0;
  UINT32 TotalWritten = 0;
  BOOLEAN Wrapped = FALSE;
  BOOLEAN IntState;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
  EFI_FILE_PROTOCOL *Root = NULL;
  EFI_FILE_PROTOCOL *Dir = NULL;
  EFI_FILE_SYSTEM_INFO *FsInfo = NULL;
  UINTN FsInfoSize = 0;
  UINT64 FreeSpace = 0;
  UINT32 Slot = 0;
  BOOLEAN NeedUpdateIndex = FALSE;
  CHAR8 HeaderBuf[LOGFS_HEADER_MAX_BYTES];
  UINTN HeaderLen;
  UINT8 *WriteStart;
  UINTN TotalOut = 0;
  CHAR16 SlotFileName[24];
  CHAR8 IdxBuf[8];
  UINTN IdxLen;

  if (gBS == NULL || mLogFsFlushing) {
    return EFI_SUCCESS;
  }

  CurrentTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (CurrentTpl);
  if (CurrentTpl > TPL_CALLBACK) {
    return EFI_UNSUPPORTED;
  }
  AllowConnect = (CurrentTpl == TPL_APPLICATION);

  mLogFsFlushing = TRUE;

  Status = LocateMemoryMapAreaByName ("UEFI RESV", &ResvRegion);
  if (EFI_ERROR (Status) || ResvRegion.Address == 0 ||
      ResvRegion.Length < sizeof (LOGFS_MU_RING_LOG)) {
    Status = EFI_NOT_FOUND;
    goto Cleanup;
  }

  SnapBuf = AllocatePool (LOGFS_HEADER_MAX_BYTES + LOGFS_MU_RING_LOG_CAPACITY);
  if (SnapBuf == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Cleanup;
  }
  PayloadBuf = SnapBuf + LOGFS_HEADER_MAX_BYTES;

  Ring = (CONST volatile LOGFS_MU_RING_LOG *)(UINTN)ResvRegion.Address;
  IntState = ArmGetInterruptState ();
  if (IntState) {
    ArmDisableInterrupts ();
  }

  if (Ring->Magic != LOGFS_MU_RING_LOG_MAGIC ||
      Ring->Capacity != LOGFS_MU_RING_LOG_CAPACITY ||
      Ring->WriteIdx >= LOGFS_MU_RING_LOG_CAPACITY) {
    if (IntState) {
      ArmEnableInterrupts ();
    }
    Status = EFI_NOT_FOUND;
    goto Cleanup;
  }

  TotalWritten = Ring->TotalWritten;

  if (TotalWritten == 0 || TotalWritten == mLogFsLastTotalWritten) {
    if (IntState) {
      ArmEnableInterrupts ();
    }
    Status = EFI_SUCCESS;
    goto Cleanup;
  }

  ReconstructMuRingLog (Ring, PayloadBuf, &PayloadLen, &TotalWritten, &Wrapped);

  if (IntState) {
    ArmEnableInterrupts ();
  }

  Status = LocateLogFsVolume (AllowConnect, &Fs);
  if (EFI_ERROR (Status) || Fs == NULL) {
    goto Cleanup;
  }

  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || Root == NULL) {
    goto Cleanup;
  }

  Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &FsInfoSize, NULL);
  if (Status == EFI_BUFFER_TOO_SMALL && FsInfoSize >= sizeof (EFI_FILE_SYSTEM_INFO)) {
    FsInfo = AllocateZeroPool (FsInfoSize);
    if (FsInfo != NULL) {
      Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &FsInfoSize, FsInfo);
    } else {
      Status = EFI_OUT_OF_RESOURCES;
    }
  } else if (!EFI_ERROR (Status)) {
    Status = EFI_DEVICE_ERROR;
  }
  if (EFI_ERROR (Status) || FsInfo == NULL) {
    goto Cleanup;
  }
  FreeSpace = FsInfo->FreeSpace;

  Status = Root->Open (Root, &Dir, LOGFS_FASTBOOT_DIR,
                       EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                       EFI_FILE_DIRECTORY);
  if (EFI_ERROR (Status) || Dir == NULL) {
    goto Cleanup;
  }

  if (mLogFsBootSlot < 0) {
    UINT32 LastSlot = LOGFS_MAX_SLOTS - 1U;
    ReadLogFsLastSlot (Dir, LOGFS_MAX_SLOTS, &LastSlot);
    Slot = (LastSlot + 1U) % LOGFS_MAX_SLOTS;
    NeedUpdateIndex = TRUE;
  } else {
    Slot = (UINT32)mLogFsBootSlot;
  }

  HeaderLen = AsciiSPrint (
      HeaderBuf, sizeof (HeaderBuf),
      "=== Pakala MU_RING_LOG (slot=%u, stage=%a, total=%u, bytes=%u, wrapped=%u) ===\n",
      Slot,
      (StageTag != NULL) ? StageTag : "unknown",
      TotalWritten,
      (UINT32)PayloadLen,
      Wrapped ? 1U : 0U);
  if (HeaderLen >= LOGFS_HEADER_MAX_BYTES) {
    HeaderLen = LOGFS_HEADER_MAX_BYTES - 1U;
  }
  WriteStart = PayloadBuf - HeaderLen;
  CopyMem (WriteStart, HeaderBuf, HeaderLen);
  TotalOut = HeaderLen + PayloadLen;

  UnicodeSPrint (SlotFileName, sizeof (SlotFileName), LOGFS_SLOT_NAME_FMT, Slot);
  Status = WriteTruncatedLogFsFile (Dir, SlotFileName, WriteStart, TotalOut, &FreeSpace);
  if (!EFI_ERROR (Status)) {
    if (NeedUpdateIndex) {
      IdxLen = AsciiSPrint (IdxBuf, sizeof (IdxBuf), "%u\n", Slot);
      WriteTruncatedLogFsFile (Dir, LOGFS_INDEX_FILE, IdxBuf, IdxLen, &FreeSpace);
    }
    mLogFsBootSlot = (INT32)Slot;
    mLogFsLastTotalWritten = TotalWritten;

    if (StageTag != NULL &&
        (AsciiStrCmp (StageTag, "reboot") == 0 ||
         AsciiStrCmp (StageTag, "shutdown") == 0)) {
      SealLiveMuRingLogAt (GetLiveMuRingLogAddress ());
    }
  }

Cleanup:
  if (Dir != NULL) {
    Dir->Flush (Dir);
    Dir->Close (Dir);
  }
  if (Root != NULL) {
    Root->Flush (Root);
    Root->Close (Root);
  }
  if (FsInfo != NULL) {
    FreePool (FsInfo);
  }
  if (SnapBuf != NULL) {
    FreePool (SnapBuf);
  }
  mLogFsFlushing = FALSE;

  if (EFI_ERROR (Status) && Status != EFI_NOT_FOUND) {
    DEBUG ((EFI_D_ERROR, "LogFs: FlushMuRingLogToLogFs(%a) failed: %r\n",
            (StageTag != NULL) ? StageTag : "unknown", Status));
  } else if (!EFI_ERROR (Status) && NeedUpdateIndex && TotalOut > 0) {
    DEBUG ((EFI_D_INFO,
            "LogFs: saved MU_RING_LOG -> \\FASTBOOT\\FBLOG%u.TXT (%u bytes, stage=%a)\n",
            Slot, (UINT32)TotalOut, (StageTag != NULL) ? StageTag : "unknown"));
  }

  return Status;
}

EFI_STATUS
FlushPrevLogsToLogFs (VOID)
{
  EFI_STATUS Status = EFI_SUCCESS;
  EFI_TPL CurrentTpl;
  BOOLEAN AllowConnect;
  ARM_MEMORY_REGION_DESCRIPTOR_EX KernelLogRegion;
  volatile LOGFS_MU_RING_LOG *PrevRing = NULL;
  RAMOOPS_PERSISTENT_BUFFER *ConsoleBuf = NULL;
  RAMOOPS_PERSISTENT_BUFFER *PanicBuf[LOGFS_RAMOOPS_RECORD_COUNT];
  BOOLEAN HasPrevRing = FALSE;
  BOOLEAN HasKConsole = FALSE;
  BOOLEAN HasKPanic = FALSE;
  INT32 LastPanicIdx = -1;
  UINT32 ConsoleMaxData = LOGFS_RAMOOPS_CONSOLE_SIZE - (UINT32)sizeof (RAMOOPS_PERSISTENT_BUFFER);
  UINT32 RecordMaxData = LOGFS_RAMOOPS_RECORD_SIZE - (UINT32)sizeof (RAMOOPS_PERSISTENT_BUFFER);
  UINT8 *SnapBuf = NULL;
  UINT8 *PayloadBuf = NULL;
  EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *Fs = NULL;
  EFI_FILE_PROTOCOL *Root = NULL;
  EFI_FILE_PROTOCOL *Dir = NULL;
  EFI_FILE_SYSTEM_INFO *FsInfo = NULL;
  UINTN FsInfoSize = 0;
  UINT64 FreeSpace = 0;
  CHAR8 HeaderBuf[LOGFS_HEADER_MAX_BYTES];
  UINTN HeaderLen = 0;
  UINTN PayloadLen = 0;
  UINT8 *WriteStart = NULL;
  UINTN TotalOut = 0;
  UINT32 ArchivedPrevBytes = 0;
  UINT32 ArchivedKLogSlot = 0;
  UINT32 ArchivedKLogBytes = 0;
  UINT32 ArchivedKPanicBytes = 0;
  INT32 ArchivedKPanicRec = -1;

  if (gBS == NULL || mLogFsFlushing) {
    return EFI_SUCCESS;
  }

  CurrentTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  gBS->RestoreTPL (CurrentTpl);
  if (CurrentTpl > TPL_CALLBACK) {
    return EFI_UNSUPPORTED;
  }
  AllowConnect = (CurrentTpl == TPL_APPLICATION);

  Status = LocateMemoryMapAreaByName ("Kernel Log", &KernelLogRegion);
  if (EFI_ERROR (Status) || KernelLogRegion.Address == 0 ||
      KernelLogRegion.Length < LOGFS_KERNEL_LOG_MIN_SIZE) {
    return EFI_SUCCESS;
  }

  InvalidateDataCacheRange ((VOID *)(UINTN)KernelLogRegion.Address, LOGFS_KERNEL_LOG_MIN_SIZE);

  PrevRing = (volatile LOGFS_MU_RING_LOG *)(UINTN)(KernelLogRegion.Address + LOGFS_PREV_RING_OFFSET);
  if (PrevRing->Magic == LOGFS_PREV_RING_LOG_MAGIC &&
      PrevRing->Capacity == LOGFS_MU_RING_LOG_CAPACITY &&
      PrevRing->WriteIdx < LOGFS_MU_RING_LOG_CAPACITY &&
      PrevRing->TotalWritten > 0) {
    HasPrevRing = TRUE;
  }

  ConsoleBuf = (RAMOOPS_PERSISTENT_BUFFER *)(UINTN)(KernelLogRegion.Address + LOGFS_RAMOOPS_CONSOLE_OFF);
  if (ConsoleBuf->Sig == LOGFS_RAMOOPS_SIG &&
      ConsoleBuf->Size > 0 &&
      ConsoleBuf->Size <= ConsoleMaxData &&
      ConsoleBuf->Start <= ConsoleMaxData) {
    HasKConsole = TRUE;
  }

  for (UINT32 i = 0; i < LOGFS_RAMOOPS_RECORD_COUNT; i++) {
    PanicBuf[i] = (RAMOOPS_PERSISTENT_BUFFER *)(UINTN)(
        KernelLogRegion.Address + (UINTN)i * LOGFS_RAMOOPS_RECORD_SIZE);
    if (PanicBuf[i]->Sig == LOGFS_RAMOOPS_SIG &&
        PanicBuf[i]->Size > 0 &&
        PanicBuf[i]->Size <= RecordMaxData &&
        PanicBuf[i]->Start <= RecordMaxData) {
      HasKPanic = TRUE;
      LastPanicIdx = (INT32)i;
    }
  }

  if (!HasPrevRing && !HasKConsole && !HasKPanic) {
    return EFI_SUCCESS;
  }

  mLogFsFlushing = TRUE;

  SnapBuf = AllocatePool (LOGFS_HEADER_MAX_BYTES + LOGFS_RAMOOPS_CONSOLE_SIZE);
  if (SnapBuf == NULL) {
    Status = EFI_OUT_OF_RESOURCES;
    goto Cleanup;
  }
  PayloadBuf = SnapBuf + LOGFS_HEADER_MAX_BYTES;

  Status = LocateLogFsVolume (AllowConnect, &Fs);
  if (EFI_ERROR (Status) || Fs == NULL) {
    goto Cleanup;
  }

  Status = Fs->OpenVolume (Fs, &Root);
  if (EFI_ERROR (Status) || Root == NULL) {
    goto Cleanup;
  }

  Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &FsInfoSize, NULL);
  if (Status == EFI_BUFFER_TOO_SMALL && FsInfoSize >= sizeof (EFI_FILE_SYSTEM_INFO)) {
    FsInfo = AllocateZeroPool (FsInfoSize);
    if (FsInfo != NULL) {
      Status = Root->GetInfo (Root, &gEfiFileSystemInfoGuid, &FsInfoSize, FsInfo);
    } else {
      Status = EFI_OUT_OF_RESOURCES;
    }
  } else if (!EFI_ERROR (Status)) {
    Status = EFI_DEVICE_ERROR;
  }
  if (EFI_ERROR (Status) || FsInfo == NULL) {
    goto Cleanup;
  }
  FreeSpace = FsInfo->FreeSpace;

  if (HasPrevRing) {
    UINT32 PrevTotal = 0;
    BOOLEAN PrevWrapped = FALSE;
    Status = Root->Open (Root, &Dir, LOGFS_FASTBOOT_DIR,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                         EFI_FILE_DIRECTORY);
    if (!EFI_ERROR (Status) && Dir != NULL) {
      ReconstructMuRingLog (PrevRing, PayloadBuf, &PayloadLen, &PrevTotal, &PrevWrapped);
      HeaderLen = AsciiSPrint (
          HeaderBuf, sizeof (HeaderBuf),
          "=== Pakala PREV MU_RING_LOG (total=%u, bytes=%u, wrapped=%u) ===\n",
          PrevTotal, (UINT32)PayloadLen, PrevWrapped ? 1U : 0U);
      if (HeaderLen >= LOGFS_HEADER_MAX_BYTES) {
        HeaderLen = LOGFS_HEADER_MAX_BYTES - 1U;
      }
      WriteStart = PayloadBuf - HeaderLen;
      CopyMem (WriteStart, HeaderBuf, HeaderLen);
      TotalOut = HeaderLen + PayloadLen;

      Status = WriteTruncatedLogFsFile (Dir, LOGFS_PREVLOG_FILE, WriteStart, TotalOut, &FreeSpace);
      if (!EFI_ERROR (Status)) {
        PrevRing->Magic = 0;
        WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)PrevRing, 64);
        ArchivedPrevBytes = (UINT32)TotalOut;
      }
      Dir->Flush (Dir);
      Dir->Close (Dir);
      Dir = NULL;
    }
  }

  if (HasKConsole || HasKPanic) {
    Status = Root->Open (Root, &Dir, LOGFS_KERNEL_DIR,
                         EFI_FILE_MODE_READ | EFI_FILE_MODE_WRITE | EFI_FILE_MODE_CREATE,
                         EFI_FILE_DIRECTORY);
    if (!EFI_ERROR (Status) && Dir != NULL) {
      if (HasKConsole) {
        UINT32 LastKSlot = LOGFS_KLOG_MAX_SLOTS - 1U;
        UINT32 KSlot;
        CHAR16 KSlotName[24];
        CHAR8 IdxBuf[8];
        UINTN IdxLen;

        ReadLogFsLastSlot (Dir, LOGFS_KLOG_MAX_SLOTS, &LastKSlot);
        KSlot = (LastKSlot + 1U) % LOGFS_KLOG_MAX_SLOTS;

        ReconstructRamoopsBuffer (ConsoleBuf, LOGFS_RAMOOPS_CONSOLE_SIZE,
                                  PayloadBuf, &PayloadLen);
        HeaderLen = AsciiSPrint (
            HeaderBuf, sizeof (HeaderBuf),
            "=== Pakala KERNEL RAMOOPS CONSOLE (slot=%u, bytes=%u, start=%u) ===\n",
            KSlot, (UINT32)PayloadLen, ConsoleBuf->Start);
        if (HeaderLen >= LOGFS_HEADER_MAX_BYTES) {
          HeaderLen = LOGFS_HEADER_MAX_BYTES - 1U;
        }
        WriteStart = PayloadBuf - HeaderLen;
        CopyMem (WriteStart, HeaderBuf, HeaderLen);
        TotalOut = HeaderLen + PayloadLen;

        UnicodeSPrint (KSlotName, sizeof (KSlotName), LOGFS_KLOG_NAME_FMT, KSlot);
        Status = WriteTruncatedLogFsFile (Dir, KSlotName, WriteStart, TotalOut, &FreeSpace);
        if (!EFI_ERROR (Status)) {
          IdxLen = AsciiSPrint (IdxBuf, sizeof (IdxBuf), "%u\n", KSlot);
          WriteTruncatedLogFsFile (Dir, LOGFS_INDEX_FILE, IdxBuf, IdxLen, &FreeSpace);
          ConsoleBuf->Sig = 0;
          WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)ConsoleBuf, 64);
          ArchivedKLogSlot = KSlot;
          ArchivedKLogBytes = (UINT32)TotalOut;
        }
      }

      if (HasKPanic && LastPanicIdx >= 0) {
        RAMOOPS_PERSISTENT_BUFFER *PBuf = PanicBuf[LastPanicIdx];
        UINT32 Compressed;
        ReconstructRamoopsBuffer (PBuf, LOGFS_RAMOOPS_RECORD_SIZE,
                                  PayloadBuf, &PayloadLen);
        Compressed = (PayloadLen > 0 && PayloadBuf[0] == 0x78) ? 1U : 0U;
        HeaderLen = AsciiSPrint (
            HeaderBuf, sizeof (HeaderBuf),
            "=== Pakala KERNEL RAMOOPS PANIC (rec=%d, bytes=%u, compressed=%u) ===\n",
            LastPanicIdx, (UINT32)PayloadLen, Compressed);
        if (HeaderLen >= LOGFS_HEADER_MAX_BYTES) {
          HeaderLen = LOGFS_HEADER_MAX_BYTES - 1U;
        }
        WriteStart = PayloadBuf - HeaderLen;
        CopyMem (WriteStart, HeaderBuf, HeaderLen);
        TotalOut = HeaderLen + PayloadLen;

        Status = WriteTruncatedLogFsFile (Dir, LOGFS_KPANIC_FILE, WriteStart, TotalOut, &FreeSpace);
        if (!EFI_ERROR (Status)) {
          for (UINT32 i = 0; i < LOGFS_RAMOOPS_RECORD_COUNT; i++) {
            if (PanicBuf[i]->Sig == LOGFS_RAMOOPS_SIG) {
              PanicBuf[i]->Sig = 0;
              WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)PanicBuf[i], 64);
            }
          }
          ArchivedKPanicBytes = (UINT32)TotalOut;
          ArchivedKPanicRec = LastPanicIdx;
        }
      }

      Dir->Flush (Dir);
      Dir->Close (Dir);
      Dir = NULL;
    }
  }

Cleanup:
  if (Dir != NULL) {
    Dir->Flush (Dir);
    Dir->Close (Dir);
  }
  if (Root != NULL) {
    Root->Flush (Root);
    Root->Close (Root);
  }
  if (FsInfo != NULL) {
    FreePool (FsInfo);
  }
  if (SnapBuf != NULL) {
    FreePool (SnapBuf);
  }
  mLogFsFlushing = FALSE;

  if (ArchivedPrevBytes > 0) {
    DEBUG ((EFI_D_WARN,
            "LogFs: archived previous UEFI log -> \\FASTBOOT\\PREVLOG.TXT (%u bytes)\n",
            ArchivedPrevBytes));
  }
  if (ArchivedKLogBytes > 0) {
    DEBUG ((EFI_D_WARN,
            "LogFs: archived kernel console -> \\KERNEL\\KLOG%u.TXT (%u bytes)\n",
            ArchivedKLogSlot, ArchivedKLogBytes));
  }
  if (ArchivedKPanicBytes > 0) {
    DEBUG ((EFI_D_WARN,
            "LogFs: archived kernel panic -> \\KERNEL\\KPANIC.TXT (rec=%d, %u bytes)\n",
            ArchivedKPanicRec, ArchivedKPanicBytes));
  }
  if (EFI_ERROR (Status) && Status != EFI_NOT_FOUND) {
    DEBUG ((EFI_D_ERROR, "LogFs: FlushPrevLogsToLogFs failed: %r\n", Status));
  }

  return Status;
}
