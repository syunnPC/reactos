/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <uchar.h>
#include "../exfat.h"

static EXFAT_VOLUME Volume;
static FILE *Image;
static unsigned int Sector;
static int FailWrite;

NTSTATUS
ExfatTransfer(EXFAT_VOLUME *V, BOOLEAN Write, ULONGLONG Offset, ULONG Length, PVOID Buffer)
{
    assert(V == &Volume && Offset % Sector == 0 && Length % Sector == 0);
    if (Write && FailWrite && --FailWrite == 0)
        return STATUS_IO_DEVICE_ERROR;
    assert(!fseeko(Image, Offset, SEEK_SET));
    if (Write)
        assert(fwrite(Buffer, 1, Length, Image) == Length);
    else
        assert(fread(Buffer, 1, Length, Image) == Length);
    return STATUS_SUCCESS;
}

NTSTATUS
ExfatSync(EXFAT_VOLUME *V)
{
    assert(V == &Volume);
    assert(!fflush(Image));
    return STATUS_SUCCESS;
}

VOID
ExfatNow(UCHAR *Time, UCHAR *Ticks, UCHAR *Zone)
{
    ExfatPut32(Time, 0x58210000);
    *Ticks = 0;
    *Zone = 0x80;
}

#define NAME(s) u##s, (sizeof(u##s) / 2 - 1)
#define OK(x) do { NTSTATUS Status = (x); if (!NT_SUCCESS(Status)) { \
    fprintf(stderr, "line %d: %s returned %08x\n", __LINE__, #x, (unsigned)Status); abort(); } } while (0)

static void
Mount(void)
{
    memset(&Volume, 0, sizeof(Volume));
    OK(ExfatMount(&Volume, Sector));
    assert(Volume.LabelLength == 4 && !memcmp(Volume.Label, u"Test", 8));
}

static void
CheckBoot(void)
{
    UCHAR *Boot = malloc(Sector * 24);
    EXFAT_NODE File;

    assert(Boot);
    assert(!fseeko(Image, 0, SEEK_SET));
    assert(fread(Boot, Sector, 24, Image) == 24);
    Boot[120] ^= 1;
    OK(ExfatTransfer(&Volume, TRUE, 0, Sector, Boot));
    Mount();
    assert(Volume.ReadOnly);
    assert(ExfatCreate(&Volume, &Volume.Root, NAME("broken"), 0, &File) == STATUS_MEDIA_WRITE_PROTECTED);
    Boot[Sector * 12 + 120] ^= 1;
    OK(ExfatTransfer(&Volume, TRUE, 0, Sector * 24, Boot));
    memset(&Volume, 0, sizeof(Volume));
    assert(ExfatMount(&Volume, Sector) == STATUS_UNRECOGNIZED_VOLUME);
    Boot[Sector * 12 + 120] ^= 1;
    Boot[120] ^= 1;
    OK(ExfatTransfer(&Volume, TRUE, 0, Sector * 24, Boot));
    free(Boot);
    Mount();
}

static void
CheckLargeFile(void)
{
    EXFAT_NODE File;
    ULONG Done, Free, After;
    UCHAR Data[8];
    ULONGLONG Size = (1ULL << 32) + 111;

    OK(ExfatFreeCount(&Volume, &Free));
    OK(ExfatCreate(&Volume, &Volume.Root, NAME("large.bin"), 0, &File));
    assert(ExfatResize(&Volume, &File, (ULONGLONG)(Free + 1) * Volume.ClusterSize) == STATUS_DISK_FULL);
    OK(ExfatFreeCount(&Volume, &After));
    assert(After == Free && File.Stream.Length == 0);
    OK(ExfatResize(&Volume, &File, Size));
    OK(ExfatFlush(&Volume));
    Mount();
    OK(ExfatLookup(&Volume, &Volume.Root, NAME("large.bin"), &File));
    assert(File.Stream.Length == Size && File.Stream.Valid == 0);
    memset(Data, 1, sizeof(Data));
    OK(ExfatRead(&Volume, &File, Size - 3, Data, sizeof(Data), &Done));
    assert(Done == 3 && !Data[0] && !Data[1] && !Data[2]);
    OK(ExfatDelete(&Volume, &File));
    OK(ExfatFreeCount(&Volume, &After));
    assert(After == Free);
    OK(ExfatFlush(&Volume));
}

static void
CheckFailures(void)
{
    EXFAT_NODE File;
    ULONG Free, After, Done;
    NTSTATUS Status;
    int i;

    OK(ExfatCreate(&Volume, &Volume.Root, NAME("rollback"), 0, &File));
    OK(ExfatFreeCount(&Volume, &Free));
    for (i = 1;; i++)
    {
        OK(ExfatFlush(&Volume));
        FailWrite = i;
        Status = ExfatWrite(&Volume, &File, 0, "test", 4, &Done);
        FailWrite = 0;
        OK(ExfatFlush(&Volume));
        Mount();
        OK(ExfatLookup(&Volume, &Volume.Root, NAME("rollback"), &File));
        if (NT_SUCCESS(Status))
            break;
        assert(Status == STATUS_IO_DEVICE_ERROR && Done == 0 && File.Stream.Length == 0);
        OK(ExfatFreeCount(&Volume, &After));
        assert(After == Free);
    }
    assert(File.Stream.Length == 4 && Done == 4);
    for (i = 1;; i++)
    {
        EXFAT_NODE Renamed;
        OK(ExfatFlush(&Volume));
        FailWrite = i;
        Status = ExfatRename(&Volume, &File, &Volume.Root, NAME("renamed beyond one name entry"), FALSE);
        FailWrite = 0;
        OK(ExfatFlush(&Volume));
        Mount();
        if (NT_SUCCESS(Status))
            break;
        assert(Status == STATUS_IO_DEVICE_ERROR);
        OK(ExfatLookup(&Volume, &Volume.Root, NAME("rollback"), &File));
        assert(
            ExfatLookup(&Volume, &Volume.Root, NAME("renamed beyond one name entry"), &Renamed) ==
            STATUS_OBJECT_NAME_NOT_FOUND);
    }
    OK(ExfatLookup(&Volume, &Volume.Root, NAME("renamed beyond one name entry"), &File));
    OK(ExfatDelete(&Volume, &File));
    OK(ExfatFlush(&Volume));
}

int
main(int argc, char **argv)
{
    EXFAT_NODE Dir, File, Other, Entry;
    EXFAT_NODE *Root = &Volume.Root;
    ULONG Size, Done, Index, Free, i;
    UCHAR *Data;
    WCHAR Name[255];

    assert(argc == 3);
    Image = fopen(argv[1], "r+b");
    assert(Image);
    Sector = atoi(argv[2]);
    Mount();
    CheckBoot();
    CheckFailures();
    if (Volume.Size > (1ULL << 32))
    {
        CheckLargeFile();
        fclose(Image);
        return 0;
    }
    Size = Volume.ClusterSize;
    Data = malloc(3 * Size + 5);
    assert(Data);
    OK(ExfatFreeCount(&Volume, &Free));
    OK(ExfatCreate(&Volume, Root, NAME("階層"), FILE_ATTRIBUTE_DIRECTORY, &Dir));
    OK(ExfatCreate(&Volume, &Dir, NAME("Café-😀-0123456789.bin"), 0, &File));
    assert(ExfatCreate(&Volume, &Dir, NAME("CAFÉ-😀-0123456789.BIN"), 0, &Other) == STATUS_OBJECT_NAME_COLLISION);
    assert(ExfatCreate(&Volume, &Dir, NAME("bad:name"), 0, &Other) == STATUS_OBJECT_NAME_INVALID);
    assert(ExfatDelete(&Volume, &Dir) == STATUS_DIRECTORY_NOT_EMPTY);
    memset(Data, 0x5a, 3 * Size + 5);
    OK(ExfatWrite(&Volume, &File, 7, Data, Size - 7, &Done));
    assert(Done == Size - 7);
    OK(ExfatCreate(&Volume, Root, NAME("blocker"), 0, &Other));
    OK(ExfatResize(&Volume, &Other, Size));
    OK(ExfatWrite(&Volume, &File, 2 * Size - 3, Data, Size + 8, &Done));
    assert(Done == Size + 8 && !File.Stream.Contiguous);
    OK(ExfatFlush(&Volume));
    Mount();
    OK(ExfatLookup(&Volume, Root, NAME("階層"), &Dir));
    OK(ExfatLookup(&Volume, &Dir, NAME("cAFÉ-😀-0123456789.bin"), &File));
    memset(Data, 0xff, 3 * Size + 5);
    OK(ExfatRead(&Volume, &File, 0, Data, 3 * Size + 5, &Done));
    assert(Done == 3 * Size + 5);
    for (i = 0; i < Done; i++)
        assert(Data[i] == ((i < 7 || (i >= Size && i < 2 * Size - 3)) ? 0 : 0x5a));
    OK(ExfatResize(&Volume, &File, 8));
    OK(ExfatResize(&Volume, &File, 2 * Size));
    OK(ExfatRead(&Volume, &File, 7, Data, 2 * Size, &Done));
    assert(Done == 2 * Size - 7 && Data[0] == 0x5a);
    for (i = 1; i < Done; i++)
        assert(!Data[i]);
    OK(ExfatLookup(&Volume, Root, NAME("blocker"), &Other));
    assert(ExfatRename(&Volume, &File, Root, NAME("blocker"), FALSE) == STATUS_OBJECT_NAME_COLLISION);
    OK(ExfatRename(&Volume, &File, Root, NAME("blocker"), TRUE));
    OK(ExfatRename(&Volume, &File, Root, NAME("BLOCKER"), FALSE));
    assert(ExfatLookup(&Volume, &Dir, NAME("Café-😀-0123456789.bin"), &Entry) == STATUS_OBJECT_NAME_NOT_FOUND);
    OK(ExfatDelete(&Volume, &File));
    for (i = 0; i < 255; i++)
        Name[i] = 'z';
    for (i = 0; i < 80; i++)
    {
        Name[0] = 0x4e00 + i;
        OK(ExfatCreate(&Volume, &Dir, Name, 255, 0, &File));
    }
    OK(ExfatFlush(&Volume));
    Mount();
    OK(ExfatLookup(&Volume, Root, NAME("階層"), &Dir));
    Index = 0;
    for (i = 0; i < 80; i++)
    {
        OK(ExfatNext(&Volume, &Dir, &Index, &Entry));
        assert(Entry.NameLength == 255 && Entry.Name[0] == 0x4e00 + i);
        OK(ExfatDelete(&Volume, &Entry));
    }
    assert(ExfatNext(&Volume, &Dir, &Index, &Entry) == STATUS_NO_MORE_FILES);
    OK(ExfatDelete(&Volume, &Dir));
    OK(ExfatFreeCount(&Volume, &i));
    assert(i == Free);
    OK(ExfatCreate(&Volume, Root, NAME("readme.txt"), 0, &File));
    OK(ExfatFlush(&Volume));
    FailWrite = 1;
    assert(ExfatWrite(&Volume, &File, 0, "test", 4, &Done) == STATUS_IO_DEVICE_ERROR);
    assert(Done == 0);
    OK(ExfatWrite(&Volume, &File, 0, "test", 4, &Done));
    OK(ExfatFlush(&Volume));
    Mount();
    OK(ExfatLookup(&Volume, Root, NAME("README.TXT"), &File));
    OK(ExfatRead(&Volume, &File, 0, Data, 10, &Done));
    assert(Done == 4 && !memcmp(Data, "test", 4));
    for (i = 0; i < 12; i++)
    {
        Name[0] = 0x4e00 + i;
        OK(ExfatCreate(&Volume, Root, Name, 255, 0, &Other));
    }
    assert(Root->Stream.Length > Size);
    OK(ExfatFlush(&Volume));
    Mount();
    for (i = 0; i < 12; i++)
    {
        Name[0] = 0x4e00 + i;
        OK(ExfatLookup(&Volume, Root, Name, 255, &Other));
        OK(ExfatDelete(&Volume, &Other));
    }
    OK(ExfatCreate(&Volume, Root, NAME("資料"), FILE_ATTRIBUTE_DIRECTORY, &Dir));
    OK(ExfatCreate(&Volume, &Dir, NAME("保存.dat"), 0, &File));
    OK(ExfatWrite(&Volume, &File, 0, Data, Size, &Done));
    OK(ExfatCreate(&Volume, &Dir, NAME("隣.dat"), 0, &Other));
    OK(ExfatWrite(&Volume, &Other, 0, Data, Size, &Done));
    OK(ExfatWrite(&Volume, &File, Size, Data, Size, &Done));
    assert(!File.Stream.Contiguous);
    OK(ExfatFlush(&Volume));
    free(Data);
    fclose(Image);
    return 0;
}
