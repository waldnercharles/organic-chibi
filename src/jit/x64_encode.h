enum
{
    CC_O,
    CC_NO,
    CC_B,
    CC_AE,
    CC_E,
    CC_NE,
    CC_BE,
    CC_A,
    CC_S,
    CC_NS,
    CC_P,
    CC_NP,
    CC_L,
    CC_GE,
    CC_LE,
    CC_G,
    CC_FEQ,
    CC_FNE,
    JUMP = 0xFF,
};

enum
{
    ALU_ADD,
    ALU_OR,
    ALU_ADC,
    ALU_SBB,
    ALU_AND,
    ALU_SUB,
    ALU_XOR,
    ALU_CMP,
};

enum
{
    SHIFT_RCL = 2,
    SHIFT_SHL = 4,
    SHIFT_SHR = 5,
    SHIFT_SAR = 7,
};

enum
{
    UNARY_NOT = 2,
    UNARY_NEG = 3,
    UNARY_MUL = 4,
    UNARY_IMUL = 5,
    UNARY_DIV = 6,
    UNARY_IDIV = 7,
};

enum
{
    OP_ADD_RM_R = 0x01,
    OP_TEST_RM_R = 0x85,
    OP_MOV_RM_R8 = 0x88,
    OP_MOV_RM_R = 0x89,
    OP_MOV_R_RM = 0x8B,
    OP_LEA = 0x8D,
    OP_MOVSXD = 0x63,
    OP_IMUL_IMM8 = 0x6B,
    OP_IMUL_IMM32 = 0x69,
    OP_ALU_IMM8 = 0x83,
    OP_ALU_IMM32 = 0x81,
    OP_SHIFT_IMM = 0xC1,
    OP_SHIFT_ONE = 0xD1,
    OP_SHIFT_CL = 0xD3,
    OP_CQO = 0x99,
    OP_MOV_RM_IMM8 = 0xC6,
    OP_MOV_RM_IMM = 0xC7,
    OP_UNARY = 0xF7,
    OP_GROUP5 = 0xFF,
    OP_PUSH = 0x50,
    OP_POP = 0x58,
    OP_MOV_IMM = 0xB8,
    OP_RET = 0xC3,
    OP_LEAVE = 0xC9,
    OP_INT3 = 0xCC,
    OP_JMP8 = 0xEB,
    OP_JMP32 = 0xE9,
    OP_CALL32 = 0xE8,
    OP_SHLD_IMM = 0x0FA4,
    OP_SHLD_CL = 0x0FA5,
    OP_SHRD_IMM = 0x0FAC,
    OP_SHRD_CL = 0x0FAD,
    OP_TEST_RM8_IMM = 0xF6,
    OP_JCC8 = 0x70,
    OP_IMUL = 0x0FAF,
    OP_PREFETCH = 0x0F18,
    OP_POPCNT = 0xF30FB8,
    OP_TZCNT = 0xF30FBC,
    OP_LZCNT = 0xF30FBD,
    OP_BT_IMM = 0x0FBA,
    OP_BSF = 0x0FBC,
    OP_BSR = 0x0FBD,
    OP_MOVZX8 = 0x0FB6,
    OP_MOVZX16 = 0x0FB7,
    OP_MOVSX8 = 0x0FBE,
    OP_MOVSX16 = 0x0FBF,
    OP_JCC32 = 0x0F80,
    OP_SETCC = 0x0F90,
    OP_CMOVCC = 0x0F40,
    OP_UD1 = 0x0FB9,
    OP_MOVSD_LOAD = 0x0F10,
    OP_MOVSD_STORE = 0x0F11,
    OP_MOVAPS = 0x0F28,
    OP_XORPS = 0x0F57,
    OP_MOVQ_TO_XMM = 0x0F6E,
    OP_MOVQ_FROM_XMM = 0x0F7E,
    OP_CVTSI2S = 0x0F2A,
    OP_CVTTS2SI = 0x0F2C,
    OP_UCOMIS = 0x0F2E,
    OP_ADDS = 0x0F58,
    OP_MULS = 0x0F59,
    OP_CVTS2S = 0x0F5A,
    OP_SUBS = 0x0F5C,
    OP_DIVS = 0x0F5E,
    OP_SHIFTX = 0xF7,
    OP_MOVMSK = 0x0F50,
    OP_PUNPCKLBW = 0x0F60,
    OP_PACKSSWB = 0x0F63,
    OP_PACKUSWB = 0x0F67,
    OP_PUNPCKHBW = 0x0F68,
    OP_PUNPCKLQDQ = 0x0F6C,
    OP_PSHUFD = 0x0F70,
    OP_PMULLW = 0x0FD5,
    OP_PMOVMSKB = 0x0FD7,
    OP_PAND = 0x0FDB,
    OP_PADDUSB = 0x0FDC,
    OP_POR = 0x0FEB,
    OP_PXOR = 0x0FEF,
    OP_PSHUFB = 0x0F3800,
    OP_PMULLD = 0x0F3840,
    PREFIX_16 = 0x66,
    PREFIX_DOUBLE = 0xF2,
    PREFIX_SINGLE = 0xF3,
};

enum
{
    VEX_66 = 1,
    VEX_F3 = 2,
    VEX_F2 = 3,
    MAP_0F = 1,
    MAP_0F38 = 2,
};

static void
put(Assembler *as, u8 byte)
{
    *as->at++ = byte;
}

static u32
width(u8 info)
{
    return (info & INFO_SCALE) == 3;
}

static bool
fits8(int64_t v)
{
    return v >= -128 && v < 128;
}

static bool
fits32(int64_t v)
{
    return v >= INT32_MIN && v <= INT32_MAX;
}

static u32
rex(u32 w, u32 reg, u32 base, bool force)
{
    u32 bits = w << 3 | (reg >> 3) << 2 | base >> 3;
    return (0x40 | bits) & -((u32)(bits != 0) | (u32)force);
}

static Code *
put_head(Code *at, u32 prefix, u32 rx, u32 op, u32 modrm, u32 modrm_bytes)
{
    u32 two = op > 0xFF;
    u64 bits = prefix;
    u32 n = prefix != 0;
    bits |= (u64)rx << (8 * n);
    n += rx != 0;
    bits |= (u64)(two ? 0x0F | (op & 0xFF) << 8 : op) << (8 * n);
    n += 1 + two;
    bits |= (u64)modrm << (8 * n);
    n += modrm_bytes;
    memcpy(at, &bits, 8);
    return at + n;
}

static Code *
put_short(Code *at, u32 rx, u32 op)
{
    u32 n = rx != 0;
    u64 bits = rx | (u64)op << (8 * n);
    memcpy(at, &bits, 8);
    return at + n + 1;
}

static Code *
put_imm(Code *at, u32 imm, u32 bytes)
{
    memcpy(at, &imm, 4);
    return at + bytes;
}

static bool
byte_reg(u32 reg)
{
    return reg >= 4 && reg < 8;
}

static Code *
put_rr(Code *at, u32 prefix, u32 op, u32 w, u32 reg, u32 rm, bool force)
{
    return put_head(at, prefix, rex(w, reg, rm, force), op, 0xC0 | (reg & 7) << 3 | (rm & 7), 1);
}

static void
rr(Assembler *as, u32 prefix, u32 op, u32 w, u32 reg, u32 rm, bool force)
{
    as->at = put_rr(as->at, prefix, op, w, reg, rm, force);
}

static void
rr_imm(Assembler *as, u32 op, u32 w, u32 reg, u32 rm, u32 imm, u32 bytes)
{
    as->at = put_imm(put_rr(as->at, 0, op, w, reg, rm, false), imm, bytes);
}

static Code *
put_rm(Code *at, u32 prefix, u32 op, u32 w, u32 reg, u32 base, int32_t disp, bool force)
{
    u32 b = base & 7;
    u32 mod = disp == 0 && b != 5 ? 0 : fits8(disp) ? 1 : 2;
    u32 sib = b == 4;
    u32 modrm = mod << 6 | (reg & 7) << 3 | b | sib * 0x2400;
    at = put_head(at, prefix, rex(w, reg, base, force), op, modrm, 1 + sib);
    return put_imm(at, (u32)disp, mod * mod);
}

static void
rm(Assembler *as, u32 prefix, u32 op, u32 w, u32 reg, u32 base, int32_t disp, bool force)
{
    as->at = put_rm(as->at, prefix, op, w, reg, base, disp, force);
}

static Code *
put_vex(Code *at, u32 pp, u32 map, u32 w, u32 reg, u32 v, u32 rm, u32 op)
{
    u32 r = (~reg >> 3 & 1) << 7;
    u32 tail = (~v & 15) << 3 | pp;
    u32 modrm = 0xC0 | (reg & 7) << 3 | (rm & 7);
    if (map == MAP_0F && !w && rm < 8) {
        u32 bits = 0xC5 | (r | tail) << 8 | op << 16 | modrm << 24;
        memcpy(at, &bits, 4);
        return at + 4;
    }
    u32 b = (~rm >> 3 & 1) << 5;
    u64 bits = 0xC4 | (r | 0x40 | b | map) << 8 | (w << 7 | tail) << 16 | op << 24 | (u64)modrm << 32;
    memcpy(at, &bits, 8);
    return at + 5;
}

static void
rm_imm(Assembler *as, u32 prefix, u32 op, u32 w, u32 reg, u32 base, int32_t disp, u32 imm, u32 bytes)
{
    as->at = put_imm(put_rm(as->at, prefix, op, w, reg, base, disp, false), imm, bytes);
}

static void
mov_rr(Assembler *as, u32 w, u32 d, u32 s)
{
    if (d != s) {
        rr(as, 0, OP_MOV_RM_R, w, s, d, false);
    }
}

static void
mov_imm(Assembler *as, u32 reg, u64 value, u32 w)
{
    if (!w || value <= 0xFFFFFFFFu) {
        as->at = put_imm(put_short(as->at, rex(0, 0, reg, false), OP_MOV_IMM + (reg & 7)), (u32)value, 4);
    } else if (fits32((int64_t)value)) {
        rr_imm(as, OP_MOV_RM_IMM, 1, 0, reg, (u32)value, 4);
    } else {
        Code *at = put_short(as->at, rex(1, 0, reg, false), OP_MOV_IMM + (reg & 7));
        memcpy(at, &value, 8);
        as->at = at + 8;
    }
}

static void
alu_rr(Assembler *as, u32 alu, u32 w, u32 d, u32 s)
{
    rr(as, 0, OP_ADD_RM_R | alu << 3, w, s, d, false);
}

static void
alu_imm(Assembler *as, u32 alu, u32 w, u32 d, int32_t imm)
{
    if (fits8(imm)) {
        rr_imm(as, OP_ALU_IMM8, w, alu, d, (u32)imm, 1);
    } else if (d == RAX) {
        as->at = put_imm(put_short(as->at, rex(w, 0, 0, false), alu << 3 | 5), (u32)imm, 4);
    } else {
        rr_imm(as, OP_ALU_IMM32, w, alu, d, (u32)imm, 4);
    }
}

static void
test_rr(Assembler *as, u32 w, u32 a, u32 b)
{
    rr(as, 0, OP_TEST_RM_R, w, b, a, false);
}

static void
test_imm(Assembler *as, u32 w, u32 a, int32_t imm)
{
    if (a == RAX) {
        as->at = put_imm(put_short(as->at, rex(w, 0, 0, false), 0xA9), (u32)imm, 4);
    } else {
        rr_imm(as, OP_UNARY, w, 0, a, (u32)imm, 4);
    }
}

static void
imul_rr(Assembler *as, u32 w, u32 d, u32 s)
{
    rr(as, 0, OP_IMUL, w, d, s, false);
}

static void
imul_imm(Assembler *as, u32 w, u32 d, u32 s, int32_t imm)
{
    if (fits8(imm)) {
        rr_imm(as, OP_IMUL_IMM8, w, d, s, (u32)imm, 1);
    } else {
        rr_imm(as, OP_IMUL_IMM32, w, d, s, (u32)imm, 4);
    }
}

static void
unary_r(Assembler *as, u32 op, u32 w, u32 d)
{
    rr(as, 0, OP_UNARY, w, op, d, false);
}

static void
shift_imm(Assembler *as, u32 op, u32 w, u32 d, u32 count)
{
    if (count == 1) {
        rr(as, 0, OP_SHIFT_ONE, w, op, d, false);
        return;
    }
    rr_imm(as, OP_SHIFT_IMM, w, op, d, count, 1);
}

static void
shift_cl(Assembler *as, u32 op, u32 w, u32 d)
{
    rr(as, 0, OP_SHIFT_CL, w, op, d, false);
}

static void
sign_extend_rax(Assembler *as, u32 w)
{
    as->at = put_short(as->at, rex(w, 0, 0, false), OP_CQO);
}

static void
bit_scan(Assembler *as, u32 op, u32 w, u32 d, u32 s)
{
    rr(as, op >> 16, op & 0xFFFF, w, d, s, false);
}

static void
shift3(Assembler *as, u32 op, u32 w, u32 d, u32 s, u32 count)
{
    u32 pp = op == SHIFT_SHL ? VEX_66 : op == SHIFT_SHR ? VEX_F2 : VEX_F3;
    as->at = put_vex(as->at, pp, MAP_0F38, w, d, count, s, OP_SHIFTX);
}

static void
set_bit(Assembler *as, u32 d, u32 bit)
{
    rr_imm(as, OP_BT_IMM, 1, 5, d, bit, 1);
}

static u32
precision(bool dbl)
{
    return dbl ? PREFIX_DOUBLE : PREFIX_SINGLE;
}

static void
float_op(Assembler *as, u32 op, bool dbl, u32 d, u32 s)
{
    rr(as, precision(dbl), op, 0, d, s, false);
}

static void
float_op3(Assembler *as, u32 op, bool dbl, u32 d, u32 a, u32 b)
{
    as->at = put_vex(as->at, dbl ? VEX_F2 : VEX_F3, MAP_0F, 0, d, a, b, op & 0xFF);
}

static void
xorps3(Assembler *as, u32 d, u32 a, u32 b)
{
    if (b >= 8 && a < 8) {
        as->at = put_vex(as->at, 0, MAP_0F, 0, d, b, a, OP_XORPS & 0xFF);
        return;
    }
    as->at = put_vex(as->at, 0, MAP_0F, 0, d, a, b, OP_XORPS & 0xFF);
}

static void
float_compare(Assembler *as, bool dbl, u32 a, u32 b)
{
    rr(as, dbl ? PREFIX_16 : 0, OP_UCOMIS, 0, a, b, false);
}

static void
int_to_float(Assembler *as, bool dbl, u32 w, u32 d, u32 s)
{
    rr(as, precision(dbl), OP_CVTSI2S, w, d, s, false);
}

static void
float_to_int(Assembler *as, bool dbl, u32 w, u32 d, u32 s)
{
    rr(as, precision(dbl), OP_CVTTS2SI, w, d, s, false);
}

static void
change_precision(Assembler *as, bool to_double, u32 d, u32 s)
{
    rr(as, precision(!to_double), OP_CVTS2S, 0, d, s, false);
}

static void
change_precision3(Assembler *as, bool to_double, u32 d, u32 s)
{
    as->at = put_vex(as->at, to_double ? VEX_F3 : VEX_F2, MAP_0F, 0, d, s, s, OP_CVTS2S & 0xFF);
}

static void
move_to_xmm(Assembler *as, u32 w, u32 d, u32 s)
{
    rr(as, PREFIX_16, OP_MOVQ_TO_XMM, w, d, s, false);
}

static void
move_from_xmm(Assembler *as, u32 w, u32 d, u32 s)
{
    rr(as, PREFIX_16, OP_MOVQ_FROM_XMM, w, s, d, false);
}

static void
cmov(Assembler *as, u8 cond, u32 w, u32 d, u32 s)
{
    rr(as, 0, OP_CMOVCC | cond, w, d, s, false);
}

static void
extend(Assembler *as, u32 bits, bool s, u32 d, u32 n)
{
    if (bits == 8) {
        rr(as, 0, s ? OP_MOVSX8 : OP_MOVZX8, 0, d, n, byte_reg(n));
    } else if (bits == 16) {
        rr(as, 0, s ? OP_MOVSX16 : OP_MOVZX16, 0, d, n, false);
    } else if (s) {
        rr(as, 0, OP_MOVSXD, 1, d, n, false);
    } else {
        mov_rr(as, 0, d, n);
        if (d == n) {
            rr(as, 0, OP_MOV_RM_R, 0, n, d, false);
        }
    }
}

static void
sign_extend_wide(Assembler *as, u32 bits, u32 d, u32 n)
{
    u32 op = bits == 8 ? OP_MOVSX8 : bits == 16 ? OP_MOVSX16 : OP_MOVSXD;
    rr(as, 0, op, 1, d, n, false);
}

static void
setcc(Assembler *as, u8 cond, u32 d)
{
    rr(as, 0, OP_SETCC | cond, 0, 0, d, byte_reg(d));
    rr(as, 0, OP_MOVZX8, 0, d, d, byte_reg(d));
}

static void
push_reg(Assembler *as, u32 reg)
{
    as->at = put_short(as->at, rex(0, 0, reg, false), OP_PUSH + (reg & 7));
}

static void
pop_reg(Assembler *as, u32 reg)
{
    as->at = put_short(as->at, rex(0, 0, reg, false), OP_POP + (reg & 7));
}

static void
lea(Assembler *as, u32 d, u32 base, int32_t disp)
{
    rm(as, 0, OP_LEA, 1, d, base, disp, false);
}

static void
lea_index(Assembler *as, u32 w, u32 d, u32 base, u32 index, u32 scale)
{
    if (scale == 0 && (base & 7) == 5) {
        u32 t = base;
        base = index;
        index = t;
    }
    u32 bits = w << 3 | (d >> 3) << 2 | (index >> 3) << 1 | base >> 3;
    u32 rx = (0x40 | bits) & -(u32)(bits != 0);
    u32 disp = (base & 7) == 5;
    u32 modrm = disp << 6 | (d & 7) << 3 | 4;
    u32 sib = scale << 6 | (index & 7) << 3 | (base & 7);
    as->at = put_head(as->at, 0, rx, OP_LEA, modrm | sib << 8, 2 + disp);
}

static void
lea_absolute(Assembler *as, u32 d, u64 to)
{
    int64_t disp = (int64_t)to - (int64_t)(uintptr_t)(as->at + 7);
    if (!fits32(disp)) {
        mov_imm(as, d, to, 1);
        return;
    }
    as->at = put_imm(put_head(as->at, 0, rex(1, d, 0, false), OP_LEA, 0x05 | (d & 7) << 3, 1), (u32)disp, 4);
}

static void
load_absolute(Assembler *as, u32 d, u64 from)
{
    int64_t disp = (int64_t)from - (int64_t)(uintptr_t)(as->at + 7);
    if (!fits32(disp)) {
        mov_imm(as, d, from, 1);
        rm(as, 0, OP_MOV_R_RM, 1, d, d, 0, false);
        return;
    }
    as->at = put_imm(put_head(as->at, 0, rex(1, d, 0, false), OP_MOV_R_RM, 0x05 | (d & 7) << 3, 1), (u32)disp, 4);
}

static void
load_vector(Assembler *as, u32 x, u32 base, int32_t disp)
{
    rm(as, 0, OP_MOVSD_LOAD, 0, x, base, disp, false);
}

static void
store_vector(Assembler *as, u32 x, u32 base, int32_t disp)
{
    rm(as, 0, OP_MOVSD_STORE, 0, x, base, disp, false);
}

static void
sse(Assembler *as, u32 op, u32 d, u32 s)
{
    if (op > 0xFFFF) {
        as->at = put_head(as->at, PREFIX_16, rex(0, d, s, false), op >> 8, (op & 0xFF) | (0xC0 | (d & 7) << 3 | (s & 7)) << 8, 2);
        return;
    }
    rr(as, PREFIX_16, op, 0, d, s, false);
}

static void
sse_imm(Assembler *as, u32 prefix, u32 op, u32 reg, u32 rm, u32 imm)
{
    as->at = put_imm(put_rr(as->at, prefix, op, 0, reg, rm, false), imm, 1);
}

static void
sub_rsp(Assembler *as, u32 bytes)
{
    if (fits8((int32_t)bytes)) {
        rr_imm(as, OP_ALU_IMM8, 1, ALU_SUB, RSP, bytes, 1);
    } else {
        rr_imm(as, OP_ALU_IMM32, 1, ALU_SUB, RSP, bytes, 4);
    }
}

static void
touch_stack(Assembler *as)
{
    rm_imm(as, 0, OP_ALU_IMM8, 1, ALU_OR, RSP, 0, 0, 1);
}

static u32
lea_rip(Assembler *as, u32 d)
{
    as->at = put_head(as->at, 0, rex(1, d, 0, false), OP_LEA, 0x05 | (d & 7) << 3, 1);
    u32 at = here(as);
    as->at = put_imm(as->at, 0, 4);
    return at;
}

static void
load_entry(Assembler *as, u32 d, u32 base, u32 index)
{
    assert((base & 7) != 5 && index != RSP);
    u32 rx = 0x48 | (d >> 3) << 2 | (index >> 3) << 1 | base >> 3;
    u32 sib = 0x80 | (index & 7) << 3 | (base & 7);
    as->at = put_head(as->at, 0, rx, OP_MOVSXD, (0x04 | (d & 7) << 3) | sib << 8, 2);
}

static void
jump_reg(Assembler *as, u32 r)
{
    rr(as, 0, OP_GROUP5, 0, 4, r, false);
}

static void
call_through(Assembler *as, u64 slot)
{
    int64_t disp = (int64_t)slot - (int64_t)(uintptr_t)(as->at + 6);
    if (fits32(disp)) {
        as->at = put_imm(put_head(as->at, 0, 0, OP_GROUP5, 0x15, 1), (u32)disp, 4);
        return;
    }
    mov_imm(as, SCRATCH, slot, 1);
    rm(as, 0, OP_GROUP5, 0, 2, SCRATCH, 0, false);
}

static void
jump_through(Assembler *as, u64 slot)
{
    int64_t disp = (int64_t)slot - (int64_t)(uintptr_t)(as->at + 6);
    if (fits32(disp)) {
        as->at = put_imm(put_head(as->at, 0, 0, OP_GROUP5, 0x25, 1), (u32)disp, 4);
        return;
    }
    mov_imm(as, SCRATCH, slot, 1);
    rm(as, 0, OP_GROUP5, 0, 4, SCRATCH, 0, false);
}

static void
trap_kind(Assembler *as, u32 kind)
{
    as->at = put_head(as->at, 0, 0, OP_UD1, 0x40 | kind << 8, 2);
}

static void
load_typed(Assembler *as, u8 t, u32 rt, u32 offset)
{
    if (is_float(t)) {
        u32 prefix = bits_of(t) == 64 ? PREFIX_DOUBLE : PREFIX_SINGLE;
        rm(as, prefix, OP_MOVSD_LOAD, 0, rt, RSP, (int32_t)offset, false);
        return;
    }
    bool s = is_signed(t);
    switch (bits_of(t)) {
        case 8:
            rm(as, 0, s ? OP_MOVSX8 : OP_MOVZX8, 0, rt, RSP, (int32_t)offset, false);
            break;
        case 16:
            rm(as, 0, s ? OP_MOVSX16 : OP_MOVZX16, 0, rt, RSP, (int32_t)offset, false);
            break;
        case 32:
            rm(as, 0, OP_MOV_R_RM, 0, rt, RSP, (int32_t)offset, false);
            break;
        default:
            rm(as, 0, OP_MOV_R_RM, 1, rt, RSP, (int32_t)offset, false);
            break;
    }
}

static void
store_typed(Assembler *as, u8 t, u32 rt, u32 offset)
{
    if (is_float(t)) {
        u32 prefix = bits_of(t) == 64 ? PREFIX_DOUBLE : PREFIX_SINGLE;
        rm(as, prefix, OP_MOVSD_STORE, 0, rt, RSP, (int32_t)offset, false);
        return;
    }
    switch (bits_of(t)) {
        case 8:
            rm(as, 0, OP_MOV_RM_R8, 0, rt, RSP, (int32_t)offset, byte_reg(rt));
            break;
        case 16:
            rm(as, PREFIX_16, OP_MOV_RM_R, 0, rt, RSP, (int32_t)offset, false);
            break;
        case 32:
            rm(as, 0, OP_MOV_RM_R, 0, rt, RSP, (int32_t)offset, false);
            break;
        default:
            rm(as, 0, OP_MOV_RM_R, 1, rt, RSP, (int32_t)offset, false);
            break;
    }
}

static void
store_imm(Assembler *as, u8 t, int32_t imm, u32 offset)
{
    switch (bits_of(t)) {
        case 8: rm_imm(as, 0, OP_MOV_RM_IMM8, 0, 0, RSP, (int32_t)offset, (u32)imm, 1); break;
        case 16: rm_imm(as, PREFIX_16, OP_MOV_RM_IMM, 0, 0, RSP, (int32_t)offset, (u32)imm, 2); break;
        default: rm_imm(as, 0, OP_MOV_RM_IMM, bits_of(t) == 64, 0, RSP, (int32_t)offset, (u32)imm, 4); break;
    }
}

static void
patch_one(Assembler *as, u32 at, u32 target)
{
    u32 rel = target - (at + 4);
    memcpy(as->code + at, &rel, 4);
}

static void
store_spill(Assembler *as, u32 h, u32 offset)
{
    if (h >= 32) {
        rm(as, PREFIX_DOUBLE, OP_MOVSD_STORE, 0, h & 31, RSP, (int32_t)offset, false);
    } else {
        rm(as, 0, OP_MOV_RM_R, 1, h, RSP, (int32_t)offset, false);
    }
}

static void
load_spill(Assembler *as, u32 reg, u32 offset, bool fl)
{
    rm(as,
       fl ? PREFIX_DOUBLE : 0,
       fl ? OP_MOVSD_LOAD : OP_MOV_R_RM,
       !fl,
       reg,
       RSP,
       (int32_t)offset,
       false);
}

static NOINLINE void
load_literal(Assembler *as, u32 reg, u64 bits, bool dbl)
{
    u32 slot = dbl ? WIDE_LITERAL : 0;
    u32 n = as->nliterals < LITERAL_SEARCH ? as->nliterals : LITERAL_SEARCH;
    u32 k = 0;
    while (k < n && (as->literals[k].bits != bits || (as->literals[k].slot & WIDE_LITERAL) != slot)) {
        k++;
    }
    if (k == n) {
        k = as->nliterals;
        as->literals = grow(as->literals, &as->literals_cap, k + 1, sizeof *as->literals);
        u32 wide = as->wide_literals;
        as->literals[k] = (Literal){ bits, 0, dbl ? WIDE_LITERAL | wide : k - wide };
        as->wide_literals = wide + dbl;
        as->nliterals = k + 1;
    }
    as->at = put_head(as->at, precision(dbl), rex(0, reg, 0, false), OP_MOVSD_LOAD, 0x05 | (reg & 7) << 3, 1);
    add_fixup(as, &as->literals[k].fixups);
    as->at = put_imm(as->at, 0, 4);
}

static void
load_immediate(Assembler *as, u32 reg, u64 bits, u8 info)
{
    if (!is_float(info)) {
        mov_imm(as, reg, bits, width(info));
        return;
    }
    if (bits == 0) {
        rr(as, 0, OP_XORPS, 0, reg, reg, false);
        return;
    }
    load_literal(as, reg, bits, bits_of(info) == 64);
}

static void
move_reg(Assembler *as, u32 d, u32 m, bool fl)
{
    if (d == m) {
        return;
    }
    if (fl) {
        rr(as, 0, OP_MOVAPS, 0, d, m, false);
    } else {
        mov_rr(as, 1, d, m);
    }
}

static Code *
put_jump(Code *at, u8 cond)
{
    u64 bits = cond == JUMP ? OP_JMP32 : 0x800F | (u32)cond << 8;
    memcpy(at, &bits, 8);
    return at + 1 + (cond != JUMP);
}

static void
jump_to_list(Assembler *as, u32 *list, u8 cond)
{
    as->at = put_jump(as->at, cond);
    add_fixup(as, list);
    as->at += 4;
}

static void
call_later(Assembler *as, u32 *list)
{
    put(as, OP_CALL32);
    add_fixup(as, list);
    as->at = put_imm(as->at, 0, 4);
}

static void
jump_later(Assembler *as, u32 *list)
{
    jump_to_list(as, list, JUMP);
}

static void
jump_if(Assembler *as, u32 *list, u8 cond)
{
    jump_to_list(as, list, cond);
}

static void
jump_back(Assembler *as, u32 start)
{
    int32_t rel = (int32_t)start - (int32_t)(here(as) + 2);
    if (fits8(rel)) {
        as->at = put_head(as->at, 0, 0, OP_JMP8, (u8)rel, 1);
        return;
    }
    as->at = put_imm(put_jump(as->at, JUMP), (u32)(rel - 3), 4);
}

static void
jump_back_if(Assembler *as, u32 start, u8 cond)
{
    int32_t rel = (int32_t)start - (int32_t)(here(as) + 2);
    if (fits8(rel)) {
        as->at = put_head(as->at, 0, 0, OP_JCC8 | cond, (u8)rel, 1);
        return;
    }
    as->at = put_imm(put_jump(as->at, cond), (u32)(rel - 4), 4);
}

static void
skip_if_zero(Assembler *as, u32 *list, u32 reg)
{
    test_rr(as, 0, reg, reg);
    jump_if(as, list, CC_E);
}

static void
skip_unless_flags(Assembler *as, u32 *list, u8 cond)
{
    if (cond == CC_FEQ) {
        jump_if(as, list, CC_NE);
        jump_if(as, list, CC_P);
        return;
    }
    if (cond == CC_FNE) {
        as->at = put_head(as->at, 0, 0, OP_JCC8 | CC_P, 6, 1);
        jump_if(as, list, CC_E);
        return;
    }
    jump_if(as, list, (u8)(cond ^ 1));
}

static void
align_loop(Assembler *as)
{
    static const u8 nops[9][9] = {
        { 0 },
        { 0x90 },
        { 0x66, 0x90 },
        { 0x0F, 0x1F, 0x00 },
        { 0x0F, 0x1F, 0x40, 0x00 },
        { 0x0F, 0x1F, 0x44, 0x00, 0x00 },
        { 0x66, 0x0F, 0x1F, 0x44, 0x00, 0x00 },
        { 0x0F, 0x1F, 0x80, 0x00, 0x00, 0x00, 0x00 },
        { 0x0F, 0x1F, 0x84, 0x00, 0x00, 0x00, 0x00, 0x00 },
    };
    u32 pad = (u32)(-(uintptr_t)as->at & 15);
    while (pad) {
        u32 n = pad > 8 ? 8 : pad;
        memcpy(as->at, nops[n], n);
        as->at += n;
        pad -= n;
    }
}

static void
sp_address(Assembler *as, u32 d, u32 offset)
{
    lea(as, d, RSP, (int32_t)offset);
}
