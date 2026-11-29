#include "../../src/common.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum
{
    INFO_SCALE = 0x03,
    INFO_FLOAT = 0x04,
    INFO_SIGNED = 0x08,
};

typedef struct
{
    u32 at;
    u32 next;
} Fixup;

#include "../../src/jit/x64_target.h"

typedef struct
{
    u64 bits;
    u32 fixups;
    u32 slot;
} Literal;

typedef struct
{
    Code *code;
    Code *at;
    Fixup *fixups;
    u32 nfixups;
    u32 fixups_cap;
    Literal *literals;
    u32 nliterals;
    u32 literals_cap;
    u32 wide_literals;
    const char *error;
} Assembler;

static void *
grow(void *p, u32 *cap, u32 need, size_t size)
{
    if (need <= *cap) {
        return p;
    }
    *cap = need * 2;
    return realloc(p, *cap * size);
}

static u32
here(const Assembler *as)
{
    return (u32)(as->at - as->code);
}

static void
add_fixup(Assembler *as, u32 *list)
{
    (void)list;
    as->nfixups++;
}

static bool
is_float(u8 info)
{
    return info & INFO_FLOAT;
}

static u32
bits_of(u8 info)
{
    return 8u << (info & INFO_SCALE);
}

static bool
is_signed(u8 info)
{
    return info & INFO_SIGNED;
}

#include "../../src/jit/x64_encode.h"

static const char *const R64[] = { "rax", "rcx", "rdx", "rbx", "rsp", "rbp",
                                   "rsi", "rdi", "r8",  "r9",  "r10", "r11",
                                   "r12", "r13", "r14", "r15" };
static const char *const R32[] = { "eax",  "ecx",  "edx",  "ebx",
                                   "esp",  "ebp",  "esi",  "edi",
                                   "r8d",  "r9d",  "r10d", "r11d",
                                   "r12d", "r13d", "r14d", "r15d" };
static const char *const R16[] = { "ax",   "cx",   "dx",   "bx",
                                   "sp",   "bp",   "si",   "di",
                                   "r8w",  "r9w",  "r10w", "r11w",
                                   "r12w", "r13w", "r14w", "r15w" };
static const char *const R8N[] = { "al",   "cl",   "dl",   "bl",
                                   "spl",  "bpl",  "sil",  "dil",
                                   "r8b",  "r9b",  "r10b", "r11b",
                                   "r12b", "r13b", "r14b", "r15b" };
static const char *const ALU[] = { "add", "or",  "adc", "sbb",
                                   "and", "sub", "xor", "cmp" };
static const char *const CC[] = { "o", "no", "b", "ae", "e", "ne", "be", "a",
                                  "s", "ns", "p", "np", "l", "ge", "le", "g" };

static Code buffer[64];
static Assembler as;

static void
start(void)
{
    as = (Assembler){ .code = buffer, .at = buffer };
}

static void
line(const char *text)
{
    for (Code *p = buffer; p < as.at; p++) {
        printf("%02x", *p);
    }
    printf("\t%s\n", text);
}

static const char *
reg(u32 w, u32 r)
{
    return w ? R64[r] : R32[r];
}

static void
mem(char *out, size_t size, const char *kind, u32 base, int32_t disp)
{
    if (disp) {
        snprintf(out, size, "%s ptr [%s %c %d]", kind, R64[base], disp < 0 ? '-' : '+', disp < 0 ? -disp : disp);
    } else {
        snprintf(out, size, "%s ptr [%s]", kind, R64[base]);
    }
}

int
main(void)
{
    static const int64_t IMMS[] = { 0,    1,    -1,         127,          128,
                                    -128, -129, 0x7FFFFFFF, -0x80000000LL };
    static const u64 MOVS[] = { 0,
                                5,
                                0xFFFFFFFFu,
                                0x100000000ull,
                                0xFFFFFFFFFFFFFFFFull,
                                0xFFFFFFFF80000000ull,
                                0x123456789ABCDEFull };
    static const int32_t DISPS[] = { 0, 8, -8, 127, 128, -129, 4096, 0x7FFFFFF0 };
    char text[160], m[96];

    for (u32 w = 0; w < 2; w++) {
        for (u32 d = 0; d < 16; d++) {
            for (u32 s = 0; s < 16; s++) {
                if (d != s) {
                    start();
                    mov_rr(&as, w, d, s);
                    snprintf(text, sizeof text, "mov %s, %s", reg(w, d), reg(w, s));
                    line(text);
                }
                for (u32 k = 0; k < 8; k++) {
                    start();
                    alu_rr(&as, k, w, d, s);
                    snprintf(text, sizeof text, "%s %s, %s", ALU[k], reg(w, d), reg(w, s));
                    line(text);
                }
                start();
                test_rr(&as, w, d, s);
                snprintf(text, sizeof text, "test %s, %s", reg(w, d), reg(w, s));
                line(text);
                if (s != RSP) {
                    for (u32 b2 = 0; b2 < 16; b2 += 5) {
                        start();
                        lea_index(&as, w, d, b2, s, 0);
                        snprintf(text, sizeof text, "lea %s, [%s + %s]", reg(w, d), R64[(b2 & 7) == 5 ? s : b2], R64[(b2 & 7) == 5 ? b2 : s]);
                        line(text);
                        for (u32 scale = 1; scale < 4; scale++) {
                            start();
                            lea_index(&as, w, d, b2, s, scale);
                            snprintf(text, sizeof text, "lea %s, [%s + %u*%s%s]", reg(w, d), R64[b2], 1u << scale, R64[s], (b2 & 7) == 5 ? " + 0" : "");
                            line(text);
                        }
                    }
                }
                start();
                imul_rr(&as, w, d, s);
                snprintf(text, sizeof text, "imul %s, %s", reg(w, d), reg(w, s));
                line(text);
                start();
                bit_scan(&as, OP_BSF, w, d, s);
                snprintf(text, sizeof text, "bsf %s, %s", reg(w, d), reg(w, s));
                line(text);
                start();
                bit_scan(&as, OP_BSR, w, d, s);
                snprintf(text, sizeof text, "bsr %s, %s", reg(w, d), reg(w, s));
                line(text);
                start();
                bit_scan(&as, OP_POPCNT, w, d, s);
                snprintf(text, sizeof text, "popcnt %s, %s", reg(w, d), reg(w, s));
                line(text);
                start();
                cmov(&as, CC_E, w, d, s);
                snprintf(text, sizeof text, "cmove %s, %s", reg(w, d), reg(w, s));
                line(text);
                start();
                imul_imm(&as, w, d, s, 100);
                snprintf(text, sizeof text, "imul %s, %s, 100", reg(w, d), reg(w, s));
                line(text);
                start();
                imul_imm(&as, w, d, s, 1000);
                snprintf(text, sizeof text, "imul %s, %s, 1000", reg(w, d), reg(w, s));
                line(text);
                start();
                extend(&as, 8, false, d, s);
                snprintf(text, sizeof text, "movzx %s, %s", R32[d], R8N[s]);
                line(text);
                start();
                extend(&as, 8, true, d, s);
                snprintf(text, sizeof text, "movsx %s, %s", R32[d], R8N[s]);
                line(text);
                start();
                extend(&as, 16, false, d, s);
                snprintf(text, sizeof text, "movzx %s, %s", R32[d], R16[s]);
                line(text);
                start();
                extend(&as, 16, true, d, s);
                snprintf(text, sizeof text, "movsx %s, %s", R32[d], R16[s]);
                line(text);
                start();
                extend(&as, 32, true, d, s);
                snprintf(text, sizeof text, "movsxd %s, %s", R64[d], R32[s]);
                line(text);
                start();
                sign_extend_wide(&as, 8, d, s);
                snprintf(text, sizeof text, "movsx %s, %s", R64[d], R8N[s]);
                line(text);
                start();
                sign_extend_wide(&as, 16, d, s);
                snprintf(text, sizeof text, "movsx %s, %s", R64[d], R16[s]);
                line(text);
            }
            for (u32 k = 0; k < 8; k++) {
                for (u32 j = 0; j < sizeof IMMS / sizeof IMMS[0]; j++) {
                    start();
                    alu_imm(&as, k, w, d, (int32_t)IMMS[j]);
                    snprintf(text, sizeof text, "%s %s, %lld", ALU[k], reg(w, d), (long long)IMMS[j]);
                    line(text);
                }
            }
            start();
            test_imm(&as, w, d, 0x1000);
            snprintf(text, sizeof text, "test %s, 4096", reg(w, d));
            line(text);
            start();
            unary_r(&as, UNARY_NEG, w, d);
            snprintf(text, sizeof text, "neg %s", reg(w, d));
            line(text);
            start();
            unary_r(&as, UNARY_MUL, w, d);
            snprintf(text, sizeof text, "mul %s", reg(w, d));
            line(text);
            start();
            unary_r(&as, UNARY_IMUL, w, d);
            snprintf(text, sizeof text, "imul %s", reg(w, d));
            line(text);
            start();
            unary_r(&as, UNARY_DIV, w, d);
            snprintf(text, sizeof text, "div %s", reg(w, d));
            line(text);
            start();
            unary_r(&as, UNARY_IDIV, w, d);
            snprintf(text, sizeof text, "idiv %s", reg(w, d));
            line(text);
            static const char *const SHIFTS[8] = { "", "", "", "", "shl", "shr", "", "sar" };
            for (u32 k = SHIFT_SHL; k <= SHIFT_SAR; k++) {
                if (k == 6) {
                    continue;
                }
                start();
                shift_cl(&as, k, w, d);
                snprintf(text, sizeof text, "%s %s, cl", SHIFTS[k], reg(w, d));
                line(text);
            }
            if (w) {
                start();
                set_bit(&as, d, 32);
                snprintf(text, sizeof text, "bts %s, 32", reg(w, d));
                line(text);
            }
            start();
            unary_r(&as, UNARY_NOT, w, d);
            snprintf(text, sizeof text, "not %s", reg(w, d));
            line(text);
            start();
            shift_imm(&as, SHIFT_SHR, w, d, 7);
            snprintf(text, sizeof text, "shr %s, 7", reg(w, d));
            line(text);
            for (u32 j = 0; j < sizeof MOVS / sizeof MOVS[0]; j++) {
                start();
                mov_imm(&as, d, MOVS[j], w);
                u64 v = w ? MOVS[j] : MOVS[j] & 0xFFFFFFFFu;
                if (w && v > 0xFFFFFFFFu && (int64_t)v >= INT32_MIN && (int64_t)v < 0) {
                    snprintf(text, sizeof text, "mov %s, %lld", R64[d], (long long)(int64_t)v);
                } else if (w && v > 0xFFFFFFFFu) {
                    snprintf(text, sizeof text, "movabs %s, %llu", R64[d], (unsigned long long)v);
                } else {
                    snprintf(text, sizeof text, "mov %s, %llu", R32[d], (unsigned long long)v);
                }
                line(text);
            }
        }
    }
    for (u32 d = 0; d < 16; d++) {
        for (u32 c = 0; c < 16; c++) {
            start();
            rr(&as, 0, OP_SETCC | c, 0, 0, d, byte_reg(d));
            snprintf(text, sizeof text, "set%s %s", CC[c], R8N[d]);
            line(text);
        }
        start();
        push_reg(&as, d);
        snprintf(text, sizeof text, "push %s", R64[d]);
        line(text);
        start();
        pop_reg(&as, d);
        snprintf(text, sizeof text, "pop %s", R64[d]);
        line(text);
        for (u32 b = 0; b < 16; b++) {
            for (u32 j = 0; j < sizeof DISPS / sizeof DISPS[0]; j++) {
                int32_t disp = DISPS[j];
                start();
                lea(&as, d, b, disp);
                mem(m, sizeof m, "qword", b, disp);
                snprintf(text, sizeof text, "lea %s, %s", R64[d], m + 10);
                line(text);
                start();
                rm(&as, 0, OP_MOV_RM_R, 1, d, b, disp, false);
                mem(m, sizeof m, "qword", b, disp);
                snprintf(text, sizeof text, "mov %s, %s", m, R64[d]);
                line(text);
                start();
                rm(&as, 0, OP_MOV_R_RM, 0, d, b, disp, false);
                mem(m, sizeof m, "dword", b, disp);
                snprintf(text, sizeof text, "mov %s, %s", R32[d], m);
                line(text);
                start();
                rm(&as, 0, OP_MOV_RM_R8, 0, d, b, disp, byte_reg(d));
                mem(m, sizeof m, "byte", b, disp);
                snprintf(text, sizeof text, "mov %s, %s", m, R8N[d]);
                line(text);
                start();
                rm(&as, PREFIX_16, OP_MOV_RM_R, 0, d, b, disp, false);
                mem(m, sizeof m, "word", b, disp);
                snprintf(text, sizeof text, "mov %s, %s", m, R16[d]);
                line(text);
                start();
                rm(&as, 0, OP_MOVSX16, 0, d, b, disp, false);
                mem(m, sizeof m, "word", b, disp);
                snprintf(text, sizeof text, "movsx %s, %s", R32[d], m);
                line(text);
            }
        }
    }
    for (u32 j = 0; j < sizeof DISPS / sizeof DISPS[0]; j++) {
        int32_t disp = DISPS[j];
        for (u32 bits = 8; bits <= 64; bits *= 2) {
            start();
            store_imm(
                &as,
                (u8)(bits == 8    ? 0
                     : bits == 16 ? 1
                     : bits == 32 ? 2
                                  : 3),
                -5,
                (u32)disp
            );
            const char *kind = bits == 8  ? "byte"
                             : bits == 16 ? "word"
                             : bits == 32 ? "dword"
                                          : "qword";
            mem(m, sizeof m, kind, RSP, disp);
            snprintf(text, sizeof text, "mov %s, -5", m);
            line(text);
        }
        start();
        store_spill(&as, 32 + 3, (u32)disp);
        mem(m, sizeof m, "qword", RSP, disp);
        snprintf(text, sizeof text, "movsd %s, xmm3", m);
        line(text);
        start();
        load_spill(&as, 12, (u32)disp, true);
        snprintf(text, sizeof text, "movsd xmm12, %s", m);
        line(text);
    }
    for (u32 b = 0; b < 16; b++) {
        for (u32 j = 0; j < sizeof DISPS / sizeof DISPS[0]; j++) {
            start();
            rm(&as, 0, OP_PREFETCH, 0, 1, b, DISPS[j], false);
            mem(m, sizeof m, "byte", b, DISPS[j]);
            snprintf(text, sizeof text, "prefetcht0 %s", m);
            line(text);
        }
    }
    for (u32 w = 0; w < 2; w++) {
        start();
        sign_extend_rax(&as, w);
        line(w ? "cqo" : "cdq");
    }
    for (u32 k = 1; k < 16; k++) {
        start();
        trap_kind(&as, k);
        snprintf(text, sizeof text, "ud1 eax, dword ptr [rax + %u]", k);
        line(text);
    }
    for (u32 d = 0; d < 16; d++) {
        for (u32 b = 0; b < 16; b++) {
            for (u32 x = 0; x < 16; x++) {
                if ((b & 7) == 5 || x == RSP) {
                    continue;
                }
                start();
                load_entry(&as, d, b, x);
                snprintf(text, sizeof text, "movsxd %s, dword ptr [%s + 4*%s]", R64[d], R64[b], R64[x]);
                line(text);
            }
        }
        start();
        jump_reg(&as, d);
        snprintf(text, sizeof text, "jmp %s", R64[d]);
        line(text);
        start();
        lea_rip(&as, d);
        snprintf(text, sizeof text, "lea %s, [rip]", R64[d]);
        line(text);
    }
    static const char *const SSE_OPS[] = { "add", "mul", "sub", "div" };
    static const u32 SSE_CODES[] = { OP_ADDS, OP_MULS, OP_SUBS, OP_DIVS };
    for (u32 d = 0; d < 16; d++) {
        for (u32 s2 = 0; s2 < 16; s2++) {
            for (u32 dbl = 0; dbl < 2; dbl++) {
                const char *suffix = dbl ? "sd" : "ss";
                for (u32 k = 0; k < 4; k++) {
                    start();
                    float_op(&as, SSE_CODES[k], dbl, d, s2);
                    snprintf(text, sizeof text, "%s%s xmm%u, xmm%u", SSE_OPS[k], suffix, d, s2);
                    line(text);
                }
                start();
                float_compare(&as, dbl, d, s2);
                snprintf(text, sizeof text, "ucomis%s xmm%u, xmm%u", dbl ? "d" : "s", d, s2);
                line(text);
                start();
                change_precision(&as, dbl, d, s2);
                snprintf(text, sizeof text, "%s xmm%u, xmm%u", dbl ? "cvtss2sd" : "cvtsd2ss", d, s2);
                line(text);
                for (u32 w = 0; w < 2; w++) {
                    start();
                    int_to_float(&as, dbl, w, d, s2);
                    snprintf(text, sizeof text, "cvtsi2%s xmm%u, %s", suffix, d, reg(w, s2));
                    line(text);
                    start();
                    float_to_int(&as, dbl, w, d, s2);
                    snprintf(text, sizeof text, "cvtt%s2si %s, xmm%u", suffix, reg(w, d), s2);
                    line(text);
                }
            }
            for (u32 w = 0; w < 2; w++) {
                start();
                move_to_xmm(&as, w, d, s2);
                snprintf(text, sizeof text, "mov%s xmm%u, %s", w ? "q" : "d", d, reg(w, s2));
                line(text);
                start();
                move_from_xmm(&as, w, d, s2);
                snprintf(text, sizeof text, "mov%s %s, xmm%u", w ? "q" : "d", reg(w, d), s2);
                line(text);
            }
            start();
            rr(&as, 0, OP_XORPS, 0, d, s2, false);
            snprintf(text, sizeof text, "xorps xmm%u, xmm%u", d, s2);
            line(text);
        }
    }
    static const char *const SHIFTX[8] = { [SHIFT_SHL] = "shlx", [SHIFT_SHR] = "shrx", [SHIFT_SAR] = "sarx" };
    for (u32 w = 0; w < 2; w++) {
        for (u32 d = 0; d < 16; d++) {
            for (u32 s2 = 0; s2 < 16; s2++) {
                start();
                bit_scan(&as, OP_TZCNT, w, d, s2);
                snprintf(text, sizeof text, "tzcnt %s, %s", reg(w, d), reg(w, s2));
                line(text);
                start();
                bit_scan(&as, OP_LZCNT, w, d, s2);
                snprintf(text, sizeof text, "lzcnt %s, %s", reg(w, d), reg(w, s2));
                line(text);
                for (u32 c = 0; c < 16; c += 5) {
                    for (u32 k = SHIFT_SHL; k <= SHIFT_SAR; k++) {
                        if (k == 6) {
                            continue;
                        }
                        start();
                        shift3(&as, k, w, d, s2, c);
                        snprintf(text, sizeof text, "%s %s, %s, %s", SHIFTX[k], reg(w, d), reg(w, s2), reg(w, c));
                        line(text);
                    }
                }
            }
        }
    }
    static const u32 FIRSTS[] = { 0, 3, 8, 14 };
    for (u32 d = 0; d < 16; d++) {
        for (u32 j = 0; j < sizeof FIRSTS / sizeof FIRSTS[0]; j++) {
            u32 a = FIRSTS[j];
            for (u32 s2 = 0; s2 < 16; s2++) {
                for (u32 dbl = 0; dbl < 2; dbl++) {
                    for (u32 k = 0; k < 4; k++) {
                        start();
                        float_op3(&as, SSE_CODES[k], dbl, d, a, s2);
                        snprintf(text, sizeof text, "v%s%s xmm%u, xmm%u, xmm%u", SSE_OPS[k], dbl ? "sd" : "ss", d, a, s2);
                        line(text);
                    }
                }
                start();
                xorps3(&as, d, a, s2);
                snprintf(text, sizeof text, "vxorps xmm%u, xmm%u, xmm%u", d, a, s2);
                line(text);
            }
        }
        for (u32 s2 = 0; s2 < 16; s2++) {
            for (u32 dbl = 0; dbl < 2; dbl++) {
                start();
                change_precision3(&as, dbl, d, s2);
                snprintf(text, sizeof text, "%s xmm%u, xmm%u, xmm%u", dbl ? "vcvtss2sd" : "vcvtsd2ss", d, s2, s2);
                line(text);
            }
        }
    }
    for (u32 d = 0; d < 16; d++) {
        start();
        lea_absolute(&as, d, (u64)(uintptr_t)buffer + 7 + 1000);
        snprintf(text, sizeof text, "lea %s, [rip + 1000]", R64[d]);
        line(text);
        start();
        load_absolute(&as, d, (u64)(uintptr_t)buffer + 7 - 24);
        snprintf(text, sizeof text, "mov %s, qword ptr [rip - 24]", R64[d]);
        line(text);
        for (u32 b2 = 0; b2 < 16; b2++) {
            for (u32 j = 0; j < sizeof DISPS / sizeof DISPS[0]; j++) {
                start();
                load_vector(&as, d, b2, DISPS[j]);
                mem(m, sizeof m, "xmmword", b2, DISPS[j]);
                snprintf(text, sizeof text, "movups xmm%u, %s", d, m);
                line(text);
                start();
                store_vector(&as, d, b2, DISPS[j]);
                snprintf(text, sizeof text, "movups %s, xmm%u", m, d);
                line(text);
            }
        }
    }
    static const struct
    {
        u32 op;
        const char *name;
    } LANE_OPS[] = {
        { 0x0FFC, "paddb" },     { 0x0FFD, "paddw" },     { 0x0FFE, "paddd" },     { 0x0FD4, "paddq" },
        { 0x0FF8, "psubb" },     { 0x0FF9, "psubw" },     { 0x0FFA, "psubd" },     { 0x0FFB, "psubq" },
        { 0x0F74, "pcmpeqb" },   { 0x0F75, "pcmpeqw" },   { 0x0F76, "pcmpeqd" },   { 0x0F3829, "pcmpeqq" },
        { 0x0F64, "pcmpgtb" },   { 0x0F65, "pcmpgtw" },   { 0x0F66, "pcmpgtd" },   { 0x0F3837, "pcmpgtq" },
        { 0x0FF1, "psllw" },     { 0x0FF2, "pslld" },     { 0x0FF3, "psllq" },     { 0x0FD1, "psrlw" },
        { 0x0FD2, "psrld" },     { 0x0FD3, "psrlq" },     { 0x0FE1, "psraw" },     { 0x0FE2, "psrad" },
        { OP_PMULLW, "pmullw" }, { OP_PMULLD, "pmulld" }, { OP_PAND, "pand" },     { OP_POR, "por" },
        { OP_PXOR, "pxor" },     { OP_PSHUFB, "pshufb" }, { OP_PADDUSB, "paddusb" }, { OP_PUNPCKLBW, "punpcklbw" },
        { OP_PUNPCKHBW, "punpckhbw" }, { OP_PUNPCKLQDQ, "punpcklqdq" }, { OP_PACKSSWB, "packsswb" },
        { OP_PACKUSWB, "packuswb" },
    };
    static const struct
    {
        u32 op;
        u32 ext;
        const char *name;
    } LANE_SHIFTS[] = {
        { 0x0F71, 2, "psrlw" }, { 0x0F71, 4, "psraw" }, { 0x0F71, 6, "psllw" }, { 0x0F72, 2, "psrld" },
        { 0x0F72, 4, "psrad" }, { 0x0F72, 6, "pslld" }, { 0x0F73, 2, "psrlq" }, { 0x0F73, 6, "psllq" },
    };
    for (u32 d = 0; d < 16; d++) {
        for (u32 s2 = 0; s2 < 16; s2 += 5) {
            for (u32 k = 0; k < sizeof LANE_OPS / sizeof LANE_OPS[0]; k++) {
                start();
                sse(&as, LANE_OPS[k].op, d, s2);
                snprintf(text, sizeof text, "%s xmm%u, xmm%u", LANE_OPS[k].name, d, s2);
                line(text);
            }
            start();
            sse_imm(&as, PREFIX_16, OP_PSHUFD, d, s2, 0x1B);
            snprintf(text, sizeof text, "pshufd xmm%u, xmm%u, 27", d, s2);
            line(text);
            start();
            sse_imm(&as, PREFIX_DOUBLE, OP_PSHUFD, d, s2, 0);
            snprintf(text, sizeof text, "pshuflw xmm%u, xmm%u, 0", d, s2);
            line(text);
            start();
            rr(&as, PREFIX_16, OP_PMOVMSKB, 0, d, s2, false);
            snprintf(text, sizeof text, "pmovmskb %s, xmm%u", R32[d], s2);
            line(text);
            start();
            rr(&as, 0, OP_MOVMSK, 0, d, s2, false);
            snprintf(text, sizeof text, "movmskps %s, xmm%u", R32[d], s2);
            line(text);
            start();
            rr(&as, PREFIX_16, OP_MOVMSK, 0, d, s2, false);
            snprintf(text, sizeof text, "movmskpd %s, xmm%u", R32[d], s2);
            line(text);
        }
        for (u32 k = 0; k < sizeof LANE_SHIFTS / sizeof LANE_SHIFTS[0]; k++) {
            start();
            sse_imm(&as, PREFIX_16, LANE_SHIFTS[k].op, LANE_SHIFTS[k].ext, d, 9);
            snprintf(text, sizeof text, "%s xmm%u, 9", LANE_SHIFTS[k].name, d);
            line(text);
        }
    }
    static const char *const ALU_NAMES[] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    for (u32 d = 0; d < 16; d++) {
        for (u32 s2 = 0; s2 < 16; s2 += 3) {
            start();
            rr(&as, 0, OP_SHLD_CL, 1, s2, d, false);
            snprintf(text, sizeof text, "shld %s, %s, cl", R64[d], R64[s2]);
            line(text);
            start();
            rr(&as, 0, OP_SHRD_CL, 1, s2, d, false);
            snprintf(text, sizeof text, "shrd %s, %s, cl", R64[d], R64[s2]);
            line(text);
            start();
            as.at = put_imm(put_rr(as.at, 0, OP_SHLD_IMM, 1, s2, d, false), 13, 1);
            snprintf(text, sizeof text, "shld %s, %s, 13", R64[d], R64[s2]);
            line(text);
            start();
            as.at = put_imm(put_rr(as.at, 0, OP_SHRD_IMM, 1, s2, d, false), 50, 1);
            snprintf(text, sizeof text, "shrd %s, %s, 50", R64[d], R64[s2]);
            line(text);
        }
        for (u32 k = 0; k < 8; k++) {
            start();
            rm(&as, 0, (k << 3) | 3, 1, d, RSP, 24, false);
            snprintf(text, sizeof text, "%s %s, qword ptr [rsp + 24]", ALU_NAMES[k], R64[d]);
            line(text);
        }
        start();
        rr(&as, 0, OP_UNARY, 1, 4, d, false);
        snprintf(text, sizeof text, "mul %s", R64[d]);
        line(text);
        start();
        rr(&as, 0, OP_UNARY, 1, 6, d, false);
        snprintf(text, sizeof text, "div %s", R64[d]);
        line(text);
        start();
        shift_imm(&as, SHIFT_RCL, 1, d, 1);
        snprintf(text, sizeof text, "rcl %s, 1", R64[d]);
        line(text);
    }
    start();
    rr_imm(&as, OP_TEST_RM8_IMM, 0, 0, RCX, 64, 1);
    line("test cl, 64");
    start();
    rr_imm(&as, OP_TEST_RM8_IMM, 0, 0, RBX, 2, 1);
    line("test bl, 2");
    start();
    call_through(&as, (u64)(uintptr_t)buffer + 6 + 1000);
    line("call qword ptr [rip + 1000]");
    start();
    jump_through(&as, (u64)(uintptr_t)buffer + 6 - 40);
    line("jmp qword ptr [rip - 40]");
    start();
    move_reg(&as, 3, 12, true);
    line("movaps xmm3, xmm12");
    start();
    load_immediate(&as, 9, 0, INFO_FLOAT | 3);
    line("xorps xmm9, xmm9");
    for (u32 d = 0; d < 16; d++) {
        start();
        load_immediate(&as, d, 0x3FF0000000000000ull, INFO_FLOAT | 3);
        snprintf(text, sizeof text, "movsd xmm%u, qword ptr [rip]", d);
        line(text);
        start();
        load_immediate(&as, d, 0x3F800000u, INFO_FLOAT | 2);
        snprintf(text, sizeof text, "movss xmm%u, dword ptr [rip]", d);
        line(text);
    }
    start();
    put(&as, OP_LEAVE);
    line("leave");
    start();
    touch_stack(&as);
    line("or qword ptr [rsp], 0");
    start();
    sub_rsp(&as, 4096);
    line("sub rsp, 4096");
    start();
    sub_rsp(&as, 24);
    line("sub rsp, 24");
    return 0;
}
