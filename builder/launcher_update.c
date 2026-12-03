/* SPDX-License-Identifier: GPL-3.0-or-later
 * The launcher's updates: asks the project's GitHub releases (MPJ_UPDATE_REPO) for the latest
 * release; when it is newer than this release's VERSION, the window offers it. Installing (after the player says yes):
 * downloads the release's Windows zip into <data>\cache\update, checks its size and the SHA-256 GitHub gives for it
 * (no checksum, no install), unpacks it with Windows' own tar.exe into <release>\.update-new, then moves each of the
 * release's top-level files and folders aside into <release>\.update-old and the new ones in (all moved back if one
 * move fails). recompdata (the build, saves, settings) is never touched. The next start deletes .update-old.
 * MPJ_UPDATE_URL (tests) replaces the GitHub address; plain http is allowed only to this computer (localhost). */
#include "launcher.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

UpdateInfo g_update;
static DWORD g_status;                                  /* the last answer's HTTP status */

/* ---------------------------------------------------------------------------------------------------------- small */
static int exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

static void post_progress(int per_mille, const wchar_t *text) {
    wchar_t *w = NULL;
    if (text) {
        size_t n = wcslen(text) + 1;
        w = HeapAlloc(GetProcessHeap(), 0, n * sizeof *w);
        if (w) memcpy(w, text, n * sizeof *w);
    }
    if (!PostMessageW(g_main, WM_UPDATE_PROGRESS, (WPARAM)per_mille, (LPARAM)w) && w) HeapFree(GetProcessHeap(), 0, w);
}

static void post_done(int ok, const wchar_t *why) {
    wchar_t *w = NULL;
    if (why) {
        size_t n = wcslen(why) + 1;
        w = HeapAlloc(GetProcessHeap(), 0, n * sizeof *w);
        if (w) memcpy(w, why, n * sizeof *w);
    }
    if (!PostMessageW(g_main, WM_UPDATE_DONE, (WPARAM)ok, (LPARAM)w) && w) HeapFree(GetProcessHeap(), 0, w);
}

void release_version(wchar_t *out, int n) {
    wchar_t p[MAX_PATH];
    char b[64] = "";
    out[0] = 0;
    _snwprintf(p, MAX_PATH, L"%ls\\VERSION", g_dir);
    FILE *f = _wfopen(p, L"rb");
    if (!f) return;
    size_t got = fread(b, 1, sizeof b - 1, f);
    fclose(f);
    b[got] = 0;
    b[strcspn(b, "\r\n \t")] = 0;
    utf8_to_wide(b, out, n);
}

static void parse_version(const wchar_t *s, int v[3], int *pre) {
    if (*s == L'v' || *s == L'V') s++;
    for (int i = 0; i < 3; i++) {
        wchar_t *e;
        v[i] = (int)wcstol(s, &e, 10);
        s = e;
        if (*s == L'.') s++;
    }
    *pre = *s == L'-';
}

int version_newer(const wchar_t *tag, const wchar_t *have) {
    int a[3], b[3], ap, bp;
    parse_version(tag, a, &ap);
    parse_version(have, b, &bp);
    for (int i = 0; i < 3; i++)
        if (a[i] != b[i]) return a[i] > b[i];
    return bp && !ap;                                   /* 0.2.0 is newer than 0.2.0-test */
}

#ifndef MPJ_UPDATE_REPO
#define MPJ_UPDATE_REPO "Kevcar98/MPJRecomp"         /* the project's GitHub repo: owner/name */
#endif

int update_repo(char *owner_repo, int n) {
    if ((int)sizeof MPJ_UPDATE_REPO > n || !MPJ_UPDATE_REPO[0]) return 0;
    memcpy(owner_repo, MPJ_UPDATE_REPO, sizeof MPJ_UPDATE_REPO);
    return 1;
}

/* -------------------------------------------------------------------------------------------------- a small JSON reader */
static const char *ws(const char *p) { while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++; return p; }
static const char *skip_str(const char *p) {
    for (p++; *p && *p != '"'; p++)
        if (*p == '\\' && p[1]) p++;
    return *p ? p + 1 : NULL;
}
static const char *skip_val(const char *p) {
    p = ws(p);
    if (*p == '"') return skip_str(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        p = ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (close == '}') {
                if (*p != '"' || !(p = skip_str(p))) return NULL;
                p = ws(p);
                if (*p != ':') return NULL;
                p++;
            }
            if (!(p = skip_val(p))) return NULL;
            p = ws(p);
            if (*p == ',') { p = ws(p + 1); continue; }
            return *p == close ? p + 1 : NULL;
        }
    }
    const char *s = p;
    while (*p && !strchr(",}] \t\r\n", *p)) p++;
    return p > s ? p : NULL;
}
static const char *obj_get(const char *o, const char *key) {  /* the value of a member of the object at o */
    o = ws(o);
    if (!o || *o != '{') return NULL;
    const char *p = ws(o + 1);
    size_t kn = strlen(key);
    while (*p == '"') {
        const char *ks = p + 1, *ke = skip_str(p);
        if (!ke) return NULL;
        p = ws(ke);
        if (*p != ':') return NULL;
        p = ws(p + 1);
        if ((size_t)(ke - 1 - ks) == kn && !memcmp(ks, key, kn)) return p;
        if (!(p = skip_val(p))) return NULL;
        p = ws(p);
        if (*p != ',') break;
        p = ws(p + 1);
    }
    return NULL;
}
static int hexv(char h) { return h >= '0' && h <= '9' ? h - '0' : (h | 32) >= 'a' && (h | 32) <= 'f' ? (h | 32) - 'a' + 10 : -1; }
static int jstr(const char *p, char *out, size_t n) {   /* a string value, as UTF-8 */
    size_t k = 0;
    if (!p || *p != '"' || !n) return 0;
    for (p++; *p && *p != '"'; ) {
        unsigned c = (unsigned char)*p++;
        if (c == '\\') {
            c = (unsigned char)*p++;
            if (c == 'n') c = '\n'; else if (c == 't') c = '\t'; else if (c == 'r') c = '\r';
            else if (c == 'b') c = '\b'; else if (c == 'f') c = '\f';
            else if (c == 'u') {
                unsigned v = 0;
                for (int i = 0; i < 4; i++) { int h = hexv(*p); if (h < 0) return 0; v = v * 16 + (unsigned)h; p++; }
                if (v >= 0xD800 && v < 0xE000) v = '?';
                char b[3];
                int m = 0;
                if (v < 0x80) b[m++] = (char)v;
                else if (v < 0x800) { b[m++] = (char)(0xC0 | v >> 6); b[m++] = (char)(0x80 | (v & 63)); }
                else { b[m++] = (char)(0xE0 | v >> 12); b[m++] = (char)(0x80 | (v >> 6 & 63)); b[m++] = (char)(0x80 | (v & 63)); }
                for (int i = 0; i < m; i++) if (k + 1 < n) out[k++] = b[i];
                continue;
            } else if (!c) return 0;
        }
        if (k + 1 < n) out[k++] = (char)c;
    }
    out[k] = 0;
    return *p == '"';
}

/* ------------------------------------------------------------------------------------------------------------- HTTP */
static int host_is_local(const wchar_t *h) { return !_wcsicmp(h, L"localhost") || !wcscmp(h, L"127.0.0.1") || !wcscmp(h, L"[::1]"); }

/* GET url: into file (when given, at most `limit` bytes, progress posted) or into a NUL-ended buffer (*body, free()).
 * https only, or http to localhost. 0 on failure, with the reason in why. */
static int http_get(const wchar_t *url, int api, HANDLE file, unsigned long long limit, char **body, wchar_t *why, int wn) {
    URL_COMPONENTS uc;
    wchar_t host[256], *path;
    ZeroMemory(&uc, sizeof uc);
    uc.dwStructSize = sizeof uc;
    uc.dwHostNameLength = uc.dwUrlPathLength = uc.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, 0, 0, &uc) || uc.dwHostNameLength >= 256) { _snwprintf(why, wn, L"a bad address"); return 0; }
    memcpy(host, uc.lpszHostName, uc.dwHostNameLength * sizeof *host);
    host[uc.dwHostNameLength] = 0;
    int secure = uc.nScheme == INTERNET_SCHEME_HTTPS;
    if (!secure && !host_is_local(host)) { _snwprintf(why, wn, L"not a secure (https) address"); return 0; }
    path = uc.lpszUrlPath;                              /* the path and the ?query after it */

    int ok = 0;
    HINTERNET s = WinHttpOpen(L"MPJRecomp", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) s = WinHttpOpen(L"MPJRecomp", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET c = s ? WinHttpConnect(s, host, uc.nPort, 0) : NULL;
    HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path && *path ? path : L"/", NULL, WINHTTP_NO_REFERER,
                                         WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (s) WinHttpSetTimeouts(s, 15000, 15000, 15000, 60000);
    const wchar_t *hdr = api ? L"Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28\r\n" : WINHTTP_NO_ADDITIONAL_HEADERS;
    if (!r || !WinHttpSendRequest(r, hdr, api ? (DWORD)-1 : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) || !WinHttpReceiveResponse(r, NULL)) {
        _snwprintf(why, wn, L"no answer from %ls (Windows error %lu)", host, GetLastError());
        goto end;
    }
    DWORD status = 0, sz = sizeof status;
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    g_status = status;
    if (status != 200) { _snwprintf(why, wn, L"%ls answered %lu", host, status); goto end; }

    static char buf[65536];
    unsigned long long total = 0, max = file ? limit : 4u << 20;
    size_t cap = 0;
    char *b = NULL;
    int last = -1;
    for (;;) {
        DWORD got = 0;
        if (!WinHttpReadData(r, buf, sizeof buf, &got)) { _snwprintf(why, wn, L"the download broke off (Windows error %lu)", GetLastError()); free(b); goto end; }
        if (!got) break;
        if (total + got > max) { _snwprintf(why, wn, L"more data than expected"); free(b); goto end; }
        if (file) {
            DWORD w;
            if (!WriteFile(file, buf, got, &w, NULL) || w != got) { _snwprintf(why, wn, L"cannot write the download (disk full?)"); goto end; }
            int pm = limit ? (int)(total * 900 / limit) : 0;
            if (pm / 10 != last) { last = pm / 10; post_progress(pm, NULL); }
        } else {
            if (total + got + 1 > cap) {
                cap = (size_t)(total + got + 1) * 2;
                char *nb = realloc(b, cap);
                if (!nb) { free(b); goto end; }
                b = nb;
            }
            memcpy(b + total, buf, got);
        }
        total += got;
    }
    if (file && limit && total != limit) { _snwprintf(why, wn, L"the download has the wrong size"); goto end; }
    if (!file) { if (!b) b = malloc(1); if (!b) goto end; b[total] = 0; *body = b; }
    ok = 1;
end:
    if (r) WinHttpCloseHandle(r);
    if (c) WinHttpCloseHandle(c);
    if (s) WinHttpCloseHandle(s);
    return ok;
}

/* ------------------------------------------------------------------------------------------------------- the check */
static int g_force;

static DWORD WINAPI check_thread(LPVOID arg) {
    (void)arg;
    wchar_t url[600], why[256], ini[MAX_PATH];
    char repo[200], v[64];
    launcher_ini_path(ini);
    DWORD n = GetEnvironmentVariableW(L"MPJ_UPDATE_URL", url, 600);
    if (!n || n >= 600) {
        if (!update_repo(repo, sizeof repo)) { PostMessageW(g_main, WM_UPDATE_INFO, 2, 0); return 0; }
        _snwprintf(url, 600, L"https://api.github.com/repos/%hs/releases/latest", repo);
    }
    if (!g_force) {
        if (ini_get(ini, "update_check", v, sizeof v) && !strcmp(v, "0")) { PostMessageW(g_main, WM_UPDATE_INFO, 3, 0); return 0; }
        long long last = ini_get(ini, "last_update_check", v, sizeof v) ? _atoi64(v) : 0, now = (long long)time(NULL);
        if (last && now - last < 86400 && now >= last) {                         /* asked today: the answer it got */
            if (ini_get(ini, "update_seen", v, sizeof v) && *v) {
                wchar_t have[64], tag[64];
                release_version(have, 64);
                utf8_to_wide(v, tag, 64);
                if (*have && version_newer(tag, have)) { g_force = 1; goto ask; }   /* still newer: get its details */
            }
            PostMessageW(g_main, WM_UPDATE_INFO, 4, 0);
            return 0;
        }
    }
ask:;
    char *body = NULL;
    g_status = 0;
    if (!http_get(url, 1, NULL, 0, &body, why, 256)) {
        if (g_status == 404) { PostMessageW(g_main, WM_UPDATE_INFO, 5, 0); return 0; }   /* no release yet */
        wchar_t *w = HeapAlloc(GetProcessHeap(), 0, 256 * sizeof *w);
        if (w) _snwprintf(w, 256, L"%ls", why);
        if (!PostMessageW(g_main, WM_UPDATE_INFO, (WPARAM)-1, (LPARAM)w) && w) HeapFree(GetProcessHeap(), 0, w);
        return 0;
    }
    UpdateInfo u;
    ZeroMemory(&u, sizeof u);
    char s[1024];
    int okj = jstr(obj_get(body, "tag_name"), s, sizeof s);
    if (okj) utf8_to_wide(s, u.tag, 64);
    if (jstr(obj_get(body, "html_url"), s, sizeof s)) utf8_to_wide(s, u.page, 512);
    const char *a = obj_get(body, "assets");
    if (a && *a == '[') {
        const char *p = ws(a + 1);
        while (*p == '{') {
            char name[256];
            if (jstr(obj_get(p, "name"), name, sizeof name)) {
                size_t nl = strlen(name), sl = strlen("-Windows-x64.zip");
                int safe = nl > sl && strspn(name, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == nl;
                if (safe && !strcmp(name + nl - sl, "-Windows-x64.zip") && jstr(obj_get(p, "browser_download_url"), s, sizeof s)) {
                    utf8_to_wide(name, u.asset, 256);
                    utf8_to_wide(s, u.url, 1024);
                    const char *sz = obj_get(p, "size");
                    u.size = sz ? strtoull(sz, NULL, 10) : 0;
                    char dg[100];
                    if (jstr(obj_get(p, "digest"), dg, sizeof dg) && !_strnicmp(dg, "sha256:", 7) && strlen(dg + 7) == 64
                        && strspn(dg + 7, "0123456789abcdefABCDEF") == 64) {
                        for (int i = 0; i < 64; i++) u.sha256[i] = (char)(dg[7 + i] | 32);
                        u.sha256[64] = 0;
                    }
                    break;
                }
            }
            if (!(p = skip_val(p))) break;
            p = ws(p);
            if (*p != ',') break;
            p = ws(p + 1);
        }
    }
    free(body);
    if (!okj || !*u.tag) {
        wchar_t *w = HeapAlloc(GetProcessHeap(), 0, 64 * sizeof *w);
        if (w) _snwprintf(w, 64, L"an answer it did not understand");
        if (!PostMessageW(g_main, WM_UPDATE_INFO, (WPARAM)-1, (LPARAM)w) && w) HeapFree(GetProcessHeap(), 0, w);
        return 0;
    }
    char now[32], tag8[128];
    snprintf(now, sizeof now, "%lld", (long long)time(NULL));
    ini_set(ini, "last_update_check", now, NULL);
    WideCharToMultiByte(CP_UTF8, 0, u.tag, -1, tag8, sizeof tag8, NULL, NULL);
    ini_set(ini, "update_seen", tag8, NULL);
    wchar_t have[64];
    release_version(have, 64);
    g_update = u;
    PostMessageW(g_main, WM_UPDATE_INFO, *have && version_newer(u.tag, have) ? 1 : 0, 0);
    return 0;
}

void update_check_start(int force) {
    g_force = force;
    HANDLE t = CreateThread(NULL, 0, check_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
}

/* ------------------------------------------------------------------------------------------------------ the install */
static void rm_tree(const wchar_t *p) {                 /* only the update's own folders (checked by the callers' names) */
    DWORD a = GetFileAttributesW(p);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(p, a & ~FILE_ATTRIBUTE_READONLY);
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) { DeleteFileW(p); return; }
    if (!(a & FILE_ATTRIBUTE_REPARSE_POINT)) {           /* a link: removed itself, never what it points to */
        wchar_t q[MAX_PATH];
        _snwprintf(q, MAX_PATH, L"%ls\\*", p);
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(q, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                _snwprintf(q, MAX_PATH, L"%ls\\%ls", p, fd.cFileName);
                rm_tree(q);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
    RemoveDirectoryW(p);
}

static void update_dirs(wchar_t *old, wchar_t *nw, wchar_t *cache) {
    _snwprintf(old, MAX_PATH, L"%ls\\.update-old", g_dir);
    _snwprintf(nw, MAX_PATH, L"%ls\\.update-new", g_dir);
    _snwprintf(cache, MAX_PATH, L"%ls\\cache\\update", g_data);
}

void update_cleanup(void) {
    wchar_t old[MAX_PATH], nw[MAX_PATH], cache[MAX_PATH];
    update_dirs(old, nw, cache);
    for (int i = 0; i < 25 && exists(old); i++) {       /* the old program may still be closing */
        rm_tree(old);
        if (exists(old)) Sleep(200);
    }
    rm_tree(nw);
    rm_tree(cache);
}

static int file_sha256(const wchar_t *path, char hex[65]) {
    BCRYPT_ALG_HANDLE a = NULL;
    BCRYPT_HASH_HANDLE h = NULL;
    unsigned char d[32];
    int ok = 0;
    HANDLE f = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    if (BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, NULL, 0) >= 0 && BCryptCreateHash(a, &h, NULL, 0, NULL, 0, 0) >= 0) {
        static unsigned char buf[1 << 16];
        DWORD got;
        ok = 1;
        while (ok && ReadFile(f, buf, sizeof buf, &got, NULL) && got) ok = BCryptHashData(h, buf, got, 0) >= 0;
        ok = ok && BCryptFinishHash(h, d, 32, 0) >= 0;
    }
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    CloseHandle(f);
    if (ok) for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", d[i]);
    return ok;
}

static int unpack(const wchar_t *zip, const wchar_t *to) {
    wchar_t tar[MAX_PATH], cmd[3 * MAX_PATH + 64];
    GetSystemDirectoryW(tar, MAX_PATH);
    wcscat(tar, L"\\tar.exe");
    _snwprintf(cmd, 3 * MAX_PATH + 64, L"\"%ls\" -x -f \"%ls\" -C \"%ls\"", tar, zip, to);
    STARTUPINFOW si = {sizeof si};
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(tar, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, to, &si, &pi)) return 0;
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return code == 0;
}

#define MAXTOP 128
static int swap_in(const wchar_t *root, const wchar_t *old, wchar_t *why, int wn) {
    static wchar_t names[MAXTOP][MAX_PATH];
    int n = 0, out[MAXTOP] = {0}, in[MAXTOP] = {0};
    wchar_t q[MAX_PATH], a[MAX_PATH], b[MAX_PATH];
    _snwprintf(q, MAX_PATH, L"%ls\\*", root);
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(q, &fd);
    if (h == INVALID_HANDLE_VALUE) { _snwprintf(why, wn, L"the new release is empty"); return 0; }
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (!_wcsicmp(fd.cFileName, L"recompdata") || !_wcsnicmp(fd.cFileName, L".update", 7)) continue;
        if (n == MAXTOP) { FindClose(h); _snwprintf(why, wn, L"the new release has too many files at its top"); return 0; }
        _snwprintf(names[n++], MAX_PATH, L"%ls", fd.cFileName);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    rm_tree(old);
    if (!CreateDirectoryW(old, NULL)) { _snwprintf(why, wn, L"cannot make %ls", old); return 0; }
    int i;
    for (i = 0; i < n; i++) {
        _snwprintf(a, MAX_PATH, L"%ls\\%ls", g_dir, names[i]);
        if (exists(a)) {
            _snwprintf(b, MAX_PATH, L"%ls\\%ls", old, names[i]);
            if (!MoveFileExW(a, b, 0)) break;
            out[i] = 1;
        }
        _snwprintf(b, MAX_PATH, L"%ls\\%ls", root, names[i]);
        if (!MoveFileExW(b, a, 0)) break;
        in[i] = 1;
    }
    if (i == n) return 1;
    DWORD e = GetLastError();
    for (; i >= 0; i--) {                               /* back as it was */
        _snwprintf(a, MAX_PATH, L"%ls\\%ls", g_dir, names[i]);
        if (in[i]) { _snwprintf(b, MAX_PATH, L"%ls\\%ls", root, names[i]); MoveFileExW(a, b, 0); }
        if (out[i]) { _snwprintf(b, MAX_PATH, L"%ls\\%ls", old, names[i]); MoveFileExW(b, a, 0); }
    }
    _snwprintf(why, wn, L"a file of this release is in use (Windows error %lu). Close the game and try again", e);
    return 0;
}

static DWORD WINAPI install_thread(LPVOID arg) {
    (void)arg;
    UpdateInfo u = g_update;
    wchar_t old[MAX_PATH], nw[MAX_PATH], cache[MAX_PATH], zip[MAX_PATH], why[400];
    update_dirs(old, nw, cache);
    if (!*u.url || !u.size) { post_done(0, L"the release has no Windows download"); return 0; }
    if (!*u.sha256) { post_done(0, L"GitHub gave no checksum for the download, so it is not installed"); return 0; }
    rm_tree(cache);
    wchar_t parent[MAX_PATH];
    _snwprintf(parent, MAX_PATH, L"%ls\\cache", g_data);
    CreateDirectoryW(g_data, NULL);
    CreateDirectoryW(parent, NULL);
    CreateDirectoryW(cache, NULL);
    _snwprintf(zip, MAX_PATH, L"%ls\\%ls", cache, u.asset);

    post_progress(0, L"Downloading...");
    HANDLE f = CreateFileW(zip, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) { post_done(0, L"cannot save the download"); return 0; }
    int ok = http_get(u.url, 0, f, u.size, NULL, why, 400);
    CloseHandle(f);
    if (!ok) { rm_tree(cache); post_done(0, why); return 0; }

    post_progress(910, L"Checking the download...");
    char hex[65] = "";
    if (!file_sha256(zip, hex) || strcmp(hex, u.sha256)) { rm_tree(cache); post_done(0, L"the download is damaged (its checksum is wrong)"); return 0; }

    post_progress(930, L"Unpacking...");
    rm_tree(nw);
    if (!CreateDirectoryW(nw, NULL) || !unpack(zip, nw)) { rm_tree(nw); rm_tree(cache); post_done(0, L"cannot unpack the download"); return 0; }
    rm_tree(cache);

    wchar_t root[MAX_PATH], t[MAX_PATH];                /* the zip's files, or its one top folder's */
    _snwprintf(root, MAX_PATH, L"%ls", nw);
    _snwprintf(t, MAX_PATH, L"%ls\\MPJRecomp.exe", root);
    if (!exists(t)) {
        WIN32_FIND_DATAW fd;
        _snwprintf(t, MAX_PATH, L"%ls\\*", nw);
        HANDLE h = FindFirstFileW(t, &fd);
        int dirs = 0, files = 0;
        wchar_t one[MAX_PATH] = L"";
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { dirs++; _snwprintf(one, MAX_PATH, L"%ls", fd.cFileName); }
                else files++;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (dirs == 1 && !files) _snwprintf(root, MAX_PATH, L"%ls\\%ls", nw, one);
        _snwprintf(t, MAX_PATH, L"%ls\\MPJRecomp.exe", root);
    }
    _snwprintf(why, 400, L"%ls\\VERSION", root);
    if (!exists(t) || !exists(why)) { rm_tree(nw); post_done(0, L"the download is not an MPJ Recomp release"); return 0; }

    post_progress(960, L"Installing...");
    if (!swap_in(root, old, why, 400)) { rm_tree(nw); post_done(0, why); return 0; }
    rm_tree(nw);
    post_progress(1000, L"Installed.");
    post_done(1, NULL);
    return 0;
}

void update_install_start(void) {
    HANDLE t = CreateThread(NULL, 0, install_thread, NULL, 0, NULL);
    if (t) CloseHandle(t);
    else post_done(0, L"cannot start the download");
}
