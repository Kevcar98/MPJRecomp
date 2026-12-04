/* SPDX-License-Identifier: GPL-3.0-or-later
 * nn::fs on host folders (NOTES > M6 design).
 *
 * Design, result codes and the save-data journal follow ssbu-recomp runtime/nnfs.c @ 73b0923 (GPL-3.0); the code is
 * written for this runtime's handler API. Paths are "mount:/dir/file" (UTF-8).
 *   MountRom      -> <dump>\romfs, READ-ONLY: no open for writing, no create/delete (PermissionDenied).
 *   MountSaveData -> <work>\save, JOURNALED as on the console: writes go to <work>\save.work.<pid> (copy on write,
 *                    tombstones for deletions) and become permanent only at CommitSaveData, which is two-phase: the
 *                    change list is written and renamed to save.commit (decided), then applied. A commit interrupted
 *                    after the rename is finished at the next mount; uncommitted working folders of dead processes are
 *                    discarded. */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"
#include "hle.h"

#define R_PATH_NOT_FOUND 0x202u
#define R_PATH_ALREADY_EXISTS 0x402u
#define R_MOUNT_NAME_EXISTS 0x7802u
#define R_TARGET_NOT_FOUND 0x7d402u
#define R_OUT_OF_RANGE 0x177a02u
#define R_NO_APPEND 0x307202u
#define R_WRITE_NOT_PERMITTED 0x307602u
#define R_PERMISSION_DENIED 0x320002u
#define R_WRITE_FILE_OPEN 0x327202u
#define R_NOT_MOUNTED 0x35f202u
#define R_GENERIC_FAILURE 0x3e802u        /* a Windows failure with no console counterpart */

enum { MK_NONE, MK_ROM, MK_SAVE };
#define MOUNT_MAX 32
#define OPEN_MAX 1024
#define DIR_MAX 256

typedef struct {
    int kind;
    char name[32];
    char root[MAX_PATH];          /* committed state (save) or the extracted RomFS */
    char work[MAX_PATH];          /* journaled mounts: working folder */
    char **tomb; int tomb_n;      /* journaled mounts: relative paths deleted since the last commit */
} Mount;

typedef struct { HANDLE h; int mode; Mount *m; } OpenRec;
typedef struct {
    int used;
    int64_t count, next;
    struct Entry { char name[0x301]; uint8_t type; int64_t size; } *e;
} OpenDir;

static Mount mounts[MOUNT_MAX];
static OpenRec files[OPEN_MAX];
static OpenDir dirs[DIR_MAX];
static CRITICAL_SECTION lock;
static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
static char rom_root[MAX_PATH], save_root[MAX_PATH];

static BOOL CALLBACK init_once(PINIT_ONCE o, PVOID p, PVOID *x) {
    InitializeCriticalSection(&lock);
    snprintf(rom_root, sizeof rom_root, "%s\\romfs", mpj_dump_dir);
    snprintf(save_root, sizeof save_root, "%s\\save", mpj_work_dir);
    return TRUE;
}
static void fs_init(void) { InitOnceExecuteOnce(&once, init_once, NULL, NULL); }

/* ---------------------------------------------------------------- host helpers (UTF-8 paths -> wide) */
static void wide(const char *s, wchar_t *w) { if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, w, MAX_PATH * 2)) w[0] = 0; }
static DWORD attrs(const char *p) { wchar_t w[MAX_PATH * 2]; wide(p, w); return GetFileAttributesW(w); }
static int exists(const char *p) { return attrs(p) != INVALID_FILE_ATTRIBUTES; }
static int is_dir(const char *p) { DWORD a = attrs(p); return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY); }
static void join(char *out, const char *root, const char *rel) {
    if (rel[0]) snprintf(out, MAX_PATH, "%s\\%s", root, rel); else snprintf(out, MAX_PATH, "%s", root);
}
static int mkdir_one(const char *p) { wchar_t w[MAX_PATH * 2]; wide(p, w); return CreateDirectoryW(w, NULL) || GetLastError() == ERROR_ALREADY_EXISTS; }
static void make_parents(const char *path) {
    char t[MAX_PATH];
    snprintf(t, sizeof t, "%s", path);
    for (char *s = t + 3; *s; s++)
        if (*s == '\\') { *s = 0; mkdir_one(t); *s = '\\'; }
}
static int delete_file(const char *p) { wchar_t w[MAX_PATH * 2]; wide(p, w); return DeleteFileW(w); }
static void remove_tree(const char *dir) {
    wchar_t w[MAX_PATH * 2], pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    wide(dir, w);
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", w);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            char name[MAX_PATH], sub[MAX_PATH];
            WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL);
            snprintf(sub, sizeof sub, "%s\\%s", dir, name);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(sub); else delete_file(sub);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    RemoveDirectoryW(w);
}
static HANDLE open_host(const char *p, int write, DWORD disposition) {
    wchar_t w[MAX_PATH * 2];
    wide(p, w);
    return CreateFileW(w, GENERIC_READ | (write ? GENERIC_WRITE : 0), FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       NULL, disposition, FILE_ATTRIBUTE_NORMAL, NULL);
}
static int copy_host(const char *from, const char *to) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2]; wide(from, a); wide(to, b); return CopyFileW(a, b, TRUE);
}
static int move_host(const char *from, const char *to) {
    wchar_t a[MAX_PATH * 2], b[MAX_PATH * 2]; wide(from, a); wide(to, b);
    return MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}

/* ---------------------------------------------------------------- mounts and paths */
static Mount *mount_find(const char *name, size_t n) {
    for (int i = 0; i < MOUNT_MAX; i++)
        if (mounts[i].kind && strlen(mounts[i].name) == n && !strncmp(mounts[i].name, name, n)) return &mounts[i];
    return NULL;
}

/* "name:/a/b" -> mount + "a\b" (no leading/trailing separator; "." and empty parts dropped, ".." refused). */
static uint32_t split_path(const char *guest, Mount **m, char *rel) {
    const char *colon = guest ? strchr(guest, ':') : NULL;
    if (!colon) return R_NOT_MOUNTED;
    *m = mount_find(guest, (size_t)(colon - guest));
    if (!*m) return R_NOT_MOUNTED;
    size_t o = 0;
    const char *s = colon + 1;
    while (*s) {
        while (*s == '/' || *s == '\\') s++;
        const char *e = s;
        while (*e && *e != '/' && *e != '\\') e++;
        size_t len = (size_t)(e - s);
        if (len == 2 && s[0] == '.' && s[1] == '.') return R_PATH_NOT_FOUND;
        if (len && !(len == 1 && s[0] == '.')) {
            if (o + len + 2 >= MAX_PATH) return R_PATH_NOT_FOUND;
            if (o) rel[o++] = '\\';
            memcpy(rel + o, s, len);
            o += len;
        }
        s = e;
    }
    rel[o] = 0;
    return 0;
}

static int tomb_hides(Mount *m, const char *rel) {          /* rel or one of its parents was deleted */
    size_t n = strlen(rel);
    for (int i = 0; i < m->tomb_n; i++) {
        size_t t = strlen(m->tomb[i]);
        if (t <= n && !_strnicmp(m->tomb[i], rel, t) && (rel[t] == 0 || rel[t] == '\\')) return 1;
    }
    return 0;
}
static void tomb_add(Mount *m, const char *rel) {
    m->tomb = realloc(m->tomb, (m->tomb_n + 1) * sizeof *m->tomb);
    m->tomb[m->tomb_n++] = _strdup(rel);
}
static void tomb_clear(Mount *m) {
    for (int i = 0; i < m->tomb_n; i++) free(m->tomb[i]);
    free(m->tomb); m->tomb = NULL; m->tomb_n = 0;
}

/* Host path where rel is visible now: the working copy, else the committed one unless deleted. 0 = does not exist. */
static int view_path(Mount *m, const char *rel, char *out) {
    if (m->work[0]) {
        join(out, m->work, rel);
        if (exists(out)) return 1;
        if (tomb_hides(m, rel)) return 0;
    }
    join(out, m->root, rel);
    return exists(out);
}
static int parent_is_dir(Mount *m, const char *rel) {
    char parent[MAX_PATH], host[MAX_PATH];
    snprintf(parent, sizeof parent, "%s", rel);
    char *s = strrchr(parent, '\\');
    if (!s) return 1;
    *s = 0;
    return view_path(m, parent, host) && is_dir(host);
}

/* ---------------------------------------------------------------- journal */
static HANDLE commit_mutex(void) {
    HANDLE mx = CreateMutexA(NULL, FALSE, "mpj_save_commit");
    if (mx) WaitForSingleObject(mx, INFINITE);
    return mx;
}
static void commit_done(HANDLE mx) { if (mx) { ReleaseMutex(mx); CloseHandle(mx); } }

static void journal_list(FILE *j, const char *work, const char *rel) {
    char dir[MAX_PATH];
    wchar_t w[MAX_PATH * 2], pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    join(dir, work, rel);
    wide(dir, w);
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", w);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[MAX_PATH], sub[MAX_PATH];
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL);
        if (rel[0]) snprintf(sub, sizeof sub, "%s\\%s", rel, name); else snprintf(sub, sizeof sub, "%s", name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { fprintf(j, "M\t%s\n", sub); journal_list(j, work, sub); }
        else fprintf(j, "F\t%s\n", sub);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* Apply a decided commit. Lines: "W <work>", "R <root>", "D rel" delete, "M rel" make folder, "F rel" move file in.
 * Every step can be repeated, so an interrupted apply is finished by running it again. */
static int journal_apply(const char *marker) {
    char line[MAX_PATH + 8], work[MAX_PATH] = "", root[MAX_PATH] = "", a[MAX_PATH], b[MAX_PATH];
    FILE *j = fopen(marker, "r");
    int n = 0;
    if (!j) return -1;
    while (fgets(line, sizeof line, j)) {
        size_t len = strlen(line);
        while (len && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = 0;
        if (len < 3) continue;
        const char *arg = line + 2;
        if (line[0] == 'W') snprintf(work, sizeof work, "%s", arg);
        else if (line[0] == 'R') snprintf(root, sizeof root, "%s", arg);
        else if (!root[0] || !work[0]) continue;
        else if (line[0] == 'D') { join(a, root, arg); if (is_dir(a)) remove_tree(a); else delete_file(a); n++; }
        else if (line[0] == 'M') { join(a, root, arg); make_parents(a); mkdir_one(a); }
        else if (line[0] == 'F') {
            join(a, work, arg); join(b, root, arg);
            if (exists(a)) { make_parents(b); if (!move_host(a, b)) { fclose(j); return -2; } }
            n++;
        }
    }
    fclose(j);
    DeleteFileA(marker);
    return n;
}

static int pid_alive(DWORD pid) {
    HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!p) return GetLastError() == ERROR_ACCESS_DENIED;
    int alive = WaitForSingleObject(p, 0) == WAIT_TIMEOUT;
    CloseHandle(p);
    return alive;
}

/* Before mounting: finish a decided commit; discard working folders/journals of processes that no longer run. */
static void journal_recover(const char *root) {
    char marker[MAX_PATH], pat[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAA fd;
    HANDLE mx = commit_mutex();
    snprintf(marker, sizeof marker, "%s.commit", root);
    if (exists(marker)) {
        int n = journal_apply(marker);
        mpj_log("nn::fs: an interrupted commit of %s was finished now (%d changes)", root, n);
    }
    snprintf(pat, sizeof pat, "%s.*", root);
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            const char *ext = strrchr(fd.cFileName, '.');
            int work = ext && ext - 5 >= fd.cFileName && !strncmp(ext - 5, ".work", 5);
            int jour = ext && ext - 8 >= fd.cFileName && !strncmp(ext - 8, ".journal", 8);
            if (!work && !jour) continue;
            DWORD pid = (DWORD)strtoul(ext + 1, NULL, 10);
            if (!pid || pid == GetCurrentProcessId() || pid_alive(pid)) continue;
            char dirpart[MAX_PATH];
            snprintf(dirpart, sizeof dirpart, "%s", root);
            char *s = strrchr(dirpart, '\\');
            if (s) *s = 0;
            snprintf(path, sizeof path, "%s\\%s", dirpart, fd.cFileName);
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) remove_tree(path); else delete_file(path);
            mpj_log_to("files.log", "journal: discarded uncommitted %s of process %lu", work ? "work" : "journal", (unsigned long)pid);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    commit_done(mx);
}

static uint32_t mount_add(const char *name, int kind, const char *root) {
    size_t n = name ? strlen(name) : 0;
    Mount *m = NULL;
    if (!n || n >= sizeof m->name) return R_GENERIC_FAILURE;
    EnterCriticalSection(&lock);
    if (mount_find(name, n)) { LeaveCriticalSection(&lock); return R_MOUNT_NAME_EXISTS; }
    for (int i = 0; i < MOUNT_MAX && !m; i++) if (!mounts[i].kind) m = &mounts[i];
    if (!m) { LeaveCriticalSection(&lock); return R_GENERIC_FAILURE; }
    memset(m, 0, sizeof *m);
    snprintf(m->name, sizeof m->name, "%s", name);
    snprintf(m->root, MAX_PATH, "%s", root);
    if (kind == MK_SAVE) {
        snprintf(m->work, MAX_PATH, "%s.work.%lu", root, (unsigned long)GetCurrentProcessId());
        remove_tree(m->work);
        mkdir_one(m->work);
    }
    m->kind = kind;
    LeaveCriticalSection(&lock);
    return 0;
}

/* ---------------------------------------------------------------- open-file table */
static int file_slot(uint64_t h) {
    for (int i = 0; i < OPEN_MAX; i++) if (files[i].h && (uint64_t)(uintptr_t)files[i].h == h) return i;
    return -1;
}
static int file_mode(uint64_t h) { int i = file_slot(h); return i < 0 ? 0 : files[i].mode; }

/* ---------------------------------------------------------------- handlers */
#define STR(n) ((const char *)(uintptr_t)c->x[n])
#define A(n) (c->x[n])
#define RET(v) (c->x[0] = (uint64_t)(uint32_t)(v))

static void fs_none(Ctx *c) { (void)c; }

/* QueryMountRomCacheSize(size_t *out): the SDK's RomFS reader asks how much metadata cache it needs. The image is not
 * here (only the extracted tree), so the four RomFS tables are sized from the tree (upstream's estimate). */
static uint32_t buckets(uint32_t n) {
    if (n < 3) return 3;
    if (n < 19) return n | 1;
    while (n % 2 == 0 || n % 3 == 0 || n % 5 == 0 || n % 7 == 0 || n % 11 == 0 || n % 13 == 0 || n % 17 == 0) n++;
    return n;
}
static void walk(const char *dir, uint32_t *nd, uint32_t *nf, uint64_t *bd, uint64_t *bf) {
    wchar_t w[MAX_PATH * 2], pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    wide(dir, w);
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", w);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        char name[MAX_PATH];
        int len = WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, name, sizeof name, NULL, NULL) - 1;
        if (len < 0) len = 0;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            char sub[MAX_PATH];
            (*nd)++; *bd += 0x18 + (uint64_t)((len + 3) & ~3);
            snprintf(sub, sizeof sub, "%s\\%s", dir, name);
            walk(sub, nd, nf, bd, bf);
        } else { (*nf)++; *bf += 0x20 + (uint64_t)((len + 3) & ~3); }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static void fs_QueryMountRomCacheSize(Ctx *c) {
    fs_init();
    uint32_t nd = 1, nf = 0;
    uint64_t bd = 0x18, bf = 0;
    walk(rom_root, &nd, &nf, &bd, &bf);
    uint64_t size = 4ull * buckets(nd) + bd + 4ull * buckets(nf) + bf;
    mpj_log_to("files.log", "QueryMountRomCacheSize: %u folders, %u files -> %llu bytes", nd, nf, (unsigned long long)size);
    wr64(A(0), size);
    RET(0);
}
static void fs_MountRom(Ctx *c) {                        /* (name) or (name, cache, cache size): cache unused */
    fs_init();
    uint32_t r = is_dir(rom_root) ? mount_add(STR(0), MK_ROM, rom_root) : R_TARGET_NOT_FOUND;
    mpj_log_to("files.log", "mount rom \"%s\" -> %s (0x%x)", STR(0), rom_root, r);
    RET(r);
}
static void fs_EnsureSaveData(Ctx *c) {                  /* (const Uid &) */
    fs_init();
    mkdir_one(mpj_work_dir);
    RET(mkdir_one(save_root) ? 0 : R_GENERIC_FAILURE);
}
static void fs_MountSaveData(Ctx *c) {                   /* (name, const Uid &) */
    fs_init();
    if (!is_dir(save_root)) { mpj_log_to("files.log", "mount save \"%s\": no save data yet", STR(0)); RET(R_TARGET_NOT_FOUND); return; }
    journal_recover(save_root);
    uint32_t r = mount_add(STR(0), MK_SAVE, save_root);
    mpj_log_to("files.log", "mount save \"%s\" -> %s (0x%x)", STR(0), save_root, r);
    RET(r);
}
static void fs_Unmount(Ctx *c) {                         /* uncommitted changes are dropped */
    fs_init();
    const char *name = STR(0);
    EnterCriticalSection(&lock);
    Mount *m = name ? mount_find(name, strlen(name)) : NULL;
    if (m) {
        for (int i = 0; i < OPEN_MAX; i++)
            if (files[i].h && files[i].m == m) { CloseHandle(files[i].h); files[i].h = NULL; }
        if (m->work[0]) remove_tree(m->work);
        tomb_clear(m);
        m->kind = MK_NONE;
    }
    LeaveCriticalSection(&lock);
    mpj_log_to("files.log", "unmount \"%s\"%s", name ? name : "(null)", m ? "" : ": not mounted");
}
/* [mpj] 2026-12-04: when the game last made its save data permanent (a CommitSaveData that worked), seconds since the
 * start; -1 not yet in this run. The PC menu's Quit game asks it (mpjgfx.dll) to say what quitting loses. */
static volatile LONG64 g_save_ms = -1;
double mpj_save_last(void) { LONG64 v = g_save_ms; return v < 0 ? -1.0 : v / 1000.0; }
static void fs_CommitSaveData(Ctx *c) {                  /* (mount name) */
    fs_init();
    const char *name = STR(0);
    char journal[MAX_PATH], marker[MAX_PATH];
    EnterCriticalSection(&lock);
    Mount *m = name ? mount_find(name, strlen(name)) : NULL;
    if (!m) { LeaveCriticalSection(&lock); RET(R_NOT_MOUNTED); return; }
    if (m->kind != MK_SAVE) { LeaveCriticalSection(&lock); RET(0); return; }
    for (int i = 0; i < OPEN_MAX; i++)
        if (files[i].h && files[i].m == m && (files[i].mode & 2)) {
            LeaveCriticalSection(&lock);
            mpj_log_to("files.log", "commit \"%s\": refused, a file is open for writing", name);
            RET(R_WRITE_FILE_OPEN);
            return;
        }
    HANDLE mx = commit_mutex();
    snprintf(journal, sizeof journal, "%s.journal.%lu", m->root, (unsigned long)GetCurrentProcessId());
    snprintf(marker, sizeof marker, "%s.commit", m->root);
    FILE *j = fopen(journal, "w");
    int ok = j != NULL, changes = -1;
    if (ok) {
        fprintf(j, "W\t%s\nR\t%s\n", m->work, m->root);
        for (int i = 0; i < m->tomb_n; i++) fprintf(j, "D\t%s\n", m->tomb[i]);
        journal_list(j, m->work, "");
        ok = fflush(j) == 0;
        fclose(j);
    }
    if (ok) ok = MoveFileExA(journal, marker, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);   /* decided here */
    if (ok) { changes = journal_apply(marker); ok = changes >= 0; }
    if (ok) { tomb_clear(m); remove_tree(m->work); mkdir_one(m->work); InterlockedExchange64(&g_save_ms, (LONG64)(mpj_uptime() * 1000.0)); }
    commit_done(mx);
    LeaveCriticalSection(&lock);
    mpj_log_to("files.log", "commit \"%s\": %s (%d changes)", name, ok ? "ok" : "FAILED", changes);
    RET(ok ? 0 : R_GENERIC_FAILURE);
}

static volatile LONG open_logged;
static void fs_OpenFile(Ctx *c) {                        /* (FileHandle *out, path, mode: 1 read, 2 write, 4 append) */
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH];
    Mount *m = NULL;
    int mode = (int)A(2), write = (mode & 6) != 0;
    EnterCriticalSection(&lock);
    uint32_t r = split_path(STR(1), &m, rel);
    if (!r && write && m->kind == MK_ROM) r = R_PERMISSION_DENIED;
    if (!r && !(view_path(m, rel, path) && !is_dir(path))) r = R_PATH_NOT_FOUND;
    if (!r && write) {                                    /* copy on write: the committed file is never opened for writing */
        char w[MAX_PATH];
        join(w, m->work, rel);
        if (_stricmp(w, path)) { make_parents(w); if (!copy_host(path, w)) r = R_GENERIC_FAILURE; }
        snprintf(path, sizeof path, "%s", w);
    }
    HANDLE h = INVALID_HANDLE_VALUE;
    if (!r) {
        h = open_host(path, write, OPEN_EXISTING);
        if (h == INVALID_HANDLE_VALUE) r = R_PATH_NOT_FOUND;
    }
    int slot = -1;
    if (!r) {
        for (int i = 0; i < OPEN_MAX && slot < 0; i++) if (!files[i].h) slot = i;
        if (slot < 0) { CloseHandle(h); r = R_GENERIC_FAILURE; }
        else files[slot] = (OpenRec){h, mode, m};
    }
    LeaveCriticalSection(&lock);
    if (InterlockedIncrement(&open_logged) <= 5000 || r)
        mpj_log_to("files.log", "open \"%s\" mode %d -> %s", STR(1), mode, r ? (r == R_NOT_MOUNTED ? "NOT MOUNTED" : r == R_PERMISSION_DENIED ? "DENIED (read-only)" : "NOT FOUND") : "ok");
    wr64(A(0), r ? 0 : (uint64_t)(uintptr_t)h);
    RET(r);
}
static void fs_CloseFile(Ctx *c) {
    EnterCriticalSection(&lock);
    int i = file_slot(A(0));
    if (i >= 0) { CloseHandle(files[i].h); files[i].h = NULL; }
    LeaveCriticalSection(&lock);
}
static uint64_t read_at(HANDLE h, int64_t offset, void *buf, uint64_t size) {
    uint64_t total = 0;
    while (total < size) {
        OVERLAPPED ov = {0};
        uint64_t pos = (uint64_t)offset + total;
        ov.Offset = (DWORD)pos; ov.OffsetHigh = (DWORD)(pos >> 32);
        DWORD chunk = size - total > 0x40000000 ? 0x40000000 : (DWORD)(size - total), got = 0;
        if (!ReadFile(h, (char *)buf + total, chunk, &got, &ov) || !got) break;
        total += got;
    }
    /* Guest memory is reserved with MEM_WRITE_WATCH (svc.c), and the graphics layer re-reads textures and vertex buffers only
     * from pages reported written; a write by the kernel (ReadFile) may not be reported, so every page read into is written
     * once more here from user mode. */
    for (uint64_t o = 0; o < total; o += 4096 - (((uintptr_t)buf + o) & 4095)) { volatile uint8_t *p = (volatile uint8_t *)buf + o; *p = *p; }
    return total;
}
static void fs_ReadFile(Ctx *c) {                        /* (handle, offset, buffer, size): exactly size bytes */
    uint64_t got = read_at((HANDLE)(uintptr_t)A(0), (int64_t)A(1), (void *)(uintptr_t)A(2), A(3));
    RET(got == A(3) ? 0 : R_OUT_OF_RANGE);
}
static void fs_ReadFileCount(Ctx *c) {                   /* (size_t *read, handle, offset, buffer, size) */
    uint64_t got = read_at((HANDLE)(uintptr_t)A(1), (int64_t)A(2), (void *)(uintptr_t)A(3), A(4));
    wr64(A(0), got);
    RET(0);
}
static void fs_WriteFile(Ctx *c) {                       /* (handle, offset, buffer, size, const WriteOption &) */
    int mode = file_mode(A(0));
    HANDLE h = (HANDLE)(uintptr_t)A(0);
    LARGE_INTEGER size;
    if (!(mode & 2)) { RET(R_WRITE_NOT_PERMITTED); return; }
    if (!(mode & 4) && GetFileSizeEx(h, &size) && (int64_t)(A(1) + A(3)) > size.QuadPart) { RET(R_NO_APPEND); return; }
    uint64_t done = 0;
    while (done < A(3)) {
        OVERLAPPED ov = {0};
        uint64_t pos = A(1) + done;
        ov.Offset = (DWORD)pos; ov.OffsetHigh = (DWORD)(pos >> 32);
        DWORD chunk = A(3) - done > 0x40000000 ? 0x40000000 : (DWORD)(A(3) - done), put = 0;
        if (!WriteFile(h, (char *)(uintptr_t)A(2) + done, chunk, &put, &ov) || !put) { RET(R_GENERIC_FAILURE); return; }
        done += put;
    }
    if (A(4)) { uint32_t opt; memcpy(&opt, (void *)(uintptr_t)A(4), 4); if (opt & 1) FlushFileBuffers(h); }
    RET(0);
}
static void fs_GetFileSize(Ctx *c) {                     /* (s64 *out, handle) */
    LARGE_INTEGER size;
    if (!GetFileSizeEx((HANDLE)(uintptr_t)A(1), &size)) { RET(R_GENERIC_FAILURE); return; }
    wr64(A(0), (uint64_t)size.QuadPart);
    RET(0);
}
static void fs_SetFileSize(Ctx *c) {                     /* (handle, s64) */
    if ((int64_t)A(1) < 0) { RET(R_OUT_OF_RANGE); return; }
    if (!(file_mode(A(0)) & 2)) { RET(R_WRITE_NOT_PERMITTED); return; }
    FILE_END_OF_FILE_INFO eof;
    eof.EndOfFile.QuadPart = (LONGLONG)A(1);
    RET(SetFileInformationByHandle((HANDLE)(uintptr_t)A(0), FileEndOfFileInfo, &eof, sizeof eof) ? 0 : R_GENERIC_FAILURE);
}
static void fs_FlushFile(Ctx *c) {
    if (!(file_mode(A(0)) & 2)) { RET(0); return; }
    RET(FlushFileBuffers((HANDLE)(uintptr_t)A(0)) ? 0 : R_GENERIC_FAILURE);
}

/* Where a new entry goes: the working folder of a journaled mount. */
static uint32_t create_target(const char *guest, Mount **m, char *rel, char *path) {
    char host[MAX_PATH];
    uint32_t r = split_path(guest, m, rel);
    if (r) return r;
    if ((*m)->kind == MK_ROM) return R_PERMISSION_DENIED;
    if (!rel[0] || view_path(*m, rel, host)) return R_PATH_ALREADY_EXISTS;
    if (!parent_is_dir(*m, rel)) return R_PATH_NOT_FOUND;
    join(path, (*m)->work, rel);
    make_parents(path);
    return 0;
}
static void fs_CreateFile(Ctx *c) {                      /* (path, s64 size) */
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = create_target(STR(0), &m, rel, path);
    if (!r) {
        HANDLE h = open_host(path, 1, CREATE_ALWAYS);
        if (h == INVALID_HANDLE_VALUE) r = R_GENERIC_FAILURE;
        else {
            LARGE_INTEGER size; size.QuadPart = (LONGLONG)A(1);
            SetFilePointerEx(h, size, NULL, FILE_BEGIN);
            SetEndOfFile(h);
            CloseHandle(h);
        }
    }
    LeaveCriticalSection(&lock);
    mpj_log_to("files.log", "create file \"%s\" size %lld -> 0x%x", STR(0), (long long)A(1), r);
    RET(r);
}
static void fs_DeleteFile(Ctx *c) {
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH], w[MAX_PATH], cm[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = split_path(STR(0), &m, rel);
    if (!r && m->kind == MK_ROM) r = R_PERMISSION_DENIED;
    if (!r && (!view_path(m, rel, path) || is_dir(path))) r = R_PATH_NOT_FOUND;
    if (!r) {
        join(w, m->work, rel); join(cm, m->root, rel);
        if (exists(w)) delete_file(w);
        if (exists(cm)) tomb_add(m, rel);
    }
    LeaveCriticalSection(&lock);
    RET(r);
}
static void fs_CreateDirectory(Ctx *c) {
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = create_target(STR(0), &m, rel, path);
    if (!r && !mkdir_one(path)) r = R_GENERIC_FAILURE;
    LeaveCriticalSection(&lock);
    RET(r);
}
static void fs_DeleteDirectoryRecursively(Ctx *c) {
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH], w[MAX_PATH], cm[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = split_path(STR(0), &m, rel);
    if (!r && m->kind == MK_ROM) r = R_PERMISSION_DENIED;
    if (!r && (!rel[0] || !view_path(m, rel, path) || !is_dir(path))) r = R_PATH_NOT_FOUND;
    if (!r) {
        join(w, m->work, rel); join(cm, m->root, rel);
        if (exists(w)) remove_tree(w);
        if (exists(cm)) tomb_add(m, rel);
    }
    LeaveCriticalSection(&lock);
    RET(r);
}
static void fs_GetEntryType(Ctx *c) {                    /* (DirectoryEntryType *out: 0 directory, 1 file, path) */
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = split_path(STR(1), &m, rel);
    if (!r && !view_path(m, rel, path)) r = R_PATH_NOT_FOUND;
    LeaveCriticalSection(&lock);
    if (!r) wr32(A(0), is_dir(path) ? 0 : 1);
    RET(r);
}

/* Directories: a snapshot of the merged view (working folder over committed, minus deletions), sorted by name. */
static int entry_cmp(const void *a, const void *b) { return strcmp(((const struct Entry *)a)->name, ((const struct Entry *)b)->name); }
static void list_into(OpenDir *d, Mount *m, const char *host_dir, const char *rel, int want, int skip_tomb) {
    wchar_t w[MAX_PATH * 2], pat[MAX_PATH * 2];
    WIN32_FIND_DATAW fd;
    wide(host_dir, w);
    swprintf(pat, MAX_PATH * 2, L"%ls\\*", w);
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        int isdir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        if (!(want & (isdir ? 1 : 2))) continue;
        struct Entry e = {0};
        WideCharToMultiByte(CP_UTF8, 0, fd.cFileName, -1, e.name, sizeof e.name, NULL, NULL);
        if (skip_tomb) {
            char sub[MAX_PATH];
            if (rel[0]) snprintf(sub, sizeof sub, "%s\\%s", rel, e.name); else snprintf(sub, sizeof sub, "%s", e.name);
            if (tomb_hides(m, sub)) continue;
        }
        int dup = 0;
        for (int64_t i = 0; i < d->count && !dup; i++) dup = !_stricmp(d->e[i].name, e.name);
        if (dup) continue;
        e.type = isdir ? 0 : 1;
        e.size = isdir ? 0 : (int64_t)(((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
        d->e = realloc(d->e, (size_t)(d->count + 1) * sizeof *d->e);
        d->e[d->count++] = e;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static void fs_OpenDirectory(Ctx *c) {                   /* (DirectoryHandle *out, path, mode: 1 dirs, 2 files) */
    fs_init();
    char rel[MAX_PATH], path[MAX_PATH];
    Mount *m;
    EnterCriticalSection(&lock);
    uint32_t r = split_path(STR(1), &m, rel);
    if (!r && !(view_path(m, rel, path) && is_dir(path))) r = R_PATH_NOT_FOUND;
    int slot = -1;
    if (!r) {
        for (int i = 1; i < DIR_MAX && slot < 0; i++) if (!dirs[i].used) slot = i;
        if (slot < 0) r = R_GENERIC_FAILURE;
    }
    if (!r) {
        OpenDir *d = &dirs[slot];
        memset(d, 0, sizeof *d);
        d->used = 1;
        int want = (int)A(2) & 3;
        if (m->work[0]) { char w[MAX_PATH]; join(w, m->work, rel); if (is_dir(w)) list_into(d, m, w, rel, want, 0); }
        char cm[MAX_PATH]; join(cm, m->root, rel);
        if (is_dir(cm)) list_into(d, m, cm, rel, want, 1);
        qsort(d->e, (size_t)d->count, sizeof *d->e, entry_cmp);
    }
    LeaveCriticalSection(&lock);
    wr64(A(0), r ? 0 : (uint64_t)slot);
    RET(r);
}
static OpenDir *dir_of(uint64_t h) { return h > 0 && h < DIR_MAX && dirs[h].used ? &dirs[h] : NULL; }
/* ReadDirectory(s64 *out, DirectoryEntry *buf, DirectoryHandle, s64 max). DirectoryEntry: name[0x301], 3 pad,
 * u8 type at 0x304, 3 pad, s64 size at 0x308; 0x310 bytes. */
static void fs_ReadDirectory(Ctx *c) {
    EnterCriticalSection(&lock);
    OpenDir *d = dir_of(A(2));
    int64_t n = 0;
    if (d) {
        uint8_t *buf = (uint8_t *)(uintptr_t)A(1);
        for (; n < (int64_t)A(3) && d->next < d->count; n++, d->next++) {
            uint8_t *o = buf + 0x310 * n;
            memset(o, 0, 0x310);
            memcpy(o, d->e[d->next].name, 0x301);
            o[0x304] = d->e[d->next].type;
            memcpy(o + 0x308, &d->e[d->next].size, 8);
        }
    }
    LeaveCriticalSection(&lock);
    wr64(A(0), (uint64_t)n);
    RET(d ? 0 : R_GENERIC_FAILURE);
}
static void fs_GetDirectoryEntryCount(Ctx *c) {          /* (s64 *out, DirectoryHandle) */
    EnterCriticalSection(&lock);
    OpenDir *d = dir_of(A(1));
    if (d) wr64(A(0), (uint64_t)d->count);
    LeaveCriticalSection(&lock);
    RET(d ? 0 : R_GENERIC_FAILURE);
}
static void fs_CloseDirectory(Ctx *c) {
    EnterCriticalSection(&lock);
    OpenDir *d = dir_of(A(0));
    if (d) { free(d->e); memset(d, 0, sizeof *d); }
    LeaveCriticalSection(&lock);
}
static void fs_GetCurrentThreadFsContext(Ctx *c) { RET(0); }   /* returns const FsContext *: none */

#define FS(n) "_ZN2nn2fs" n
/* Host path of a guest path ("Contents:/movie/a.mp4"), as the game would see it now; 0 = not mounted or missing.
 * For host code that opens a game file itself (hle_movie.c: Media Foundation reads the movie). */
int mpj_fs_host_path(const char *guest, char *out) {
    fs_init();
    Mount *m;
    char rel[MAX_PATH];
    if (split_path(guest, &m, rel)) return 0;
    return view_path(m, rel, out);
}

const HleEntry hle_fs_table[] = {
    {FS("22QueryMountRomCacheSizeEPm"), fs_QueryMountRomCacheSize},
    {FS("8MountRomEPKc"), fs_MountRom},
    {FS("8MountRomEPKcPvm"), fs_MountRom},
    {FS("14EnsureSaveDataERKNS_7account3UidE"), fs_EnsureSaveData},
    {FS("13MountSaveDataEPKcRKNS_7account3UidE"), fs_MountSaveData},
    {FS("14CommitSaveDataEPKc"), fs_CommitSaveData},
    {FS("7UnmountEPKc"), fs_Unmount},
    {FS("8OpenFileEPNS0_10FileHandleEPKci"), fs_OpenFile},
    {FS("9CloseFileENS0_10FileHandleE"), fs_CloseFile},
    {FS("8ReadFileENS0_10FileHandleElPvm"), fs_ReadFile},
    {FS("8ReadFileEPmNS0_10FileHandleElPvm"), fs_ReadFileCount},
    {FS("9WriteFileENS0_10FileHandleElPKvmRKNS0_11WriteOptionE"), fs_WriteFile},
    {FS("11GetFileSizeEPlNS0_10FileHandleE"), fs_GetFileSize},
    {FS("11SetFileSizeENS0_10FileHandleEl"), fs_SetFileSize},
    {FS("9FlushFileENS0_10FileHandleE"), fs_FlushFile},
    {FS("10CreateFileEPKcl"), fs_CreateFile},
    {FS("10DeleteFileEPKc"), fs_DeleteFile},
    {FS("15CreateDirectoryEPKc"), fs_CreateDirectory},
    {FS("26DeleteDirectoryRecursivelyEPKc"), fs_DeleteDirectoryRecursively},
    {FS("12GetEntryTypeEPNS0_18DirectoryEntryTypeEPKc"), fs_GetEntryType},
    {FS("13OpenDirectoryEPNS0_15DirectoryHandleEPKci"), fs_OpenDirectory},
    {FS("13ReadDirectoryEPlPNS0_14DirectoryEntryENS0_15DirectoryHandleEl"), fs_ReadDirectory},
    {FS("22GetDirectoryEntryCountEPlNS0_15DirectoryHandleE"), fs_GetDirectoryEntryCount},
    {FS("14CloseDirectoryENS0_15DirectoryHandleE"), fs_CloseDirectory},
    {FS("25GetCurrentThreadFsContextEv"), fs_GetCurrentThreadFsContext},
    {FS("25SetCurrentThreadFsContextEPKNS0_9FsContextE"), fs_none},
    {FS("26SetPriorityOnCurrentThreadENS0_8PriorityE"), fs_none},
    {NULL, NULL}
};
