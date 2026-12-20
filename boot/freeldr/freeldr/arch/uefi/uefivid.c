/*
 * PROJECT:     FreeLoader UEFI Support
 * LICENSE:     GPL-2.0-or-later (https://spdx.org/licenses/GPL-2.0-or-later)
 * PURPOSE:     Video output
 * COPYRIGHT:   Copyright 2022 Justin Miller <justinmiller100@gmail.com>
 */

#include <uefildr.h>
#include <bootlogo.h>
#include "../vidfb.h"
#include <drivers/bootvid/bootgraphics.h>

#include <debug.h>
DBG_DEFAULT_CHANNEL(UI);

/* GLOBALS ********************************************************************/

extern EFI_SYSTEM_TABLE* GlobalSystemTable;
extern EFI_HANDLE GlobalImageHandle;
EFI_GUID EfiGraphicsOutputProtocol = EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID;
EFI_GUID AppleGraphInfoProtocol = APPLE_GRAPH_INFO_PROTOCOL_GUID;

ULONG_PTR VramAddress;
ULONG VramSize;
PCM_FRAMEBUF_DEVICE_DATA FrameBufferData = NULL;

typedef struct _UEFI_BGRT_LOGO
{
    BOOLEAN Valid;
    BOOLEAN TopDown;
    UCHAR Orientation;
    PUCHAR PixelData;
    ULONG Width;
    ULONG Height;
    ULONG RowStride;
    USHORT BitsPerPixel;
    ULONG SourceX;
    ULONG SourceY;
    ULONG PositionX;
    ULONG PositionY;
    ULONG DrawWidth;
    ULONG DrawHeight;
} UEFI_BGRT_LOGO, *PUEFI_BGRT_LOGO;

static UEFI_BGRT_LOGO UefiBgrtLogo = {0};

#define BMP_SIGNATURE 0x4D42
#define BI_RGB        0
#define BI_RLE4       2

#define BGRT_STATUS_ORIENTATION_MASK  (0x3 << 1)
#define BGRT_ORIENTATION_0            0
#define BGRT_ORIENTATION_90           1
#define BGRT_ORIENTATION_180          2
#define BGRT_ORIENTATION_270          3

#include <pshpack1.h>
typedef struct _BMP_FILE_HEADER
{
    USHORT Type;
    ULONG Size;
    USHORT Reserved1;
    USHORT Reserved2;
    ULONG BitsOffset;
} BMP_FILE_HEADER, *PBMP_FILE_HEADER;

typedef struct _BMP_INFO_HEADER
{
    ULONG Size;
    LONG Width;
    LONG Height;
    USHORT Planes;
    USHORT BitCount;
    ULONG Compression;
    ULONG SizeImage;
    LONG XPelsPerMeter;
    LONG YPelsPerMeter;
    ULONG ClrUsed;
    ULONG ClrImportant;
} BMP_INFO_HEADER, *PBMP_INFO_HEADER;
#include <poppack.h>

C_ASSERT(sizeof(BMP_FILE_HEADER) == 14);
C_ASSERT(sizeof(BMP_INFO_HEADER) == 40);

/* FUNCTIONS ******************************************************************/

/* EFI 1.x */
#ifdef EFI_UGA_DRAW_PROTOCOL_GUID

/* NOTE: EFI UGA does not support any other format than 32-bit xRGB, and
 * no direct access to the underlying hardware framebuffer is offered */
C_ASSERT(sizeof(EFI_UGA_PIXEL) == sizeof(ULONG));

#endif /* EFI */

/* UEFI support, see efi/GraphicsOutput.h */
#ifdef EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID // __GRAPHICS_OUTPUT_H__

C_ASSERT(sizeof(EFI_GRAPHICS_OUTPUT_BLT_PIXEL) == sizeof(ULONG));

/**
 * @brief   Maps UEFI GOP pixel format to pixel masks.
 * @see     EFI_PIXEL_BITMASK
 **/
static EFI_PIXEL_BITMASK EfiPixelMasks[] =
{ /* Red,        Green,      Blue,       Reserved */
    {0x000000FF, 0x0000FF00, 0x00FF0000, 0xFF000000},   // PixelRedGreenBlueReserved8BitPerColor
    {0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000},   // PixelBlueGreenRedReserved8BitPerColor
    {0,          0,          0,          0}             // PixelBitMask, PixelBltOnly, ...
};

#endif /* UEFI */

BOOLEAN
UefiCalculateBmpRowStride(
    _In_ ULONG Width,
    _In_ USHORT BitsPerPixel,
    _Out_ PULONG RowStride)
{
    ULONGLONG BitsPerRow, Stride;

    BitsPerRow = (ULONGLONG)Width * BitsPerPixel;
    Stride = ((BitsPerRow + 31) / 32) * 4;
    if (Stride > MAXULONG)
        return FALSE;

    *RowStride = (ULONG)Stride;
    return TRUE;
}

static
VOID
UefiPrepareCenteredLogoAxis(
    _In_ ULONG BitmapSize,
    _In_ ULONG ScreenSize,
    _Out_ PULONG SourceOffset,
    _Out_ PULONG DestinationOffset,
    _Out_ PULONG DrawSize)
{
    if (BitmapSize >= ScreenSize)
    {
        *SourceOffset = (BitmapSize - ScreenSize) / 2;
        *DestinationOffset = 0;
        *DrawSize = ScreenSize;
        return;
    }

    *SourceOffset = 0;
    *DrawSize = BitmapSize;
    *DestinationOffset = (ScreenSize - BitmapSize) / 2;
}

static
VOID
UefiPreparePositionedLogoAxis(
    _In_ ULONG BitmapSize,
    _In_ ULONG ScreenSize,
    _In_ ULONG RequestedOffset,
    _Out_ PULONG SourceOffset,
    _Out_ PULONG DestinationOffset,
    _Out_ PULONG DrawSize)
{
    *SourceOffset = 0;
    *DestinationOffset = RequestedOffset;

    if (RequestedOffset >= ScreenSize)
    {
        *DrawSize = 0;
        return;
    }

    *DrawSize = min(BitmapSize, ScreenSize - RequestedOffset);
}

static
VOID
UefiGetRotatedLogoSize(
    _In_ PUEFI_BGRT_LOGO Logo,
    _Out_ PULONG Width,
    _Out_ PULONG Height)
{
    if ((Logo->Orientation == BGRT_ORIENTATION_90) ||
        (Logo->Orientation == BGRT_ORIENTATION_270))
    {
        *Width = Logo->Height;
        *Height = Logo->Width;
        return;
    }

    *Width = Logo->Width;
    *Height = Logo->Height;
}

static
VOID
UefiGetLogoSourceCoordinates(
    _In_ PUEFI_BGRT_LOGO Logo,
    _In_ ULONG X,
    _In_ ULONG Y,
    _Out_ PULONG SourceX,
    _Out_ PULONG SourceY)
{
    switch (Logo->Orientation)
    {
        case BGRT_ORIENTATION_90:
            *SourceX = Y;
            *SourceY = Logo->Height - 1 - X;
            break;

        case BGRT_ORIENTATION_180:
            *SourceX = Logo->Width - 1 - X;
            *SourceY = Logo->Height - 1 - Y;
            break;

        case BGRT_ORIENTATION_270:
            *SourceX = Logo->Width - 1 - Y;
            *SourceY = X;
            break;

        case BGRT_ORIENTATION_0:
        default:
            *SourceX = X;
            *SourceY = Y;
            break;
    }
}

static
__inline
PUCHAR
UefiGetLogoPixelAddress(
    _In_ PUEFI_BGRT_LOGO Logo,
    _In_ ULONG X,
    _In_ ULONG Y)
{
    ULONG SourceRowIndex;

    SourceRowIndex = (Logo->TopDown ? Y : (Logo->Height - 1 - Y));
    return Logo->PixelData +
           SourceRowIndex * Logo->RowStride +
           X * (Logo->BitsPerPixel / 8);
}

static BOOLEAN
UefiParseBitmap(PBMP_FILE_HEADER FileHeader, SIZE_T Available)
{
    PBMP_INFO_HEADER InfoHeader;
    ULONG RowStride, HeaderSize;
    ULONG Width, Height;
    ULONGLONG ImageSize;
    LONGLONG SignedHeight;

    if (Available < sizeof(*FileHeader) || FileHeader->Size > Available)
        return FALSE;

    if (FileHeader->Type != BMP_SIGNATURE)
    {
        WARN("BGRT logo does not contain a BMP signature\n");
        return FALSE;
    }

    if (FileHeader->Size < sizeof(*FileHeader) + sizeof(*InfoHeader))
    {
        WARN("BGRT BMP is too small for a BITMAPINFOHEADER (%lu)\n",
             FileHeader->Size);
        return FALSE;
    }

    InfoHeader = (PBMP_INFO_HEADER)(FileHeader + 1);
    if ((InfoHeader->Size < sizeof(*InfoHeader)) ||
        (InfoHeader->Size > FileHeader->Size - sizeof(*FileHeader)))
    {
        WARN("Unsupported BMP info header size %lu\n", InfoHeader->Size);
        return FALSE;
    }

    SignedHeight = (LONGLONG)InfoHeader->Height;
    if ((InfoHeader->Width <= 0) || (SignedHeight == 0))
    {
        WARN("Unsupported BMP dimensions %ld x %ld\n",
             InfoHeader->Width, InfoHeader->Height);
        return FALSE;
    }

    if (InfoHeader->Planes != 1)
    {
        WARN("Unsupported BMP plane count %u\n", InfoHeader->Planes);
        return FALSE;
    }

    if ((InfoHeader->BitCount != 24) && (InfoHeader->BitCount != 32))
    {
        WARN("Unsupported BMP bit depth %u\n", InfoHeader->BitCount);
        return FALSE;
    }

    if (InfoHeader->Compression != BI_RGB)
    {
        WARN("Unsupported BMP compression %lu\n", InfoHeader->Compression);
        return FALSE;
    }

    Width = (ULONG)InfoHeader->Width;
    Height = (ULONG)ABS(SignedHeight);

    if (!UefiCalculateBmpRowStride(Width, InfoHeader->BitCount, &RowStride))
    {
        WARN("BMP row stride overflows\n");
        return FALSE;
    }

    if (InfoHeader->Size > MAXULONG - sizeof(*FileHeader))
    {
        WARN("BMP header size overflows\n");
        return FALSE;
    }

    HeaderSize = sizeof(*FileHeader) + InfoHeader->Size;
    ImageSize = (ULONGLONG)RowStride * Height;

    if ((FileHeader->BitsOffset < HeaderSize) ||
        (FileHeader->Size < FileHeader->BitsOffset) ||
        (ImageSize > (ULONGLONG)FileHeader->Size - FileHeader->BitsOffset))
    {
        WARN("BGRT BMP image bounds are invalid\n");
        return FALSE;
    }

    UefiBgrtLogo.Valid = TRUE;
    UefiBgrtLogo.TopDown = (SignedHeight < 0);
    UefiBgrtLogo.PixelData = (PUCHAR)FileHeader + FileHeader->BitsOffset;
    UefiBgrtLogo.Width = Width;
    UefiBgrtLogo.Height = Height;
    UefiBgrtLogo.RowStride = RowStride;
    UefiBgrtLogo.BitsPerPixel = InfoHeader->BitCount;
    return TRUE;
}

/* Bound all BMP reads by the firmware descriptor containing the image. */
static SIZE_T
UefiImageBytes(ULONGLONG Address)
{
    EFI_BOOT_SERVICES *Services = GlobalSystemTable->BootServices;
    EFI_MEMORY_DESCRIPTOR *Map = NULL, *Entry;
    UINTN Size = 0, Key, Stride, Offset;
    UINT32 Version;
    SIZE_T Available = 0;

    if (Services->GetMemoryMap(&Size, NULL, &Key, &Stride, &Version) != EFI_BUFFER_TOO_SMALL)
        return 0;

    Size += 2 * Stride;
    if (EFI_ERROR(Services->AllocatePool(EfiLoaderData, Size, (VOID **)&Map)))
        return 0;

    if (!EFI_ERROR(Services->GetMemoryMap(&Size, Map, &Key, &Stride, &Version)))
    {
        for (Offset = 0; Offset < Size; Offset += Stride)
        {
            ULONGLONG Length, Delta;
            Entry = (EFI_MEMORY_DESCRIPTOR *)((PUCHAR)Map + Offset);
            if (Entry->Type != EfiBootServicesData && Entry->Type != EfiACPIReclaimMemory &&
                Entry->Type != EfiACPIMemoryNVS && Entry->Type != EfiConventionalMemory &&
                Entry->Type != EfiLoaderData && Entry->Type != EfiRuntimeServicesData)
            {
                continue;
            }

            Length = Entry->NumberOfPages << EFI_PAGE_SHIFT;
            Delta = Address - Entry->PhysicalStart;
            if (Delta < Length)
            {
                Available = (SIZE_T)min(Length - Delta, MAXULONG_PTR - Address);
                break;
            }
        }
    }
    Services->FreePool(Map);
    return Available;
}

static
VOID
UefiInitializeBgrtLogo(VOID)
{
    PBGRT_TABLE BgrtTable;
    PBMP_FILE_HEADER FileHeader;
    SIZE_T Available;
    ULONG RotatedWidth, RotatedHeight;
    BOOLEAN UseFirmwarePlacement;
    UCHAR Checksum = 0;

    RtlZeroMemory(&UefiBgrtLogo, sizeof(UefiBgrtLogo));

    if ((FrameBufferData == NULL) ||
        (FrameBufferData->ScreenWidth == 0) ||
        (FrameBufferData->ScreenHeight == 0))
    {
        return;
    }

    BgrtTable = (PBGRT_TABLE)UefiFindAcpiTable(BGRT_SIGNATURE);
    if (BgrtTable == NULL)
    {
        TRACE("No BGRT table found\n");
        return;
    }

    if (BgrtTable->Header.Length != sizeof(*BgrtTable) || BgrtTable->Version != 1)
    {
        WARN("Unsupported BGRT size or version\n");
        return;
    }

    for (ULONG i = 0; i < sizeof(*BgrtTable); ++i)
        Checksum += ((PUCHAR)BgrtTable)[i];
    if (Checksum != 0)
        return;

    if ((BgrtTable->Status & BGRT_STATUS_IMAGE_VALID) == 0)
    {
        TRACE("BGRT image is not marked valid\n");
        return;
    }

    if (BgrtTable->ImageType != BgrtImageTypeBitmap)
    {
        WARN("Unsupported BGRT image type %u\n", BgrtTable->ImageType);
        return;
    }

    if ((BgrtTable->LogoAddress == 0) ||
        (BgrtTable->LogoAddress != (ULONGLONG)(ULONG_PTR)BgrtTable->LogoAddress))
    {
        WARN("Unsupported BGRT logo address 0x%llx\n", BgrtTable->LogoAddress);
        return;
    }

    FileHeader = (PBMP_FILE_HEADER)(ULONG_PTR)BgrtTable->LogoAddress;
    Available = UefiImageBytes(BgrtTable->LogoAddress);
    if (!UefiParseBitmap(FileHeader, Available))
        return;

    UefiBgrtLogo.Orientation =
        (UCHAR)((BgrtTable->Status & BGRT_STATUS_ORIENTATION_MASK) >> 1);

    UefiGetRotatedLogoSize(&UefiBgrtLogo, &RotatedWidth, &RotatedHeight);

    UseFirmwarePlacement =
        (RotatedWidth <= FrameBufferData->ScreenWidth) &&
        (RotatedHeight <= FrameBufferData->ScreenHeight) &&
        (BgrtTable->OffsetX <= FrameBufferData->ScreenWidth - RotatedWidth) &&
        (BgrtTable->OffsetY <= FrameBufferData->ScreenHeight - RotatedHeight);

    if (UseFirmwarePlacement)
    {
        UefiPreparePositionedLogoAxis(RotatedWidth,
                                      FrameBufferData->ScreenWidth,
                                      BgrtTable->OffsetX,
                                      &UefiBgrtLogo.SourceX,
                                      &UefiBgrtLogo.PositionX,
                                      &UefiBgrtLogo.DrawWidth);

        UefiPreparePositionedLogoAxis(RotatedHeight,
                                      FrameBufferData->ScreenHeight,
                                      BgrtTable->OffsetY,
                                      &UefiBgrtLogo.SourceY,
                                      &UefiBgrtLogo.PositionY,
                                      &UefiBgrtLogo.DrawHeight);
    }
    else
    {
        UefiPrepareCenteredLogoAxis(RotatedWidth,
                                    FrameBufferData->ScreenWidth,
                                    &UefiBgrtLogo.SourceX,
                                    &UefiBgrtLogo.PositionX,
                                    &UefiBgrtLogo.DrawWidth);

        UefiPrepareCenteredLogoAxis(RotatedHeight,
                                    FrameBufferData->ScreenHeight,
                                    &UefiBgrtLogo.SourceY,
                                    &UefiBgrtLogo.PositionY,
                                    &UefiBgrtLogo.DrawHeight);
    }

    TRACE("BGRT logo ready: %lux%lu rot=%u @ (%lu,%lu), crop (%lu,%lu) -> %lux%lu\n",
          UefiBgrtLogo.Width, UefiBgrtLogo.Height,
          UefiBgrtLogo.Orientation * 90,
          UefiBgrtLogo.PositionX, UefiBgrtLogo.PositionY,
          UefiBgrtLogo.SourceX, UefiBgrtLogo.SourceY,
          UefiBgrtLogo.DrawWidth, UefiBgrtLogo.DrawHeight);
}

static VOID
UefiBlitLogo(PUCHAR Destination, ULONG Pitch)
{
    ULONG Bytes = FrameBufferData->BitsPerPixel / 8;
    ULONG Row, Col;

    for (Row = 0; Row < UefiBgrtLogo.DrawHeight; ++Row)
    {
        for (Col = 0; Col < UefiBgrtLogo.DrawWidth; ++Col)
        {
            ULONG SourceX, SourceY;
            PUCHAR SourcePixel;

            UefiGetLogoSourceCoordinates(&UefiBgrtLogo,
                                         UefiBgrtLogo.SourceX + Col,
                                         UefiBgrtLogo.SourceY + Row,
                                         &SourceX,
                                         &SourceY);

            SourcePixel = UefiGetLogoPixelAddress(&UefiBgrtLogo, SourceX, SourceY);

            BootStorePixel(Destination + Col * Bytes, Bytes,
                           BootPackRgb(FrameBufferData, SourcePixel[2], SourcePixel[1], SourcePixel[0]));
        }
        Destination += Pitch;
    }
}

static PLOADER_BOOT_GRAPHICS
UefiAllocateBootGraphics(ULONG Width, ULONG Height)
{
    PLOADER_BOOT_GRAPHICS Graphics;
    ULONG Bytes = FrameBufferData->BitsPerPixel / 8;
    SIZE_T Length;

    /* VidFbInitializeVideo has checked that the entire display fits in VRAM. */
    if (!Width || !Height ||
        Width > FrameBufferData->ScreenWidth || Height > FrameBufferData->ScreenHeight)
    {
        return NULL;
    }

    Length = (SIZE_T)Width * Bytes * Height;
    if (Length > MAXULONG_PTR - sizeof(*Graphics) - PAGE_SIZE)
        return NULL;

    Graphics = MmAllocateMemoryWithType(sizeof(*Graphics) + Length, LoaderOsloaderHeap);
    if (!Graphics)
        return NULL;

    Graphics->Display = *FrameBufferData;
    Graphics->FrameBuffer = NULL;
    Graphics->Width = Width;
    Graphics->Height = Height;
    return Graphics;
}

static BOOLEAN
UefiDecodeLogoPixels(
    _Inout_ PLOADER_BOOT_GRAPHICS Graphics,
    _In_reads_bytes_(Length) const UCHAR *Data,
    _In_ ULONG Length,
    _In_reads_(Colors) const ULONG *Palette,
    _In_ ULONG Colors,
    _In_ ULONG Scale,
    _In_ BOOLEAN TopDown,
    _In_ BOOLEAN Compressed)
{
    ULONG Width = Graphics->Width / Scale, Height = Graphics->Height / Scale;
    ULONG Bytes = Graphics->Display.BitsPerPixel / 8;
    ULONG Pitch = Graphics->Width * Bytes;
    ULONG X = 0, Y = 0, Stride;

    if (Compressed)
    {
        /* Deltas and short rows leave pixels at palette index zero. */
        for (ULONG i = 0; i < Pitch * Graphics->Height; i += Bytes)
            BootStorePixel(Graphics->Pixels + i, Bytes, Palette[0]);
    }
    else if (!UefiCalculateBmpRowStride(Width, 4, &Stride) || Height > Length / Stride)
    {
        return FALSE;
    }

    for (;;)
    {
        const UCHAR *Run;
        ULONG Count, Row;
        BOOLEAN Encoded = FALSE;

        if (!Compressed)
        {
            if (Y == Height)
                return TRUE;
            Run = Data + Y * Stride;
            Count = Width;
        }
        else
        {
            if (Length < 2)
                return FALSE;

            Count = Data[0];
            Run = Data + 1;
            Data += 2;
            Length -= 2;
            if (Count)
            {
                Encoded = TRUE;
            }
            else if (*Run == 1)
            {
                return TRUE;
            }
            else if (*Run == 0)
            {
                if (Y >= Height)
                    return FALSE;
                X = 0;
                ++Y;
                continue;
            }
            else if (*Run == 2)
            {
                if (Length < 2 || Data[0] >= Width - X || Data[1] >= Height - Y)
                    return FALSE;
                X += Data[0];
                Y += Data[1];
                Data += 2;
                Length -= 2;
                continue;
            }
            else
            {
                /* Absolute runs are padded to a word boundary. */
                ULONG Size = ((*Run + 3) / 4) * 2;

                if (Size > Length)
                    return FALSE;
                Count = *Run;
                Run = Data;
                Data += Size;
                Length -= Size;
            }
        }

        if (Y >= Height || Count > Width - X)
            return FALSE;

        Row = (TopDown ? Y : Height - 1 - Y) * Scale;
        for (ULONG i = 0; i < Count; ++i, ++X)
        {
            UCHAR Pair = Run[Encoded ? 0 : i / 2];
            ULONG Index = (i & 1) ? (Pair & 0x0F) : (Pair >> 4);
            PUCHAR Pixel = Graphics->Pixels + Row * Pitch + X * Scale * Bytes;

            if (Index >= Colors)
                return FALSE;
            for (ULONG j = 0; j < Scale; ++j)
            {
                for (ULONG k = 0; k < Scale; ++k)
                    BootStorePixel(Pixel + j * Pitch + k * Bytes, Bytes, Palette[Index]);
            }
        }

        if (!Compressed)
        {
            X = 0;
            ++Y;
        }
    }
}

static PLOADER_BOOT_GRAPHICS
UefiDrawReactOsLogo(_In_reads_bytes_(Length) const UCHAR *Data, _In_ SIZE_T Length)
{
    const BMP_FILE_HEADER *File = (const BMP_FILE_HEADER *)Data;
    const BMP_INFO_HEADER *Info;
    PLOADER_BOOT_GRAPHICS Graphics;
    ULONG ScreenWidth = FrameBufferData->ScreenWidth;
    ULONG ScreenHeight = FrameBufferData->ScreenHeight;
    ULONG HeaderSize, ImageSize, Palette[16], Colors;
    ULONG Width, Height, Scale, Center;

    if (Length < sizeof(*File) + sizeof(*Info) ||
        File->Type != BMP_SIGNATURE || File->Size > Length ||
        File->BitsOffset < sizeof(*File) + sizeof(*Info) ||
        File->BitsOffset > File->Size)
    {
        return NULL;
    }

    Info = (const BMP_INFO_HEADER *)(File + 1);
    if (Info->Size < sizeof(*Info) || Info->Size > File->BitsOffset - sizeof(*File) ||
        Info->Width <= 0 || !Info->Height || Info->Planes != 1 || Info->BitCount != 4 ||
        (Info->Compression != BI_RGB && Info->Compression != BI_RLE4))
    {
        return NULL;
    }

    HeaderSize = sizeof(*File) + Info->Size;
    Colors = Info->ClrUsed ? Info->ClrUsed : RTL_NUMBER_OF(Palette);
    ImageSize = File->Size - File->BitsOffset;
    if (Colors > RTL_NUMBER_OF(Palette) || Colors > (File->BitsOffset - HeaderSize) / 4 ||
        Info->SizeImage > ImageSize)
    {
        return NULL;
    }
    if (Info->SizeImage)
        ImageSize = Info->SizeImage;

    Scale = max(1ul, min(ScreenWidth / 1280, ScreenHeight / 960));
    Width = Info->Width;
    Height = (ULONG)ABS((LONGLONG)Info->Height);
    if (Width > ScreenWidth / Scale || Height > ScreenHeight / Scale)
        return NULL;

    Width *= Scale;
    Height *= Scale;
    Graphics = UefiAllocateBootGraphics(Width, Height);
    if (!Graphics)
        return NULL;

    for (ULONG i = 0; i < Colors; ++i)
    {
        const UCHAR *Entry = Data + HeaderSize + 4 * i;
        Palette[i] = BootPackRgb(FrameBufferData, Entry[2], Entry[1], Entry[0]);
    }

    if (!UefiDecodeLogoPixels(Graphics, Data + File->BitsOffset, ImageSize,
                              Palette, Colors, Scale, Info->Height < 0,
                              Info->Compression == BI_RLE4))
    {
        MmFreeMemory(Graphics);
        return NULL;
    }

    Center = (ULONG)((ULONGLONG)ScreenHeight * 2 / 5);
    Graphics->Left = (ScreenWidth - Width) / 2;
    Graphics->Top = (Center > Height / 2) ? min(Center - Height / 2, ScreenHeight - Height) : 0;
    return Graphics;
}

PLOADER_BOOT_GRAPHICS
UefiPrepareBootGraphics(VOID)
{
    PLOADER_BOOT_GRAPHICS Graphics;
    ULONG Bytes, Pitch, Row, Stride;
    PUCHAR Destination;

    if (!FrameBufferData || !VramAddress)
        return NULL;

    Bytes = FrameBufferData->BitsPerPixel / 8;
    Pitch = FrameBufferData->PixelsPerScanLine * Bytes;
    if (UefiBgrtLogo.Valid)
    {
        Graphics = UefiAllocateBootGraphics(UefiBgrtLogo.DrawWidth, UefiBgrtLogo.DrawHeight);
        if (!Graphics)
            return NULL;

        Graphics->Left = UefiBgrtLogo.PositionX;
        Graphics->Top = UefiBgrtLogo.PositionY;
        UefiBlitLogo(Graphics->Pixels, Graphics->Width * Bytes);
    }
    else
    {
        Graphics = UefiDrawReactOsLogo(BootReactOsLogo, sizeof(BootReactOsLogo));
        if (!Graphics)
            return NULL;
    }

    RtlZeroMemory((PVOID)VramAddress, Pitch * FrameBufferData->ScreenHeight);
    Destination = (PUCHAR)VramAddress + Graphics->Top * Pitch + Graphics->Left * Bytes;
    Stride = Graphics->Width * Bytes;
    for (Row = 0; Row < Graphics->Height; ++Row)
    {
        RtlCopyMemory(Destination, Graphics->Pixels + Row * Stride, Stride);
        Destination += Pitch;
    }
    return Graphics;
}

static
EFI_STATUS
UefiInitializeGop(VOID)
{
    EFI_STATUS Status;
    EFI_GRAPHICS_OUTPUT_PROTOCOL* gop = NULL;

    EFI_GRAPHICS_PIXEL_FORMAT PixelFormat;
    EFI_PIXEL_BITMASK* pPixelBitmask;
    ULONG BitsPerPixel;

    Status = GlobalSystemTable->BootServices->LocateProtocol(&EfiGraphicsOutputProtocol, 0, (void**)&gop);
    if (Status != EFI_SUCCESS)
    {
        TRACE("Failed to find GOP with status %d\n", Status);
        return Status;
    }

    /* Keep the firmware mode and the coordinate system used by BGRT. */
    if (!gop->Mode || !gop->Mode->Info || !gop->Mode->FrameBufferBase ||
        gop->Mode->FrameBufferSize > MAXULONG ||
        gop->Mode->FrameBufferBase > MAXULONG_PTR - gop->Mode->FrameBufferSize)
        return EFI_UNSUPPORTED;

    /* Physical format of the pixel */
    PixelFormat = gop->Mode->Info->PixelFormat;
    switch (PixelFormat)
    {
        case PixelRedGreenBlueReserved8BitPerColor:
        case PixelBlueGreenRedReserved8BitPerColor:
        {
            pPixelBitmask = &EfiPixelMasks[PixelFormat];
            BitsPerPixel = RTL_BITS_OF(EFI_GRAPHICS_OUTPUT_BLT_PIXEL);
            break;
        }

        case PixelBitMask:
        {
            /*
             * When the GOP pixel format is given by PixelBitMask, the pixel
             * element size _may be_ different from 4 bytes.
             * See UEFI Spec Rev.2.10 Section 12.9 "Graphics Output Protocol":
             * example code "GetPixelElementSize()" function.
             */
            ULONG Mask;

            pPixelBitmask = &gop->Mode->Info->PixelInformation;
            Mask = pPixelBitmask->RedMask | pPixelBitmask->GreenMask |
                   pPixelBitmask->BlueMask | pPixelBitmask->ReservedMask;
            if (Mask <= 0xff || !pPixelBitmask->RedMask ||
                !pPixelBitmask->GreenMask || !pPixelBitmask->BlueMask)
            {
                return EFI_UNSUPPORTED;
            }
            BitsPerPixel = (Mask > 0xffffff) ? 32 : (Mask > 0xffff) ? 24 : 16;
            break;
        }

        case PixelBltOnly:
        default:
        {
            ERR("Unsupported UEFI GOP format %lu\n", PixelFormat);
            pPixelBitmask = NULL;
            BitsPerPixel = 0;
            break;
        }
    }

    VramAddress = (ULONG_PTR)gop->Mode->FrameBufferBase;
    VramSize = gop->Mode->FrameBufferSize;
    if (!VidFbInitializeVideo(&FrameBufferData,
                              VramAddress,
                              VramSize,
                              gop->Mode->Info->HorizontalResolution,
                              gop->Mode->Info->VerticalResolution,
                              gop->Mode->Info->PixelsPerScanLine,
                              BitsPerPixel,
                              (PPIXEL_BITMASK)pPixelBitmask))
    {
        ERR("Couldn't initialize video framebuffer\n");
        Status = EFI_UNSUPPORTED;
    }
    else
    {
        UefiInitializeBgrtLogo();
    }
    return Status;
}

static
EFI_STATUS
UefiInitializeAppleGraphics(VOID)
{
    EFI_STATUS Status;
    APPLE_GRAPH_INFO_PROTOCOL *AppleGraph = NULL;
    EFI_PIXEL_BITMASK* pPixelBitmask;

    UINT64 BaseAddress, FrameBufferSize;
    UINT32 BytesPerRow, Width, Height, Depth;

    Status = GlobalSystemTable->BootServices->LocateProtocol(&AppleGraphInfoProtocol, 0, (VOID**)&AppleGraph);
    if (Status != EFI_SUCCESS)
    {
        TRACE("Failed to find Apple Graphics Info with status %d\n", Status);
        return Status;
    }

    Status = AppleGraph->GetInfo(AppleGraph,
                                 &BaseAddress,
                                 &FrameBufferSize,
                                 &BytesPerRow,
                                 &Width,
                                 &Height,
                                 &Depth);

    if (Status != EFI_SUCCESS)
    {
        ERR("Failed to get graphics info from Apple Scren Info: %d\n", Status);
        return Status;
    }

    /* All devices requiring Apple Graphics Info use PixelBlueGreenRedReserved8BitPerColor. */
    pPixelBitmask = &EfiPixelMasks[PixelBlueGreenRedReserved8BitPerColor];

    if (!BaseAddress || FrameBufferSize > MAXULONG || BaseAddress > MAXULONG_PTR - FrameBufferSize ||
        Depth != 32)
    {
        return EFI_UNSUPPORTED;
    }

    VramAddress = (ULONG_PTR)BaseAddress;
    VramSize = (ULONG)FrameBufferSize;
    if (!VidFbInitializeVideo(&FrameBufferData,
                              VramAddress,
                              VramSize,
                              Width,
                              Height,
                              (BytesPerRow / 4),
                              Depth,
                              (PPIXEL_BITMASK)pPixelBitmask))
    {
        ERR("Couldn't initialize video framebuffer\n");
        Status = EFI_UNSUPPORTED;
    }
    else
    {
        UefiInitializeBgrtLogo();
    }

    return Status;
}

EFI_STATUS
UefiInitializeVideo(VOID)
{
    EFI_STATUS Status;

    /* First, try GOP */
    Status = UefiInitializeGop();
    if (Status == EFI_SUCCESS)
        return Status;

    /* Try Apple Graphics Info if that fails */
    TRACE("Failed to detect GOP, trying Apple Graphics Info\n");
    Status = UefiInitializeAppleGraphics();
    if (Status == EFI_SUCCESS)
        return Status;

    /* Firmware may expose only a serial terminal or a BLT-only display. */
    return UefiInitializeTextConsole();
}


VOID
UefiVideoClearScreen(UCHAR Attr)
{
    FbConsClearScreen(Attr);
}

VOID
UefiVideoPutChar(int Ch, UCHAR Attr, unsigned X, unsigned Y)
{
    FbConsPutChar(Ch, Attr, X, Y);
}

VOID
UefiVideoGetDisplaySize(PULONG Width, PULONG Height, PULONG Depth)
{
    FbConsGetDisplaySize(Width, Height, Depth);
}

VIDEODISPLAYMODE
UefiVideoSetDisplayMode(PCSTR DisplayMode, BOOLEAN Init)
{
    /* We only have one mode, semi-text */
    return VideoTextMode;
}

ULONG
UefiVideoGetBufferSize(VOID)
{
    return FbConsGetBufferSize();
}

VOID
UefiVideoCopyOffScreenBufferToVRAM(PVOID Buffer)
{
    FbConsCopyOffScreenBufferToVRAM(Buffer);
    if (UefiBgrtLogo.Valid && UiProgressBar.Show)
    {
        ULONG Bytes = FrameBufferData->BitsPerPixel / 8;
        ULONG Pitch = FrameBufferData->PixelsPerScanLine * Bytes;
        UefiBlitLogo((PUCHAR)VramAddress + UefiBgrtLogo.PositionY * Pitch +
                     UefiBgrtLogo.PositionX * Bytes, Pitch);
    }
}

VOID
UefiVideoSetTextCursorPosition(UCHAR X, UCHAR Y)
{
    /* We don't have a cursor yet */
}

VOID
UefiVideoHideShowTextCursor(BOOLEAN Show)
{
    /* We don't have a cursor yet */
}

BOOLEAN
UefiVideoIsPaletteFixed(VOID)
{
    return 0;
}

VOID
UefiVideoSetPaletteColor(UCHAR Color, UCHAR Red,
                         UCHAR Green, UCHAR Blue)
{
    /* Not supported */
}

VOID
UefiVideoGetPaletteColor(UCHAR Color, UCHAR* Red,
                         UCHAR* Green, UCHAR* Blue)
{
    /* Not supported */
}
