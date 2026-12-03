/* SPDX-License-Identifier: GPL-3.0-or-later
 * Unit test for the nn::fs handlers (system/runtime/hle_fs.c) on temporary folders - no game files.
 * Run: <build>\mpj_fs_test.exe  (exit code 0 = all passed) */
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include "mpjrt.h"

#define FS(n) "_ZN2nn2fs" n
static int failures, checks;
#define CHECK(cond, what) do { checks++; if (!(cond)) { failures++; printf("FAIL: %s (line %d)\n", what, __LINE__); } } while (0)

static uint32_t call(const char *name, uint64_t a0, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4) {
    static Ctx c;
    HleFn f = mpj_hle_find(name);
    if (!f) { printf("FAIL: no handler %s\n", name); failures++; return 0xFFFFFFFF; }
    memset(&c, 0, sizeof c);
    c.x[0] = a0; c.x[1] = a1; c.x[2] = a2; c.x[3] = a3; c.x[4] = a4;
    f(&c);
    return (uint32_t)c.x[0];
}
#define U(p) ((uint64_t)(uintptr_t)(p))

static void write_host(const char *path, const char *text) {
    FILE *f = fopen(path, "wb"); fputs(text, f); fclose(f);
}
static int host_exists(const char *path) { return GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES; }

static uint64_t open_file(const char *path, int mode, uint32_t *r) {
    uint64_t h = 0;
    *r = call(FS("8OpenFileEPNS0_10FileHandleEPKci"), U(&h), U(path), (uint64_t)mode, 0, 0);
    return h;
}
static int read_all(const char *path, char *buf, size_t n) {
    uint32_t r;
    uint64_t h = open_file(path, 1, &r);
    if (r) return -1;
    int64_t size = 0;
    call(FS("11GetFileSizeEPlNS0_10FileHandleE"), U(&size), h, 0, 0, 0);
    if ((size_t)size >= n) size = (int64_t)n - 1;
    r = call(FS("8ReadFileENS0_10FileHandleElPvm"), h, 0, U(buf), (uint64_t)size, 0);
    buf[size] = 0;
    call(FS("9CloseFileENS0_10FileHandleE"), h, 0, 0, 0, 0);
    return r ? -1 : (int)size;
}
static uint32_t write_new(const char *path, const char *text) {
    uint32_t r = call(FS("10CreateFileEPKcl"), U(path), 0, 0, 0, 0);
    if (r) return r;
    uint64_t h = open_file(path, 2 | 4, &r);
    if (r) return r;
    uint32_t opt = 0;
    r = call(FS("9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE"), h, 0, U(text), strlen(text), U(&opt));
    call(FS("9CloseFileENS0_10FileHandleE"), h, 0, 0, 0, 0);
    return r;
}
static uint32_t mount_save(void) {
    uint64_t uid[2] = {1, 0};
    return call(FS("13MountSaveDataEPKcRKNS_7account3UidE"), U("save"), U(uid), 0, 0, 0);
}
static void unmount(const char *n) { call(FS("7UnmountEPKc"), U(n), 0, 0, 0, 0); }

int main(void) {
    char tmp[MAX_PATH], work[MAX_PATH], dump[MAX_PATH], p[MAX_PATH], buf[256];
    GetTempPathA(sizeof tmp, tmp);
    snprintf(work, sizeof work, "%smpj_fs_test_%lu\\work", tmp, GetCurrentProcessId());
    snprintf(dump, sizeof dump, "%smpj_fs_test_%lu\\dump", tmp, GetCurrentProcessId());
    snprintf(p, sizeof p, "%smpj_fs_test_%lu", tmp, GetCurrentProcessId()); CreateDirectoryA(p, NULL);
    CreateDirectoryA(work, NULL); CreateDirectoryA(dump, NULL);
    snprintf(p, sizeof p, "%s\\romfs", dump); CreateDirectoryA(p, NULL);
    snprintf(p, sizeof p, "%s\\romfs\\data", dump); CreateDirectoryA(p, NULL);
    snprintf(p, sizeof p, "%s\\romfs\\data\\hello.txt", dump); write_host(p, "rom says hi");
    mpj_log_open(work);
    mpj_work_dir = work;
    mpj_dump_dir = dump;

    /* --- RomFS: readable, never writable */
    uint64_t sz = 0;
    CHECK(call(FS("22QueryMountRomCacheSizeEPm"), U(&sz), 0, 0, 0, 0) == 0 && sz > 0, "QueryMountRomCacheSize");
    CHECK(call(FS("8MountRomEPKcPvm"), U("rom"), 0, 0, 0, 0) == 0, "MountRom");
    CHECK(call(FS("8MountRomEPKcPvm"), U("rom"), 0, 0, 0, 0) == 0x7802, "second MountRom of the same name = MountNameAlreadyExists");
    CHECK(read_all("rom:/data/hello.txt", buf, sizeof buf) == 11 && !strcmp(buf, "rom says hi"), "read a RomFS file");
    uint32_t r;
    open_file("rom:/data/hello.txt", 2, &r);
    CHECK(r == 0x320002, "open RomFS file for writing = PermissionDenied");
    CHECK(call(FS("10CreateFileEPKcl"), U("rom:/data/new.txt"), 0, 0, 0, 0) == 0x320002, "create in RomFS = PermissionDenied");
    open_file("rom:/data/missing.txt", 1, &r);
    CHECK(r == 0x202, "missing file = PathNotFound");
    open_file("nope:/x", 1, &r);
    CHECK(r == 0x35f202, "unknown mount = NotMounted");
    uint32_t type = 9;
    CHECK(call(FS("12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc"), U(&type), U("rom:/data"), 0, 0, 0) == 0 && type == 0, "GetEntryType directory");
    CHECK(call(FS("12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc"), U(&type), U("rom:/data/hello.txt"), 0, 0, 0) == 0 && type == 1, "GetEntryType file");

    /* --- save data: missing until EnsureSaveData */
    CHECK(mount_save() == 0x7d402, "MountSaveData before EnsureSaveData = TargetNotFound");
    uint64_t uid[2] = {1, 0};
    CHECK(call(FS("14EnsureSaveDataERKNS_7account3UidE"), U(uid), 0, 0, 0, 0) == 0, "EnsureSaveData");
    CHECK(mount_save() == 0, "MountSaveData");

    /* uncommitted writes vanish at unmount */
    CHECK(write_new("save:/draft.bin", "draft") == 0, "write an uncommitted file");
    CHECK(read_all("save:/draft.bin", buf, sizeof buf) == 5, "uncommitted file readable while mounted");
    snprintf(p, sizeof p, "%s\\save\\draft.bin", work);
    CHECK(!host_exists(p), "uncommitted file not in the committed folder");
    unmount("save");
    CHECK(mount_save() == 0, "remount");
    CHECK(read_all("save:/draft.bin", buf, sizeof buf) < 0, "uncommitted file gone after remount");

    /* committed writes survive */
    CHECK(call(FS("15CreateDirectoryEPKc"), U("save:/slot"), 0, 0, 0, 0) == 0, "CreateDirectory");
    CHECK(write_new("save:/slot/game.bin", "progress-1") == 0, "write save file");
    uint64_t hw = open_file("save:/slot/game.bin", 2, &r);
    CHECK(call(FS("14CommitSaveDataEPKc"), U("save"), 0, 0, 0, 0) == 0x327202, "commit with a file open for writing = refused");
    call(FS("9CloseFileENS0_10FileHandleE"), hw, 0, 0, 0, 0);
    CHECK(call(FS("14CommitSaveDataEPKc"), U("save"), 0, 0, 0, 0) == 0, "CommitSaveData");
    snprintf(p, sizeof p, "%s\\save\\slot\\game.bin", work);
    CHECK(host_exists(p), "committed file in the committed folder");
    unmount("save");
    CHECK(mount_save() == 0, "remount after commit");
    CHECK(read_all("save:/slot/game.bin", buf, sizeof buf) == 10 && !strcmp(buf, "progress-1"), "committed file survives remount");

    /* append-only growth: writing past the end without append mode is refused */
    uint64_t h2 = open_file("save:/slot/game.bin", 2, &r);
    uint32_t opt = 0;
    CHECK(call(FS("9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE"), h2, 8, U("xyz"), 3, U(&opt)) == 0x307202, "grow without append mode = NoAppend");
    call(FS("9CloseFileENS0_10FileHandleE"), h2, 0, 0, 0, 0);

    /* directory listing */
    CHECK(write_new("save:/slot/b.bin", "b") == 0 && write_new("save:/slot/a.bin", "a") == 0, "two more files");
    uint64_t dh = 0;
    CHECK(call(FS("13OpenDirectoryEPNS0_15DirectoryHandleEPKci"), U(&dh), U("save:/slot"), 3, 0, 0) == 0, "OpenDirectory");
    int64_t count = 0, got = 0;
    call(FS("22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE"), U(&count), dh, 0, 0, 0);
    CHECK(count == 3, "3 entries (committed + uncommitted merged)");
    static uint8_t ents[0x310 * 8];
    call(FS("13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl"), U(&got), U(ents), dh, 8, 0);
    CHECK(got == 3 && !strcmp((char *)ents, "a.bin") && ents[0x304] == 1, "entries sorted, type file");
    int64_t size1; memcpy(&size1, ents + 0x308, 8);
    CHECK(size1 == 1, "entry size");
    call(FS("14CloseDirectoryENS0_15DirectoryHandleE"), dh, 0, 0, 0, 0);

    /* deletion is journaled too */
    CHECK(call(FS("10DeleteFileEPKc"), U("save:/slot/game.bin"), 0, 0, 0, 0) == 0, "DeleteFile");
    CHECK(read_all("save:/slot/game.bin", buf, sizeof buf) < 0, "deleted file invisible");
    CHECK(host_exists(p), "deleted file still committed until commit");
    CHECK(call(FS("14CommitSaveDataEPKc"), U("save"), 0, 0, 0, 0) == 0, "commit deletion");
    CHECK(!host_exists(p), "deletion committed");
    unmount("save");

    /* a commit decided but interrupted before it was applied is finished at the next mount */
    char fake_work[MAX_PATH], marker[MAX_PATH];
    snprintf(fake_work, sizeof fake_work, "%s\\save.crashed", work);
    CreateDirectoryA(fake_work, NULL);
    snprintf(p, sizeof p, "%s\\late.bin", fake_work); write_host(p, "late");
    snprintf(marker, sizeof marker, "%s\\save.commit", work);
    FILE *m = fopen(marker, "w");
    fprintf(m, "W\t%s\nR\t%s\\save\nF\tlate.bin\n", fake_work, work);
    fclose(m);
    CHECK(mount_save() == 0, "mount with an interrupted commit pending");
    CHECK(read_all("save:/late.bin", buf, sizeof buf) == 4 && !strcmp(buf, "late"), "interrupted commit rolled forward");
    CHECK(!host_exists(marker), "commit marker removed");
    unmount("save");

    printf("fs_test: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
