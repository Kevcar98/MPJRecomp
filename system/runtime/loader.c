/* SPDX-License-Identifier: GPL-3.0-or-later
 * C loader: the same model as translation/loader (module.py + link.py), checked against its output.
 * Reads NSOs from the dump, decompresses (LZ4), checks segment SHA-256, maps each image at its fixed base,
 * applies RELA/JMPREL/RELR, binds symbols in global scope (first definition wins; LOCAL or hidden/protected
 * symbols bind to their own module), and refuses to continue unless every relocated image hashes to the
 * value in layout.txt. */
#include <windows.h>
#include <bcrypt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "mpjrt.h"

#define MAX_IMAGES 160
static MpjImage images[MAX_IMAGES];
static int nimages;

/* ---------------------------------------------------------------- layout.txt */
int mpj_load_layout(const char *work_dir) {
    char p[MAX_PATH];
    snprintf(p, sizeof p, "%s\\layout.txt", work_dir);
    FILE *f = fopen(p, "r");
    if (!f) { mpj_log("cannot open %s (run: python -m translation.loader ...)", p); return -1; }
    MpjImage im;
    while (nimages < MAX_IMAGES) {
        memset(&im, 0, sizeof im);
        unsigned long long base, size;
        if (fscanf(f, "%31s %3s %llx %llx %64s", im.name, im.kind, &base, &size, im.ref_sha) != 5) break;
        im.base = base; im.map_size = size;
        images[nimages++] = im;
    }
    fclose(f);
    return nimages ? 0 : -1;
}

MpjImage *mpj_image(const char *name) {
    for (int i = 0; i < nimages; i++)
        if (!strcmp(images[i].name, name)) return &images[i];
    return NULL;
}

/* the i-th image of layout.txt (layout order), NULL past the end */
MpjImage *mpj_image_at(int i) { return i >= 0 && i < nimages ? &images[i] : NULL; }

/* ---------------------------------------------------------------- helpers */
static uint32_t u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }
static uint64_t u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }

static int sha256(const void *data, size_t n, uint8_t out[32]) {
    static BCRYPT_ALG_HANDLE alg;
    BCRYPT_HASH_HANDLE h;
    if (!alg && BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0)) return -1;
    if (BCryptCreateHash(alg, &h, NULL, 0, NULL, 0, 0)) return -1;
    const uint8_t *p = data;
    while (n) {                                      /* BCryptHashData takes a ULONG length */
        ULONG k = n > 0x40000000 ? 0x40000000 : (ULONG)n;
        BCryptHashData(h, (PUCHAR)p, k, 0);
        p += k; n -= k;
    }
    NTSTATUS st = BCryptFinishHash(h, out, 32, 0);
    BCryptDestroyHash(h);
    return st ? -1 : 0;
}
static void hex(const uint8_t *b, int n, char *out) {
    for (int i = 0; i < n; i++) sprintf(out + 2 * i, "%02x", b[i]);
}

static int lz4_block(const uint8_t *src, size_t n, uint8_t *dst, size_t out_size) {
    size_t i = 0, o = 0;
    while (i < n) {
        unsigned token = src[i++];
        size_t lit = token >> 4;
        if (lit == 15) { unsigned b; do { b = src[i++]; lit += b; } while (b == 255); }
        if (o + lit > out_size || i + lit > n) return -1;
        memcpy(dst + o, src + i, lit); o += lit; i += lit;
        if (i >= n) break;
        size_t off = src[i] | (src[i + 1] << 8); i += 2;
        if (!off || off > o) return -1;
        size_t len = token & 15;
        if (len == 15) { unsigned b; do { b = src[i++]; len += b; } while (b == 255); }
        len += 4;
        if (o + len > out_size) return -1;
        for (size_t k = 0; k < len; k++, o++) dst[o] = dst[o - off];   /* overlapping copy byte by byte */
    }
    return o == out_size ? 0 : -1;
}

static uint8_t *read_file(const char *path, size_t *size) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    uint8_t *b = malloc(n);
    if (b && fread(b, 1, n, f) != (size_t)n) { free(b); b = NULL; }
    fclose(f);
    *size = n;
    return b;
}

static int parse_dynamic(MpjImage *im);

/* ---------------------------------------------------------------- NSO */
int mpj_load_nso(MpjImage *im, const char *path) {
    size_t fsize;
    uint8_t *raw = read_file(path, &fsize);
    if (!raw || fsize < 0x100 || memcmp(raw, "NSO0", 4)) { mpj_log("%s: not an NSO", path); return -1; }
    uint32_t flags = u32(raw + 0x0C);
    uint32_t seg[3][3], csz[3];
    for (int k = 0; k < 3; k++) {
        for (int j = 0; j < 3; j++) seg[k][j] = u32(raw + 0x10 + k * 0x10 + j * 4);
        csz[k] = u32(raw + 0x60 + k * 4);
    }
    im->image_size = (uint64_t)seg[2][1] + seg[2][2];
    im->image = calloc(1, im->image_size);
    for (int k = 0; k < 3; k++) {
        uint8_t *dst = im->image + seg[k][1];
        if (flags & (1u << k)) {
            if (lz4_block(raw + seg[k][0], csz[k], dst, seg[k][2])) { mpj_log("%s: LZ4 error in segment %d", im->name, k); return -1; }
        } else memcpy(dst, raw + seg[k][0], seg[k][2]);
        uint8_t h[32];
        sha256(dst, seg[k][2], h);
        if (memcmp(h, raw + 0xA0 + 0x20 * k, 32)) { mpj_log("%s: segment %d hash mismatch", im->name, k); return -1; }
    }
    im->text_off = seg[0][1]; im->text_size = seg[0][2];
    im->ro_off = seg[1][1]; im->ro_size = seg[1][2];
    im->data_off = seg[2][1]; im->data_size = seg[2][2];
    im->bss_size = u32(raw + 0x3C);
    im->file = raw;
    return parse_dynamic(im);
}

static int parse_dynamic(MpjImage *im) {
    uint8_t *I = im->image;
    im->mod0 = u32(I + 4);
    if (memcmp(I + im->mod0, "MOD0", 4)) { mpj_log("%s: no MOD0", im->name); return -1; }
    int32_t dyn_o, ehs, ehe;
    memcpy(&dyn_o, I + im->mod0 + 4, 4);
    memcpy(&ehs, I + im->mod0 + 16, 4);
    memcpy(&ehe, I + im->mod0 + 20, 4);
    im->dynamic = im->mod0 + dyn_o;
    im->eh_hdr_start = im->mod0 + ehs; im->eh_hdr_end = im->mod0 + ehe;
    for (uint64_t p = im->dynamic;; p += 16) {
        int64_t tag = (int64_t)u64(I + p);
        uint64_t val = u64(I + p + 8);
        if (tag == 0) break;
        if (tag > 0 && tag < 64 && tag != 1 && !im->dt[tag]) im->dt[tag] = val;
    }
    im->symtab = im->dt[6]; im->strtab = im->dt[5];
    im->nsym = im->dt[4] ? u32(I + im->dt[4] + 4) : (im->strtab - im->symtab) / 24;
    im->relr = im->dt[36]; im->relrsz = im->dt[35];
    im->init_array = im->dt[25]; im->init_count = im->dt[27] / 8;
    return 0;
}

/* ---------------------------------------------------------------- NRO (M5) */
int mpj_sha256(const void *data, size_t n, uint8_t out[32]) { return sha256(data, n, out); }

/* An NRO is stored as it is mapped: header 0x10 'NRO0', image size at 0x18, text/ro/data (offset, size) at 0x20,
 * 0x28, 0x30, bss size at 0x38 (translation/loader/module.py load_nro). */
static int load_nro(MpjImage *im, const char *path) {
    size_t fsize;
    uint8_t *raw = read_file(path, &fsize);
    if (!raw || fsize < 0x80 || memcmp(raw + 0x10, "NRO0", 4)) { mpj_log("%s: not an NRO", path); free(raw); return -1; }
    uint32_t size = u32(raw + 0x18);
    if (size > fsize) { mpj_log("%s: image size beyond the file", path); return -1; }
    im->image_size = size;
    im->image = raw;                                  /* the image is the file's first `size` bytes */
    im->file = raw;
    im->file_size = fsize;
    im->text_off = u32(raw + 0x20); im->text_size = u32(raw + 0x24);
    im->ro_off = u32(raw + 0x28); im->ro_size = u32(raw + 0x2C);
    im->data_off = u32(raw + 0x30); im->data_size = u32(raw + 0x34);
    im->bss_size = u32(raw + 0x38);
    sha256(raw, fsize, im->file_sha);
    return parse_dynamic(im);
}

static int base_cmp(const void *a, const void *b) {
    uint64_t x = (*(MpjImage *const *)a)->base, y = (*(MpjImage *const *)b)->base;
    return x < y ? -1 : x > y;
}

static void scope_rebuild(void);
static SRWLOCK glock = SRWLOCK_INIT;                         /* the global symbol table (mpj_lookup_global) */

/* <dir>\**\<file>: the first match below dir (depth first), as translation/loader/pipeline.py's glob of romfs\nro */
static int find_below(const char *dir, const char *file, char *out, size_t n, int depth) {
    char q[MAX_PATH];
    snprintf(q, sizeof q, "%s\\%s", dir, file);
    if (GetFileAttributesA(q) != INVALID_FILE_ATTRIBUTES) { snprintf(out, n, "%s", q); return 1; }
    if (depth > 8) return 0;
    snprintf(q, sizeof q, "%s\\*", dir);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(q, &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    int found = 0;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
        snprintf(q, sizeof q, "%s\\%s", dir, fd.cFileName);
        found = find_below(q, file, out, n, depth + 1);
    } while (!found && FindNextFileA(h, &fd));
    FindClose(h);
    return found;
}

int mpj_find_nro(const char *dump_dir, const char *name, char *out, size_t n) {
    char dir[MAX_PATH], file[MAX_PATH];
    snprintf(dir, sizeof dir, "%s\\romfs\\nro", dump_dir);
    snprintf(file, sizeof file, "%s.nro", name);
    if (find_below(dir, file, out, n, 0)) return 0;
    snprintf(out, n, "%s\\%s", dir, file);                  /* not found: the error names where it looked */
    return -1;
}

int mpj_load_nros(const char *dump_dir) {
    MpjImage *nros[MAX_IMAGES];
    int n = 0;
    for (int i = 0; i < nimages; i++) {
        if (strcmp(images[i].kind, "nro")) continue;
        char p[MAX_PATH];
        mpj_find_nro(dump_dir, images[i].name, p, sizeof p);
        if (load_nro(&images[i], p)) return -1;
        nros[n++] = &images[i];
    }
    qsort(nros, n, sizeof *nros, base_cmp);
    int bad = mpj_link_nros(nros, n);
    AcquireSRWLockExclusive(&glock); scope_rebuild(); ReleaseSRWLockExclusive(&glock);      /* [M5] at run time only the NROs ldr:ro has mapped are in scope */
    mpj_log("loader: %d NROs read, reference relocation in full scope: %s", n,
            bad ? "MISMATCH with layout.txt (see above)" : "all == layout.txt (Python reference)");
    return bad ? -1 : 0;
}

MpjImage *mpj_nro_by_sha(const uint8_t sha[32]) {
    for (int i = 0; i < nimages; i++)
        if (!strcmp(images[i].kind, "nro") && images[i].image && !memcmp(images[i].file_sha, sha, 32)) return &images[i];
    return NULL;
}

const char *mpj_symbol_name(MpjImage *im, uint64_t i) {
    uint32_t off = u32(im->image + im->symtab + 24 * i);
    return (const char *)im->image + im->strtab + off;
}

/* ---------------------------------------------------------------- global symbol table */
typedef struct { const char *name; uint64_t addr; } SymSlot;
static SymSlot *gtab;
static uint64_t gcap, gused;

static uint64_t fnv(const char *s) {
    uint64_t h = 1469598103934665603ull;
    while (*s) { h ^= (uint8_t)*s++; h *= 1099511628211ull; }
    return h;
}
typedef struct { const char *name; uint64_t addr; uint64_t seq; } SymSlotX;
static uint64_t gseq;
static uint64_t *gseqs;                                       /* insertion order of each slot (for growing) */
static int gput(const char *name, uint64_t addr) {
    uint64_t i = fnv(name) & (gcap - 1);
    while (gtab[i].name) { if (!strcmp(gtab[i].name, name)) return 0; i = (i + 1) & (gcap - 1); }   /* first wins */
    gtab[i].name = name; gtab[i].addr = addr;
    if (!gseqs || gseqs[gcap] != gcap) {                      /* (re)allocate the order array for this capacity */
        free(gseqs); gseqs = calloc(gcap + 1, sizeof *gseqs); gseqs[gcap] = gcap;
    }
    gseqs[i] = ++gseq;
    return 1;
}
static int seq_cmp(const void *a, const void *b) {
    uint64_t x = ((const SymSlotX *)a)->seq, y = ((const SymSlotX *)b)->seq;
    return x < y ? -1 : x > y;
}
static SymSlot *gorder_save(SymSlot *old, uint64_t oc) {     /* old table's entries in insertion order */
    SymSlotX *x = calloc(gused ? gused : 1, sizeof *x);
    uint64_t n = 0;
    for (uint64_t i = 0; i < oc; i++) if (old[i].name) x[n++] = (SymSlotX){old[i].name, old[i].addr, gseqs[i]};
    qsort(x, n, sizeof *x, seq_cmp);
    SymSlot *out = calloc(n ? n : 1, sizeof *out);
    for (uint64_t i = 0; i < n; i++) out[i] = (SymSlot){x[i].name, x[i].addr};
    free(x);
    free(gseqs); gseqs = NULL; gseq = 0;
    return out;
}
/* The table is rebuilt when ldr:ro unloads an NRO, on the thread that asks; other threads resolve imports meanwhile (2026-11-20:
 * the title screen's L+R unloaded NRO op while the main thread resolved nn::os::TryWaitEvent for the first time: "no module
 * defines it"). Lookups hold it shared, additions and rebuilds exclusively (never while relocating: that looks up). */
int mpj_lookup_global(const char *name, uint64_t *addr) {
    int found = 0;
    AcquireSRWLockShared(&glock);
    if (gtab) {
        uint64_t i = fnv(name) & (gcap - 1);
        while (gtab[i].name) {
            if (!strcmp(gtab[i].name, name)) { *addr = gtab[i].addr; found = 1; break; }
            i = (i + 1) & (gcap - 1);
        }
    }
    ReleaseSRWLockShared(&glock);
    return found;
}

static int relocate_all(MpjImage **scope, int n, int verbose);

/* ---------------------------------------------------------------- link */
typedef struct { uint32_t st_name; uint8_t info, other; uint16_t shndx; uint64_t value, size; } Sym;
static Sym sym_at(MpjImage *im, uint64_t i) { Sym s; memcpy(&s, im->image + im->symtab + 24 * i, 24); return s; }

/* add the exported symbols of these images to the global table, after those already there (first wins) */
static void gadd(MpjImage **scope, int n) {
    uint64_t total = gused;
    for (int k = 0; k < n; k++) total += scope[k]->nsym;
    if (total * 2 > gcap) {                                   /* grow: re-insert in the original order */
        SymSlot *old = gtab; uint64_t oc = gcap;
        gcap = 1; while (gcap < total * 2) gcap <<= 1;
        gtab = calloc(gcap, sizeof *gtab);
        SymSlot *order = gorder_save(old, oc);
        for (uint64_t i = 0; i < gused; i++) gput(order[i].name, order[i].addr);
        free(order); free(old);
    }
    for (int k = 0; k < n; k++) {
        MpjImage *im = scope[k];
        for (uint64_t i = 1; i < im->nsym; i++) {
            Sym s = sym_at(im, i);
            if (!s.st_name || !s.shndx || (s.info >> 4) == 0 || (s.other & 3)) continue;
            if (gput(mpj_symbol_name(im, i), s.shndx == 0xFFF1 ? s.value : im->base + s.value)) gused++;
        }
    }
}

static MpjImage *exefs_scope[4];
static int n_exefs_scope;
static MpjImage *loaded_nros[MAX_IMAGES];
static int n_loaded_nros;

int mpj_link(MpjImage **scope, int n) {
    for (int k = 0; k < n && k < 4; k++) exefs_scope[k] = scope[k];
    n_exefs_scope = n < 4 ? n : 4;
    AcquireSRWLockExclusive(&glock); gadd(scope, n); ReleaseSRWLockExclusive(&glock);
    return relocate_all(scope, n, 1);
}

/* [M5] the global symbol table as Horizon's loaders see it at run time: the exefs modules, then the NROs loaded so far, in
 * load order (first definition wins). Rebuilt after the boot-time full-scope check and at every unload. */
static void scope_rebuild(void) {
    free(gtab); gtab = NULL; free(gseqs); gseqs = NULL; gcap = 0; gused = 0; gseq = 0;
    gadd(exefs_scope, n_exefs_scope);
    if (n_loaded_nros) gadd(loaded_nros, n_loaded_nros);
}

/* [M5] ldr:ro maps an NRO: its symbols join the scope after those already there; its reference relocation is computed in
 * that scope (what nn::ro will do), for mpj_verify_rtld_relocation after nn::ro::LoadModule */
int mpj_nro_loaded(MpjImage *im) {
    for (int k = 0; k < n_loaded_nros; k++) if (loaded_nros[k] == im) return 0;
    loaded_nros[n_loaded_nros++] = im;
    AcquireSRWLockExclusive(&glock); gadd(&im, 1); ReleaseSRWLockExclusive(&glock);
    free(im->eager); im->eager = NULL; free(im->jump_slot); im->jump_slot = NULL;
    return relocate_all(&im, 1, 2);
}
void mpj_nro_unloaded(MpjImage *im) {
    int k;
    for (k = 0; k < n_loaded_nros && loaded_nros[k] != im; k++) {}
    if (k == n_loaded_nros) return;
    memmove(&loaded_nros[k], &loaded_nros[k + 1], (size_t)(n_loaded_nros - k - 1) * sizeof *loaded_nros);
    n_loaded_nros--;
    AcquireSRWLockExclusive(&glock); scope_rebuild(); ReleaseSRWLockExclusive(&glock);
}

/* NROs: reference relocation in full scope (exefs, then NROs by base), as translation/loader does; quiet = one line */
int mpj_link_nros(MpjImage **nros, int n) {
    AcquireSRWLockExclusive(&glock); gadd(nros, n); ReleaseSRWLockExclusive(&glock);
    return relocate_all(nros, n, 0);
}

static int relocate_all(MpjImage **scope, int n, int verbose) {
    int bad = 0;
    for (int k = 0; k < n; k++) {
        MpjImage *im = scope[k];
        /* the reference relocation goes into a side buffer; guest memory is relocated by the lifted rtld */
        uint8_t *G = im->eager = malloc(im->image_size);
        im->jump_slot = calloc(im->image_size / 8 + 1, 1);
        free(im->reloc_mark); im->reloc_mark = calloc(im->image_size / 8 + 1, 1);
        memcpy(G, im->image, im->image_size);
        uint64_t unresolved = 0, applied = 0;
        uint64_t lists[2][2] = {{im->dt[7], im->dt[8]}, {im->dt[23], im->dt[2]}};
        for (int L = 0; L < 2; L++) {
            for (uint64_t q = lists[L][0]; q < lists[L][0] + lists[L][1]; q += 24) {
                uint64_t off = u64(im->image + q), info = u64(im->image + q + 8);
                int64_t addend; memcpy(&addend, im->image + q + 16, 8);
                uint32_t type = (uint32_t)info, si = (uint32_t)(info >> 32);
                uint64_t v = 0;
                if (type == 1027) v = im->base + addend;                      /* RELATIVE */
                else if (type == 257 || type == 1025 || type == 1026) {       /* ABS64, GLOB_DAT, JUMP_SLOT */
                    uint64_t s = 0;
                    if (si) {
                        Sym sy = sym_at(im, si);
                        uint64_t own = sy.shndx == 0xFFF1 ? sy.value : im->base + sy.value;
                        if (sy.shndx && ((sy.info >> 4) == 0 || (sy.other & 3))) s = own;
                        else if (!mpj_lookup_global(mpj_symbol_name(im, si), &s)) {
                            if (sy.shndx) s = own;
                            else if ((sy.info >> 4) != 2) unresolved++;
                        }
                    }
                    v = s ? s + addend : 0;
                } else { mpj_log("%s: unsupported relocation type %u", im->name, type); return -1; }
                if (type == 1026) im->jump_slot[off / 8] = 1;
                if (off / 8 < im->image_size / 8 + 1) im->reloc_mark[off / 8] = 1;
                memcpy(G + off, &v, 8);
                applied++;
            }
        }
        if (im->relrsz) {                                                     /* RELR */
            uint64_t where = 0;
            for (uint64_t q = im->relr; q < im->relr + im->relrsz; q += 8) {
                uint64_t w = u64(im->image + q);
                if (!(w & 1)) {
                    uint64_t v = u64(im->image + w) + im->base; memcpy(G + w, &v, 8); applied++; im->reloc_mark[w / 8] = 1;
                    where = w + 8;
                } else {
                    for (int b = 0; b < 63; b++)
                        if ((w >> (b + 1)) & 1) {
                            uint64_t a = where + 8 * b, v = u64(im->image + a) + im->base;
                            memcpy(G + a, &v, 8); applied++; im->reloc_mark[a / 8] = 1;
                        }
                    where += 63 * 8;
                }
            }
        }
        uint8_t h[32]; char hs[65];
        sha256(G, im->image_size, h);
        hex(h, 32, hs);
        int ok = verbose == 2 || !strcmp(hs, im->ref_sha);       /* [M5] 2: run-time scope, layout.txt does not apply */
        if (verbose == 1 || !ok || unresolved)
            mpj_log("loader: %-8s base 0x%llx  %llu relocations, %llu unresolved  sha256 %.16s... %s",
                    im->name, (unsigned long long)im->base, (unsigned long long)applied, (unsigned long long)unresolved,
                    hs, ok ? "== layout.txt (Python reference): OK" : "!= layout.txt: MISMATCH");
        if (!ok || unresolved) bad++;
    }
    return bad ? -1 : 0;
}

/* ---------------------------------------------------------------- Horizon-style mapping for rtld */
int mpj_map_unrelocated(MpjImage *im) {
    if (mpj_mem_map(im->base, im->map_size, im->name)) return -1;
    memcpy((void *)(uintptr_t)im->base, im->image, im->image_size);           /* bss stays zero */
    mpj_mem_describe_module(im->base, im->ro_off, im->data_off, im->map_size, im->name);
    return 0;
}

static void describe_addr(uint64_t v, char *out, size_t n) {
    for (int i = 0; i < nimages; i++)
        if (v >= images[i].base && v < images[i].base + images[i].map_size) {
            snprintf(out, n, "%s+0x%llx", images[i].name, (unsigned long long)(v - images[i].base));
            return;
        }
    snprintf(out, n, "0x%llx", (unsigned long long)v);
}

/* After the lifted rtld has relocated the modules: every byte must equal our reference relocation, except
 * JUMP_SLOT words of lazily bound modules (rtld leaves those pointing at PLT0 until first call). */
int mpj_verify_rtld_relocation(MpjImage **scope, int n) {
    int bad = 0;
    for (int k = 0; k < n; k++) {
        MpjImage *im = scope[k];
        const uint8_t *G = (const uint8_t *)(uintptr_t)im->base;
        uint64_t diff_words = 0, lazy_slots = 0, first = ~0ull;
        uint64_t got = im->dt[3];                    /* DT_PLTGOT: rtld fills GOT[1] (its module object) and GOT[2]
                                                        (lazy resolver) at run time; no relocation produces them */
        if (got) {
            uint64_t g1, g2;
            memcpy(&g1, G + got + 8, 8); memcpy(&g2, G + got + 16, 8);
            mpj_log("rtld relocation check: %-8s GOT[1] = 0x%llx, GOT[2] = 0x%llx (set by rtld)", im->name,
                    (unsigned long long)g1, (unsigned long long)g2);
        }
        int32_t mo_rel = 0;                          /* [M5] MOD0 +0x18: where the loader keeps its module object for this module */
        memcpy(&mo_rel, im->image + im->mod0 + 0x18, 4);
        uint64_t mo = (uint64_t)((int64_t)im->mod0 + mo_rel), mo_end = mo + 0x100;
        int nro = !strcmp(im->kind, "nro");
        for (uint64_t w = 0; w < im->image_size / 8; w++) {
            if (!memcmp(G + 8 * w, im->eager + 8 * w, 8)) continue;
            if (8 * w >= mo && 8 * w < mo_end) continue;
            if (nro && !im->reloc_mark[w]) continue;      /* [M5] constructors (already run) write their own data */
            if (got && (8 * w == got + 8 || 8 * w == got + 16)) continue;
            if (im->jump_slot[w]) { lazy_slots++; continue; }
            if (first == ~0ull) first = 8 * w;
            diff_words++;
        }
        mpj_log("%s relocation check: %-8s %llu %swords differ from the reference%s, %llu JUMP_SLOTs left lazy", nro ? "nn::ro" : "rtld", im->name,
                (unsigned long long)diff_words, nro ? "relocated " : "", diff_words ? " (MISMATCH)" : "", (unsigned long long)lazy_slots);
        if (diff_words) {
            mpj_log("  first difference at %s+0x%llx", im->name, (unsigned long long)first);
            /* the first differing words: relocation type there, guest and reference values as module + offset */
            int shown = 0;
            for (uint64_t w = first / 8; w < im->image_size / 8 && shown < 12; w++) {
                if (!memcmp(G + 8 * w, im->eager + 8 * w, 8) || im->jump_slot[w]) continue;
                if (8 * w >= mo && 8 * w < mo_end) continue;
                if (nro && !im->reloc_mark[w]) continue;
                if (got && (8 * w == got + 8 || 8 * w == got + 16)) continue;
                uint64_t gv, rv, type = 0;
                memcpy(&gv, G + 8 * w, 8); memcpy(&rv, im->eager + 8 * w, 8);
                uint64_t lists[2][2] = {{im->dt[7], im->dt[8]}, {im->dt[23], im->dt[2]}};
                for (int L = 0; L < 2 && !type; L++)
                    for (uint64_t q = lists[L][0]; q < lists[L][0] + lists[L][1]; q += 24)
                        if (u64(im->image + q) == 8 * w) { type = (uint32_t)u64(im->image + q + 8); break; }
                char gs[80], rs[80];
                describe_addr(gv, gs, sizeof gs); describe_addr(rv, rs, sizeof rs);
                mpj_log("    %s+0x%llx (relocation type %llu): guest %s, reference %s", im->name, (unsigned long long)(8 * w),
                        (unsigned long long)type, gs, rs);
                shown++;
            }
            bad++;
        }
    }
    return bad ? -1 : 0;
}

/* ---------------------------------------------------------------- symbolization for reports */
/* Nearest defined FUNC symbol at or below addr in the module that contains it (exported names only). */
const char *mpj_symbolize(uint64_t addr, uint64_t *offset_out) {
    for (int i = 0; i < nimages; i++) {
        MpjImage *im = &images[i];
        if (!im->image || addr < im->base || addr >= im->base + im->map_size) continue;
        uint64_t off = addr - im->base, best = 0;
        const char *name = NULL;
        for (uint64_t k = 1; k < im->nsym; k++) {
            Sym s = sym_at(im, k);
            if (!s.shndx || (s.info & 0xF) != 2 || s.value > off) continue;
            if (!name || s.value > best) { best = s.value; name = mpj_symbol_name(im, k); }
        }
        if (offset_out) *offset_out = off - best;
        return name;
    }
    return NULL;
}
