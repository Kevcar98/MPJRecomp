/* SPDX-License-Identifier: GPL-3.0-or-later
 * wt_glslang.dll check: one vertex, one fragment and one compute stage to SPIR-V; one broken stage must be rejected
 * with a message. Run beside wt_glslang.dll and glslang*.dll (MPJ_BIN_DIR). Exit 0 = pass. */
#include <windows.h>
#include <stdio.h>
#include <stdint.h>

static int (*to_spirv)(int, const char *, uint32_t **, size_t *, char *, size_t);
static void (*spv_free)(uint32_t *);

static int one(int stage, const char *src, int want_ok) {
    uint32_t *w = NULL; size_t n = 0; char log[1024];
    int ok = to_spirv(stage, src, &w, &n, log, sizeof log);
    int pass = want_ok ? (ok && n > 5 && w[0] == 0x07230203) : (!ok && log[0]);
    printf("%s stage %d: %s, %zu words%s%s\n", pass ? "PASS" : "FAIL", stage, ok ? "compiled" : "rejected", n,
           ok ? "" : " - ", ok ? "" : log);
    if (w) spv_free(w);
    return pass;
}

int main(void) {
    HMODULE m = LoadLibraryA("wt_glslang.dll");
    if (!m) { printf("FAIL: wt_glslang.dll not loaded (error %lu)\n", GetLastError()); return 1; }
    to_spirv = (void *)GetProcAddress(m, "wt_glsl_to_spirv");
    spv_free = (void *)GetProcAddress(m, "wt_spirv_free");
    if (!to_spirv || !spv_free) { printf("FAIL: exports missing\n"); return 1; }
    int p = 1;
    p &= one(0, "#version 460\nlayout(location=0) in vec4 a;\nvoid main(){ gl_Position = a; }\n", 1);
    p &= one(1, "#version 460\nlayout(location=0) out vec4 o;\nvoid main(){ o = vec4(1,0,0,1); }\n", 1);
    p &= one(5, "#version 460\nlayout(local_size_x=64) in;\nlayout(std430,binding=0) buffer B { uint d[]; };\n"
                "void main(){ d[gl_GlobalInvocationID.x] *= 2u; }\n", 1);
    p &= one(1, "#version 460\nvoid main(){ undefined_thing = 1; }\n", 0);
    printf("glsl_test: %s\n", p ? "all passed" : "FAILED");
    return p ? 0 : 1;
}
