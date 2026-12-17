/** @file

  Copyright (c) 2022-2024 DuoWoA authors

  SPDX-License-Identifier: MIT

**/
#include <PiDxe.h>

#include <Library/ArmLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryMapHelperLib.h>
#include <Library/SerialPortLib.h>

#include <Resources/FbColor.h>
#include <Resources/font5x12.h>

#include <Library/FrameBufferSerialPortLib.h>

#define MU_RING_LOG_MAGIC      0x474C554DU
#define MU_PREV_RING_LOG_MAGIC 0x474F4C50U /* 'PLOG' */
#define MU_RING_LOG_SEALED_MAGIC 0x444C534DU /* 'MSLD' */
#define MU_RING_LOG_CAPACITY   0xFFF0U
#define MU_LIVE_RING_OFFSET    0x00100000U
#define MU_PREV_RING_OFFSET    0x00110000U

/* Linux pstore persistent_ram_buffer (ecc=0) in Oplus Ramoops @ 0x880000000 */
#define OPLUS_RAMOOPS_SIG          0x43474244U /* 'DBGC' */
#define OPLUS_RAMOOPS_CONSOLE_SIZE 0x00040000U
#define OPLUS_RAMOOPS_PMSG_OFFSET  0x00040000U
#define OPLUS_RAMOOPS_PMSG_SIZE    0x00200000U
#define OPLUS_PRAM_HDR_SIZE        12U

#define FBCON_WIN_MAGIC               0x4E495746U /* 'FWIN' */
#define FBCON_WIN_FLAG_DISABLE_SCREEN 0x00000001U

typedef struct {
  UINT32 Sig;
  UINT32 Start;
  UINT32 Size;
  UINT8  Data[1];
} OPLUS_PRAM_BUF;

typedef struct {
  UINT32 Magic;
  UINT32 Flags;
  INTN   MinRow;
} FBCON_WINDOW;

typedef struct {
  UINT32 Magic;
  UINT32 WriteIdx;
  UINT32 TotalWritten;
  UINT32 Capacity;
  UINT8  Data[MU_RING_LOG_CAPACITY];
} MU_RING_LOG;

STATIC volatile FBCON_WINDOW *p_Window      = NULL;
STATIC volatile MU_RING_LOG  *mRingLog      = NULL;
STATIC volatile MU_RING_LOG  *mLiveRingLog  = NULL;
STATIC volatile MU_RING_LOG  *mPrevRingLog  = NULL;
STATIC volatile OPLUS_PRAM_BUF *mOplusConsoleBuf = NULL;
STATIC volatile OPLUS_PRAM_BUF *mOplusPmsgBuf    = NULL;
STATIC BOOLEAN                mRingLogProbed = FALSE;

ARM_MEMORY_REGION_DESCRIPTOR_EX DisplayMemoryRegion;

FBCON_POSITION* p_Position = NULL;
FBCON_POSITION m_MaxPosition;
FBCON_COLOR    m_Color;
BOOLEAN        m_Initialized = FALSE;

UINTN gWidth = FixedPcdGet32(PcdMipiFrameBufferWidth);
// Reserve half screen for output
UINTN gHeight = FixedPcdGet32(PcdMipiFrameBufferHeight);
UINTN gBpp    = FixedPcdGet32(PcdMipiFrameBufferPixelBpp);

// Module-used internal routine
void FbConPutCharWithFactor(char c, int type, unsigned scale_factor);

void FbConDrawglyph(
    char *pixels, unsigned stride, unsigned bpp, unsigned *glyph,
    unsigned scale_factor);

void FbConReset(void);
void FbConScrollUp(void);
void FbConFlush(void);
void FbConFlushLine(INTN Row, unsigned ScaleFactor);
void FbConClearLine(INTN Row, unsigned ScaleFactor);

STATIC
unsigned
GetFbScaleFactor(void)
{
  return (gWidth >= 2560) ? 3U : 2U;
}

STATIC
INTN
GetFbMinRow(unsigned ScaleFactor)
{
  INTN MinRow = 0;
  if (p_Window != NULL && p_Window->Magic == FBCON_WIN_MAGIC) {
    MinRow = p_Window->MinRow;
  }
  if (MinRow < 0 || MinRow >= m_MaxPosition.y - (INTN)ScaleFactor) {
    MinRow = 0;
  }
  return MinRow;
}

STATIC
BOOLEAN
IsScreenLogDisabled(VOID)
{
  return (p_Window != NULL &&
          p_Window->Magic == FBCON_WIN_MAGIC &&
          (p_Window->Flags & FBCON_WIN_FLAG_DISABLE_SCREEN) != 0U);
}

STATIC
VOID
SetFbMinRow(INTN MinRow)
{
  UINT32 Flags = 0U;

  if (p_Window == NULL) {
    return;
  }
  if (p_Window->Magic == FBCON_WIN_MAGIC) {
    Flags = p_Window->Flags;
  }
  p_Window->Magic  = FBCON_WIN_MAGIC;
  p_Window->Flags  = Flags;
  p_Window->MinRow = MinRow;
  WriteBackDataCacheRange((VOID *)(UINTN)p_Window, sizeof(FBCON_WINDOW));
}

STATIC
VOID
FbConClearRange(INTN StartRow)
{
  UINTN BytesPerPixel = gBpp / 8;
  UINTN ScanlineBytes = gWidth * BytesPerPixel;
  UINTN StartScanline;
  UINTN ClearBytes;
  UINT32 *Pixel32;

  if (StartRow < 0 || BytesPerPixel == 0 || gWidth == 0 || gHeight == 0) {
    return;
  }

  StartScanline = (UINTN)StartRow * FONT_HEIGHT;
  if (StartScanline >= gHeight) {
    return;
  }

  ClearBytes = (gHeight - StartScanline) * ScanlineBytes;
  if (BytesPerPixel == 4) {
    Pixel32 = (UINT32 *)(DisplayMemoryRegion.Address + StartScanline * ScanlineBytes);
    for (UINTN i = 0; i < ClearBytes / 4; i++) {
      Pixel32[i] = FB_BGRA8888_BLACK;
    }
  } else {
    char *Pixels = (char *)DisplayMemoryRegion.Address + StartScanline * ScanlineBytes;
    for (UINTN i = 0; i < ClearBytes; i++) {
      Pixels[i] = 0;
    }
  }

  WriteBackInvalidateDataCacheRange(
      (VOID *)(DisplayMemoryRegion.Address + StartScanline * ScanlineBytes),
      ClearBytes);
}

RETURN_STATUS
EFIAPI
SerialPortInitialize(VOID)
{
  // Prevent dup initialization
  if (m_Initialized)
    return RETURN_SUCCESS;

  EFI_STATUS Status = LocateMemoryMapAreaByName("Display Reserved", &DisplayMemoryRegion);
  if (EFI_ERROR(Status)) {
    return Status;
  }
  
  p_Position = (FBCON_POSITION*)(DisplayMemoryRegion.Address + (FixedPcdGet32(PcdMipiFrameBufferWidth) * FixedPcdGet32(PcdMipiFrameBufferHeight) * FixedPcdGet32(PcdMipiFrameBufferPixelBpp) / 8));
  p_Window   = (volatile FBCON_WINDOW *)(p_Position + 1);

  // Reset console
  FbConReset();

  if (p_Position != NULL) {
    INTN MinRow = GetFbMinRow(GetFbScaleFactor());
    if (p_Position->x < 0 || p_Position->x >= m_MaxPosition.x) {
      p_Position->x = 0;
    }
    if (p_Position->y < MinRow || p_Position->y >= m_MaxPosition.y) {
      p_Position->y = MinRow;
    }
  }

  // Set flag
  m_Initialized = TRUE;

  return RETURN_SUCCESS;
}

void ResetFb(void)
{
  // Clear current screen.
  char *Pixels  = (void *)DisplayMemoryRegion.Address;
  UINTN BgColor = FB_BGRA8888_BLACK;

  // Set to black color.
  for (UINTN i = 0; i < gWidth; i++) {
    for (UINTN j = 0; j < gHeight; j++) {
      BgColor = FB_BGRA8888_BLACK;
      // Set pixel bit
      for (UINTN p = 0; p < (gBpp / 8); p++) {
        *Pixels = (unsigned char)BgColor;
        BgColor = BgColor >> 8;
        Pixels++;
      }
    }
  }
}

void FbConReset(void)
{
  // Calc max position.
  m_MaxPosition.x = gWidth / (FONT_WIDTH + 1);
  m_MaxPosition.y = (gHeight - 1) / FONT_HEIGHT;

  // Reset color.
  m_Color.Foreground = FB_BGRA8888_WHITE;
  m_Color.Background = FB_BGRA8888_BLACK;
}

void FbConPutCharWithFactor(char c, int type, unsigned scale_factor)
{
  char   *Pixels;
  BOOLEAN intstate      = FALSE;
  BOOLEAN IsNewlineChar = FALSE;

  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return;
    }
  }
  if (p_Position == NULL || DisplayMemoryRegion.Address == 0) {
    return;
  }

paint:

  if ((unsigned char)c > 127)
    return;

  if ((unsigned char)c < 32) {
    if (c == '\n') {
      IsNewlineChar = TRUE;
      intstate      = ArmGetInterruptState();
      if (intstate)
        ArmDisableInterrupts();
      goto newline;
    }
    else if (c == '\r') {
      p_Position->x = 0;
      return;
    }
    else if (c == '\f') {
      intstate = ArmGetInterruptState();
      if (intstate)
        ArmDisableInterrupts();
      SetFbMinRow(0);
      p_Position->x = 0;
      p_Position->y = 0;
      FbConClearLine(0, scale_factor);
      if (intstate)
        ArmEnableInterrupts();
      return;
    }
    else if (c == '\v') {
      INTN BottomThirdRow = ((m_MaxPosition.y * 2) / 3 / (INTN)scale_factor) * (INTN)scale_factor;
      intstate = ArmGetInterruptState();
      if (intstate)
        ArmDisableInterrupts();
      if (BottomThirdRow < 0 || BottomThirdRow >= m_MaxPosition.y - (INTN)scale_factor) {
        BottomThirdRow = 0;
      }
      SetFbMinRow(BottomThirdRow);
      p_Position->x = 0;
      p_Position->y = BottomThirdRow;
      FbConClearRange(BottomThirdRow);
      FbConClearLine(p_Position->y, scale_factor);
      if (intstate)
        ArmEnableInterrupts();
      return;
    }
    else {
      return;
    }
  }

  // Save some space
  if (p_Position->x == 0 && (unsigned char)c == ' ' &&
      type != FBCON_SUBTITLE_MSG && type != FBCON_TITLE_MSG)
    return;

  intstate = ArmGetInterruptState();
  if (intstate)
    ArmDisableInterrupts();

  {
    INTN MinRow = GetFbMinRow(scale_factor);
    if (p_Position->y < MinRow || p_Position->y >= m_MaxPosition.y - (INTN)scale_factor) {
      p_Position->y = MinRow;
      p_Position->x = 0;
      FbConClearLine(p_Position->y, scale_factor);
    }
  }

  Pixels = (void *)DisplayMemoryRegion.Address;
  Pixels += p_Position->y * ((gBpp / 8) * FONT_HEIGHT * gWidth);
  Pixels += p_Position->x * scale_factor * ((gBpp / 8) * (FONT_WIDTH + 1));

  FbConDrawglyph(
      Pixels, gWidth, (gBpp / 8), font5x12 + (c - 32) * 2, scale_factor);

  p_Position->x++;

  if (p_Position->x >= (int)(m_MaxPosition.x / scale_factor))
    goto newline;

  if (intstate)
    ArmEnableInterrupts();
  return;

newline:
  {
    INTN PrevRow = p_Position->y;
    INTN MinRow  = GetFbMinRow(scale_factor);
    FbConFlushLine(PrevRow, scale_factor);
    p_Position->y += scale_factor;
    p_Position->x = 0;
    if (p_Position->y < MinRow || p_Position->y >= m_MaxPosition.y - (INTN)scale_factor) {
      p_Position->y = MinRow;
    }
    FbConClearLine(p_Position->y, scale_factor);
    if (intstate)
      ArmEnableInterrupts();
    if (!IsNewlineChar)
      goto paint;
  }
}

void FbConDrawglyph(
    char *pixels, unsigned stride, unsigned bpp, unsigned *glyph,
    unsigned scale_factor)
{
  char *       bg_pixels = pixels;
  unsigned     x, y, i, j, k;
  unsigned     data, temp;
  unsigned int fg_color = m_Color.Foreground;
  unsigned int bg_color = m_Color.Background;
  stride -= FONT_WIDTH * scale_factor;

  for (y = 0; y < FONT_HEIGHT / 2; ++y) {
    for (i = 0; i < scale_factor; i++) {
      for (x = 0; x < FONT_WIDTH; ++x) {
        for (j = 0; j < scale_factor; j++) {
          bg_color = m_Color.Background;
          for (k = 0; k < bpp; k++) {
            *bg_pixels = (unsigned char)bg_color;
            bg_color   = bg_color >> 8;
            bg_pixels++;
          }
        }
      }
      bg_pixels += (stride * bpp);
    }
  }

  for (y = 0; y < FONT_HEIGHT / 2; ++y) {
    for (i = 0; i < scale_factor; i++) {
      for (x = 0; x < FONT_WIDTH; ++x) {
        for (j = 0; j < scale_factor; j++) {
          bg_color = m_Color.Background;
          for (k = 0; k < bpp; k++) {
            *bg_pixels = (unsigned char)bg_color;
            bg_color   = bg_color >> 8;
            bg_pixels++;
          }
        }
      }
      bg_pixels += (stride * bpp);
    }
  }

  data = glyph[0];
  for (y = 0; y < FONT_HEIGHT / 2; ++y) {
    temp = data;
    for (i = 0; i < scale_factor; i++) {
      data = temp;
      for (x = 0; x < FONT_WIDTH; ++x) {
        if (data & 1) {
          for (j = 0; j < scale_factor; j++) {
            fg_color = m_Color.Foreground;
            for (k = 0; k < bpp; k++) {
              *pixels  = (unsigned char)fg_color;
              fg_color = fg_color >> 8;
              pixels++;
            }
          }
        }
        else {
          for (j = 0; j < scale_factor; j++) {
            pixels = pixels + bpp;
          }
        }
        data >>= 1;
      }
      pixels += (stride * bpp);
    }
  }

  data = glyph[1];
  for (y = 0; y < FONT_HEIGHT / 2; ++y) {
    temp = data;
    for (i = 0; i < scale_factor; i++) {
      data = temp;
      for (x = 0; x < FONT_WIDTH; ++x) {
        if (data & 1) {
          for (j = 0; j < scale_factor; j++) {
            fg_color = m_Color.Foreground;
            for (k = 0; k < bpp; k++) {
              *pixels  = (unsigned char)fg_color;
              fg_color = fg_color >> 8;
              pixels++;
            }
          }
        }
        else {
          for (j = 0; j < scale_factor; j++) {
            pixels = pixels + bpp;
          }
        }
        data >>= 1;
      }
      pixels += (stride * bpp);
    }
  }
}

/* TODO: Take stride into account */
void FbConScrollUp(void)
{
  unsigned short *dst   = (void *)DisplayMemoryRegion.Address;
  unsigned short *src   = dst + (gWidth * FONT_HEIGHT);
  unsigned        count = gWidth * (gHeight - FONT_HEIGHT);

  while (count--) {
    *dst++ = *src++;
  }

  count = gWidth * FONT_HEIGHT;
  while (count--) {
    *dst++ = m_Color.Background;
  }

  FbConFlush();
}

void FbConFlush(void)
{
  unsigned total_x, total_y;
  unsigned bytes_per_bpp;

  total_x       = gWidth;
  total_y       = gHeight;
  bytes_per_bpp = (gBpp / 8);

  WriteBackInvalidateDataCacheRange(
      (void *)DisplayMemoryRegion.Address,
      (total_x * total_y * bytes_per_bpp));
}

void FbConFlushLine(INTN Row, unsigned ScaleFactor)
{
  UINTN BytesPerPixel = gBpp / 8;
  UINTN RowBytes      = gWidth * FONT_HEIGHT * BytesPerPixel;
  UINTN TotalFbBytes  = gWidth * gHeight * BytesPerPixel;
  UINTN Offset;
  UINTN Len;

  if (Row < 0) {
    return;
  }

  Offset = (UINTN)Row * RowBytes;
  if (Offset >= TotalFbBytes) {
    return;
  }

  Len = (UINTN)ScaleFactor * RowBytes;
  if (Offset + Len > TotalFbBytes) {
    Len = TotalFbBytes - Offset;
  }

  WriteBackInvalidateDataCacheRange(
      (VOID *)(DisplayMemoryRegion.Address + Offset), Len);
}

void FbConClearLine(INTN Row, unsigned ScaleFactor)
{
  UINTN BytesPerPixel = gBpp / 8;
  UINTN ScanlineBytes = gWidth * BytesPerPixel;
  UINTN StartScanline;
  UINTN ClearScanlines;
  UINTN BarScanlines = 0;
  char *Pixels;

  if (Row < 0 || BytesPerPixel == 0 || gWidth == 0 || gHeight == 0) {
    return;
  }

  StartScanline = (UINTN)Row * FONT_HEIGHT;
  if (StartScanline >= gHeight) {
    return;
  }

  ClearScanlines = (UINTN)ScaleFactor * FONT_HEIGHT;
  if (StartScanline + ClearScanlines > gHeight) {
    ClearScanlines = gHeight - StartScanline;
  }

  Pixels = (char *)DisplayMemoryRegion.Address + StartScanline * ScanlineBytes;
  for (UINTN y = 0; y < ClearScanlines; y++) {
    for (UINTN x = 0; x < gWidth; x++) {
      UINTN Color = FB_BGRA8888_BLACK;
      for (UINTN p = 0; p < BytesPerPixel; p++) {
        *Pixels++ = (unsigned char)Color;
        Color >>= 8;
      }
    }
  }

  if (StartScanline + ClearScanlines < gHeight) {
    BarScanlines = gHeight - (StartScanline + ClearScanlines);
    if (BarScanlines > 2) {
      BarScanlines = 2;
    }
    for (UINTN y = 0; y < BarScanlines; y++) {
      for (UINTN x = 0; x < gWidth; x++) {
        UINTN Color = FB_BGRA8888_CYAN;
        for (UINTN p = 0; p < BytesPerPixel; p++) {
          *Pixels++ = (unsigned char)Color;
          Color >>= 8;
        }
      }
    }
  }

  WriteBackInvalidateDataCacheRange(
      (VOID *)(DisplayMemoryRegion.Address + StartScanline * ScanlineBytes),
      (ClearScanlines + BarScanlines) * ScanlineBytes);
}

STATIC
VOID
FlushRingLogRange(
  IN volatile MU_RING_LOG *Ring,
  IN UINT32                StartIdx,
  IN UINTN                 Count
  )
{
  if (Ring == NULL) {
    return;
  }

  /* Always flush 64-byte header (Magic/WriteIdx/TotalWritten/Capacity) */
  WriteBackDataCacheRange((VOID *)(UINTN)Ring, 64U);

  if (Count == 0) {
    return;
  }
  if (Count >= MU_RING_LOG_CAPACITY) {
    WriteBackDataCacheRange((VOID *)(UINTN)Ring->Data, MU_RING_LOG_CAPACITY);
    return;
  }

  UINTN TailLen = MU_RING_LOG_CAPACITY - (UINTN)StartIdx;
  if (Count <= TailLen) {
    WriteBackDataCacheRange((VOID *)(UINTN)&Ring->Data[StartIdx], Count);
  } else {
    WriteBackDataCacheRange((VOID *)(UINTN)&Ring->Data[StartIdx], TailLen);
    WriteBackDataCacheRange((VOID *)(UINTN)&Ring->Data[0], Count - TailLen);
  }
}

STATIC
VOID
AppendOplusPramBuf(
  IN volatile OPLUS_PRAM_BUF *Buf,
  IN UINT32                   TotalZoneBytes,
  IN CONST UINT8              *Src,
  IN UINTN                    Len
  )
{
  UINT32 Cap;
  UINT32 Start;
  UINT32 Size;
  UINTN  i;

  if (Buf == NULL || Src == NULL || Len == 0 || TotalZoneBytes <= OPLUS_PRAM_HDR_SIZE) {
    return;
  }

  Cap = TotalZoneBytes - OPLUS_PRAM_HDR_SIZE;
  if (Buf->Sig != OPLUS_RAMOOPS_SIG || Buf->Start >= Cap || Buf->Size > Cap) {
    Buf->Sig   = OPLUS_RAMOOPS_SIG;
    Buf->Start = 0U;
    Buf->Size  = 0U;
  }

  Start = Buf->Start;
  Size  = Buf->Size;

  for (i = 0; i < Len; i++) {
    Buf->Data[Start] = Src[i];
    Start++;
    if (Start >= Cap) {
      Start = 0U;
    }
    if (Size < Cap) {
      Size++;
    }
  }

  Buf->Start = Start;
  Buf->Size  = Size;
  MemoryFence();
}

STATIC
VOID
MuRingLogWrite(IN CONST UINT8 *Buffer, IN UINTN NumberOfBytes)
{
  if (Buffer == NULL || NumberOfBytes == 0) {
    return;
  }

  if (mRingLog == NULL && !mRingLogProbed) {
    ARM_MEMORY_REGION_DESCRIPTOR_EX ResvRegion;
    ARM_MEMORY_REGION_DESCRIPTOR_EX KernelLogRegion;
    ARM_MEMORY_REGION_DESCRIPTOR_EX OplusRamoopsRegion;
    mRingLogProbed = TRUE;
    if (!EFI_ERROR(LocateMemoryMapAreaByName("UEFI RESV", &ResvRegion)) &&
        ResvRegion.Length >= 0x10000) {
      mRingLog = (volatile MU_RING_LOG *)(UINTN)ResvRegion.Address;
    }
    if (!EFI_ERROR(LocateMemoryMapAreaByName("Kernel Log", &KernelLogRegion)) &&
        KernelLogRegion.Address != 0 &&
        KernelLogRegion.Length >= 0x120000) {
      mLiveRingLog = (volatile MU_RING_LOG *)(UINTN)(KernelLogRegion.Address + MU_LIVE_RING_OFFSET);
      mPrevRingLog = (volatile MU_RING_LOG *)(UINTN)(KernelLogRegion.Address + MU_PREV_RING_OFFSET);
    }
    if (!EFI_ERROR(LocateMemoryMapAreaByName("Oplus Ramoops", &OplusRamoopsRegion)) &&
        OplusRamoopsRegion.Address != 0 &&
        OplusRamoopsRegion.Length >= OPLUS_RAMOOPS_PMSG_OFFSET + OPLUS_RAMOOPS_PMSG_SIZE) {
      mOplusConsoleBuf = (volatile OPLUS_PRAM_BUF *)(UINTN)OplusRamoopsRegion.Address;
      mOplusPmsgBuf = (volatile OPLUS_PRAM_BUF *)(UINTN)(OplusRamoopsRegion.Address + OPLUS_RAMOOPS_PMSG_OFFSET);
    }
  }

  AppendOplusPramBuf(mOplusConsoleBuf, OPLUS_RAMOOPS_CONSOLE_SIZE, Buffer, NumberOfBytes);
  AppendOplusPramBuf(mOplusPmsgBuf, OPLUS_RAMOOPS_PMSG_SIZE, Buffer, NumberOfBytes);

  if (mRingLog == NULL) {
    return;
  }

  BOOLEAN LiveActive = (mLiveRingLog != NULL &&
                        mLiveRingLog->Magic != MU_RING_LOG_SEALED_MAGIC);

  if (mRingLog->Magic != MU_RING_LOG_MAGIC ||
      mRingLog->Capacity != MU_RING_LOG_CAPACITY) {
    if (LiveActive && mPrevRingLog != NULL &&
        mLiveRingLog->Magic == MU_RING_LOG_MAGIC &&
        mLiveRingLog->Capacity == MU_RING_LOG_CAPACITY &&
        mLiveRingLog->WriteIdx < MU_RING_LOG_CAPACITY &&
        mLiveRingLog->TotalWritten > 0) {
      CONST volatile UINT8 *Src = (CONST volatile UINT8 *)mLiveRingLog;
      volatile UINT8 *Dst       = (volatile UINT8 *)mPrevRingLog;
      for (UINTN j = 0; j < sizeof(MU_RING_LOG); j++) {
        Dst[j] = Src[j];
      }
      mPrevRingLog->Magic = MU_PREV_RING_LOG_MAGIC;
      WriteBackDataCacheRange((VOID *)(UINTN)mPrevRingLog, 0x10000);
    }

    mRingLog->Magic        = MU_RING_LOG_MAGIC;
    mRingLog->WriteIdx     = 0;
    mRingLog->TotalWritten = 0;
    mRingLog->Capacity     = MU_RING_LOG_CAPACITY;
    mRingLog->Data[0]      = 0;

    if (LiveActive) {
      mLiveRingLog->Magic        = MU_RING_LOG_MAGIC;
      mLiveRingLog->WriteIdx     = 0;
      mLiveRingLog->TotalWritten = 0;
      mLiveRingLog->Capacity     = MU_RING_LOG_CAPACITY;
      mLiveRingLog->Data[0]      = 0;
    }
  } else if (LiveActive &&
             (mLiveRingLog->Magic != MU_RING_LOG_MAGIC ||
              mLiveRingLog->Capacity != MU_RING_LOG_CAPACITY ||
              mLiveRingLog->WriteIdx >= MU_RING_LOG_CAPACITY)) {
    mLiveRingLog->Magic        = MU_RING_LOG_MAGIC;
    mLiveRingLog->WriteIdx     = 0;
    mLiveRingLog->TotalWritten = 0;
    mLiveRingLog->Capacity     = MU_RING_LOG_CAPACITY;
    mLiveRingLog->Data[0]      = 0;
  }

  UINT32 RingStartIdx = mRingLog->WriteIdx % MU_RING_LOG_CAPACITY;
  UINT32 LiveStartIdx = LiveActive ? (mLiveRingLog->WriteIdx % MU_RING_LOG_CAPACITY) : 0U;

  for (UINTN i = 0; i < NumberOfBytes; i++) {
    UINT32 Idx = mRingLog->WriteIdx % MU_RING_LOG_CAPACITY;
    mRingLog->Data[Idx]    = Buffer[i];
    mRingLog->WriteIdx     = (Idx + 1U) % MU_RING_LOG_CAPACITY;
    mRingLog->TotalWritten = mRingLog->TotalWritten + 1U;

    if (LiveActive) {
      UINT32 LiveIdx = mLiveRingLog->WriteIdx % MU_RING_LOG_CAPACITY;
      mLiveRingLog->Data[LiveIdx] = Buffer[i];
      mLiveRingLog->WriteIdx      = (LiveIdx + 1U) % MU_RING_LOG_CAPACITY;
      mLiveRingLog->TotalWritten  = mLiveRingLog->TotalWritten + 1U;
    }
  }

  FlushRingLogRange(mRingLog, RingStartIdx, NumberOfBytes);
  if (LiveActive) {
    FlushRingLogRange(mLiveRingLog, LiveStartIdx, NumberOfBytes);
  }
}

UINTN
EFIAPI
SerialPortWrite(IN UINT8 *Buffer, IN UINTN NumberOfBytes)
{
  UINT8 *CONST Final          = &Buffer[NumberOfBytes];
  UINTN        InterruptState = ArmGetInterruptState();
  unsigned     ScaleFactor    = GetFbScaleFactor();

  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return NumberOfBytes;
    }
  }
  if (p_Position == NULL || DisplayMemoryRegion.Address == 0) {
    return NumberOfBytes;
  }

  if (InterruptState)
    ArmDisableInterrupts();

  MuRingLogWrite(Buffer, NumberOfBytes);

  if (!IsScreenLogDisabled()) {
    while (Buffer < Final) {
      FbConPutCharWithFactor(*Buffer++, FBCON_COMMON_MSG, ScaleFactor);
    }
  } else {
    while (Buffer < Final) {
      char c = (char)*Buffer++;
      if (c == '\f') {
        SetFbMinRow(0);
        p_Position->x = 0;
        p_Position->y = 0;
      } else if (c == '\v') {
        INTN BottomThirdRow = ((m_MaxPosition.y * 2) / 3 / (INTN)ScaleFactor) * (INTN)ScaleFactor;
        if (BottomThirdRow < 0 || BottomThirdRow >= m_MaxPosition.y - (INTN)ScaleFactor) {
          BottomThirdRow = 0;
        }
        SetFbMinRow(BottomThirdRow);
        p_Position->x = 0;
        p_Position->y = BottomThirdRow;
      }
    }
  }

  if (InterruptState)
    ArmEnableInterrupts();
  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortWriteCritical(IN UINT8 *Buffer, IN UINTN NumberOfBytes)
{
  UINT8 *CONST Final             = &Buffer[NumberOfBytes];
  UINTN        CurrentForeground;
  UINTN        InterruptState    = ArmGetInterruptState();
  unsigned     ScaleFactor       = GetFbScaleFactor();

  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return NumberOfBytes;
    }
  }
  if (p_Position == NULL || DisplayMemoryRegion.Address == 0) {
    return NumberOfBytes;
  }

  CurrentForeground = m_Color.Foreground;

  if (InterruptState)
    ArmDisableInterrupts();

  MuRingLogWrite(Buffer, NumberOfBytes);

  m_Color.Foreground = FB_BGRA8888_YELLOW;

  while (Buffer < Final) {
    FbConPutCharWithFactor(*Buffer++, FBCON_COMMON_MSG, ScaleFactor);
  }

  m_Color.Foreground = CurrentForeground;

  if (InterruptState)
    ArmEnableInterrupts();
  return NumberOfBytes;
}

UINTN
EFIAPI
SerialPortRead(OUT UINT8 *Buffer, IN UINTN NumberOfBytes) { return 0; }

BOOLEAN
EFIAPI
SerialPortPoll(VOID) { return FALSE; }

RETURN_STATUS
EFIAPI
SerialPortSetControl(IN UINT32 Control) { return RETURN_UNSUPPORTED; }

RETURN_STATUS
EFIAPI
SerialPortGetControl(OUT UINT32 *Control) { return RETURN_UNSUPPORTED; }

RETURN_STATUS
EFIAPI
SerialPortSetAttributes(
    IN OUT UINT64 *BaudRate, IN OUT UINT32 *ReceiveFifoDepth,
    IN OUT UINT32 *Timeout, IN OUT EFI_PARITY_TYPE *Parity,
    IN OUT UINT8 *DataBits, IN OUT EFI_STOP_BITS_TYPE *StopBits)
{
  return RETURN_UNSUPPORTED;
}

UINTN SerialPortFlush(VOID) { return 0; }

VOID
EFIAPI
FbConInitSilentBoot(VOID)
{
  UINTN InterruptState;

  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return;
    }
  }
  if (p_Window == NULL || p_Position == NULL) {
    return;
  }

  InterruptState = ArmGetInterruptState();
  if (InterruptState) {
    ArmDisableInterrupts();
  }

  p_Window->Magic  = FBCON_WIN_MAGIC;
  p_Window->Flags  = FBCON_WIN_FLAG_DISABLE_SCREEN;
  p_Window->MinRow = 0;
  WriteBackDataCacheRange((VOID *)(UINTN)p_Window, sizeof(FBCON_WINDOW));

  p_Position->x = 0;
  p_Position->y = 0;
  WriteBackDataCacheRange((VOID *)(UINTN)p_Position, sizeof(FBCON_POSITION));

  if (InterruptState) {
    ArmEnableInterrupts();
  }
}

VOID
EFIAPI
FbConSetScreenLogEnabled(IN BOOLEAN Enabled)
{
  UINTN    InterruptState;
  UINT32   Flags;
  BOOLEAN  WasDisabled;
  INTN     MinRow;
  unsigned ScaleFactor = GetFbScaleFactor();

  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return;
    }
  }
  if (p_Window == NULL || p_Position == NULL || DisplayMemoryRegion.Address == 0) {
    return;
  }

  InterruptState = ArmGetInterruptState();
  if (InterruptState) {
    ArmDisableInterrupts();
  }

  Flags = (p_Window->Magic == FBCON_WIN_MAGIC) ? p_Window->Flags : 0U;
  WasDisabled = (Flags & FBCON_WIN_FLAG_DISABLE_SCREEN) != 0U;
  MinRow = GetFbMinRow(ScaleFactor);

  if (Enabled) {
    Flags &= ~FBCON_WIN_FLAG_DISABLE_SCREEN;
  } else {
    Flags |= FBCON_WIN_FLAG_DISABLE_SCREEN;
  }

  p_Window->Magic  = FBCON_WIN_MAGIC;
  p_Window->Flags  = Flags;
  p_Window->MinRow = MinRow;
  WriteBackDataCacheRange((VOID *)(UINTN)p_Window, sizeof(FBCON_WINDOW));

  if (!WasDisabled && !Enabled && MinRow > 0) {
    FbConClearRange(MinRow);
  } else if (WasDisabled && Enabled && MinRow > 0) {
    p_Position->x = 0;
    p_Position->y = MinRow;
    FbConClearRange(MinRow);
    FbConClearLine(MinRow, ScaleFactor);
  }

  if (InterruptState) {
    ArmEnableInterrupts();
  }
}

BOOLEAN
EFIAPI
FbConIsScreenLogEnabled(VOID)
{
  if (!m_Initialized) {
    if (RETURN_ERROR(SerialPortInitialize())) {
      return TRUE;
    }
  }
  return !IsScreenLogDisabled();
}

VOID EnableSynchronousSerialPortIO(VOID)
{
  // Already synchronous
}