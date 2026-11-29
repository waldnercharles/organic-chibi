static const char NO_FLOATS[] = "the x86-64 backend doesn't support floats yet";
static const char NO_MEMORY[] = "the x86-64 backend doesn't support arrays, "
                                "structs or slices yet";
static const char
    NO_WIDE[] = "the x86-64 backend doesn't support 128-bit integers yet";
static const char NO_PAIRS[] = "the x86-64 backend doesn't support optionals, "
                               "errors or tuples yet";
static const char NO_VECTORS[] = "the x86-64 backend doesn't support vectors yet";

static void
refuse(Emit *e, const char *why)
{
    if (!e->as.error) {
        e->as.error = why;
    }
}

static void
trap_if(Emit *e, u8 cond, u8 kind)
{
    jump_if(&e->as, &e->traps[kind], cond);
}

static void
trap_if_zero(Emit *e, u32 reg, u32 w, u8 kind)
{
    test_rr(&e->as, w, reg, reg);
    trap_if(e, CC_E, kind);
}

static void
trap_unless_zero(Emit *e, u32 reg, u32 w, u8 kind)
{
    test_rr(&e->as, w, reg, reg);
    trap_if(e, CC_NE, kind);
}

static NOINLINE void
data_address(Emit *e, u32 i, u32 type, u32 offset)
{
    u32 d = result(e, i, e->info[type]);
    lea_absolute(&e->as, d, (u64)(uintptr_t)(e->data + offset));
}

static NOINLINE void
global_address(Emit *e, u32 i, u32 type, u32 offset)
{
    u32 d = result(e, i, e->info[type]);
    lea_absolute(&e->as, d, (u64)(uintptr_t)(e->globals + offset));
}

static void
swap(u32 *a, u32 *b)
{
    u32 t = *a;
    *a = *b;
    *b = t;
}

static bool
imm_operand(const Emit *e, u32 x, u32 w, int32_t *imm)
{
    if (!(x & IR_CONST)) {
        return false;
    }
    u64 v = constant_bits(e, x);
    if (!w) {
        *imm = (int32_t)(u32)v;
        return true;
    }
    if (!fits32((int64_t)v)) {
        return false;
    }
    *imm = (int32_t)v;
    return true;
}

static void
normalize(Emit *e, u8 t, u32 d, u32 n)
{
    if (is_small(t)) {
        extend(&e->as, bits_of(t), is_signed(t), d, n);
    } else {
        mov_rr(&e->as, width(t), d, n);
    }
}

static void
take_from_c(Emit *e, u8 info, u32 d, u32 r)
{
    u32 bits = bits_of(info);
    if (bits < 32) {
        extend(&e->as, bits, is_signed(info), d, r);
    } else if (bits == 32) {
        rr(&e->as, 0, OP_MOV_RM_R, 0, r, d, false);
    } else {
        mov_rr(&e->as, 1, d, r);
    }
}

static void
check_small(Emit *e, u8 t, u32 d)
{
    if (is_signed(t)) {
        extend(&e->as, bits_of(t), true, SCRATCH, d);
        alu_rr(&e->as, ALU_CMP, 0, d, SCRATCH);
        trap_if(e, CC_NE, TRAP_OVERFLOW);
        return;
    }
    alu_imm(&e->as, ALU_CMP, 0, d, bits_of(t) == 8 ? 0xFF : 0xFFFF);
    trap_if(e, CC_A, TRAP_OVERFLOW);
}

static void
binary(Emit *e, u32 alu, u32 w, u32 d, u32 ra, u32 rb, const int32_t *imm)
{
    if (imm) {
        mov_rr(&e->as, w, d, ra);
        alu_imm(&e->as, alu, w, d, *imm);
        return;
    }
    if (d == rb && d != ra) {
        if (alu != ALU_SUB) {
            alu_rr(&e->as, alu, w, d, ra);
            return;
        }
        mov_rr(&e->as, w, SCRATCH, ra);
        alu_rr(&e->as, alu, w, SCRATCH, rb);
        mov_rr(&e->as, w, d, SCRATCH);
        return;
    }
    mov_rr(&e->as, w, d, ra);
    alu_rr(&e->as, alu, w, d, rb);
}

static void
float_arith(Emit *e, u32 i, u32 op, u8 t, u32 a, u32 b)
{
    bool dbl = bits_of(t) == 64;
    u32 ra = fetch(e, a, XMM14);
    u32 rb = fetch(e, b, XMM15);
    release(e, a);
    release(e, b);
    u32 d = result(e, i, t);
    if (e->features & CPU_AVX) {
        float_op3(&e->as, op, dbl, d, ra, rb);
        return;
    }
    if (d == rb && d != ra) {
        if (op == OP_ADDS || op == OP_MULS) {
            float_op(&e->as, op, dbl, d, ra);
            return;
        }
        move_reg(&e->as, XMM14, ra, true);
        float_op(&e->as, op, dbl, XMM14, rb);
        move_reg(&e->as, d, XMM14, true);
        return;
    }
    move_reg(&e->as, d, ra, true);
    float_op(&e->as, op, dbl, d, rb);
}

static void
add_sub(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    bool sub = kind == IR_SUB || kind == IR_SUB_WRAP;
    if (is_float(t)) {
        float_arith(e, i, sub ? OP_SUBS : OP_ADDS, t, a, b);
        return;
    }

    bool checked = kind == IR_ADD || kind == IR_SUB;
    bool small = is_small(t);
    if (!sub && (a & IR_CONST) && !(b & IR_CONST)) {
        swap(&a, &b);
    }
    u32 w = width(t);
    int32_t imm = 0;
    bool is_imm = imm_operand(e, b, w, &imm);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = is_imm ? 0 : fetch(e, b, SCRATCH2);
    release(e, a);
    release(e, b);
    u32 d = result(e, i, t);
    bool flags = checked && !small;
    if (flags || d == ra || (sub && is_imm && imm == INT32_MIN)) {
        binary(e, sub ? ALU_SUB : ALU_ADD, w, d, ra, rb, is_imm ? &imm : NULL);
    } else if (is_imm) {
        rm(&e->as, 0, OP_LEA, w, d, ra, sub ? -imm : imm, false);
    } else if (!sub && d != rb) {
        lea_index(&e->as, w, d, ra, rb, 0);
    } else if (sub && d == rb) {
        unary_r(&e->as, UNARY_NEG, w, d);
        alu_rr(&e->as, ALU_ADD, w, d, ra);
    } else {
        binary(e, sub ? ALU_SUB : ALU_ADD, w, d, ra, rb, NULL);
    }
    if (checked && !small) {
        trap_if(e, is_signed(t) ? CC_O : CC_B, TRAP_OVERFLOW);
    } else if (small && checked) {
        check_small(e, t, d);
    } else if (small) {
        normalize(e, t, d, d);
    }
}

static void
product(Emit *e, u32 w, u32 d, u32 ra, u32 rb, const int32_t *imm)
{
    if (imm) {
        imul_imm(&e->as, w, d, ra, *imm);
    } else if (d == ra) {
        imul_rr(&e->as, w, d, rb);
    } else if (d == rb) {
        imul_rr(&e->as, w, d, ra);
    } else {
        mov_rr(&e->as, w, d, ra);
        imul_rr(&e->as, w, d, rb);
    }
}

static void
free_reg(Emit *e, u32 reg, u32 avoid)
{
    u32 v = e->holders[reg];
    if (v == NO_VALUE) {
        return;
    }
    u32 spare = e->free_int & ~avoid;
    if (!spare) {
        spill_reg(e, reg);
        return;
    }
    u32 to = (u32)__builtin_ctz(spare);
    mov_rr(&e->as, 1, to, reg);
    e->free_int = (e->free_int & ~(1u << to)) | 1u << reg;
    e->holders[to] = v;
    e->holders[reg] = NO_VALUE;
    e->regs[v] = (u8)to;
}

static void
free_rax_rdx(Emit *e)
{
    u32 avoid = 1u << RAX | 1u << RDX;
    free_reg(e, RAX, avoid);
    free_reg(e, RDX, avoid);
}

static void
wide_product(Emit *e, u32 a, u32 b)
{
    free_rax_rdx(e);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = fetch(e, b, SCRATCH2);
    mov_rr(&e->as, 1, RAX, ra);
    unary_r(&e->as, UNARY_MUL, 1, rb);
    release(e, a);
    release(e, b);
}

static void
check_high_half(Emit *e, u32 d)
{
    mov_rr(&e->as, 1, SCRATCH, d);
    shift_imm(&e->as, SHIFT_SHR, 1, SCRATCH, 32);
}

static void
multiply(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    if (is_float(t)) {
        float_arith(e, i, OP_MULS, t, a, b);
        return;
    }

    bool wrap = kind == IR_MUL_WRAP;
    bool small = is_small(t);
    bool s = is_signed(t);
    u32 w = width(t);
    if (!wrap && !small && !s && w) {
        wide_product(e, a, b);
        trap_if(e, CC_O, TRAP_OVERFLOW);
        mov_rr(&e->as, 1, result(e, i, t), RAX);
        return;
    }
    if ((a & IR_CONST) && !(b & IR_CONST)) {
        swap(&a, &b);
    }
    u32 op_w = !wrap && !small && !s ? 1 : w;
    int32_t imm = 0;
    bool is_imm = imm_operand(e, b, op_w, &imm);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = is_imm ? 0 : fetch(e, b, SCRATCH2);
    release(e, a);
    release(e, b);
    u32 d = result(e, i, t);
    product(e, op_w, d, ra, rb, is_imm ? &imm : NULL);
    if (wrap) {
        if (small) {
            normalize(e, t, d, d);
        }
    } else if (small) {
        check_small(e, t, d);
    } else if (s) {
        trap_if(e, CC_O, TRAP_OVERFLOW);
    } else {
        check_high_half(e, d);
        trap_if(e, CC_NE, TRAP_OVERFLOW);
    }
}

static bool
tests_zero(const Emit *e, u32 i)
{
    if (i + 1 >= e->fn->count) {
        return false;
    }
    u32 at = e->fn->first + i + 1;
    u8 kind = e->ir->kinds[at];
    u32 b = e->ir->bs[at];
    return (kind == IR_EQ || kind == IR_NE) && e->ir->as[at] == i &&
           (b & IR_CONST) && constant_bits(e, b) == 0;
}

static void
test_mask(Emit *e, u32 w, u32 r, u64 mask, u32 tmp)
{
    if (mask <= 0x7FFFFFFFu) {
        test_imm(&e->as, w, r, (int32_t)mask);
        return;
    }
    mov_imm(&e->as, tmp, mask, 1);
    test_rr(&e->as, w, r, tmp);
}

static void
and_mask(Emit *e, u32 w, u32 d, u64 mask, u32 tmp)
{
    if (mask <= 0x7FFFFFFFu) {
        alu_imm(&e->as, ALU_AND, w, d, (int32_t)mask);
        return;
    }
    mov_imm(&e->as, tmp, mask, 1);
    alu_rr(&e->as, ALU_AND, w, d, tmp);
}

static void
signed_bias(Emit *e, u32 w, u32 bits, u32 k, u32 ra)
{
    mov_rr(&e->as, w, SCRATCH2, ra);
    if (k > 1) {
        shift_imm(&e->as, SHIFT_SAR, w, SCRATCH2, bits - 1);
    }
    shift_imm(&e->as, SHIFT_SHR, w, SCRATCH2, bits - k);
}

static void
multiply_high(Emit *e, u8 t, u32 ra, u64 divisor)
{
    u32 w = width(t);
    u32 bits = w ? 64 : 32;
    if (is_signed(t)) {
        int64_t magic;
        u32 shift;
        signed_magic((int64_t)divisor, bits, &magic, &shift);
        mov_imm(&e->as, RAX, (u64)magic, w);
        unary_r(&e->as, UNARY_IMUL, w, ra);
        if ((int64_t)divisor > 0 && magic < 0) {
            alu_rr(&e->as, ALU_ADD, w, RDX, ra);
        } else if ((int64_t)divisor < 0 && magic > 0) {
            alu_rr(&e->as, ALU_SUB, w, RDX, ra);
        }
        if (shift) {
            shift_imm(&e->as, SHIFT_SAR, w, RDX, shift);
        }
        mov_rr(&e->as, w, RAX, RDX);
        shift_imm(&e->as, SHIFT_SHR, w, RAX, bits - 1);
        alu_rr(&e->as, ALU_ADD, w, RDX, RAX);
        return;
    }
    u64 magic;
    bool add;
    u32 shift;
    unsigned_magic(divisor, &magic, &add, &shift);
    mov_imm(&e->as, RAX, magic, 1);
    unary_r(&e->as, UNARY_MUL, 1, ra);
    if (add) {
        mov_rr(&e->as, 1, RAX, ra);
        alu_rr(&e->as, ALU_SUB, 1, RAX, RDX);
        shift_imm(&e->as, SHIFT_SHR, 1, RAX, 1);
        alu_rr(&e->as, ALU_ADD, 1, RDX, RAX);
        shift_imm(&e->as, SHIFT_SHR, 1, RDX, shift - 1);
    } else if (shift) {
        shift_imm(&e->as, SHIFT_SHR, 1, RDX, shift);
    }
}

static void
divide_constant(Emit *e, u32 i, u8 kind, u8 t, u32 a, u64 divisor)
{
    u32 w = width(t);
    u32 bits = w ? 64 : 32;
    bool s = is_signed(t);
    bool rem = kind == IR_REM;
    bool pow2 = (!s || (int64_t)divisor > 0) && !(divisor & (divisor - 1));
    u32 k = (u32)__builtin_ctzll(divisor);
    if (rem && pow2 && k > 0 && tests_zero(e, i)) {
        u32 ra = fetch(e, a, SCRATCH);
        release(e, a);
        test_mask(e, w, ra, divisor - 1, SCRATCH2);
        e->tested = i + 1;
        return;
    }
    if (pow2) {
        u32 ra = fetch(e, a, SCRATCH);
        if (s && k > 0) {
            signed_bias(e, w, bits, k, ra);
        }
        release(e, a);
        u32 d = result(e, i, t);
        if (k == 0) {
            if (rem) {
                mov_imm(&e->as, d, 0, 0);
            } else {
                mov_rr(&e->as, w, d, ra);
            }
            return;
        }
        mov_rr(&e->as, w, d, ra);
        if (!s) {
            if (rem) {
                and_mask(e, w, d, divisor - 1, SCRATCH2);
            } else {
                shift_imm(&e->as, SHIFT_SHR, w, d, k);
            }
            return;
        }
        alu_rr(&e->as, ALU_ADD, w, d, SCRATCH2);
        if (rem) {
            and_mask(e, w, d, divisor - 1, SCRATCH);
            alu_rr(&e->as, ALU_SUB, w, d, SCRATCH2);
        } else {
            shift_imm(&e->as, SHIFT_SAR, w, d, k);
        }
        return;
    }

    free_rax_rdx(e);
    u32 ra = fetch(e, a, SCRATCH);
    multiply_high(e, t, ra, divisor);
    u32 from = RDX;
    if (rem) {
        if (!w || fits32((int64_t)divisor)) {
            imul_imm(&e->as, w, RDX, RDX, (int32_t)divisor);
        } else {
            mov_imm(&e->as, RAX, divisor, 1);
            imul_rr(&e->as, w, RDX, RAX);
        }
        mov_rr(&e->as, w, RAX, ra);
        alu_rr(&e->as, ALU_SUB, w, RAX, RDX);
        from = RAX;
    }
    release(e, a);
    mov_rr(&e->as, w, result(e, i, t), from);
}

static NOINLINE void
divide(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    if (is_float(t)) {
        float_arith(e, i, OP_DIVS, t, a, b);
        return;
    }
    u32 w = width(t);
    bool s = is_signed(t);
    bool rem = kind == IR_REM;
    bool known = (b & IR_CONST) != 0;
    u64 divisor = 0;
    if (known) {
        divisor = constant_bits(e, b);
        if (!w) {
            divisor = s ? (u64)(int64_t)(int32_t)(u32)divisor : divisor & 0xFFFFFFFFu;
        }
        if (divisor != 0 && (!s || divisor != ~0ull)) {
            divide_constant(e, i, kind, t, a, divisor);
            return;
        }
    }

    free_rax_rdx(e);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = fetch(e, b, SCRATCH2);
    if (!known || divisor == 0) {
        trap_if_zero(e, rb, w, TRAP_DIVIDE);
    }
    bool full = bits_of(t) >= 32;
    u32 done = 0;
    if (s && full && (!known || divisor == ~0ull)) {
        alu_imm(&e->as, ALU_CMP, w, rb, -1);
        if (rem) {
            mov_imm(&e->as, RDX, 0, 0);
            jump_if(&e->as, &done, CC_E);
        } else {
            u32 skip = 0;
            jump_if(&e->as, &skip, CC_NE);
            alu_imm(&e->as, ALU_CMP, w, ra, 1);
            trap_if(e, CC_O, TRAP_OVERFLOW);
            patch(&e->as, skip, here(&e->as));
        }
    }
    mov_rr(&e->as, w, RAX, ra);
    if (s) {
        sign_extend_rax(&e->as, w);
    } else {
        alu_rr(&e->as, ALU_XOR, 0, RDX, RDX);
    }
    unary_r(&e->as, s ? UNARY_IDIV : UNARY_DIV, w, rb);
    patch(&e->as, done, here(&e->as));
    release(e, a);
    release(e, b);
    u32 d = result(e, i, t);
    mov_rr(&e->as, w, d, rem ? RDX : RAX);
    if (!rem && s && !full) {
        check_small(e, t, d);
    }
}

static void
bitwise(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    u32 w = width(t);
    if ((a & IR_CONST) && !(b & IR_CONST)) {
        swap(&a, &b);
    }
    int32_t imm = 0;
    bool is_imm = imm_operand(e, b, w, &imm);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = is_imm ? 0 : fetch(e, b, SCRATCH2);
    release(e, a);
    release(e, b);
    if (kind == IR_AND && tests_zero(e, i)) {
        if (is_imm) {
            test_imm(&e->as, w, ra, imm);
        } else {
            test_rr(&e->as, w, ra, rb);
        }
        e->tested = i + 1;
        return;
    }
    u32 d = result(e, i, t);
    u32 alu = kind == IR_AND ? ALU_AND : kind == IR_OR ? ALU_OR : ALU_XOR;
    binary(e, alu, w, d, ra, rb, is_imm ? &imm : NULL);
}

static void
fetch_wide(Emit *e, u32 x, u32 lo, u32 hi)
{
    if (x & IR_CONST) {
        mov_imm(&e->as, lo, constant_bits(e, x), 1);
        mov_imm(&e->as, hi, constant_high(e, x), 1);
        return;
    }
    u32 home = e->spills[x];
    if (home == NO_VALUE) {
        move_from_xmm(&e->as, 1, lo, LANES);
        sse_imm(&e->as, PREFIX_16, OP_PSHUFD, XMM15, LANES, 0xEE);
        move_from_xmm(&e->as, 1, hi, XMM15);
        return;
    }
    rm(&e->as, 0, OP_MOV_R_RM, 1, lo, RSP, (int32_t)home, false);
    rm(&e->as, 0, OP_MOV_R_RM, 1, hi, RSP, (int32_t)home + 8, false);
    release_home(e, home);
}

static void
put_words(Emit *e, u32 lo, u32 hi, u32 home)
{
    rm(&e->as, 0, OP_MOV_RM_R, 1, lo, RSP, (int32_t)home, false);
    rm(&e->as, 0, OP_MOV_RM_R, 1, hi, RSP, (int32_t)home + 8, false);
}

static void
keep_wide(Emit *e, u32 v, u8 t, u32 lo, u32 hi)
{
    u32 home = new_home(e);
    put_words(e, lo, hi, home);
    e->spills[v] = home;
    e->vinfo[v] = t;
}

static u32
wide_home(Emit *e, u32 x)
{
    if (x & IR_CONST) {
        u32 home = new_home(e);
        mov_imm(&e->as, SCRATCH, constant_bits(e, x), 1);
        rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)home, false);
        mov_imm(&e->as, SCRATCH, constant_high(e, x), 1);
        rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)home + 8, false);
        return home;
    }
    u32 home = e->spills[x];
    if (home == NO_VALUE) {
        home = new_home(e);
        store_vector(&e->as, LANES, RSP, (int32_t)home);
    }
    return home;
}

static u32
wide_count(Emit *e, u32 b, u32 bits, u32 scratch)
{
    u8 info = operand_info(e, b);
    u32 r = scratch;
    if (info & INFO_UNSUPPORTED) {
        u32 hc = wide_home(e, b);
        rm(&e->as, 0, OP_MOV_R_RM, 1, scratch, RSP, (int32_t)hc + 8, false);
        test_rr(&e->as, 1, scratch, scratch);
        trap_if(e, CC_NE, TRAP_SHIFT);
        rm(&e->as, 0, OP_MOV_R_RM, 1, scratch, RSP, (int32_t)hc, false);
        release_home(e, hc);
        info = e->info[TYPE_ID_U64];
    } else {
        r = fetch(e, b, scratch);
        release(e, b);
    }
    alu_imm(&e->as, ALU_CMP, width(info), r, (int32_t)bits);
    trap_if(e, CC_AE, TRAP_SHIFT);
    return r;
}

static NOINLINE void
shift(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    u32 w = width(t);
    u32 op = kind == IR_SHL ? SHIFT_SHL : is_signed(t) ? SHIFT_SAR : SHIFT_SHR;
    bool renormalize = kind == IR_SHL && is_small(t);
    if (b & IR_CONST) {
        u32 ra = fetch(e, a, SCRATCH);
        release(e, a);
        u32 d = result(e, i, t);
        mov_rr(&e->as, w, d, ra);
        shift_imm(&e->as, op, w, d, (u32)constant_bits(e, b));
        if (renormalize) {
            normalize(e, t, d, d);
        }
        return;
    }

    bool bmi2 = (e->features & CPU_BMI2) != 0;
    if (!bmi2) {
        free_reg(e, RCX, 1u << RCX);
    }
    u32 rb = wide_count(e, b, bits_of(t), SCRATCH2);
    u32 ra = fetch(e, a, SCRATCH);
    if (bmi2) {
        release(e, a);
        u32 d = result(e, i, t);
        shift3(&e->as, op, w, d, ra, rb);
        if (renormalize) {
            normalize(e, t, d, d);
        }
        return;
    }
    mov_rr(&e->as, 0, RCX, rb);
    mov_rr(&e->as, w, SCRATCH, ra);
    shift_cl(&e->as, op, w, SCRATCH);
    release(e, a);
    u32 d = result(e, i, t);
    if (renormalize) {
        normalize(e, t, d, SCRATCH);
    } else {
        mov_rr(&e->as, w, d, SCRATCH);
    }
}

static u8
compare_cond(const Emit *e, u8 kind, u32 type)
{
    u8 t = e->info[type];
    if (is_float(t)) {
        static const u8 conds[] = { CC_FEQ, CC_FNE, CC_A, CC_AE, CC_A, CC_AE };
        return conds[kind - IR_EQ];
    }
    if (kind == IR_EQ) {
        return CC_E;
    }
    if (kind == IR_NE) {
        return CC_NE;
    }
    if (is_signed(t)) {
        static const u8 conds[] = { CC_L, CC_LE, CC_G, CC_GE };
        return conds[kind - IR_LT];
    }
    static const u8 conds[] = { CC_B, CC_BE, CC_A, CC_AE };
    return conds[kind - IR_LT];
}

static void
flag_result(Emit *e, u32 i, u8 cond)
{
    u32 next = e->fn->first + i + 1;
    if (i + 1 < e->fn->count && e->ir->kinds[next] == IR_IF && e->ir->as[next] == i) {
        e->fused = i;
        e->fused_cond = cond;
        return;
    }
    u32 d = result(e, i, e->info[TYPE_ID_BOOL]);
    if (cond >= CC_FEQ) {
        bool eq = cond == CC_FEQ;
        setcc(&e->as, eq ? CC_E : CC_NE, d);
        setcc(&e->as, eq ? CC_NP : CC_P, SCRATCH);
        alu_rr(&e->as, eq ? ALU_AND : ALU_OR, 0, d, SCRATCH);
        return;
    }
    setcc(&e->as, cond, d);
}

static void
compare(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    if (e->tested == i) {
        e->tested = NO_VALUE;
    } else if (is_float(t)) {
        u32 ra = fetch(e, a, XMM14);
        u32 rb = fetch(e, b, XMM15);
        release(e, a);
        release(e, b);
        bool swapped = kind == IR_LT || kind == IR_LE;
        float_compare(&e->as, bits_of(t) == 64, swapped ? rb : ra, swapped ? ra : rb);
    } else {
        if ((a & IR_CONST) && !(b & IR_CONST)) {
            swap(&a, &b);
            static const u8 mirrored[] = { IR_GT, IR_GE, IR_LT, IR_LE };
            kind = kind >= IR_LT ? mirrored[kind - IR_LT] : kind;
        }
        u32 w = width(t);
        int32_t imm = 0;
        bool is_imm = imm_operand(e, b, w, &imm);
        u32 ra = fetch(e, a, SCRATCH);
        u32 rb = is_imm ? 0 : fetch(e, b, SCRATCH2);
        release(e, a);
        release(e, b);
        if (is_imm) {
            alu_imm(&e->as, ALU_CMP, w, ra, imm);
        } else {
            alu_rr(&e->as, ALU_CMP, w, ra, rb);
        }
    }

    flag_result(e, i, compare_cond(e, kind, type));
}

static void
unary(Emit *e, u32 i, u8 kind, u32 type, u32 a)
{
    u8 t = e->info[type];
    if (is_float(t)) {
        assert(kind == IR_NEG);
        bool dbl = bits_of(t) == 64;
        u32 ra = fetch(e, a, XMM14);
        load_immediate(&e->as, XMM15, dbl ? 0x8000000000000000ull : 0x80000000u, t);
        release(e, a);
        u32 d = result(e, i, t);
        if (e->features & CPU_AVX) {
            xorps3(&e->as, d, ra, XMM15);
            return;
        }
        move_reg(&e->as, d, ra, true);
        rr(&e->as, 0, OP_XORPS, 0, d, XMM15, false);
        return;
    }

    u32 ra = fetch(e, a, SCRATCH);
    release(e, a);
    u32 d = result(e, i, t);
    u32 w = width(t);
    bool small = is_small(t);
    switch (kind) {
        case IR_NOT:
            mov_rr(&e->as, 0, d, ra);
            alu_imm(&e->as, ALU_XOR, 0, d, 1);
            break;
        case IR_BIT_NOT:
            mov_rr(&e->as, w, d, ra);
            unary_r(&e->as, UNARY_NOT, w, d);
            if (small && !is_signed(t)) {
                normalize(e, t, d, d);
            }
            break;
        case IR_NEG_WRAP:
            mov_rr(&e->as, w, d, ra);
            unary_r(&e->as, UNARY_NEG, w, d);
            if (small) {
                normalize(e, t, d, d);
            }
            break;
        case IR_NEG:
            if (!is_signed(t)) {
                trap_unless_zero(e, ra, w, TRAP_OVERFLOW);
                mov_imm(&e->as, d, 0, 0);
            } else if (small) {
                mov_rr(&e->as, 0, d, ra);
                unary_r(&e->as, UNARY_NEG, 0, d);
                check_small(e, t, d);
            } else {
                mov_rr(&e->as, w, d, ra);
                unary_r(&e->as, UNARY_NEG, w, d);
                trap_if(e, CC_O, TRAP_OVERFLOW);
            }
            break;
        default: assert(false && "not a unary instruction");
    }
}

static NOINLINE void
count_wide(Emit *e, u32 i, u8 kind, u32 type, u32 a)
{
    fetch_wide(e, a, SCRATCH, SCRATCH2);
    u32 d = result(e, i, e->info[type]);
    if (kind == IR_COUNT_ONES) {
        bit_scan(&e->as, OP_POPCNT, 1, d, SCRATCH);
        bit_scan(&e->as, OP_POPCNT, 1, SCRATCH, SCRATCH2);
        alu_rr(&e->as, ALU_ADD, 1, d, SCRATCH);
        return;
    }
    bool tz = kind == IR_TRAILING_ZEROS;
    u32 first = tz ? SCRATCH : SCRATCH2;
    u32 second = tz ? SCRATCH2 : SCRATCH;
    u32 other = 0;
    u32 zero = 0;
    u32 done = 0;
    for (u32 k = 0; k < 2; k++) {
        u32 x = k ? second : first;
        test_rr(&e->as, 1, x, x);
        jump_if(&e->as, k ? &zero : &other, CC_E);
        bit_scan(&e->as, tz ? OP_BSF : OP_BSR, 1, d, x);
        if (!tz) {
            alu_imm(&e->as, ALU_XOR, 0, d, 63);
        }
        if (k) {
            alu_imm(&e->as, ALU_ADD, 0, d, 64);
        }
        jump_later(&e->as, &done);
        if (!k) {
            patch(&e->as, other, here(&e->as));
        }
    }
    patch(&e->as, zero, here(&e->as));
    mov_imm(&e->as, d, 128, 0);
    patch(&e->as, done, here(&e->as));
}

static NOINLINE void
count_bits(Emit *e, u32 i, u8 kind, u32 type, u32 a)
{
    u8 from = operand_info(e, a);
    if (is_wide(from)) {
        count_wide(e, i, kind, type, a);
        return;
    }
    u32 bits = bits_of(from);
    u32 w = width(from);
    u32 x = fetch(e, a, SCRATCH);
    if (kind != IR_TRAILING_ZEROS && is_small(from) && is_signed(from)) {
        extend(&e->as, bits, false, SCRATCH, x);
        x = SCRATCH;
    }
    bool tzcnt = kind == IR_TRAILING_ZEROS && bits >= 32 && (e->features & CPU_BMI1);
    bool lzcnt = kind == IR_LEADING_ZEROS && (e->features & CPU_LZCNT);
    if (tzcnt || lzcnt) {
        release(e, a);
        u32 d = result(e, i, e->info[type]);
        bit_scan(&e->as, tzcnt ? OP_TZCNT : OP_LZCNT, w, d, x);
        if (bits < 32) {
            alu_imm(&e->as, ALU_SUB, 0, d, (int32_t)(32 - bits));
        }
        return;
    }
    switch (kind) {
        case IR_TRAILING_ZEROS:
            if (w) {
                bit_scan(&e->as, OP_BSF, 1, SCRATCH, x);
                mov_imm(&e->as, SCRATCH2, 64, 0);
                cmov(&e->as, CC_E, 1, SCRATCH, SCRATCH2);
            } else {
                mov_rr(&e->as, 0, SCRATCH, x);
                set_bit(&e->as, SCRATCH, bits);
                bit_scan(&e->as, OP_BSF, 1, SCRATCH, SCRATCH);
            }
            break;
        case IR_LEADING_ZEROS:
            if (w) {
                bit_scan(&e->as, OP_BSR, 1, SCRATCH, x);
                mov_imm(&e->as, SCRATCH2, ~0ull, 1);
                cmov(&e->as, CC_E, 1, SCRATCH, SCRATCH2);
                bits = 63;
            } else {
                mov_rr(&e->as, 0, SCRATCH, x);
                alu_rr(&e->as, ALU_ADD, 1, SCRATCH, SCRATCH);
                alu_imm(&e->as, ALU_OR, 1, SCRATCH, 1);
                bit_scan(&e->as, OP_BSR, 1, SCRATCH, SCRATCH);
            }
            unary_r(&e->as, UNARY_NEG, 1, SCRATCH);
            alu_imm(&e->as, ALU_ADD, 1, SCRATCH, (int32_t)bits);
            break;
        case IR_COUNT_ONES: bit_scan(&e->as, OP_POPCNT, w, SCRATCH, x); break;
        default: assert(false && "not a bit count");
    }
    release(e, a);
    mov_rr(&e->as, 1, result(e, i, e->info[type]), SCRATCH);
}

static void
test_overflow(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    u32 w = width(t);
    bool s = is_signed(t);
    bool small = is_small(t);
    bool mul = kind == IR_MUL_OVERFLOWS;
    bool sub = kind == IR_SUB_OVERFLOWS;
    if (mul && !small && !s && w) {
        wide_product(e, a, b);
        flag_result(e, i, CC_O);
        return;
    }
    if (!sub && (a & IR_CONST) && !(b & IR_CONST)) {
        swap(&a, &b);
    }
    u32 op_w = mul && !small && !s ? 1 : w;
    int32_t imm = 0;
    bool is_imm = imm_operand(e, b, op_w, &imm);
    u32 ra = fetch(e, a, SCRATCH);
    u32 rb = is_imm ? 0 : fetch(e, b, SCRATCH2);
    release(e, a);
    release(e, b);

    if (mul) {
        product(e, op_w, SCRATCH, ra, rb, is_imm ? &imm : NULL);
    } else {
        binary(e, sub ? ALU_SUB : ALU_ADD, w, SCRATCH, ra, rb, is_imm ? &imm : NULL);
    }
    u8 cond = s ? CC_O : CC_B;
    if (small) {
        if (s) {
            extend(&e->as, bits_of(t), true, SCRATCH2, SCRATCH);
            alu_rr(&e->as, ALU_CMP, 0, SCRATCH, SCRATCH2);
            cond = CC_NE;
        } else {
            alu_imm(&e->as, ALU_CMP, 0, SCRATCH, bits_of(t) == 8 ? 0xFF : 0xFFFF);
            cond = CC_A;
        }
    } else if (mul && !s) {
        shift_imm(&e->as, SHIFT_SHR, 1, SCRATCH, 32);
        cond = CC_NE;
    }
    flag_result(e, i, cond);
}

static void
move_narrower(Emit *e, u8 tt, u8 from, u32 d, u32 ra)
{
    if (!width(tt) && width(from)) {
        extend(&e->as, 32, false, d, ra);
    } else {
        mov_rr(&e->as, width(tt), d, ra);
    }
}

static void
unsigned_to_float(Emit *e, bool dbl, u32 d, u32 ra)
{
    u32 big = 0;
    u32 done = 0;
    rr(&e->as, 0, OP_XORPS, 0, d, d, false);
    test_rr(&e->as, 1, ra, ra);
    jump_if(&e->as, &big, CC_S);
    int_to_float(&e->as, dbl, 1, d, ra);
    jump_later(&e->as, &done);
    patch(&e->as, big, here(&e->as));
    if (ra == SCRATCH) {
        mov_rr(&e->as, 1, SCRATCH2, ra);
        shift_imm(&e->as, SHIFT_SHR, 1, SCRATCH2, 1);
        alu_imm(&e->as, ALU_AND, 0, SCRATCH, 1);
    } else {
        mov_rr(&e->as, 1, SCRATCH, ra);
        alu_imm(&e->as, ALU_AND, 0, SCRATCH, 1);
        mov_rr(&e->as, 1, SCRATCH2, ra);
        shift_imm(&e->as, SHIFT_SHR, 1, SCRATCH2, 1);
    }
    alu_rr(&e->as, ALU_OR, 1, SCRATCH2, SCRATCH);
    int_to_float(&e->as, dbl, 1, d, SCRATCH2);
    float_op(&e->as, OP_ADDS, dbl, d, d);
    patch(&e->as, done, here(&e->as));
}

static void
negate_if(Emit *e, u32 lo, u32 hi, u32 mask)
{
    alu_rr(&e->as, ALU_XOR, 1, lo, mask);
    alu_rr(&e->as, ALU_XOR, 1, hi, mask);
    alu_rr(&e->as, ALU_SUB, 1, lo, mask);
    alu_rr(&e->as, ALU_SBB, 1, hi, mask);
}

static NOINLINE void
convert_float(Emit *e, u32 i, u8 tt, u8 from, u32 a)
{
    bool dbl = bits_of(tt) == 64;
    if (is_float(from)) {
        u32 ra = fetch(e, a, XMM14);
        release(e, a);
        u32 d = result(e, i, tt);
        if (bits_of(from) == bits_of(tt)) {
            move_reg(&e->as, d, ra, true);
        } else if (e->features & CPU_AVX) {
            change_precision3(&e->as, dbl, d, ra);
        } else {
            change_precision(&e->as, dbl, d, ra);
        }
        return;
    }
    u32 ra = fetch(e, a, SCRATCH);
    release(e, a);
    u32 d = result(e, i, tt);
    if (is_signed(from) || bits_of(from) < 64) {
        rr(&e->as, 0, OP_XORPS, 0, d, d, false);
        int_to_float(&e->as, dbl, is_signed(from) ? width(from) : 1, d, ra);
        return;
    }
    unsigned_to_float(e, dbl, d, ra);
}

static NOINLINE void
float_from_wide(Emit *e, u32 i, u8 tt, u8 from, u32 a)
{
    bool s = is_signed(from);
    bool dbl = bits_of(tt) == 64;
    u32 scale = take_reg(e, false);
    u32 sign = s ? take_reg(e, false) : NO_REG;
    fetch_wide(e, a, SCRATCH, SCRATCH2);
    u32 d = result(e, i, tt);
    if (s) {
        mov_rr(&e->as, 1, sign, SCRATCH2);
        shift_imm(&e->as, SHIFT_SAR, 1, sign, 63);
        negate_if(e, SCRATCH, SCRATCH2, sign);
    }
    u32 big = 0;
    u32 done = 0;
    test_rr(&e->as, 1, SCRATCH2, SCRATCH2);
    jump_if(&e->as, &big, CC_NE);
    unsigned_to_float(e, dbl, d, SCRATCH);
    jump_later(&e->as, &done);
    patch(&e->as, big, here(&e->as));
    push_reg(&e->as, RCX);
    bit_scan(&e->as, OP_BSR, 1, RCX, SCRATCH2);
    alu_imm(&e->as, ALU_XOR, 0, RCX, 63);
    rr(&e->as, 0, OP_SHLD_CL, 1, SCRATCH, SCRATCH2, false);
    shift_cl(&e->as, SHIFT_SHL, 1, SCRATCH);
    mov_imm(&e->as, scale, dbl ? 1087 : 191, 0);
    alu_rr(&e->as, ALU_SUB, 1, scale, RCX);
    pop_reg(&e->as, RCX);
    shift_imm(&e->as, SHIFT_SHL, 1, scale, dbl ? 52 : 23);
    unary_r(&e->as, UNARY_NEG, 1, SCRATCH);
    alu_rr(&e->as, ALU_SBB, 1, SCRATCH, SCRATCH);
    unary_r(&e->as, UNARY_NEG, 1, SCRATCH);
    alu_rr(&e->as, ALU_OR, 1, SCRATCH2, SCRATCH);
    unsigned_to_float(e, dbl, d, SCRATCH2);
    move_to_xmm(&e->as, dbl, XMM15, scale);
    float_op(&e->as, OP_MULS, dbl, d, XMM15);
    patch(&e->as, done, here(&e->as));
    if (s) {
        u32 kept = 0;
        test_rr(&e->as, 1, sign, sign);
        jump_if(&e->as, &kept, CC_E);
        load_immediate(&e->as, XMM15, dbl ? 1ull << 63 : 1ull << 31, tt);
        rr(&e->as, 0, OP_XORPS, 0, d, XMM15, false);
        patch(&e->as, kept, here(&e->as));
        e->free_int |= 1u << sign;
    }
    e->free_int |= 1u << scale;
}

static void
convert(Emit *e, u32 i, u32 to, u32 a)
{
    u8 tt = e->info[to];
    u8 from = operand_info(e, a);
    if (is_wide(from)) {
        float_from_wide(e, i, tt, from, a);
        return;
    }
    if (is_float(from) || is_float(tt)) {
        convert_float(e, i, tt, from, a);
        return;
    }
    u32 ra = fetch(e, a, SCRATCH);
    release(e, a);
    u32 d = result(e, i, tt);
    if (width(tt) && !width(from)) {
        extend(&e->as, 32, is_signed(from), d, ra);
    } else {
        move_narrower(e, tt, from, d, ra);
    }
}

static void
compare_value(Emit *e, u32 reg, u64 v, u32 w)
{
    int64_t sv = w ? (int64_t)v : (int32_t)(u32)v;
    if (fits32(sv)) {
        alu_imm(&e->as, ALU_CMP, w, reg, (int32_t)sv);
        return;
    }
    mov_imm(&e->as, RAX, v, 1);
    alu_rr(&e->as, ALU_CMP, 1, reg, RAX);
}

static void
subtract_value(Emit *e, u32 d, u32 n, u64 v, u32 w)
{
    mov_rr(&e->as, w, d, n);
    int64_t sv = w ? (int64_t)v : (int32_t)(u32)v;
    if (fits32(sv)) {
        alu_imm(&e->as, ALU_SUB, w, d, (int32_t)sv);
        return;
    }
    mov_imm(&e->as, RAX, v, 1);
    alu_rr(&e->as, ALU_SUB, 1, d, RAX);
}

static void
branch_to(Emit *e, u8 cond, u32 target, u8 trap)
{
    e->as.at = put_jump(e->as.at, cond);
    if (target == NO_VALUE) {
        add_fixup(&e->as, &e->traps[trap]);
    } else {
        e->branches = grow(
            e->branches,
            &e->branches_cap,
            e->nbranches + 1,
            sizeof *e->branches
        );
        e->branches[e->nbranches++] = (Branch){ here(&e->as), target };
    }
    e->as.at += 4;
}

static void
test_range(Emit *e, u32 r, u8 t, Range range, u8 trap)
{
    u32 w = width(t);
    if (range.lo == range.hi) {
        compare_value(e, r, range.lo, w);
        branch_to(e, CC_E, range.target, trap);
        return;
    }
    subtract_value(e, SCRATCH2, r, range.lo, w);
    compare_value(e, SCRATCH2, range.hi - range.lo, w);
    branch_to(e, CC_BE, range.target, trap);
}

static void
search(Emit *e, u32 r, u8 t, const Range *ranges, u32 n, u32 fallback, u8 trap)
{
    if (n <= 3) {
        for (u32 k = 0; k < n; k++) {
            test_range(e, r, t, ranges[k], trap);
        }
        branch_to(e, JUMP, fallback, trap);
        return;
    }
    u32 mid = n / 2;
    compare_value(e, r, ranges[mid].lo, width(t));
    u32 left = 0;
    jump_if(&e->as, &left, is_signed(t) ? CC_L : CC_B);
    search(e, r, t, ranges + mid, n - mid, fallback, trap);
    patch(&e->as, left, here(&e->as));
    search(e, r, t, ranges, mid, fallback, trap);
}

static void
check_member(Emit *e, u32 d, u8 t, const u32 *runs)
{
    u32 n = runs[0] / 4;
    e->ranges = grow(e->ranges, &e->ranges_cap, n + 1, sizeof *e->ranges);
    for (u32 k = 0; k < n; k++) {
        const u32 *v = runs + 1 + 4 * k;
        e->ranges[k] = (Range){ v[0] | (u64)v[1] << 32, v[2] | (u64)v[3] << 32, 0 };
    }
    u32 first = e->nbranches;
    search(e, d, t, e->ranges, n, NO_VALUE, TRAP_RANGE);
    for (u32 k = first; k < e->nbranches; k++) {
        patch_one(&e->as, e->branches[k].at, here(&e->as));
    }
    e->nbranches = first;
}

static u64
power_bits(u8 t, int32_t k)
{
    return bits_of(t) == 64 ? (u64)(1023 + k) << 52 : (u64)(127 + k) << 23;
}

static void
float_to_unsigned(Emit *e, u8 from, u32 d, u32 ra)
{
    bool dbl = bits_of(from) == 64;
    u32 big = 0;
    u32 done = 0;
    load_immediate(&e->as, XMM15, power_bits(from, 63), from);
    float_compare(&e->as, dbl, ra, XMM15);
    jump_if(&e->as, &big, CC_AE);
    float_to_int(&e->as, dbl, 1, d, ra);
    jump_later(&e->as, &done);
    patch(&e->as, big, here(&e->as));
    float_op(&e->as, OP_SUBS, dbl, ra, XMM15);
    float_to_int(&e->as, dbl, 1, d, ra);
    mov_imm(&e->as, SCRATCH, 1ull << 63, 1);
    alu_rr(&e->as, ALU_XOR, 1, d, SCRATCH);
    patch(&e->as, done, here(&e->as));
}

static void
float_bound(Emit *e, u8 t, double value)
{
    u64 bits = 0;
    if (bits_of(t) == 64) {
        memcpy(&bits, &value, sizeof bits);
    } else {
        float f = (float)value;
        u32 single;
        memcpy(&single, &f, sizeof single);
        bits = single;
    }
    load_immediate(&e->as, XMM15, bits, t);
}

static void
check_float_range(Emit *e, u32 ra, u8 from, u32 to_bits, bool to_signed)
{
    bool dbl = bits_of(from) == 64;
    u32 mantissa = dbl ? 53 : 24;
    load_immediate(&e->as, XMM15, power_bits(from, (int32_t)(to_signed ? to_bits - 1 : to_bits)), from);
    float_compare(&e->as, dbl, XMM15, ra);
    trap_if(e, CC_BE, TRAP_RANGE);
    if (!to_signed) {
        float_bound(e, from, -1.0);
        float_compare(&e->as, dbl, ra, XMM15);
        trap_if(e, CC_BE, TRAP_RANGE);
    } else if (to_bits - 1 < mantissa) {
        float_bound(e, from, -(double)(1ull << (to_bits - 1)) - 1.0);
        float_compare(&e->as, dbl, ra, XMM15);
        trap_if(e, CC_BE, TRAP_RANGE);
    } else {
        u64 sign = dbl ? 1ull << 63 : 1ull << 31;
        load_immediate(&e->as, XMM15, sign | power_bits(from, (int32_t)to_bits - 1), from);
        float_compare(&e->as, dbl, ra, XMM15);
        trap_if(e, CC_B, TRAP_RANGE);
    }
}

static NOINLINE void
narrow_float(Emit *e, u32 i, u8 tt, u8 from, u32 a)
{
    bool dbl = bits_of(from) == 64;
    u32 to_bits = bits_of(tt);
    bool to_signed = is_signed(tt);
    u32 ra = fetch(e, a, XMM14);
    release(e, a);
    check_float_range(e, ra, from, to_bits, to_signed);
    u32 d = result(e, i, tt);
    if (to_signed || to_bits < 64) {
        float_to_int(&e->as, dbl, to_bits == 64 || (!to_signed && to_bits == 32), d, ra);
        return;
    }
    load_immediate(&e->as, XMM15, power_bits(from, 63), from);
    u32 big = 0;
    u32 done = 0;
    float_compare(&e->as, dbl, ra, XMM15);
    jump_if(&e->as, &big, CC_AE);
    float_to_int(&e->as, dbl, 1, d, ra);
    jump_later(&e->as, &done);
    patch(&e->as, big, here(&e->as));
    if (e->features & CPU_AVX) {
        float_op3(&e->as, OP_SUBS, dbl, XMM14, ra, XMM15);
    } else {
        move_reg(&e->as, XMM14, ra, true);
        float_op(&e->as, OP_SUBS, dbl, XMM14, XMM15);
    }
    float_to_int(&e->as, dbl, 1, d, XMM14);
    mov_imm(&e->as, SCRATCH, 1ull << 63, 1);
    alu_rr(&e->as, ALU_XOR, 1, d, SCRATCH);
    patch(&e->as, done, here(&e->as));
}

static NOINLINE u8
narrow_wide(Emit *e, u32 a, u8 from, bool to_signed)
{
    fetch_wide(e, a, SCRATCH, SCRATCH2);
    if (is_signed(from) && to_signed) {
        u32 t = take_reg(e, false);
        mov_rr(&e->as, 1, t, SCRATCH);
        shift_imm(&e->as, SHIFT_SAR, 1, t, 63);
        alu_rr(&e->as, ALU_CMP, 1, t, SCRATCH2);
        trap_if(e, CC_NE, TRAP_RANGE);
        e->free_int |= 1u << t;
        return e->info[TYPE_ID_I64];
    }
    test_rr(&e->as, 1, SCRATCH2, SCRATCH2);
    trap_if(e, CC_NE, TRAP_RANGE);
    return e->info[TYPE_ID_U64];
}

static void
narrow(Emit *e, u32 i, u32 to, u32 a)
{
    u8 tt = e->info[to];
    u8 from = operand_info(e, a);
    if (is_float(from)) {
        narrow_float(e, i, tt, from, a);
        return;
    }
    u32 to_bits = bits_of(tt);
    bool to_signed = is_signed(tt);
    u32 ra = SCRATCH;
    if (is_wide(from)) {
        from = narrow_wide(e, a, from, to_signed);
    } else {
        ra = fetch(e, a, SCRATCH);
        release(e, a);
    }
    u32 w = width(from);
    u32 from_bits = bits_of(from);
    if (is_signed(from)) {
        if (to_signed && to_bits >= from_bits) {
        } else if (to_bits >= from_bits) {
            test_rr(&e->as, w, ra, ra);
            trap_if(e, CC_S, TRAP_RANGE);
        } else {
            if (w && to_signed) {
                sign_extend_wide(&e->as, to_bits, SCRATCH2, ra);
            } else {
                extend(&e->as, to_bits, to_signed, SCRATCH2, ra);
            }
            alu_rr(&e->as, ALU_CMP, w, ra, SCRATCH2);
            trap_if(e, CC_NE, TRAP_RANGE);
        }
    } else if (to_bits - to_signed < from_bits) {
        mov_rr(&e->as, w, SCRATCH2, ra);
        shift_imm(&e->as, SHIFT_SHR, w, SCRATCH2, to_bits - to_signed);
        trap_if(e, CC_NE, TRAP_RANGE);
    }
    u32 d = result(e, i, tt);
    if (width(tt) && !w) {
        extend(&e->as, 32, is_signed(from) && to_signed, d, ra);
    } else {
        move_narrower(e, tt, from, d, ra);
    }
    if (e->c->types.kinds[to] == TYPE_ENUM) {
        check_member(
            e,
            d,
            tt,
            e->ir->extra + e->fn->first_extra + e->ir->bs[e->fn->first + i]
        );
    }
}

static void
truncate_to(Emit *e, u32 i, u32 to, u32 a)
{
    u8 tt = e->info[to];
    u8 from = operand_info(e, a);
    if (is_float(tt) || is_float(from)) {
        refuse(e, NO_FLOATS);
        return;
    }
    u32 ra = SCRATCH;
    if (is_wide(from)) {
        fetch_wide(e, a, SCRATCH, SCRATCH2);
        from = e->info[TYPE_ID_U64];
    } else {
        ra = fetch(e, a, SCRATCH);
        release(e, a);
    }
    u32 d = result(e, i, tt);
    if (is_small(tt)) {
        extend(&e->as, bits_of(tt), is_signed(tt), d, ra);
    } else {
        move_narrower(e, tt, from, d, ra);
    }
}

static bool
consumed_next(const Emit *e, u32 v)
{
    if (v + 1 >= e->fn->count) {
        return false;
    }
    u8 kind = e->ir->kinds[e->fn->first + v + 1];
    return kind == IR_STORE || kind == IR_RET || kind == IR_CALL || kind == IR_CALL_C;
}

static bool
can_take_over(const Emit *e, u32 i, u32 a)
{
    return !(a & IR_CONST) && e->regs[a] != NO_REG && !consumed_next(e, i);
}

static u8
half_target(const Emit *e, u32 i, u32 half)
{
    u32 at = i + 2;
    if (at + half >= e->fn->count) {
        return NO_REG;
    }
    u32 g = e->fn->first + at;
    u32 s = g + half;
    if (e->ir->kinds[g] != IR_STORE || e->ir->kinds[s] != IR_STORE || e->ir->bs[s] != i + half) {
        return NO_REG;
    }
    u8 h = e->slot_regs[e->ir->as[s]];
    return h != NO_REG && !aliased(e, h) ? h : NO_REG;
}

static u32
half_result(Emit *e, u32 i, u32 half, u8 info)
{
    u8 h = half_target(e, i, half);
    if (h == NO_REG) {
        return alloc(e, i + half, info);
    }
    add_alias(e, i + half, h, info);
    return h & 31u;
}

static void
move_half(Emit *e, u32 i, u32 half, u8 info, u32 x)
{
    u8 h = half_target(e, i, half);
    if (h == NO_REG && !(x & IR_CONST) && e->regs[x] != NO_REG) {
        take_over(e, x, i + half, info);
        return;
    }
    u32 r = fetch(e, x, SCRATCH);
    release(e, x);
    mov_rr(&e->as, 1, half_result(e, i, half, info), r);
}

static NOINLINE void
bitcast_to(Emit *e, u32 i, u32 to, u32 a)
{
    u8 tt = e->info[to];
    u8 from = operand_info(e, a);
    if (is_float(from) != is_float(tt)) {
        bool wide = bits_of(tt) == 64;
        u32 ra = fetch(e, a, is_float(from) ? XMM14 : SCRATCH);
        release(e, a);
        u32 d = result(e, i, tt);
        if (is_float(tt)) {
            move_to_xmm(&e->as, wide, d, ra);
        } else {
            move_from_xmm(&e->as, wide, d, ra);
        }
        return;
    }
    if (is_float(from) && !(bits_of(tt) == 64 && can_take_over(e, i, a))) {
        u32 ra = fetch(e, a, XMM14);
        release(e, a);
        move_reg(&e->as, result(e, i, tt), ra, true);
        return;
    }
    if (bits_of(tt) == 64 && can_take_over(e, i, a)) {
        take_over(e, a, i, tt);
        return;
    }
    truncate_to(e, i, to, a);
}

static void
keep_or_copy(Emit *e, u32 i, u32 type, u32 a, u32 ra)
{
    if (can_take_over(e, i, a)) {
        take_over(e, a, i, e->info[type]);
        return;
    }
    release(e, a);
    mov_rr(&e->as, 1, result(e, i, e->info[type]), ra);
}

static NOINLINE void
check_align(Emit *e, u32 i, u32 type, u32 a, u32 align)
{
    u32 ra = fetch(e, a, SCRATCH);
    test_imm(&e->as, 1, ra, (int32_t)(align - 1));
    trap_if(e, CC_NE, TRAP_ALIGN);
    keep_or_copy(e, i, type, a, ra);
}

static NOINLINE void
check_nil(Emit *e, u32 i, u32 type, u32 a)
{
    u32 ra = fetch(e, a, SCRATCH);
    trap_if_zero(e, ra, 1, TRAP_NIL);
    keep_or_copy(e, i, type, a, ra);
}

static NOINLINE void
check_assert(Emit *e, u32 a)
{
    u32 ra = fetch(e, a, SCRATCH);
    trap_if_zero(e, ra, 0, TRAP_ASSERT);
    release(e, a);
}

static NOINLINE void
offset_address(Emit *e, u32 i, u8 info, u32 a, u64 offset)
{
    if (offset == 0 && can_take_over(e, i, a)) {
        take_over(e, a, i, info);
        return;
    }
    u32 ra = fetch(e, a, SCRATCH);
    bool far = !fits32((int64_t)offset);
    if (far) {
        mov_imm(&e->as, SCRATCH2, offset, 1);
    }
    release(e, a);
    u32 d = result(e, i, info);
    if (far) {
        lea_index(&e->as, 1, d, ra, SCRATCH2, 0);
    } else if (offset == 0) {
        mov_rr(&e->as, 1, d, ra);
    } else {
        lea(&e->as, d, ra, (int32_t)offset);
    }
}

static u32
fetch_index(Emit *e, u32 x, u32 scratch)
{
    u8 t = operand_info(e, x);
    u32 r = fetch(e, x, scratch);
    if (bits_of(t) < 64 && is_signed(t)) {
        sign_extend_wide(&e->as, 32, scratch, r);
        r = scratch;
    }
    return r;
}

static void
check_bound(Emit *e, u32 r, u64 len, u8 cond)
{
    if (fits32((int64_t)len)) {
        alu_imm(&e->as, ALU_CMP, 1, r, (int32_t)len);
    } else {
        mov_imm(&e->as, SCRATCH, len, 1);
        alu_rr(&e->as, ALU_CMP, 1, r, SCRATCH);
    }
    trap_if(e, cond, TRAP_BOUNDS);
}

static u32
scale_of(u64 size)
{
    return size != 0 && size <= 8 && !(size & (size - 1)) ? (u32)__builtin_ctzll(size) : NO_REG;
}

static u32
scale_index(Emit *e, u32 r, u64 size)
{
    if (scale_of(size) != NO_REG) {
        return r;
    }
    if (fits32((int64_t)size)) {
        imul_imm(&e->as, 1, SCRATCH2, r, (int32_t)size);
    } else {
        mov_rr(&e->as, 1, SCRATCH2, r);
        mov_imm(&e->as, SCRATCH, size, 1);
        imul_rr(&e->as, 1, SCRATCH2, SCRATCH);
    }
    return SCRATCH2;
}

static void
scaled_address(Emit *e, u32 d, u32 p, u32 r, u64 size)
{
    u32 scale = scale_of(size);
    if (size == 0) {
        mov_rr(&e->as, 1, d, p);
    } else {
        lea_index(&e->as, 1, d, p, r, scale == NO_REG ? 0 : scale);
    }
}

static NOINLINE void
index_address(Emit *e, u32 i, u32 type, u32 a, u32 b)
{
    const Types *t = &e->c->types;
    u64 size = check_type_size(e->c, t->arg0[type]);
    if (b & IR_CONST) {
        offset_address(e, i, e->info[type], a, constant_bits(e, b) * size);
        return;
    }

    u32 base = e->ir->types[e->fn->first + a];
    u32 r = fetch_index(e, b, SCRATCH2);
    if (t->kinds[base] == TYPE_POINTER) {
        check_bound(e, r, t->arg1[t->arg0[base]], CC_AE);
    }
    r = scale_index(e, r, size);
    u32 p = fetch(e, a, SCRATCH);
    release(e, a);
    release(e, b);
    u32 d = result(e, i, e->info[type]);
    scaled_address(e, d, p, r, size);
}

static NOINLINE void
index_len(Emit *e, u32 i, u32 type, u32 a, u32 b)
{
    const u32 *x = e->ir->extra + e->fn->first_extra + b;
    u32 len = x[0];
    u32 at = x[1];
    u64 size = check_type_size(e->c, e->c->types.arg0[type]);
    if (at & IR_CONST) {
        u64 k = constant_bits(e, at);
        u32 n = fetch(e, len, SCRATCH2);
        check_bound(e, n, k, CC_BE);
        release(e, len);
        offset_address(e, i, e->info[type], a, k * size);
        return;
    }

    u32 r = fetch_index(e, at, SCRATCH2);
    if (len & IR_CONST) {
        check_bound(e, r, constant_bits(e, len), CC_AE);
    } else {
        u32 n = fetch(e, len, SCRATCH);
        alu_rr(&e->as, ALU_CMP, 1, r, n);
        trap_if(e, CC_AE, TRAP_BOUNDS);
        release(e, len);
    }
    r = scale_index(e, r, size);
    u32 p = fetch(e, a, SCRATCH);
    release(e, a);
    release(e, at);
    u32 d = result(e, i, e->info[type]);
    scaled_address(e, d, p, r, size);
}

static void
check_order(Emit *e, u32 x, u32 y)
{
    if ((x & IR_CONST) && ((y & IR_CONST) || constant_bits(e, x) == 0)) {
        return;
    }
    if (x & IR_CONST) {
        check_bound(e, fetch_index(e, y, SCRATCH2), constant_bits(e, x), CC_B);
        return;
    }
    u32 r = fetch_index(e, x, SCRATCH2);
    if (y & IR_CONST) {
        check_bound(e, r, constant_bits(e, y), CC_A);
        return;
    }
    alu_rr(&e->as, ALU_CMP, 1, r, fetch_index(e, y, SCRATCH));
    trap_if(e, CC_A, TRAP_BOUNDS);
}

static void
add_offset(Emit *e, u32 d, u32 p, u64 offset)
{
    if (!fits32((int64_t)offset)) {
        mov_imm(&e->as, SCRATCH2, offset, 1);
        lea_index(&e->as, 1, d, p, SCRATCH2, 0);
    } else if (offset == 0) {
        mov_rr(&e->as, 1, d, p);
    } else {
        lea(&e->as, d, p, (int32_t)offset);
    }
}

static void
subtract_from(Emit *e, u32 d, u32 r, u64 k)
{
    mov_rr(&e->as, 1, d, r);
    if (fits32((int64_t)k)) {
        alu_imm(&e->as, ALU_SUB, 1, d, (int32_t)k);
        return;
    }
    mov_imm(&e->as, SCRATCH, k, 1);
    alu_rr(&e->as, ALU_SUB, 1, d, SCRATCH);
}

static NOINLINE void
slice(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    const u32 *x = e->ir->extra + e->fn->first_extra + b;
    u32 len = x[0];
    u32 lo = x[1];
    u32 hi = kind == IR_SLICE ? x[2] : len;
    u64 size = check_type_size(e->c, e->c->types.arg0[type]);
    u8 t = e->info[type];
    u8 n = e->info[TYPE_ID_I64];
    if (kind == IR_SLICE) {
        check_order(e, hi, len);
        release(e, len);
    }
    check_order(e, lo, hi);

    if (lo & IR_CONST) {
        u64 k = constant_bits(e, lo);
        if (hi & IR_CONST) {
            mov_imm(&e->as, half_result(e, i, 1, n), constant_bits(e, hi) - k, 1);
        } else if (k == 0) {
            move_half(e, i, 1, n, hi);
        } else {
            u32 r = fetch_index(e, hi, SCRATCH2);
            release(e, hi);
            subtract_from(e, half_result(e, i, 1, n), r, k);
        }
        if (k == 0) {
            move_half(e, i, 0, t, a);
        } else {
            u32 p = fetch(e, a, SCRATCH);
            release(e, a);
            add_offset(e, half_result(e, i, 0, t), p, k * size);
        }
        return;
    }

    u32 d0 = half_result(e, i, 0, t);
    u32 d1 = half_result(e, i, 1, n);
    u32 r = fetch_index(e, lo, SCRATCH2);
    if (hi & IR_CONST) {
        mov_imm(&e->as, d1, constant_bits(e, hi), 1);
    } else {
        mov_rr(&e->as, 1, d1, fetch_index(e, hi, SCRATCH));
    }
    alu_rr(&e->as, ALU_SUB, 1, d1, r);
    r = scale_index(e, r, size);
    u32 p = fetch(e, a, SCRATCH);
    scaled_address(e, d0, p, r, size);
    release(e, a);
    release(e, lo);
    release(e, hi);
}

static void
zero_bytes(Emit *e, u32 p, u64 size, u32 zero)
{
    int32_t k = 0;
    for (; size >= 16; size -= 16, k += 16) {
        store_vector(&e->as, XMM15, p, k);
    }
    if (size & 8) {
        rm(&e->as, PREFIX_DOUBLE, OP_MOVSD_STORE, 0, XMM15, p, k, false);
        k += 8;
    }
    if (size & 4) {
        rm(&e->as, PREFIX_SINGLE, OP_MOVSD_STORE, 0, XMM15, p, k, false);
        k += 4;
    }
    if (size & 3) {
        alu_rr(&e->as, ALU_XOR, 0, zero, zero);
    }
    if (size & 2) {
        rm(&e->as, PREFIX_16, OP_MOV_RM_R, 0, zero, p, k, false);
        k += 2;
    }
    if (size & 1) {
        rm(&e->as, 0, OP_MOV_RM_R8, 0, zero, p, k, byte_reg(zero));
    }
}

static NOINLINE void
zero_memory(Emit *e, u32 type, u32 a)
{
    u64 size = check_type_size(e->c, type);
    u32 p = fetch(e, a, SCRATCH);
    release(e, a);
    rr(&e->as, 0, OP_XORPS, 0, XMM15, XMM15, false);
    if (size <= UNROLLED_BYTES) {
        zero_bytes(e, p, size, SCRATCH2);
        return;
    }
    mov_rr(&e->as, 1, SCRATCH2, p);
    mov_imm(&e->as, SCRATCH, size / 32, size / 32 > 0xFFFFFFFFu);
    u32 loop = here(&e->as);
    store_vector(&e->as, XMM15, SCRATCH2, 0);
    store_vector(&e->as, XMM15, SCRATCH2, 16);
    alu_imm(&e->as, ALU_ADD, 1, SCRATCH2, 32);
    rr(&e->as, 0, OP_GROUP5, 1, 1, SCRATCH, false);
    jump_back_if(&e->as, loop, CC_NE);
    zero_bytes(e, SCRATCH2, size % 32, SCRATCH);
}

static void
copy_bytes(Emit *e, u32 d, u32 s, u64 size, u32 temp)
{
    int32_t k = 0;
    for (; size >= 16; size -= 16, k += 16) {
        load_vector(&e->as, XMM15, s, k);
        store_vector(&e->as, XMM15, d, k);
    }
    if (size & 8) {
        rm(&e->as, PREFIX_DOUBLE, OP_MOVSD_LOAD, 0, XMM15, s, k, false);
        rm(&e->as, PREFIX_DOUBLE, OP_MOVSD_STORE, 0, XMM15, d, k, false);
        k += 8;
    }
    if (size & 4) {
        rm(&e->as, PREFIX_SINGLE, OP_MOVSD_LOAD, 0, XMM15, s, k, false);
        rm(&e->as, PREFIX_SINGLE, OP_MOVSD_STORE, 0, XMM15, d, k, false);
        k += 4;
    }
    if (size & 2) {
        rm(&e->as, 0, OP_MOVZX16, 0, temp, s, k, false);
        rm(&e->as, PREFIX_16, OP_MOV_RM_R, 0, temp, d, k, false);
        k += 2;
    }
    if (size & 1) {
        rm(&e->as, 0, OP_MOVZX8, 0, temp, s, k, false);
        rm(&e->as, 0, OP_MOV_RM_R8, 0, temp, d, k, byte_reg(temp));
    }
}

static NOINLINE void
copy_between(Emit *e, u32 d, u32 s, u64 size)
{
    assert(d != SCRATCH2 && s != SCRATCH);
    if (size <= UNROLLED_BYTES) {
        u32 temp = d != SCRATCH ? SCRATCH : s != SCRATCH2 ? SCRATCH2 : RAX;
        bool borrowed = temp == RAX && (size & 3);
        if (borrowed) {
            e->wide_record = true;
            push_reg(&e->as, RAX);
        }
        copy_bytes(e, d, s, size, temp);
        if (borrowed) {
            pop_reg(&e->as, RAX);
        }
        return;
    }
    e->wide_record = true;
    mov_rr(&e->as, 1, SCRATCH, d);
    mov_rr(&e->as, 1, SCRATCH2, s);
    push_reg(&e->as, RAX);
    mov_imm(&e->as, RAX, size / 32, size / 32 > 0xFFFFFFFFu);
    u32 loop = here(&e->as);
    load_vector(&e->as, XMM15, SCRATCH2, 0);
    store_vector(&e->as, XMM15, SCRATCH, 0);
    load_vector(&e->as, XMM15, SCRATCH2, 16);
    store_vector(&e->as, XMM15, SCRATCH, 16);
    alu_imm(&e->as, ALU_ADD, 1, SCRATCH2, 32);
    alu_imm(&e->as, ALU_ADD, 1, SCRATCH, 32);
    rr(&e->as, 0, OP_GROUP5, 1, 1, RAX, false);
    jump_back_if(&e->as, loop, CC_NE);
    copy_bytes(e, SCRATCH, SCRATCH2, size % 32, RAX);
    pop_reg(&e->as, RAX);
}

static NOINLINE void
copy_memory(Emit *e, u32 type, u32 a, u32 b)
{
    u64 size = check_type_size(e->c, type);
    u32 d = fetch(e, a, SCRATCH);
    u32 s = fetch(e, b, SCRATCH2);
    release(e, a);
    release(e, b);
    copy_between(e, d, s, size);
}

static void
move_into(Emit *e, u32 d, u32 x, bool fl)
{
    u8 t = operand_info(e, x);
    if (x & IR_CONST) {
        load_immediate(&e->as, d, constant_bits(e, x), t);
        return;
    }
    if (e->regs[x] != NO_REG) {
        move_reg(&e->as, d, e->regs[x] & 31u, fl);
    } else {
        load_spill(&e->as, d, e->spills[x], fl);
    }
    release(e, x);
}

static bool
in_register(const Emit *e, u32 x, u32 r)
{
    if (x & IR_CONST) {
        return false;
    }
    u8 h = e->regs[x];
    return h != NO_REG && (h >= ALIAS ? h - ALIAS : h) == r;
}

static void
move_pair(Emit *e, u32 d0, u32 d1, u32 a, u32 b)
{
    if (in_register(e, a, d1) && in_register(e, b, d0)) {
        mov_rr(&e->as, 1, SCRATCH, d0);
        mov_rr(&e->as, 1, d0, d1);
        mov_rr(&e->as, 1, d1, SCRATCH);
        release(e, a);
        release(e, b);
    } else if (in_register(e, b, d0)) {
        move_into(e, d1, b, false);
        move_into(e, d0, a, false);
    } else {
        move_into(e, d0, a, false);
        move_into(e, d1, b, false);
    }
}

static NOINLINE void
move_halves(Emit *e, u32 type, u32 d0, u32 d1, u32 a, u32 b)
{
    if (!is_float(e->info[type])) {
        move_pair(e, d0, d1, a, b);
        return;
    }
    move_into(e, d0, a, true);
    move_into(e, d1, b, false);
}

static void
load_value(Emit *e, u8 t, u32 d, u32 p, int32_t offset)
{
    if (is_float(t)) {
        rm(&e->as, precision(bits_of(t) == 64), OP_MOVSD_LOAD, 0, d, p, offset, false);
        return;
    }
    bool s = is_signed(t);
    switch (bits_of(t)) {
        case 8:
            rm(&e->as, 0, s ? OP_MOVSX8 : OP_MOVZX8, 0, d, p, offset, false);
            break;
        case 16:
            rm(&e->as, 0, s ? OP_MOVSX16 : OP_MOVZX16, 0, d, p, offset, false);
            break;
        case 32: rm(&e->as, 0, OP_MOV_R_RM, 0, d, p, offset, false); break;
        default: rm(&e->as, 0, OP_MOV_R_RM, 1, d, p, offset, false); break;
    }
}

static void
store_value(Emit *e, u8 t, u32 r, u32 p, int32_t offset)
{
    if (is_float(t)) {
        rm(&e->as, precision(bits_of(t) == 64), OP_MOVSD_STORE, 0, r, p, offset, false);
        return;
    }
    switch (bits_of(t)) {
        case 8: rm(&e->as, 0, OP_MOV_RM_R8, 0, r, p, offset, byte_reg(r)); break;
        case 16: rm(&e->as, PREFIX_16, OP_MOV_RM_R, 0, r, p, offset, false); break;
        case 32: rm(&e->as, 0, OP_MOV_RM_R, 0, r, p, offset, false); break;
        default: rm(&e->as, 0, OP_MOV_RM_R, 1, r, p, offset, false); break;
    }
}

static NOINLINE void
store_flagged(Emit *e, u32 type, u32 a, u32 b)
{
    const u32 *x = e->ir->extra + e->fn->first_extra + b;
    u8 t = e->info[type];
    int32_t size = (int32_t)check_type_size(e->c, e->c->types.arg0[type]);
    u32 p = fetch(e, a, SCRATCH);
    u32 r = fetch(e, x[0], is_float(t) ? XMM15 : SCRATCH2);
    store_value(e, t, r, p, 0);
    release(e, x[0]);
    u32 f = fetch(e, x[1], SCRATCH2);
    rm(&e->as, 0, OP_MOV_RM_R8, 0, f, p, size, byte_reg(f));
    release(e, x[1]);
    release(e, a);
}

static void
store_word(Emit *e, u32 p, int32_t offset, u32 x)
{
    int32_t imm = 0;
    if (imm_operand(e, x, 1, &imm)) {
        rm_imm(&e->as, 0, OP_MOV_RM_IMM, 1, 0, p, offset, (u32)imm, 4);
        return;
    }
    u32 r = fetch(e, x, SCRATCH2);
    rm(&e->as, 0, OP_MOV_RM_R, 1, r, p, offset, false);
    release(e, x);
}

static NOINLINE void
store_pair(Emit *e, u32 a, u32 b)
{
    const u32 *x = e->ir->extra + e->fn->first_extra + b;
    u32 p = fetch(e, a, SCRATCH);
    store_word(e, p, 0, x[0]);
    store_word(e, p, 8, x[1]);
    release(e, a);
}

enum
{
    CLASS_WORDS = 3,
    CLASS_MEMORY = 16,
};

enum
{
    ARG_INT,
    ARG_FLOAT,
    ARG_PAIR,
    ARG_STRUCT,
    ARG_HALVES,
    ARG_WIDE,
    ARG_REFUSED,
    ARG_BITS = 3,
    STACK_ARG = 0x80000000u,
};

static void
mark_words(const Emit *e, u32 type, u64 offset, u32 *ints)
{
    const Types *t = &e->c->types;
    u8 kind = t->kinds[type];
    u64 size = check_type_size(e->c, type);
    if (size == 0 || kind == TYPE_FLOAT) {
        return;
    }
    if (kind == TYPE_ARRAY) {
        u32 elem = t->arg0[type];
        u64 step = check_type_size(e->c, elem);
        for (u64 k = 0; k < size / step; k++) {
            mark_words(e, elem, offset + k * step, ints);
        }
        return;
    }
    if (kind == TYPE_STRUCT) {
        u32 decl = t->arg0[type];
        u32 first = e->c->decls.members[decl];
        for (u32 m = first; m < first + e->c->decls.member_counts[decl]; m++) {
            mark_words(e, e->c->members[m].type, offset + check_member_offset(e->c, decl, m), ints);
        }
        return;
    }
    if (check_is_flag_optional(e->c, type)) {
        u32 payload = t->arg0[type];
        mark_words(e, payload, offset, ints);
        *ints |= 1u << ((offset + check_type_size(e->c, payload)) / 8);
        return;
    }
    for (u64 w = offset / 8; w <= (offset + size - 1) / 8; w++) {
        *ints |= 1u << w;
    }
}

static u32
words_class(const Emit *e, u32 type)
{
    u64 size = check_type_size(e->c, type);
    if (size > 16) {
        return CLASS_MEMORY;
    }
    u32 ints = 0;
    mark_words(e, type, 0, &ints);
    return (u32)((size + 7) / 8) | ints << 2;
}

static bool
plain_slice(const Emit *e, u32 type)
{
    return e->c->types.kinds[type] == TYPE_SLICE;
}

static u32
kind_class(const Emit *e, u32 type)
{
    u8 t = e->info[type];
    if ((t & INFO_WIDE) == INFO_WIDE) {
        return ARG_WIDE;
    }
    if (t & INFO_PAIR) {
        return plain_slice(e, type) ? ARG_PAIR : ARG_REFUSED;
    }
    if ((t & INFO_MEMORY) && !(t & INFO_UNSUPPORTED)) {
        return ARG_STRUCT;
    }
    if (t & (INFO_MEMORY | INFO_UNSUPPORTED)) {
        return ARG_REFUSED;
    }
    if (check_is_flag_optional(e->c, type) || check_is_error_pair(e->c, type)) {
        return ARG_HALVES;
    }
    return is_float(t) ? ARG_FLOAT : ARG_INT;
}

static NOINLINE u32
classify(const Emit *e, u32 type)
{
    u32 words = e->info[type] & INFO_MEMORY ? words_class(e, type) : 0;
    u32 k = kind_class(e, type) | words << ARG_BITS;
    e->classes[type] = (u8)k;
    return k;
}

static ALWAYS_INLINE u32
type_class(const Emit *e, u32 type)
{
    u32 k = e->classes[type];
    return LIKELY(k != NO_CLASS) ? k : classify(e, type);
}

static u32
arg_class(const Emit *e, u32 type)
{
    return type_class(e, type) & ((1u << ARG_BITS) - 1);
}

static u32
struct_class(const Emit *e, u32 type)
{
    return type_class(e, type) >> ARG_BITS;
}

static bool
word_is_int(u32 cls, u32 k)
{
    return (cls >> (2 + k)) & 1;
}

static u32
by_pointer(const Emit *e, u32 type)
{
    return (struct_class(e, type) & CLASS_MEMORY) != 0;
}

static void
load_bytes(Emit *e, u32 d, u32 s, int32_t offset, u32 n)
{
    u32 done = n >= 8 ? 8 : n >= 4 ? 4 : n >= 2 ? 2 : 1;
    u32 op = done == 1 ? OP_MOVZX8 : done == 2 ? OP_MOVZX16 : OP_MOV_R_RM;
    rm(&e->as, 0, op, done == 8, d, s, offset, false);
    while (done < n) {
        u32 piece = n - done >= 2 ? 2 : 1;
        rm(&e->as, 0, piece == 2 ? OP_MOVZX16 : OP_MOVZX8, 0, SCRATCH2, s, offset + (int32_t)done, false);
        shift_imm(&e->as, SHIFT_SHL, 1, SCRATCH2, 8 * done);
        alu_rr(&e->as, ALU_OR, 1, d, SCRATCH2);
        done += piece;
    }
}

static void
store_bytes(Emit *e, u32 r, u32 base, int32_t offset, u32 n)
{
    if (n == 8 || n == 4) {
        rm(&e->as, 0, OP_MOV_RM_R, n == 8, r, base, offset, false);
        return;
    }
    mov_rr(&e->as, 1, SCRATCH2, r);
    for (u32 done = 0; done < n;) {
        u32 piece = n - done >= 4 ? 4 : n - done >= 2 ? 2 : 1;
        int32_t at = offset + (int32_t)done;
        if (piece == 4) {
            rm(&e->as, 0, OP_MOV_RM_R, 0, SCRATCH2, base, at, false);
        } else if (piece == 2) {
            rm(&e->as, PREFIX_16, OP_MOV_RM_R, 0, SCRATCH2, base, at, false);
        } else {
            rm(&e->as, 0, OP_MOV_RM_R8, 0, SCRATCH2, base, at, false);
        }
        done += piece;
        if (done < n) {
            shift_imm(&e->as, SHIFT_SHR, 1, SCRATCH2, 8 * piece);
        }
    }
}

static void
move_words(Emit *e, bool load, u32 type, u32 cls, u32 base, int32_t offset, const u8 *ints, const u8 *floats)
{
    u32 size = (u32)check_type_size(e->c, type);
    u32 ni = 0;
    u32 nf = 0;
    for (u32 k = 0; k < (cls & CLASS_WORDS); k++) {
        u32 bytes = size - 8 * k < 8 ? size - 8 * k : 8;
        int32_t at = offset + (int32_t)(8 * k);
        if (!word_is_int(cls, k)) {
            u32 x = floats[nf++];
            rm(&e->as, precision(bytes == 8), load ? OP_MOVSD_LOAD : OP_MOVSD_STORE, 0, x, base, at, false);
        } else if (load) {
            load_bytes(e, ints[ni++], base, at, bytes);
        } else {
            store_bytes(e, ints[ni++], base, at, bytes);
        }
    }
}

static bool
inside_loop(const Emit *e)
{
    for (u32 k = 0; k < e->nopen; k++) {
        if (e->open[k].kind == IR_LOOP) {
            return true;
        }
    }
    return false;
}

static NOINLINE void
callback_address(Emit *e, u32 i, u32 type, u32 k, u32 decl, const Native *n)
{
    if (e->c->decls.bodies[decl] != NO_BODY) {
        u32 d = result(e, i, e->info[type]);
        lea_absolute(&e->as, d, e->adapters[k]);
        return;
    }
    if (!n->entries[decl] && !bind_c(e, n, decl)) {
        return;
    }

    u32 d = result(e, i, e->info[type]);
    load_absolute(&e->as, d, (u64)(uintptr_t)(n->entries + decl));
}

static NOINLINE void
c_global_address(Emit *e, u32 i, u32 type, u32 decl, const Native *n)
{
    if (!n->entries[decl] && !bind_c(e, n, decl)) {
        return;
    }
    u32 d = result(e, i, e->info[type]);
    load_absolute(&e->as, d, (u64)(uintptr_t)(n->entries + decl));
}

static bool
plain_int(const Emit *e, u32 type)
{
    u8 t = e->info[type];
    return !(t & (INFO_MEMORY | INFO_PAIR | INFO_UNSUPPORTED)) && !is_float(t) &&
           !check_is_flag_optional(e->c, type) && !check_is_error_pair(e->c, type);
}

static bool
plain_value(const Emit *e, u32 type)
{
    u8 t = e->info[type];
    return plain_int(e, type) || (is_float(t) && !(t & (INFO_MEMORY | INFO_UNSUPPORTED)));
}

static const char *
unsupported(const Emit *e, u32 type)
{
    u8 t = e->info[type];
    return (t & INFO_WIDE) == INFO_WIDE       ? NO_WIDE
         : (t & INFO_VECTOR) == INFO_VECTOR ? NO_VECTORS
         : (t & INFO_MEMORY)                ? NO_MEMORY
                                            : NO_PAIRS;
}

static const u32 *
param_types(const Emit *e, u32 decl)
{
    return e->c->lists + e->c->types.arg0[e->c->decls.types[decl]];
}

static const u8 FLOAT_ARG_REGS[FLOAT_ARGS] = { 0, 1, 2, 3, 4, 5, 6, 7 };
static const u8 INT_RESULTS[2] = { RAX, RDX };
static const u8 FLOAT_RESULTS[2] = { 0, 1 };

static u32
first_class(const Emit *e, u32 type)
{
    return is_float(e->info[type]) ? ARG_FLOAT : ARG_INT;
}

static u8
second_info(const Emit *e, u32 type)
{
    return e->info[check_is_flag_optional(e->c, type) ? TYPE_ID_BOOL : TYPE_ID_ERROR];
}

static bool
passable(const Emit *e, u32 type)
{
    return arg_class(e, type) != ARG_REFUSED;
}

static u32
place_arg(u32 used[3], u32 cls)
{
    if (cls == ARG_PAIR || cls == ARG_WIDE) {
        if (used[0] + 2 <= INT_ARGS) {
            used[0] += 2;
            return used[0] - 2;
        }
        used[2] += 2;
        return STACK_ARG | (used[2] - 2);
    }
    bool fl = cls == ARG_FLOAT;
    if (used[fl] < (fl ? FLOAT_ARGS : INT_ARGS)) {
        return used[fl]++;
    }
    return STACK_ARG | used[2]++;
}

static NOINLINE u32
place_struct(const Emit *e, u32 used[3], u32 type)
{
    u32 sc = struct_class(e, type);
    u32 words = sc & CLASS_MEMORY ? (u32)((check_type_size(e->c, type) + 7) / 8) : sc & CLASS_WORDS;
    u32 ints = (u32)__builtin_popcount((sc >> 2) & ((1u << (sc & CLASS_WORDS)) - 1));
    if (!(sc & CLASS_MEMORY) && used[0] + ints <= INT_ARGS && used[1] + words - ints <= FLOAT_ARGS) {
        u32 at = used[0] | used[1] << 8;
        used[0] += ints;
        used[1] += words - ints;
        return at;
    }
    used[2] += words;
    return STACK_ARG | (used[2] - words);
}

static ALWAYS_INLINE u32
place_param(const Emit *e, u32 used[3], u32 type, u32 cls)
{
    return cls == ARG_STRUCT ? place_struct(e, used, type) : place_arg(used, cls);
}

static NOINLINE void
push_struct(Emit *e, u32 word, u32 v, u32 type)
{
    lea(&e->as, SCRATCH, RSP, (int32_t)(8 * word));
    u32 s = fetch(e, v, SCRATCH2);
    release(e, v);
    copy_between(e, SCRATCH, s, check_type_size(e->c, type));
}

static NOINLINE void
pass_struct(Emit *e, u32 at, u32 v, u32 type)
{
    u32 s = fetch(e, v, SCRATCH);
    move_words(e, true, type, struct_class(e, type), s, 0, INT_ARG_REGS + (at & 0xFF), FLOAT_ARG_REGS + (at >> 8));
    release(e, v);
}

static bool
hidden_result(const Emit *e, u32 fn)
{
    u32 ret = (u32)e->c->types.arg1[fn];
    return (e->info[ret] & INFO_MEMORY) && by_pointer(e, ret);
}

static u8
argument_info(const Emit *e, u32 x)
{
    if (x & IR_CONST) {
        return operand_info(e, x);
    }
    return e->info[e->ir->types[e->fn->first + x]];
}

static u32
variadic_class(const Emit *e, u32 x)
{
    return is_float(argument_info(e, x)) ? ARG_FLOAT : ARG_INT;
}

enum
{
    PLAN_NAMED,
    PLAN_INTS,
    PLAN_FLOATS,
    PLAN_STACK,
    PLAN_REFUSED,
    PLAN_HEAD,
    PLAN_CLASS = 28,
    PLAN_AT = (1u << PLAN_CLASS) - 1,
};

static NOINLINE u32
build_plan(Emit *e, u32 fn)
{
    const u32 *list = e->c->lists + e->c->types.arg0[fn];
    const u32 *params = list + 1;
    u32 at = e->nplans;
    e->plans = grow(e->plans, &e->plans_cap, at + PLAN_HEAD + 2 * list[0], sizeof *e->plans);
    u32 *plan = e->plans + at;

    u32 first = (e->c->types.arg1[fn] & FN_C_CALL ? 0 : FIRST_INT_ARG) + hidden_result(e, fn);
    u32 used[3] = { first, 0, 0 };
    u32 refused = 0;
    u32 j = PLAN_HEAD;
    for (u32 k = 0; k < list[0]; k++) {
        u32 cls = arg_class(e, params[k]);
        if (cls == ARG_HALVES) {
            u32 half = first_class(e, params[k]);
            plan[j++] = half << PLAN_CLASS | place_arg(used, half);
            plan[j++] = ARG_INT << PLAN_CLASS | place_arg(used, ARG_INT);
            continue;
        }
        if (cls == ARG_REFUSED && refused == 0) {
            refused = k + 1;
        }
        u32 place = place_param(e, used, params[k], cls);
        if (cls == ARG_PAIR) {
            plan[j++] = ARG_INT << PLAN_CLASS | place;
            plan[j++] = ARG_INT << PLAN_CLASS | (place + 1);
            continue;
        }
        plan[j++] = cls << PLAN_CLASS | place;
    }

    plan[PLAN_NAMED] = j - PLAN_HEAD;
    plan[PLAN_INTS] = used[0];
    plan[PLAN_FLOATS] = used[1];
    plan[PLAN_STACK] = used[2];
    plan[PLAN_REFUSED] = refused;
    e->nplans = at + j;
    e->plan_at[fn] = at;
    return at;
}

static const u32 *
plan_of(Emit *e, u32 decl)
{
    u32 fn = e->c->decls.types[decl];
    u32 at = e->plan_at[fn];
    if (UNLIKELY(at == NO_VALUE)) {
        at = build_plan(e, fn);
    }
    return e->plans + at;
}

static NOINLINE u32
variadic_stack(const Emit *e, const u32 *plan, const u32 *args)
{
    u32 used[3] = { plan[PLAN_INTS], plan[PLAN_FLOATS], plan[PLAN_STACK] };
    for (u32 j = plan[PLAN_NAMED] + 1; j <= args[0]; j++) {
        place_arg(used, variadic_class(e, args[j]));
    }
    return used[2];
}

static u32
stack_args(Emit *e, u32 decl, const u32 *args)
{
    const u32 *plan = plan_of(e, decl);
    if (LIKELY(plan[PLAN_NAMED] >= args[0])) {
        return plan[PLAN_STACK];
    }
    return variadic_stack(e, plan, args);
}

static void
store_arg(Emit *e, u32 at, u32 x, u8 info, u32 word)
{
    bool fl = is_float(info);
    u32 r = fetch(e, x, fl ? XMM15 : SCRATCH);
    release(e, x);
    int32_t to = (int32_t)(8 * ((at & ~STACK_ARG) + word));
    if (fl) {
        rm(&e->as, precision(bits_of(info) == 64), OP_MOVSD_STORE, 0, r, RSP, to, false);
    } else {
        rm(&e->as, 0, OP_MOV_RM_R, 1, r, RSP, to, false);
    }
}

static NOINLINE void
store_variadic(Emit *e, const u32 *args, u32 j, u32 used[3])
{
    for (; j <= args[0]; j++) {
        u32 at = place_arg(used, variadic_class(e, args[j]));
        if (at & STACK_ARG) {
            store_arg(e, at, args[j], argument_info(e, args[j]), 0);
        }
    }
}

static NOINLINE void
move_variadic(Emit *e, const u32 *args, u32 j, u32 used[3])
{
    for (; j <= args[0]; j++) {
        u32 cls = variadic_class(e, args[j]);
        u32 at = place_arg(used, cls);
        if (!(at & STACK_ARG)) {
            bool fl = cls == ARG_FLOAT;
            move_into(e, fl ? at : INT_ARG_REGS[at], args[j], fl);
        }
    }
}

static NOINLINE void
store_args(Emit *e, const u32 *plan, const u32 *args)
{
    const u32 *entries = plan + PLAN_HEAD;
    for (u32 j = 1; j <= plan[PLAN_NAMED]; j++) {
        u32 p = entries[j - 1];
        if (!(p & STACK_ARG)) {
            continue;
        }
        u32 cls = (p >> PLAN_CLASS) & 7;
        u32 word = p & PLAN_AT;
        if (cls == ARG_STRUCT) {
            push_struct(e, word, args[j], e->ir->types[e->fn->first + args[j]]);
        } else if (cls == ARG_WIDE) {
            fetch_wide(e, args[j], SCRATCH, SCRATCH2);
            rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)(8 * word), false);
            rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH2, RSP, (int32_t)(8 * word + 8), false);
        } else {
            store_arg(e, word, args[j], operand_info(e, args[j]), 0);
        }
    }
    if (plan[PLAN_NAMED] < args[0]) {
        u32 used[3] = { plan[PLAN_INTS], plan[PLAN_FLOATS], plan[PLAN_STACK] };
        store_variadic(e, args, plan[PLAN_NAMED] + 1, used);
    }
}

static ALWAYS_INLINE u32
pass_args(Emit *e, const u32 *plan, const u32 *args)
{
    const u32 *entries = plan + PLAN_HEAD;
    for (u32 j = 1; j <= plan[PLAN_NAMED]; j++) {
        u32 p = entries[j - 1];
        if (p & STACK_ARG) {
            continue;
        }
        u32 cls = p >> PLAN_CLASS;
        u32 at = p & PLAN_AT;
        if (cls == ARG_INT) {
            move_into(e, INT_ARG_REGS[at], args[j], false);
        } else if (cls == ARG_FLOAT) {
            move_into(e, at, args[j], true);
        } else if (cls == ARG_STRUCT) {
            pass_struct(e, at, args[j], e->ir->types[e->fn->first + args[j]]);
        } else if (cls == ARG_WIDE) {
            fetch_wide(e, args[j], INT_ARG_REGS[at], INT_ARG_REGS[at + 1]);
        }
    }
    if (LIKELY(plan[PLAN_NAMED] >= args[0])) {
        return plan[PLAN_FLOATS];
    }
    u32 used[3] = { plan[PLAN_INTS], plan[PLAN_FLOATS], plan[PLAN_STACK] };
    move_variadic(e, args, plan[PLAN_NAMED] + 1, used);
    return used[1];
}

static NOINLINE void
halves_result(Emit *e, u32 i, u32 type)
{
    u8 t = e->info[type];
    if (is_float(t)) {
        move_reg(&e->as, half_result(e, i, 0, t), 0, true);
    } else {
        mov_rr(&e->as, 1, half_result(e, i, 0, t), RAX);
    }
    mov_rr(&e->as, 1, half_result(e, i, 1, second_info(e, type)), RDX);
}

static ALWAYS_INLINE void
call(Emit *e, u32 i, u32 type, u32 decl, u32 b, const Native *n, u32 ints)
{
    const u32 *args = e->ir->extra + e->fn->first_extra + b;
    const u32 *plan = plan_of(e, decl);
    if (type != TYPE_ID_VOID && !passable(e, type)) {
        refuse(e, unsupported(e, type));
        return;
    }
    if (!ints && !n->entries[decl] && !bind_c(e, n, decl)) {
        return;
    }
    if (UNLIKELY(plan[PLAN_REFUSED] != 0)) {
        refuse(e, unsupported(e, param_types(e, decl)[plan[PLAN_REFUSED]]));
        return;
    }

    save_for_call(e, ~e->free_int & INT_POOL, false);
    save_for_call(e, ~e->free_float & FLOAT_POOL, true);
    u32 hidden = (e->info[type] & INFO_MEMORY) && by_pointer(e, type);
    if (plan[PLAN_STACK] != 0 || plan[PLAN_NAMED] < args[0]) {
        store_args(e, plan, args);
    }
    u32 floats = pass_args(e, plan, args);
    if (ints && (e->called || inside_loop(e))) {
        rm(&e->as, 0, OP_MOV_R_RM, 1, hidden ? RSI : RDI, RBP, -8, false);
        e->context_saved = true;
    } else if (ints && hidden) {
        mov_rr(&e->as, 1, RSI, RDI);
    }
    if (hidden) {
        sp_address(&e->as, RDI, e->slot_offsets[args[args[0] + 1]]);
    }
    if (!ints && (e->c->types.arg1[e->c->decls.types[decl]] & FN_VARIADIC)) {
        mov_imm(&e->as, RAX, floats, 0);
    }
    e->called = true;
    call_through(&e->as, (u64)(uintptr_t)(n->entries + decl));

    if (type == TYPE_ID_VOID) {
        return;
    }
    u8 t = e->info[type];
    if (is_wide(t)) {
        keep_wide(e, i, t, RAX, RDX);
        return;
    }
    if (t & INFO_MEMORY) {
        u32 cls = struct_class(e, type);
        if (!(cls & CLASS_MEMORY)) {
            move_words(e, false, type, cls, RSP, (int32_t)e->slot_offsets[args[args[0] + 1]], INT_RESULTS, FLOAT_RESULTS);
        }
        return;
    }
    if (t & INFO_PAIR) {
        mov_rr(&e->as, 1, half_result(e, i, 0, t), RAX);
        mov_rr(&e->as, 1, half_result(e, i, 1, e->info[TYPE_ID_I64]), RDX);
        return;
    }
    if (check_is_flag_optional(e->c, type) || check_is_error_pair(e->c, type)) {
        halves_result(e, i, type);
        return;
    }
    u32 d = result(e, i, t);
    if (!ints && !is_float(t)) {
        take_from_c(e, t, d, RAX);
        return;
    }
    move_reg(&e->as, d, is_float(t) ? 0 : RAX, is_float(t));
}

static NOINLINE void
load_pair(Emit *e, u32 i, u32 p, u8 t)
{
    u32 d0 = half_result(e, i, 0, t);
    u32 d1 = half_result(e, i, 1, e->info[TYPE_ID_I64]);
    if (d0 == p) {
        rm(&e->as, 0, OP_MOV_R_RM, 1, d1, p, 8, false);
        rm(&e->as, 0, OP_MOV_R_RM, 1, d0, p, 0, false);
        return;
    }
    rm(&e->as, 0, OP_MOV_R_RM, 1, d0, p, 0, false);
    rm(&e->as, 0, OP_MOV_R_RM, 1, d1, p, 8, false);
}

static NOINLINE void
hold_struct(Emit *e, u32 i, u32 a)
{
    if (e->regs[a] != NO_REG) {
        take_over(e, a, i, INFO_MEMORY | 3);
        return;
    }
    e->spills[i] = e->spills[a];
    e->vinfo[i] = INFO_MEMORY | 3;
}

static NOINLINE void
load_flagged(Emit *e, u32 i, u32 p, u32 type)
{
    u8 t = e->info[type];
    int32_t size = (int32_t)check_type_size(e->c, e->c->types.arg0[type]);
    u32 d0 = half_result(e, i, 0, t);
    u32 d1 = half_result(e, i, 1, e->info[TYPE_ID_BOOL]);
    if (!is_float(t) && d0 == p) {
        rm(&e->as, 0, OP_MOVZX8, 0, d1, p, size, false);
        load_value(e, t, d0, p, 0);
        return;
    }
    load_value(e, t, d0, p, 0);
    rm(&e->as, 0, OP_MOVZX8, 0, d1, p, size, false);
}

static void
load_at(Emit *e, u32 i, u32 type, u32 a)
{
    u8 t = e->info[type];
    bool pair = plain_slice(e, type);
    u32 cls = arg_class(e, type);
    if (cls == ARG_REFUSED) {
        refuse(e, unsupported(e, type));
        return;
    }
    if (cls == ARG_STRUCT) {
        hold_struct(e, i, a);
        return;
    }
    if (cls == ARG_HALVES && !check_is_flag_optional(e->c, type)) {
        refuse(e, NO_PAIRS);
        return;
    }
    u32 p = fetch(e, a, SCRATCH);
    release(e, a);
    if (pair) {
        load_pair(e, i, p, t);
        return;
    }
    if (cls == ARG_HALVES) {
        load_flagged(e, i, p, type);
        return;
    }
    load_value(e, t, result(e, i, t), p, 0);
}

static void
store_at(Emit *e, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    if (!plain_value(e, type)) {
        refuse(e, NO_MEMORY);
        return;
    }
    if (is_float(t)) {
        u32 r = fetch(e, b, XMM15);
        u32 p = fetch(e, a, SCRATCH);
        store_value(e, t, r, p, 0);
        release(e, a);
        release(e, b);
        return;
    }
    u32 p = fetch(e, a, SCRATCH);
    u32 r = fetch(e, b, SCRATCH2);
    store_value(e, t, r, p, 0);
    release(e, a);
    release(e, b);
}

static void
prefetch_at(Emit *e, u32 a)
{
    u32 p = fetch(e, a, SCRATCH);
    rm(&e->as, 0, OP_PREFETCH, 0, 1, p, 0, false);
    release(e, a);
}

static NOINLINE void
open_switch(Emit *e, u32 i, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    u32 w = width(t);
    u64 mask = w ? ~0ull : 0xFFFFFFFFull;
    const u32 *x = e->ir->extra + e->fn->first_extra + b;
    u32 n = x[0];
    u32 fallback = x[1];
    u32 r = fetch(e, a, SCRATCH);
    release(e, a);
    spill_all(e);
    mov_rr(&e->as, 1, SCRATCH, r);

    Open o = { .target = i,
               .kind = IR_SWITCH,
               .result = NO_REG,
               .first_branch = e->nbranches,
               .first_arm = e->narms,
               .table = NO_VALUE,
               .stub = NO_VALUE };
    e->ranges = grow(e->ranges, &e->ranges_cap, n + 1, sizeof *e->ranges);
    u64 count = 0;
    for (u32 k = 0; k < n; k++) {
        const u32 *v = x + 2 + 5 * k;
        Range range = { v[0] | (u64)v[1] << 32, v[2] | (u64)v[3] << 32, v[4] };
        e->ranges[k] = range;
        count += ((range.hi - range.lo) & mask) + 1;
    }

    u64 span = n ? ((e->ranges[n - 1].hi - e->ranges[0].lo) & mask) + 1 : 0;
    if (n >= 4 && span != 0 && span <= 8ull * n && 10 * count >= 4 * span) {
        o.min = e->ranges[0].lo;
        o.span = (u32)span;
        subtract_value(e, SCRATCH2, SCRATCH, o.min, w);
        compare_value(e, SCRATCH2, span - 1, w);
        branch_to(e, CC_A, fallback, TRAP_UNREACHABLE);
        u32 disp = lea_rip(&e->as, SCRATCH);
        load_entry(&e->as, SCRATCH2, SCRATCH, SCRATCH2);
        alu_rr(&e->as, ALU_ADD, 1, SCRATCH, SCRATCH2);
        jump_reg(&e->as, SCRATCH);
        o.table = here(&e->as);
        u32 rel = o.table - (disp + 4);
        memcpy(e->as.code + disp, &rel, 4);
        memset(e->as.at, 0, 4 * span);
        e->as.at += 4 * span;
        if (count < span && fallback == NO_VALUE) {
            o.stub = here(&e->as);
            branch_to(e, JUMP, NO_VALUE, TRAP_UNREACHABLE);
        }
    } else {
        search(e, SCRATCH, t, e->ranges, n, fallback, TRAP_UNREACHABLE);
    }

    e->arm_at = grow(e->arm_at, &e->arms_cap, e->narms + 1, sizeof *e->arm_at);
    e->arm_at[e->narms++] = here(&e->as);
    e->open = grow(e->open, &e->open_cap, e->nopen + 1, sizeof *e->open);
    e->open[e->nopen++] = o;
}

static NOINLINE void
finish_switch(Emit *e, const Open *o)
{
    const u32 *arms = e->arm_at + o->first_arm;
    for (u32 k = o->first_branch; k < e->nbranches; k++) {
        patch_one(&e->as, e->branches[k].at, arms[e->branches[k].target]);
    }
    if (o->table != NO_VALUE) {
        const u32 *x = e->ir->extra + e->fn->first_extra +
                       e->ir->bs[e->fn->first + o->target];
        u32 fallback = x[1] == NO_VALUE ? o->stub : arms[x[1]];
        u32 entry = fallback - o->table;
        for (u32 k = 0; k < o->span; k++) {
            memcpy(e->as.code + o->table + 4 * k, &entry, 4);
        }
        for (u32 k = 0; k < x[0]; k++) {
            const u32 *v = x + 2 + 5 * k;
            u32 lo = (u32)((v[0] | (u64)v[1] << 32) - o->min);
            u32 hi = (u32)((v[2] | (u64)v[3] << 32) - o->min);
            entry = arms[v[4]] - o->table;
            for (u32 m = lo; m <= hi; m++) {
                memcpy(e->as.code + o->table + 4 * m, &entry, 4);
            }
        }
    }
    e->nbranches = o->first_branch;
    e->narms = o->first_arm;
}

static u32
outgoing_bytes(Emit *e)
{
    const IrFunc *fn = e->fn;
    if (!fn->passes_memory && fn->most_words + FIRST_INT_ARG <= INT_ARGS) {
        return 0;
    }
    u32 most = 0;
    for (u32 i = 0; i < fn->count; i++) {
        u32 at = fn->first + i;
        if ((u8)(e->ir->kinds[at] - IR_CALL) > IR_CALL_C - IR_CALL) {
            continue;
        }
        u32 n = stack_args(e, e->ir->as[at], e->ir->extra + fn->first_extra + e->ir->bs[at]);
        if (n > most) {
            most = n;
        }
    }
    return 8 * most;
}

static void
keep_slot(Emit *e, u32 s, u32 at, u32 fixed, u32 *kept, u32 *room)
{
    if (*room == 0 || (at & STACK_ARG)) {
        return;
    }
    u32 r = INT_ARG_REGS[at];
    u32 w = e->slots[s].weight;
    if (!((fixed >> r) & 1) && w != 0 && w != WEIGHT_ADDRESSED) {
        e->slot_regs[s] = (u8)r;
        *kept |= 1u << r;
        (*room)--;
    }
}

static u32
keep_params(Emit *e)
{
    const IrFunc *fn = e->fn;
    const IrSlot *slots = e->slots;
    u32 fixed = (fn->fixed_ops & (FIXED_DIVIDE | FIXED_PRODUCT) ? 1u << RDX : 0) |
                ((fn->fixed_ops & FIXED_SHIFT) && !(e->features & CPU_BMI2) ? 1u << RCX : 0);
    u32 kept = 0;
    u32 room = KEPT_PARAMS;
    u32 used[3] = { FIRST_INT_ARG + hidden_result(e, e->c->decls.types[fn->decl]), 0, 0 };
    for (u32 p = 0; p < fn->nparams && room; p++) {
        u32 type = slots[p].type;
        u32 cls = arg_class(e, type);
        if (cls == ARG_REFUSED) {
            break;
        }
        if (cls == ARG_HALVES) {
            u32 first = first_class(e, type);
            u32 at = place_arg(used, first);
            if (first == ARG_INT) {
                keep_slot(e, p, at, fixed, &kept, &room);
            }
            p++;
            keep_slot(e, p, place_arg(used, ARG_INT), fixed, &kept, &room);
            continue;
        }
        u32 at = place_param(e, used, type, cls);
        if (cls == ARG_INT || cls == ARG_PAIR) {
            keep_slot(e, p, at, fixed, &kept, &room);
        }
        if (cls == ARG_PAIR) {
            p++;
            keep_slot(e, p, at + 1, fixed, &kept, &room);
        }
    }
    return kept;
}

static void
pin_locals(Emit *e)
{
    const IrFunc *fn = e->fn;
    const IrSlot *slots = e->ir->slots + fn->first_slot;
    e->slot_regs = grow(
        e->slot_regs,
        &e->slot_regs_cap,
        fn->nslots + 1,
        sizeof *e->slot_regs
    );
    memset(e->slot_regs, NO_REG, fn->nslots);
    e->saved_int = 0;
    e->saved_float = 0;
    e->by_ref = 0;
    e->slots = slots;

    u32 cheap = fn->calls == 0 ? 1u << RDI : 0;
    u32 kept = fn->calls == 0 ? keep_params(e) : 0;
    u32 counted[2];
    u32 assignable[2];
    collect_pins(e, 0, counted, assignable);
    u32 callee = CALLEE_INT;
    if (assignable[0] > (u32)__builtin_popcount(cheap | callee)) {
        pin_by_weight(e, false, e->pins, assignable[0], cheap, callee);
    } else {
        pin_in_order(e, false, e->pins, assignable[0], cheap, callee);
    }
    e->pinned_int = e->saved_int | kept;
    e->free_int &= ~kept;
    e->pinned_float = 0;
    e->free_callee_int = CALLEE_INT & ~e->saved_int;
    e->free_callee_float = 0;
    if (fn->calls != 0) {
        return;
    }
    const u32 *floats = e->pins + fn->nslots;
    if (assignable[1] > (u32)__builtin_popcount(FLOAT_PINS)) {
        pin_by_weight(e, true, floats, assignable[1], FLOAT_PINS, 0);
    } else {
        pin_in_order(e, true, floats, assignable[1], FLOAT_PINS, 0);
    }
    for (u32 k = 0; k < assignable[1]; k++) {
        u8 h = e->slot_regs[floats[k]];
        e->pinned_float |= h != NO_REG ? 1u << (h - 32) : 0;
    }
    e->free_float &= ~e->pinned_float;
}

static void
param_address(Emit *e, u32 i, u32 p, u8 info)
{
    (void)i;
    (void)p;
    (void)info;
    refuse(e, NO_MEMORY);
}

static void
receive_param(Emit *e, u32 p, u32 at, bool fl)
{
    const IrSlot *slots = e->slots;
    u8 info = e->info[slots[p].type];
    bool in_reg = !(at & STACK_ARG);
    int32_t from = (int32_t)(16 + 8 * (at & ~STACK_ARG));
    u8 h = e->slot_regs[p];
    if (h == NO_REG && !slots[p].weight) {
        return;
    }
    if (fl) {
        u32 r = at;
        if (!in_reg) {
            e->wide_record = true;
            r = h != NO_REG ? h & 31u : XMM15;
            rm(&e->as, precision(bits_of(info) == 64), OP_MOVSD_LOAD, 0, r, RBP, from, false);
        }
        if (h != NO_REG) {
            move_reg(&e->as, h & 31u, r, true);
        } else {
            store_typed(&e->as, info, r, e->slot_offsets[p]);
        }
        return;
    }
    if (in_reg && h == NO_REG) {
        store_typed(&e->as, info, INT_ARG_REGS[at], e->slot_offsets[p]);
        return;
    }
    if (in_reg) {
        take_from_c(e, info, h, INT_ARG_REGS[at]);
        return;
    }
    e->wide_record = true;
    u32 r = h != NO_REG ? h : SCRATCH;
    rm(&e->as, 0, OP_MOV_R_RM, 1, r, RBP, from, false);
    if (h == NO_REG) {
        store_typed(&e->as, info, r, e->slot_offsets[p]);
    } else {
        take_from_c(e, info, r, r);
    }
}

static NOINLINE void
receive_wide(Emit *e, u32 p, u32 at)
{
    if (!e->slots[p].weight) {
        return;
    }
    int32_t to = (int32_t)e->slot_offsets[p];
    for (u32 w = 0; w < 2; w++) {
        u32 r = SCRATCH;
        if (at & STACK_ARG) {
            e->wide_record = true;
            rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RBP, (int32_t)(16 + 8 * ((at & ~STACK_ARG) + w)), false);
        } else {
            r = INT_ARG_REGS[at + w];
        }
        rm(&e->as, 0, OP_MOV_RM_R, 1, r, RSP, to + 8 * (int32_t)w, false);
    }
}

static NOINLINE void
receive_struct(Emit *e, u32 p, u32 at)
{
    const IrSlot *slot = &e->slots[p];
    if (!slot->weight) {
        return;
    }
    int32_t to = (int32_t)e->slot_offsets[p];
    if (at & STACK_ARG) {
        e->wide_record = true;
        lea(&e->as, SCRATCH2, RBP, (int32_t)(16 + 8 * (at & ~STACK_ARG)));
        lea(&e->as, SCRATCH, RSP, to);
        copy_between(e, SCRATCH, SCRATCH2, check_type_size(e->c, slot->type));
        return;
    }
    move_words(e, false, slot->type, struct_class(e, slot->type), RSP, to, INT_ARG_REGS + (at & 0xFF), FLOAT_ARG_REGS + (at >> 8));
}

static void
begin_function(Emit *e, Code *code)
{
    const IrFunc *fn = e->fn;
    memset(code, OP_INT3, PROLOGUE_BYTES);
    e->as.at = code + PROLOGUE_BYTES;
    u32 hidden = e->result_at != NO_VALUE;
    if (hidden) {
        rm(&e->as, 0, OP_MOV_RM_R, 1, RDI, RSP, (int32_t)e->result_at, false);
        if (fn->calls) {
            mov_rr(&e->as, 1, RDI, RSI);
        }
    }

    const IrSlot *slots = e->slots;
    u32 used[3] = { FIRST_INT_ARG + hidden, 0, 0 };
    for (u32 p = 0; p < fn->nparams; p++) {
        u32 type = slots[p].type;
        u32 cls = arg_class(e, type);
        if (cls == ARG_REFUSED) {
            refuse(e, unsupported(e, type));
            return;
        }
        if (cls == ARG_HALVES) {
            u32 first = first_class(e, type);
            receive_param(e, p, place_arg(used, first), first == ARG_FLOAT);
            p++;
            receive_param(e, p, place_arg(used, ARG_INT), false);
            continue;
        }
        u32 at = place_param(e, used, type, cls);
        if (cls == ARG_STRUCT) {
            receive_struct(e, p, at);
            continue;
        }
        if (cls == ARG_WIDE) {
            receive_wide(e, p, at);
            continue;
        }
        receive_param(e, p, at, cls == ARG_FLOAT);
        if (cls == ARG_PAIR) {
            p++;
            receive_param(e, p, at + 1, false);
        }
    }
}

static void
store_local(Emit *e, u32 type, u32 slot, u32 b)
{
    u8 t = e->info[type];
    int32_t imm = 0;
    if (!is_float(t) && imm_operand(e, b, width(t), &imm)) {
        store_imm(&e->as, t, imm, e->slot_offsets[slot]);
        return;
    }
    u32 r = fetch(e, b, is_float(t) ? XMM15 : SCRATCH);
    release(e, b);
    store_typed(&e->as, t, r, e->slot_offsets[slot]);
}

static NOINLINE void
return_struct(Emit *e, u32 type, u32 a)
{
    u32 cls = struct_class(e, type);
    if (cls & CLASS_MEMORY) {
        u32 s = fetch(e, a, SCRATCH2);
        release(e, a);
        rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RSP, (int32_t)e->result_at, false);
        copy_between(e, SCRATCH, s, check_type_size(e->c, type));
        rm(&e->as, 0, OP_MOV_R_RM, 1, RAX, RSP, (int32_t)e->result_at, false);
        return;
    }
    u32 s = fetch(e, a, SCRATCH);
    if (s == RAX || s == RDX) {
        mov_rr(&e->as, 1, SCRATCH, s);
        s = SCRATCH;
    }
    release(e, a);
    move_words(e, true, type, cls, s, 0, INT_RESULTS, FLOAT_RESULTS);
}

static void
return_value(Emit *e, u32 type, u32 a, u32 b)
{
    (void)b;
    if (type == TYPE_ID_VOID) {
        return;
    }
    if (plain_slice(e, type)) {
        move_pair(e, RAX, RDX, a, b);
        return;
    }
    if (check_is_flag_optional(e->c, type) || check_is_error_pair(e->c, type)) {
        move_halves(e, type, is_float(e->info[type]) ? 0 : RAX, RDX, a, b);
        return;
    }
    if (arg_class(e, type) == ARG_STRUCT) {
        return_struct(e, type, a);
        return;
    }
    if (!passable(e, type)) {
        refuse(e, unsupported(e, type));
        return;
    }
    bool fl = is_float(e->info[type]);
    move_into(e, fl ? 0 : RAX, a, fl);
}

static const u32 LANE_ADD[4] = { 0x0FFC, 0x0FFD, 0x0FFE, 0x0FD4 };
static const u32 LANE_SUB[4] = { 0x0FF8, 0x0FF9, 0x0FFA, 0x0FFB };
static const u32 LANE_EQ[4] = { 0x0F74, 0x0F75, 0x0F76, 0x0F3829 };
static const u32 LANE_GT[4] = { 0x0F64, 0x0F65, 0x0F66, 0x0F3837 };
static const u32 LANE_SHIFT_IMM[4] = { 0x0F71, 0x0F71, 0x0F72, 0x0F73 };
static const u32 LANE_SLL[4] = { 0x0FF1, 0x0FF1, 0x0FF2, 0x0FF3 };
static const u32 LANE_SRL[4] = { 0x0FD1, 0x0FD1, 0x0FD2, 0x0FD3 };
static const u32 LANE_SRA[4] = { 0x0FE1, 0x0FE1, 0x0FE2, 0x0FE2 };

enum
{
    SHIFT_LANES_RIGHT = 2,
    SHIFT_LANES_ARITH = 4,
    SHIFT_LANES_LEFT = 6,
};

static u32
take_xmm(Emit *e)
{
    return take_reg(e, true);
}

static void
give_xmm(Emit *e, u32 r)
{
    e->free_float |= 1u << r;
}

static u64
spread_lane(u64 lane, u32 scale)
{
    for (u32 bits = 8u << scale; bits < 64; bits *= 2) {
        lane |= lane << bits;
    }
    return lane;
}

static void
lane_constant(Emit *e, u32 d, u8 t, u64 bits)
{
    u32 scale = t & INFO_SCALE;
    u64 ones = scale == 3 ? ~0ull : (1ull << (8u << scale)) - 1;
    u64 lane = bits & ones;
    if (lane == 0) {
        sse(&e->as, OP_PXOR, d, d);
        return;
    }
    if (lane == ones) {
        sse(&e->as, LANE_EQ[0], d, d);
        return;
    }
    load_literal(&e->as, d, spread_lane(lane, scale), true);
    sse(&e->as, OP_PUNPCKLQDQ, d, d);
}

static void
wide_constant(Emit *e, u32 d, u64 lo, u64 hi)
{
    if ((lo == 0 || lo == ~0ull) && hi == lo) {
        sse(&e->as, lo ? LANE_EQ[0] : OP_PXOR, d, d);
        return;
    }
    u32 home = new_home(e);
    mov_imm(&e->as, SCRATCH, lo, 1);
    rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)home, false);
    mov_imm(&e->as, SCRATCH, hi, 1);
    rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)home + 8, false);
    load_vector(&e->as, d, RSP, (int32_t)home);
    release_home(e, home);
}

static u32
fetch_lanes(Emit *e, u32 x, u32 scratch)
{
    if (x & IR_CONST) {
        u8 t = operand_info(e, x);
        if (is_wide(t)) {
            wide_constant(e, scratch, constant_bits(e, x), constant_high(e, x));
        } else {
            lane_constant(e, scratch, t, constant_bits(e, x));
        }
        return scratch;
    }
    u32 home = e->spills[x];
    if (home == NO_VALUE) {
        return LANES;
    }
    load_vector(&e->as, scratch, RSP, (int32_t)home);
    release_home(e, home);
    return scratch;
}

static void
move_lanes(Emit *e, u32 d, u32 x)
{
    u32 r = fetch_lanes(e, x, d);
    if (r != d) {
        move_reg(&e->as, d, r, true);
    }
}

static void
keep_lanes(Emit *e, u32 v)
{
    if (reads_lanes_next(e, v)) {
        e->spills[v] = NO_VALUE;
        return;
    }
    u32 home = new_home(e);
    store_vector(&e->as, LANES, RSP, (int32_t)home);
    e->spills[v] = home;
}

static void
both_lanes(Emit *e, u32 a, u32 b)
{
    if (!(b & IR_CONST) && e->spills[b] == NO_VALUE) {
        move_reg(&e->as, XMM15, LANES, true);
        move_lanes(e, LANES, a);
        return;
    }
    move_lanes(e, LANES, a);
    move_lanes(e, XMM15, b);
}

static void
not_lanes(Emit *e)
{
    sse(&e->as, LANE_EQ[0], XMM15, XMM15);
    sse(&e->as, OP_PXOR, LANES, XMM15);
}

static void
shift_imm_lanes(Emit *e, u32 scale, u32 ext, u32 x, u32 count)
{
    sse_imm(&e->as, PREFIX_16, LANE_SHIFT_IMM[scale], ext, x, count);
}

static void
multiply_bytes(Emit *e)
{
    u32 t = take_xmm(e);
    move_reg(&e->as, t, LANES, true);
    sse(&e->as, OP_PMULLW, t, XMM15);
    shift_imm_lanes(e, 1, SHIFT_LANES_LEFT, t, 8);
    shift_imm_lanes(e, 1, SHIFT_LANES_RIGHT, t, 8);
    shift_imm_lanes(e, 1, SHIFT_LANES_RIGHT, LANES, 8);
    shift_imm_lanes(e, 1, SHIFT_LANES_RIGHT, XMM15, 8);
    sse(&e->as, OP_PMULLW, LANES, XMM15);
    shift_imm_lanes(e, 1, SHIFT_LANES_LEFT, LANES, 8);
    sse(&e->as, OP_POR, LANES, t);
    give_xmm(e, t);
}

static void
multiply_quads(Emit *e)
{
    u32 ha = new_home(e);
    u32 hb = new_home(e);
    store_vector(&e->as, LANES, RSP, (int32_t)ha);
    store_vector(&e->as, XMM15, RSP, (int32_t)hb);
    for (int32_t k = 0; k < 16; k += 8) {
        rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RSP, (int32_t)ha + k, false);
        rm(&e->as, 0, OP_IMUL, 1, SCRATCH, RSP, (int32_t)hb + k, false);
        rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, (int32_t)ha + k, false);
    }
    load_vector(&e->as, LANES, RSP, (int32_t)ha);
    release_home(e, ha);
    release_home(e, hb);
}

static void
compare_kernel(Emit *e, u8 kind, u8 t)
{
    u32 scale = t & INFO_SCALE;
    if (kind == IR_EQ || kind == IR_NE) {
        sse(&e->as, LANE_EQ[scale], LANES, XMM15);
    } else {
        if (!is_signed(t)) {
            u32 bias = take_xmm(e);
            lane_constant(e, bias, t, 1ull << ((8u << scale) - 1));
            sse(&e->as, OP_PXOR, LANES, bias);
            sse(&e->as, OP_PXOR, XMM15, bias);
            give_xmm(e, bias);
        }
        if (kind == IR_LT || kind == IR_GE) {
            sse(&e->as, LANE_GT[scale], XMM15, LANES);
            move_reg(&e->as, LANES, XMM15, true);
        } else {
            sse(&e->as, LANE_GT[scale], LANES, XMM15);
        }
    }
    if (kind == IR_NE || kind == IR_LE || kind == IR_GE) {
        not_lanes(e);
    }
}

static void
lane_kernel(Emit *e, u8 kind, u8 t)
{
    u32 scale = t & INFO_SCALE;
    switch (kind) {
        case IR_ADD_WRAP: sse(&e->as, LANE_ADD[scale], LANES, XMM15); break;
        case IR_SUB_WRAP: sse(&e->as, LANE_SUB[scale], LANES, XMM15); break;
        case IR_AND: sse(&e->as, OP_PAND, LANES, XMM15); break;
        case IR_OR: sse(&e->as, OP_POR, LANES, XMM15); break;
        case IR_XOR: sse(&e->as, OP_PXOR, LANES, XMM15); break;
        case IR_MUL_WRAP:
            if (scale == 0) {
                multiply_bytes(e);
            } else if (scale == 3) {
                multiply_quads(e);
            } else {
                sse(&e->as, scale == 1 ? OP_PMULLW : OP_PMULLD, LANES, XMM15);
            }
            break;
        case IR_LOOKUP: {
            u32 r = take_xmm(e);
            lane_constant(e, r, e->info[TYPE_ID_U8], 0x70);
            sse(&e->as, OP_PADDUSB, r, XMM15);
            sse(&e->as, OP_PSHUFB, LANES, r);
            give_xmm(e, r);
            break;
        }
        default: compare_kernel(e, kind, t); break;
    }
}

static void
shift_bytes(Emit *e, u8 kind, bool arith, bool constant, u32 count)
{
    u32 t = take_xmm(e);
    move_reg(&e->as, t, LANES, true);
    sse(&e->as, OP_PUNPCKLBW, LANES, LANES);
    sse(&e->as, OP_PUNPCKHBW, t, t);
    u32 widen = arith ? SHIFT_LANES_ARITH : SHIFT_LANES_RIGHT;
    shift_imm_lanes(e, 1, widen, LANES, 8);
    shift_imm_lanes(e, 1, widen, t, 8);
    u32 ext = kind == IR_SHL ? SHIFT_LANES_LEFT : widen;
    u32 op = kind == IR_SHL ? LANE_SLL[1] : arith ? LANE_SRA[1] : LANE_SRL[1];
    for (u32 k = 0; k < 2; k++) {
        u32 r = k ? t : LANES;
        if (constant) {
            shift_imm_lanes(e, 1, ext, r, count);
        } else {
            sse(&e->as, op, r, XMM15);
        }
        if (kind == IR_SHL) {
            shift_imm_lanes(e, 1, SHIFT_LANES_LEFT, r, 8);
            shift_imm_lanes(e, 1, SHIFT_LANES_RIGHT, r, 8);
        }
    }
    sse(&e->as, arith ? OP_PACKSSWB : OP_PACKUSWB, LANES, t);
    give_xmm(e, t);
}

static void
shift_kernel(Emit *e, u8 kind, u8 t, bool constant, u32 count)
{
    u32 scale = t & INFO_SCALE;
    bool arith = kind == IR_SHR && is_signed(t);
    if (scale == 0) {
        shift_bytes(e, kind, arith, constant, count);
        return;
    }
    u32 sign = NO_REG;
    if (arith && scale == 3) {
        sign = take_xmm(e);
        sse(&e->as, OP_PXOR, sign, sign);
        sse(&e->as, LANE_GT[3], sign, LANES);
        sse(&e->as, OP_PXOR, LANES, sign);
        arith = false;
    }
    u32 ext = kind == IR_SHL ? SHIFT_LANES_LEFT : arith ? SHIFT_LANES_ARITH : SHIFT_LANES_RIGHT;
    if (constant) {
        shift_imm_lanes(e, scale, ext, LANES, count);
    } else {
        sse(&e->as, kind == IR_SHL ? LANE_SLL[scale] : arith ? LANE_SRA[scale] : LANE_SRL[scale], LANES, XMM15);
    }
    if (sign != NO_REG) {
        sse(&e->as, OP_PXOR, LANES, sign);
        give_xmm(e, sign);
    }
}

static bool
count_lanes(Emit *e, u32 b, u32 bits, u32 *count)
{
    if (b & IR_CONST) {
        *count = (u32)constant_bits(e, b);
        return true;
    }
    move_to_xmm(&e->as, 1, XMM15, wide_count(e, b, bits, SCRATCH));
    return false;
}

static void
top_bits_kernel(Emit *e, u32 scale, u32 r, u32 d)
{
    switch (scale) {
        case 0: rr(&e->as, PREFIX_16, OP_PMOVMSKB, 0, d, r, false); break;
        case 1:
            if (r != XMM15) {
                move_reg(&e->as, XMM15, r, true);
            }
            sse(&e->as, OP_PACKSSWB, XMM15, XMM15);
            rr(&e->as, PREFIX_16, OP_PMOVMSKB, 0, d, XMM15, false);
            extend(&e->as, 8, false, d, d);
            break;
        case 2: rr(&e->as, 0, OP_MOVMSK, 0, d, r, false); break;
        default: rr(&e->as, PREFIX_16, OP_MOVMSK, 0, d, r, false); break;
    }
}

static void
splat_lanes(Emit *e, u32 scale, u32 a)
{
    u32 r = fetch(e, a, SCRATCH);
    release(e, a);
    move_to_xmm(&e->as, scale == 3, LANES, r);
    switch (scale) {
        case 0:
            sse(&e->as, OP_PXOR, XMM15, XMM15);
            sse(&e->as, OP_PSHUFB, LANES, XMM15);
            break;
        case 1:
            sse_imm(&e->as, PREFIX_DOUBLE, OP_PSHUFD, LANES, LANES, 0);
            sse(&e->as, OP_PUNPCKLQDQ, LANES, LANES);
            break;
        case 2: sse_imm(&e->as, PREFIX_16, OP_PSHUFD, LANES, LANES, 0); break;
        default: sse(&e->as, OP_PUNPCKLQDQ, LANES, LANES); break;
    }
}

static void
quarter_into(Emit *e, u32 x, u32 q, u32 r)
{
    if (x & IR_CONST) {
        lane_constant(e, r, operand_info(e, x), constant_bits(e, x));
        return;
    }
    load_vector(&e->as, r, RSP, (int32_t)(e->spills[x] + 16 * q));
}

static void
put_quarter(Emit *e, u32 r, u32 home, u32 q)
{
    store_vector(&e->as, r, RSP, (int32_t)(home + 16 * q));
}

static void
copy_quarters(Emit *e, u32 home, u32 x)
{
    for (u32 q = 0; q < 4; q++) {
        quarter_into(e, x, q, XMM15);
        put_quarter(e, XMM15, home, q);
    }
    release_quarters(e, x);
}

static void
top_bits64(Emit *e, u32 i, u8 t, u32 type, u32 a)
{
    u32 scale = t & INFO_SCALE;
    u32 d = result(e, i, e->info[check_top_bits_type(e->c, type)]);
    for (u32 q = 0; q < 4; q++) {
        quarter_into(e, a, q, LANES);
        top_bits_kernel(e, scale, LANES, q ? SCRATCH : d);
        if (q) {
            shift_imm(&e->as, SHIFT_SHL, 1, SCRATCH, q * (16u >> scale));
            alu_rr(&e->as, ALU_OR, 1, d, SCRATCH);
        }
    }
    release_quarters(e, a);
}

static void
store_at64(Emit *e, u32 a, u32 b)
{
    u32 p = RSP;
    int32_t base = (int32_t)e->framed_offset;
    if (a != e->framed) {
        p = fetch(e, a, SCRATCH2);
        base = 0;
    }
    for (u32 q = 0; q < 4; q++) {
        quarter_into(e, b, q, XMM15);
        store_vector(&e->as, XMM15, p, base + (int32_t)(16 * q));
    }
    if (a == e->framed) {
        e->framed = NO_VALUE;
    } else {
        release(e, a);
    }
    release_quarters(e, b);
}

static void
load_at64(Emit *e, u32 a, u32 home)
{
    u32 p = RSP;
    int32_t base = (int32_t)e->framed_offset;
    if (a == e->framed) {
        e->framed = NO_VALUE;
    } else {
        p = fetch(e, a, SCRATCH2);
        release(e, a);
        base = 0;
    }
    for (u32 q = 0; q < 4; q++) {
        load_vector(&e->as, LANES, p, base + (int32_t)(16 * q));
        put_quarter(e, LANES, home, q);
    }
}

static void
alu_home(Emit *e, u32 alu, u32 reg, u32 home)
{
    rm(&e->as, 0, (alu << 3) | 3, 1, reg, RSP, (int32_t)home, false);
}

static void
add_sub_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    bool sub = kind == IR_SUB || kind == IR_SUB_WRAP;
    u32 hb = wide_home(e, b);
    fetch_wide(e, a, SCRATCH, SCRATCH2);
    alu_home(e, sub ? ALU_SUB : ALU_ADD, SCRATCH, hb);
    alu_home(e, sub ? ALU_SBB : ALU_ADC, SCRATCH2, hb + 8);
    if (kind == IR_ADD || kind == IR_SUB) {
        trap_if(e, is_signed(t) ? CC_O : CC_B, TRAP_OVERFLOW);
    }
    release_home(e, hb);
    keep_wide(e, i, t, SCRATCH, SCRATCH2);
}

static void
compare_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    if (kind == IR_EQ || kind == IR_NE) {
        u32 hb = wide_home(e, b);
        fetch_wide(e, a, SCRATCH, SCRATCH2);
        alu_home(e, ALU_XOR, SCRATCH, hb);
        alu_home(e, ALU_XOR, SCRATCH2, hb + 8);
        alu_rr(&e->as, ALU_OR, 1, SCRATCH, SCRATCH2);
        release_home(e, hb);
        flag_result(e, i, kind == IR_EQ ? CC_E : CC_NE);
        return;
    }
    bool swapped = kind == IR_GT || kind == IR_LE;
    u32 r = wide_home(e, swapped ? a : b);
    fetch_wide(e, swapped ? b : a, SCRATCH, SCRATCH2);
    alu_home(e, ALU_CMP, SCRATCH, r);
    alu_home(e, ALU_SBB, SCRATCH2, r + 8);
    release_home(e, r);
    bool less = kind == IR_LT || kind == IR_GT;
    flag_result(e, i, is_signed(t) ? (less ? CC_L : CC_GE) : (less ? CC_B : CC_AE));
}

static void
negate_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a)
{
    u32 ha = wide_home(e, a);
    if (kind == IR_NEG && !is_signed(t)) {
        rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RSP, (int32_t)ha, false);
        alu_home(e, ALU_OR, SCRATCH, ha + 8);
        trap_if(e, CC_NE, TRAP_OVERFLOW);
        release_home(e, ha);
        keep_wide(e, i, t, SCRATCH, SCRATCH);
        return;
    }
    alu_rr(&e->as, ALU_XOR, 0, SCRATCH, SCRATCH);
    alu_rr(&e->as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
    alu_home(e, ALU_SUB, SCRATCH, ha);
    alu_home(e, ALU_SBB, SCRATCH2, ha + 8);
    if (kind == IR_NEG) {
        trap_if(e, CC_O, TRAP_OVERFLOW);
    }
    release_home(e, ha);
    keep_wide(e, i, t, SCRATCH, SCRATCH2);
}

static void
double_shift(Emit *e, u32 op, u32 d, u32 s, u32 count)
{
    e->as.at = put_imm(put_rr(e->as.at, 0, op, 1, s, d, false), count, 1);
}

static void
shift_wide_by(Emit *e, u8 kind, bool s, u32 n)
{
    u32 shr = s ? SHIFT_SAR : SHIFT_SHR;
    if (kind == IR_SHL && n >= 64) {
        mov_rr(&e->as, 1, SCRATCH2, SCRATCH);
        if (n > 64) {
            shift_imm(&e->as, SHIFT_SHL, 1, SCRATCH2, n - 64);
        }
        alu_rr(&e->as, ALU_XOR, 0, SCRATCH, SCRATCH);
    } else if (kind == IR_SHL && n > 0) {
        double_shift(e, OP_SHLD_IMM, SCRATCH2, SCRATCH, n);
        shift_imm(&e->as, SHIFT_SHL, 1, SCRATCH, n);
    } else if (n >= 64) {
        mov_rr(&e->as, 1, SCRATCH, SCRATCH2);
        if (n > 64) {
            shift_imm(&e->as, shr, 1, SCRATCH, n - 64);
        }
        if (s) {
            shift_imm(&e->as, SHIFT_SAR, 1, SCRATCH2, 63);
        } else {
            alu_rr(&e->as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
        }
    } else if (n > 0) {
        double_shift(e, OP_SHRD_IMM, SCRATCH, SCRATCH2, n);
        shift_imm(&e->as, shr, 1, SCRATCH2, n);
    }
}

static void
shift_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    bool s = is_signed(t);
    if (b & IR_CONST) {
        fetch_wide(e, a, SCRATCH, SCRATCH2);
        shift_wide_by(e, kind, s, (u32)constant_bits(e, b));
        keep_wide(e, i, t, SCRATCH, SCRATCH2);
        return;
    }
    u32 ha = wide_home(e, a);
    u32 r = wide_count(e, b, 128, SCRATCH);
    push_reg(&e->as, RCX);
    if (r != RCX) {
        mov_rr(&e->as, 0, RCX, r);
    }
    rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RSP, (int32_t)ha + 8, false);
    rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH2, RSP, (int32_t)ha + 16, false);
    u32 small = 0;
    if (kind == IR_SHL) {
        rr(&e->as, 0, OP_SHLD_CL, 1, SCRATCH, SCRATCH2, false);
        shift_cl(&e->as, SHIFT_SHL, 1, SCRATCH);
        rr_imm(&e->as, OP_TEST_RM8_IMM, 0, 0, RCX, 64, 1);
        jump_if(&e->as, &small, CC_E);
        mov_rr(&e->as, 1, SCRATCH2, SCRATCH);
        alu_rr(&e->as, ALU_XOR, 0, SCRATCH, SCRATCH);
    } else {
        rr(&e->as, 0, OP_SHRD_CL, 1, SCRATCH2, SCRATCH, false);
        shift_cl(&e->as, s ? SHIFT_SAR : SHIFT_SHR, 1, SCRATCH2);
        rr_imm(&e->as, OP_TEST_RM8_IMM, 0, 0, RCX, 64, 1);
        jump_if(&e->as, &small, CC_E);
        mov_rr(&e->as, 1, SCRATCH, SCRATCH2);
        if (s) {
            shift_imm(&e->as, SHIFT_SAR, 1, SCRATCH2, 63);
        } else {
            alu_rr(&e->as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
        }
    }
    patch(&e->as, small, here(&e->as));
    pop_reg(&e->as, RCX);
    put_words(e, SCRATCH, SCRATCH2, ha);
    e->spills[i] = ha;
    e->vinfo[i] = t;
}

static u32
call_wide(Emit *e, u32 a, u32 hb, u32 *calls, u32 mode)
{
    u32 ha = wide_home(e, a);
    lea(&e->as, SCRATCH, RSP, (int32_t)ha);
    lea(&e->as, SCRATCH2, RSP, (int32_t)(hb + mode));
    call_later(&e->as, calls);
    release_home(e, hb);
    return ha;
}

static void
multiply_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    u32 mode = kind == IR_MUL_WRAP ? 0 : is_signed(t) ? 2 : 1;
    e->spills[i] = call_wide(e, a, wide_home(e, b), &e->products, mode);
    e->vinfo[i] = t;
    if (mode) {
        trap_if(e, CC_NE, TRAP_OVERFLOW);
    }
}

static void
divide_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    u32 hb = wide_home(e, b);
    rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RSP, (int32_t)hb, false);
    alu_home(e, ALU_OR, SCRATCH, hb + 8);
    trap_if(e, CC_E, TRAP_DIVIDE);
    bool rem = kind == IR_REM;
    u32 mode = (is_signed(t) ? 2u : 0u) | (rem ? 1u : 0u);
    e->spills[i] = call_wide(e, a, hb, &e->divisions, mode);
    e->vinfo[i] = t;
    if (is_signed(t) && !rem) {
        trap_if(e, CC_NE, TRAP_OVERFLOW);
    }
}

static void
overflows_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a, u32 b)
{
    bool s = is_signed(t);
    if (kind == IR_MUL_OVERFLOWS) {
        release_home(e, call_wide(e, a, wide_home(e, b), &e->products, s ? 2 : 1));
        flag_result(e, i, CC_NE);
        return;
    }
    bool sub = kind == IR_SUB_OVERFLOWS;
    u32 hb = wide_home(e, b);
    fetch_wide(e, a, SCRATCH, SCRATCH2);
    alu_home(e, sub ? ALU_SUB : ALU_ADD, SCRATCH, hb);
    alu_home(e, sub ? ALU_SBB : ALU_ADC, SCRATCH2, hb + 8);
    release_home(e, hb);
    flag_result(e, i, s ? CC_O : CC_B);
}

static NOINLINE void
wide_from_float(Emit *e, u32 i, u8 t, u8 from, u32 a)
{
    bool s = is_signed(t);
    bool dbl = bits_of(from) == 64;
    u32 x = take_xmm(e);
    u32 q = take_xmm(e);
    u32 hi = take_reg(e, false);
    u32 lo = take_reg(e, false);
    u32 ra = fetch(e, a, x);
    release(e, a);
    check_float_range(e, ra, from, 128, s);
    move_reg(&e->as, x, ra, true);
    u32 sign = NO_REG;
    if (s) {
        sign = take_reg(e, false);
        rr(&e->as, dbl ? PREFIX_16 : 0, OP_MOVMSK, 0, sign, x, false);
        alu_imm(&e->as, ALU_AND, 0, sign, 1);
        alu_rr(&e->as, ALU_SUB, 1, lo, lo);
        alu_rr(&e->as, ALU_SUB, 1, lo, sign);
        mov_rr(&e->as, 1, sign, lo);
        load_immediate(&e->as, XMM15, dbl ? 0x7FFFFFFFFFFFFFFFull : 0x7FFFFFFFull, from);
        sse(&e->as, OP_PAND, x, XMM15);
    }
    load_immediate(&e->as, q, power_bits(from, -64), from);
    float_op(&e->as, OP_MULS, dbl, q, x);
    float_to_unsigned(e, from, hi, q);
    unsigned_to_float(e, dbl, q, hi);
    load_immediate(&e->as, XMM15, power_bits(from, 64), from);
    float_op(&e->as, OP_MULS, dbl, q, XMM15);
    float_op(&e->as, OP_SUBS, dbl, x, q);
    float_to_unsigned(e, from, lo, x);
    if (s) {
        negate_if(e, lo, hi, sign);
        e->free_int |= 1u << sign;
    }
    keep_wide(e, i, t, lo, hi);
    e->free_int |= 1u << hi | 1u << lo;
    give_xmm(e, x);
    give_xmm(e, q);
}

static void
convert_to_wide(Emit *e, u32 i, u8 kind, u8 t, u32 a)
{
    u8 from = operand_info(e, a);
    if (is_float(from)) {
        wide_from_float(e, i, t, from, a);
        return;
    }
    if (is_wide(from) && kind != IR_NARROW) {
        move_lanes(e, LANES, a);
        e->vinfo[i] = t;
        keep_lanes(e, i);
        return;
    }
    if (is_wide(from)) {
        fetch_wide(e, a, SCRATCH, SCRATCH2);
        test_rr(&e->as, 1, SCRATCH2, SCRATCH2);
        trap_if(e, CC_S, TRAP_RANGE);
        keep_wide(e, i, t, SCRATCH, SCRATCH2);
        return;
    }
    u32 ra = fetch(e, a, SCRATCH);
    release(e, a);
    if (kind == IR_NARROW) {
        test_rr(&e->as, width(from), ra, ra);
        trap_if(e, CC_S, TRAP_RANGE);
    }
    if (width(from)) {
        mov_rr(&e->as, 1, SCRATCH, ra);
    } else {
        extend(&e->as, 32, is_signed(from), SCRATCH, ra);
    }
    if (is_signed(from)) {
        mov_rr(&e->as, 1, SCRATCH2, SCRATCH);
        shift_imm(&e->as, SHIFT_SAR, 1, SCRATCH2, 63);
    } else {
        alu_rr(&e->as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
    }
    keep_wide(e, i, t, SCRATCH, SCRATCH2);
}

static NOINLINE void
wide_int(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    switch (kind) {
        case IR_ADD:
        case IR_SUB:
        case IR_ADD_WRAP:
        case IR_SUB_WRAP: add_sub_wide(e, i, kind, t, a, b); break;
        case IR_MUL:
        case IR_MUL_WRAP: multiply_wide(e, i, kind, t, a, b); break;
        case IR_DIV:
        case IR_REM: divide_wide(e, i, kind, t, a, b); break;
        case IR_SHL:
        case IR_SHR: shift_wide(e, i, kind, t, a, b); break;
        case IR_NEG:
        case IR_NEG_WRAP: negate_wide(e, i, kind, t, a); break;
        case IR_EQ:
        case IR_NE:
        case IR_LT:
        case IR_LE:
        case IR_GT:
        case IR_GE: compare_wide(e, i, kind, t, a, b); break;
        case IR_ADD_OVERFLOWS:
        case IR_SUB_OVERFLOWS:
        case IR_MUL_OVERFLOWS: overflows_wide(e, i, kind, t, a, b); break;
        case IR_CONVERT:
        case IR_NARROW:
        case IR_TRUNCATE: convert_to_wide(e, i, kind, t, a); break;
        default: refuse(e, NO_WIDE); break;
    }
}

static NOINLINE void
lanes64(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b)
{
    u8 t = e->info[type];
    u32 scale = t & INFO_SCALE;
    switch (kind) {
        case IR_TOP_BITS: top_bits64(e, i, t, type, a); return;
        case IR_STORE_AT: store_at64(e, a, b); return;
        case IR_ELSE: {
            Open *o = &e->open[e->nopen - 1];
            copy_quarters(e, transfer_home(e), a);
            jump_later(&e->as, &o->ends);
            patch(&e->as, o->skip, here(&e->as));
            o->skip = 0;
            return;
        }
        case IR_EXIT: {
            Open *o = find_open(e, a);
            copy_quarters(e, transfer_home(e), b);
            bool falls = i + 1 < e->fn->count && e->ir->kinds[e->fn->first + i + 1] == IR_END &&
                         o == &e->open[e->nopen - 1];
            if (!falls) {
                jump_later(&e->as, &o->ends);
            }
            return;
        }
        case IR_BITCAST:
            assert(!(a & IR_CONST));
            e->spills[i] = e->spills[a];
            e->vinfo[i] = t;
            return;
        default: break;
    }

    u32 home = new_home64(e);
    switch (kind) {
        case IR_LOAD_AT: load_at64(e, a, home); break;
        case IR_SPLAT:
            splat_lanes(e, scale, a);
            for (u32 q = 0; q < 4; q++) {
                put_quarter(e, LANES, home, q);
            }
            break;
        case IR_SHL:
        case IR_SHR: {
            u32 count = 0;
            bool constant = count_lanes(e, b, 8u << scale, &count);
            for (u32 q = 0; q < 4; q++) {
                quarter_into(e, a, q, LANES);
                shift_kernel(e, kind, t, constant, count);
                put_quarter(e, LANES, home, q);
            }
            release_quarters(e, a);
            break;
        }
        case IR_NEG_WRAP:
        case IR_BIT_NOT:
            for (u32 q = 0; q < 4; q++) {
                quarter_into(e, a, q, XMM15);
                if (kind == IR_BIT_NOT) {
                    move_reg(&e->as, LANES, XMM15, true);
                    not_lanes(e);
                } else {
                    sse(&e->as, OP_PXOR, LANES, LANES);
                    sse(&e->as, LANE_SUB[scale], LANES, XMM15);
                }
                put_quarter(e, LANES, home, q);
            }
            release_quarters(e, a);
            break;
        case IR_LOOKUP: {
            u32 table = take_xmm(e);
            move_lanes(e, table, a);
            for (u32 q = 0; q < 4; q++) {
                quarter_into(e, b, q, XMM15);
                move_reg(&e->as, LANES, table, true);
                lane_kernel(e, kind, t);
                put_quarter(e, LANES, home, q);
            }
            give_xmm(e, table);
            release_quarters(e, b);
            break;
        }
        case IR_END: {
            Open o = e->open[--e->nopen];
            assert(o.kind == IR_BLOCK || o.kind == IR_IF);
            if (o.kind == IR_IF) {
                copy_quarters(e, transfer_home(e), a);
            }
            patch(&e->as, o.ends, here(&e->as));
            for (u32 q = 0; q < 4; q++) {
                load_vector(&e->as, LANES, RSP, (int32_t)(transfer_home(e) + 16 * q));
                put_quarter(e, LANES, home, q);
            }
            break;
        }
        default:
            assert(a != b || (a & IR_CONST));
            for (u32 q = 0; q < 4; q++) {
                quarter_into(e, a, q, LANES);
                quarter_into(e, b, q, XMM15);
                lane_kernel(e, kind, t);
                put_quarter(e, LANES, home, q);
            }
            release_quarters(e, a);
            release_quarters(e, b);
            break;
    }
    e->spills[i] = home;
    e->vinfo[i] = t;
}

static NOINLINE void
lanes(Emit *e, u32 i, u8 kind, u32 type, u32 a, u32 b, const Native *n)
{
    u8 t = e->info[type];
    u32 scale = t & INFO_SCALE;
    if (is_wide(t) && kind >= IR_ADD && kind <= IR_TRUNCATE && kind != IR_AND && kind != IR_OR &&
        kind != IR_XOR && kind != IR_BIT_NOT) {
        wide_int(e, i, kind, type, a, b);
        return;
    }
    if (is_vector64(t) && kind != IR_IF) {
        lanes64(e, i, kind, type, a, b);
        return;
    }
    switch (kind) {
        case IR_LOAD: load_vector(&e->as, LANES, RSP, (int32_t)e->slot_offsets[a]); break;
        case IR_LOAD_AT:
            if (a == e->framed) {
                load_vector(&e->as, LANES, RSP, (int32_t)e->framed_offset);
                e->framed = NO_VALUE;
                break;
            }
            {
                u32 p = fetch(e, a, SCRATCH);
                release(e, a);
                load_vector(&e->as, LANES, p, 0);
            }
            break;
        case IR_SPLAT: splat_lanes(e, scale, a); break;
        case IR_SHL:
        case IR_SHR: {
            u32 count = 0;
            bool constant = count_lanes(e, b, 8u << scale, &count);
            move_lanes(e, LANES, a);
            shift_kernel(e, kind, t, constant, count);
            break;
        }
        case IR_NEG_WRAP:
            move_lanes(e, XMM15, a);
            sse(&e->as, OP_PXOR, LANES, LANES);
            sse(&e->as, LANE_SUB[scale], LANES, XMM15);
            break;
        case IR_BIT_NOT:
            move_lanes(e, LANES, a);
            not_lanes(e);
            break;
        case IR_STORE: {
            u32 r = fetch_lanes(e, b, XMM15);
            store_vector(&e->as, r, RSP, (int32_t)e->slot_offsets[a]);
            return;
        }
        case IR_STORE_AT: {
            u32 r = fetch_lanes(e, b, XMM15);
            if (a == e->framed) {
                store_vector(&e->as, r, RSP, (int32_t)e->framed_offset);
                e->framed = NO_VALUE;
                return;
            }
            u32 p = fetch(e, a, SCRATCH);
            store_vector(&e->as, r, p, 0);
            release(e, a);
            return;
        }
        case IR_TOP_BITS: {
            u32 r = fetch_lanes(e, a, XMM15);
            top_bits_kernel(e, scale, r, result(e, i, e->info[check_top_bits_type(e->c, type)]));
            return;
        }
        case IR_BITCAST: move_lanes(e, LANES, a); break;
        case IR_IF: {
            e->open = grow(e->open, &e->open_cap, e->nopen + 1, sizeof *e->open);
            Open o = { .target = i, .kind = IR_IF, .result = NO_REG };
            if (e->fused == a) {
                spill_all(e);
                skip_unless_flags(&e->as, &o.skip, e->fused_cond);
                e->fused = NO_VALUE;
            } else {
                u32 r = fetch(e, a, SCRATCH);
                release(e, a);
                spill_all(e);
                skip_if_zero(&e->as, &o.skip, r);
            }
            e->open[e->nopen++] = o;
            return;
        }
        case IR_ELSE: {
            Open *o = &e->open[e->nopen - 1];
            move_lanes(e, LANES, a);
            jump_later(&e->as, &o->ends);
            patch(&e->as, o->skip, here(&e->as));
            o->skip = 0;
            return;
        }
        case IR_EXIT: {
            Open *o = find_open(e, a);
            move_lanes(e, LANES, b);
            bool falls = i + 1 < e->fn->count && e->ir->kinds[e->fn->first + i + 1] == IR_END &&
                         o == &e->open[e->nopen - 1];
            if (!falls) {
                jump_later(&e->as, &o->ends);
            }
            return;
        }
        case IR_END: {
            Open o = e->open[--e->nopen];
            assert(o.kind == IR_BLOCK || o.kind == IR_IF);
            if (o.kind == IR_IF) {
                move_lanes(e, LANES, a);
            }
            patch(&e->as, o.ends, here(&e->as));
            break;
        }
        case IR_CALL:
        case IR_CALL_C:
            if (!is_wide(t)) {
                refuse(e, NO_VECTORS);
                return;
            }
            call(e, i, type, a, b, n, kind == IR_CALL ? FIRST_INT_ARG : 0);
            return;
        case IR_RET:
            if (!is_wide(t)) {
                refuse(e, NO_VECTORS);
                return;
            }
            fetch_wide(e, a, RAX, RDX);
            if (i + 1 < e->fn->count) {
                jump_later(&e->as, &e->epilogue);
            }
            return;
        default:
            both_lanes(e, a, b);
            lane_kernel(e, kind, t);
            break;
    }
    e->vinfo[i] = t;
    keep_lanes(e, i);
}

static NOINLINE void
describe_frame(Emit *e, u32 entry)
{
    const IrFunc *fn = e->fn;
    u32 nsaves = (u32)__builtin_popcount(e->saved_int);
    u32 pushes = nsaves + e->context_saved;
    bool record = fn->calls || e->locals + e->spill_max || pushes || e->wide_record;
    if (!record) {
        return;
    }
    u32 pushed = 4 + e->context_saved;
    for (u32 r = 0; r < 16; r++) {
        pushed += (e->saved_int >> r & 1) * (1 + (r >= 8));
    }

    Cfa f = start_frame(e, entry);
    frame_advance(&f, entry + 1);
    frame_cfa_offset(&f, 16);
    frame_saved(&f, DWARF_RBP, 16);
    frame_advance(&f, entry + 4);
    frame_cfa_register(&f, DWARF_RBP);
    frame_advance(&f, entry + pushed);
    u32 below = 16 + 8 * e->context_saved;
    for (u32 r = 0; r < 16; r++) {
        if (e->saved_int >> r & 1) {
            below += 8;
            frame_saved(&f, DWARF_REGS[r], below);
        }
    }
    frame_advance(&f, e->popped);
    frame_remember(&f);
    frame_cfa(&f, DWARF_SP, 8);
    frame_restore(&f, DWARF_RBP);
    if (e->stubs < here(&e->as)) {
        frame_advance(&f, e->stubs);
        frame_recall(&f);
    }
    end_frame(e, f);
}

static NOINLINE void
place_trap_sites(Emit *e)
{
    for (u32 k = 0; k < e->nsites; k++) {
        patch(&e->as, e->sites[k].fixups, here(&e->as));
        mark_row(e, e->sites[k].token);
        trap_kind(&e->as, e->sites[k].kind);
    }
}

static NOINLINE void
place_literals(Assembler *as)
{
    u32 wide = as->wide_literals;
    u32 pad = -here(as) & (wide ? 7 : 3);
    memset(as->at, OP_INT3, pad);
    u32 doubles = here(as) + pad;
    u32 singles = doubles + 8 * wide;
    for (u32 k = 0; k < as->nliterals; k++) {
        const Literal *l = &as->literals[k];
        u32 slot = l->slot & ~WIDE_LITERAL;
        u32 at = l->slot & WIDE_LITERAL ? doubles + 8 * slot : singles + 4 * slot;
        memcpy(as->code + at, &l->bits, 8);
        patch(as, l->fixups, at);
    }
    as->at = as->code + singles + 4 * (as->nliterals - wide);
}

static const u8 ROUTINE_SAVES[] = { RAX, RCX, RDX, RSI, RDI, R8, R9, RBX };

static void
enter_routine(Assembler *as)
{
    for (u32 k = 0; k < sizeof ROUTINE_SAVES; k++) {
        push_reg(as, ROUTINE_SAVES[k]);
    }
    mov_rr(as, 1, RBX, SCRATCH2);
    alu_imm(as, ALU_AND, 0, RBX, 3);
    alu_imm(as, ALU_AND, 1, SCRATCH2, -4);
    rm(as, 0, OP_MOV_R_RM, 1, R8, SCRATCH, 0, false);
    rm(as, 0, OP_MOV_R_RM, 1, R9, SCRATCH, 8, false);
    rm(as, 0, OP_MOV_R_RM, 1, RSI, SCRATCH2, 0, false);
    rm(as, 0, OP_MOV_R_RM, 1, RDI, SCRATCH2, 8, false);
}

static void
leave_routine(Assembler *as, u32 lo, u32 hi, u32 flag)
{
    rm(as, 0, OP_MOV_RM_R, 1, lo, SCRATCH, 0, false);
    rm(as, 0, OP_MOV_RM_R, 1, hi, SCRATCH, 8, false);
    test_rr(as, 1, flag, flag);
    for (u32 k = sizeof ROUTINE_SAVES; k-- > 0;) {
        pop_reg(as, ROUTINE_SAVES[k]);
    }
    put(as, OP_RET);
}

static void
take_signs(Emit *e)
{
    Assembler *as = &e->as;
    mov_rr(as, 1, RAX, R9);
    shift_imm(as, SHIFT_SAR, 1, RAX, 63);
    negate_if(e, R8, R9, RAX);
    mov_rr(as, 1, RAX, RDI);
    shift_imm(as, SHIFT_SAR, 1, RAX, 63);
    negate_if(e, RSI, RDI, RAX);
}

static NOINLINE void
emit_wide_multiply(Emit *e)
{
    Assembler *as = &e->as;
    enter_routine(as);
    alu_rr(as, ALU_XOR, 0, RCX, RCX);
    alu_rr(as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
    u32 plain = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RBX, 2, 1);
    jump_if(as, &plain, CC_E);
    mov_rr(as, 1, SCRATCH2, R9);
    alu_rr(as, ALU_XOR, 1, SCRATCH2, RDI);
    shift_imm(as, SHIFT_SAR, 1, SCRATCH2, 63);
    take_signs(e);
    patch(as, plain, here(as));

    u32 wrap = 0;
    u32 fix = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RBX, 3, 1);
    jump_if(as, &wrap, CC_E);
    u32 one_high = 0;
    test_rr(as, 1, R9, R9);
    jump_if(as, &one_high, CC_E);
    test_rr(as, 1, RDI, RDI);
    jump_if(as, &one_high, CC_E);
    mov_imm(as, RCX, 1, 0);
    patch(as, one_high, here(as));
    mov_rr(as, 1, RAX, R8);
    rr(as, 0, OP_UNARY, 1, 4, RDI, false);
    alu_rr(as, ALU_OR, 1, RCX, RDX);
    mov_rr(as, 1, RDI, RAX);
    mov_rr(as, 1, RAX, R9);
    rr(as, 0, OP_UNARY, 1, 4, RSI, false);
    alu_rr(as, ALU_OR, 1, RCX, RDX);
    alu_rr(as, ALU_ADD, 1, RDI, RAX);
    mov_rr(as, 1, RAX, R8);
    rr(as, 0, OP_UNARY, 1, 4, RSI, false);
    alu_rr(as, ALU_ADD, 1, RDX, RDI);
    rr_imm(as, OP_ALU_IMM8, 1, ALU_ADC, RCX, 0, 1);
    jump_later(as, &fix);

    patch(as, wrap, here(as));
    rr(as, 0, OP_IMUL, 1, RDI, R8, false);
    rr(as, 0, OP_IMUL, 1, R9, RSI, false);
    alu_rr(as, ALU_ADD, 1, RDI, R9);
    mov_rr(as, 1, RAX, R8);
    rr(as, 0, OP_UNARY, 1, 4, RSI, false);
    alu_rr(as, ALU_ADD, 1, RDX, RDI);

    patch(as, fix, here(as));
    u32 done = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RBX, 2, 1);
    jump_if(as, &done, CC_E);
    u32 fits = 0;
    test_rr(as, 1, RDX, RDX);
    jump_if(as, &fits, CC_NS);
    u32 overflow = 0;
    test_rr(as, 1, SCRATCH2, SCRATCH2);
    jump_if(as, &overflow, CC_E);
    mov_rr(as, 1, R9, RDX);
    alu_rr(as, ALU_ADD, 1, R9, R9);
    alu_rr(as, ALU_OR, 1, R9, RAX);
    jump_if(as, &fits, CC_E);
    patch(as, overflow, here(as));
    mov_imm(as, RCX, 1, 0);
    patch(as, fits, here(as));
    negate_if(e, RAX, RDX, SCRATCH2);
    patch(as, done, here(as));
    leave_routine(as, RAX, RDX, RCX);
}

static NOINLINE void
emit_wide_divmod(Emit *e)
{
    Assembler *as = &e->as;
    enter_routine(as);
    alu_rr(as, ALU_XOR, 0, RAX, RAX);
    alu_rr(as, ALU_XOR, 0, RDX, RDX);
    u32 plain = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RBX, 2, 1);
    jump_if(as, &plain, CC_E);
    mov_rr(as, 1, RDX, R9);
    shift_imm(as, SHIFT_SAR, 1, RDX, 63);
    mov_rr(as, 1, RCX, R9);
    alu_rr(as, ALU_XOR, 1, RCX, RDI);
    shift_imm(as, SHIFT_SAR, 1, RCX, 63);
    push_reg(as, RCX);
    push_reg(as, RDX);
    take_signs(e);
    pop_reg(as, RDX);
    pop_reg(as, RAX);
    patch(as, plain, here(as));
    push_reg(as, RBX);
    push_reg(as, RAX);
    push_reg(as, RDX);

    u32 long_divide = 0;
    u32 select = 0;
    test_rr(as, 1, RDI, RDI);
    jump_if(as, &long_divide, CC_NE);
    mov_rr(as, 1, RAX, R9);
    alu_rr(as, ALU_XOR, 0, RDX, RDX);
    rr(as, 0, OP_UNARY, 1, 6, RSI, false);
    mov_rr(as, 1, RCX, RAX);
    mov_rr(as, 1, RAX, R8);
    rr(as, 0, OP_UNARY, 1, 6, RSI, false);
    mov_rr(as, 1, R8, RAX);
    mov_rr(as, 1, R9, RCX);
    mov_rr(as, 1, SCRATCH2, RDX);
    alu_rr(as, ALU_XOR, 0, RBX, RBX);
    jump_later(as, &select);

    patch(as, long_divide, here(as));
    alu_rr(as, ALU_XOR, 0, SCRATCH2, SCRATCH2);
    alu_rr(as, ALU_XOR, 0, RBX, RBX);
    mov_imm(as, RCX, 128, 0);
    u32 loop = here(as);
    shift_imm(as, SHIFT_SHL, 1, R8, 1);
    shift_imm(as, SHIFT_RCL, 1, R9, 1);
    shift_imm(as, SHIFT_RCL, 1, SCRATCH2, 1);
    shift_imm(as, SHIFT_RCL, 1, RBX, 1);
    mov_rr(as, 1, RAX, SCRATCH2);
    mov_rr(as, 1, RDX, RBX);
    alu_rr(as, ALU_SUB, 1, RAX, RSI);
    alu_rr(as, ALU_SBB, 1, RDX, RDI);
    u32 skip = 0;
    jump_if(as, &skip, CC_B);
    mov_rr(as, 1, SCRATCH2, RAX);
    mov_rr(as, 1, RBX, RDX);
    alu_imm(as, ALU_OR, 1, R8, 1);
    patch(as, skip, here(as));
    alu_imm(as, ALU_SUB, 0, RCX, 1);
    jump_back_if(as, loop, CC_NE);

    patch(as, select, here(as));
    pop_reg(as, RDX);
    pop_reg(as, RAX);
    pop_reg(as, RCX);
    u32 quotient = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RCX, 1, 1);
    jump_if(as, &quotient, CC_E);
    mov_rr(as, 1, R8, SCRATCH2);
    mov_rr(as, 1, R9, RBX);
    mov_rr(as, 1, RAX, RDX);
    patch(as, quotient, here(as));
    alu_rr(as, ALU_XOR, 0, RDX, RDX);
    u32 fits = 0;
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RCX, 2, 1);
    jump_if(as, &fits, CC_E);
    rr_imm(as, OP_TEST_RM8_IMM, 0, 0, RCX, 1, 1);
    jump_if(as, &fits, CC_NE);
    test_rr(as, 1, RAX, RAX);
    jump_if(as, &fits, CC_NE);
    mov_rr(as, 1, RDX, R9);
    shift_imm(as, SHIFT_SHR, 1, RDX, 63);
    patch(as, fits, here(as));
    negate_if(e, R8, R9, RAX);
    leave_routine(as, R8, R9, RDX);
}

static u32
finish_function(Emit *e, Code *code)
{
    const IrFunc *fn = e->fn;
    u32 nsaves = (u32)__builtin_popcount(e->saved_int);
    u32 pushes = nsaves + e->context_saved;
    u32 frame = e->locals + e->spill_max;
    frame += (16 - (frame + 8 * pushes) % 16) % 16;
    bool record = fn->calls || frame || pushes || e->wide_record;

    patch(&e->as, e->epilogue, here(&e->as));
    if (nsaves && frame) {
        lea(&e->as, RSP, RBP, -(int32_t)(8 * pushes));
    }
    for (u32 r = 16; r-- > 0;) {
        if (e->saved_int >> r & 1) {
            pop_reg(&e->as, r);
        }
    }
    if (record) {
        put(&e->as, OP_LEAVE);
    }
    e->popped = here(&e->as);
    put(&e->as, OP_RET);
    if (e->products) {
        patch(&e->as, e->products, here(&e->as));
        emit_wide_multiply(e);
    }
    if (e->divisions) {
        patch(&e->as, e->divisions, here(&e->as));
        emit_wide_divmod(e);
    }
    e->stubs = here(&e->as);
    if (UNLIKELY(e->symfile != NULL)) {
        open_stubs(e);
    }

    static_assert(NTRAPS <= 32, "every trap kind needs a bit in `kinds`");
    u32 kinds = 0;
    for (u32 k = 1; k < NTRAPS; k++) {
        kinds |= (u32)(e->traps[k] != 0) << k;
    }
    for (; kinds; kinds &= kinds - 1) {
        u32 k = (u32)__builtin_ctz(kinds);
        patch(&e->as, e->traps[k], here(&e->as));
        trap_kind(&e->as, k);
    }
    if (UNLIKELY(e->symfile != NULL)) {
        place_trap_sites(e);
    }

    if (frame >= FRAME_LIMIT) {
        e->as.error = "a function's frame is larger than 16 MB";
        return 0;
    }
    u32 probe = 0;
    u32 back = 0;
    if (frame >= PROBE_INTERVAL) {
        probe = here(&e->as);
        mov_imm(&e->as, SCRATCH, frame / PROBE_INTERVAL, 0);
        u32 loop = here(&e->as);
        sub_rsp(&e->as, PROBE_INTERVAL);
        touch_stack(&e->as);
        rr(&e->as, 0, OP_GROUP5, 0, 1, SCRATCH, false);
        e->as.at = put_jump(e->as.at, CC_NE);
        e->as.at = put_imm(e->as.at, loop - (here(&e->as) + 4), 4);
        if (frame % PROBE_INTERVAL) {
            sub_rsp(&e->as, frame % PROBE_INTERVAL);
            touch_stack(&e->as);
        }
        e->as.at = put_jump(e->as.at, JUMP);
        back = here(&e->as);
        e->as.at = put_imm(e->as.at, 0, 4);
    }
    if (e->as.nliterals) {
        place_literals(&e->as);
    }

    Code prologue[PROLOGUE_BYTES + 8];
    Assembler pro = { .code = prologue, .at = prologue };
    if (record) {
        push_reg(&pro, RBP);
        mov_rr(&pro, 1, RBP, RSP);
    }
    if (e->context_saved) {
        push_reg(&pro, e->result_at != NO_VALUE ? RSI : RDI);
    }
    for (u32 r = 0; r < 16; r++) {
        if (e->saved_int >> r & 1) {
            push_reg(&pro, r);
        }
    }
    u32 jump = 0;
    if (probe) {
        pro.at = put_jump(pro.at, JUMP);
        jump = here(&pro);
        pro.at = put_imm(pro.at, 0, 4);
    } else if (frame) {
        sub_rsp(&pro, frame);
    }
    u32 k = here(&pro);
    assert(k <= PROLOGUE_BYTES);
    u32 entry = PROLOGUE_BYTES - k;
    memcpy(code + entry, prologue, k);
    if (probe) {
        u32 from = entry + jump;
        u32 rel = probe - (from + 4);
        memcpy(code + from, &rel, 4);
        rel = PROLOGUE_BYTES - (back + 4);
        memcpy(code + back, &rel, 4);
    }
    return entry;
}

enum
{
    WORD_FLOAT = 0x40,
};

static u32
word_count(const Emit *e, u32 type, u32 cls)
{
    if (cls == ARG_PAIR || cls == ARG_WIDE) {
        return 2;
    }
    return cls == ARG_STRUCT ? (u32)((check_type_size(e->c, type) + 7) / 8) : 1;
}

static u32
word_location(const Emit *e, u32 type, u32 cls, u32 at, u32 w)
{
    if (at & STACK_ARG) {
        return at + w;
    }
    if (cls == ARG_FLOAT) {
        return WORD_FLOAT | at;
    }
    if (cls != ARG_STRUCT) {
        return at + w;
    }
    u32 sc = struct_class(e, type);
    u32 ints = (u32)__builtin_popcount((sc >> 2) & ((1u << w) - 1));
    return word_is_int(sc, w) ? (at & 0xFF) + ints : WORD_FLOAT | ((at >> 8) + w - ints);
}

static void
adapter_store(Emit *e, u32 from, u32 slot)
{
    int32_t to = (int32_t)(8 * slot);
    if (from & STACK_ARG) {
        rm(&e->as, 0, OP_MOV_R_RM, 1, SCRATCH, RBP, (int32_t)(16 + 8 * (from & ~STACK_ARG)), false);
        rm(&e->as, 0, OP_MOV_RM_R, 1, SCRATCH, RSP, to, false);
    } else if (from & WORD_FLOAT) {
        rm(&e->as, precision(true), OP_MOVSD_STORE, 0, from & ~WORD_FLOAT, RSP, to, false);
    } else {
        rm(&e->as, 0, OP_MOV_RM_R, 1, INT_ARG_REGS[from], RSP, to, false);
    }
}

static NOINLINE void
emit_adapter(Emit *e, u32 decl, const Native *n)
{
    const u32 *list = param_types(e, decl);
    const u32 *params = list + 1;
    u32 hidden = hidden_result(e, e->c->decls.types[decl]);
    u32 in[3] = { hidden, 0, 0 };
    u32 out[3] = { FIRST_INT_ARG + hidden, 0, 0 };
    for (u32 k = 0; k < list[0]; k++) {
        u32 cls = arg_class(e, params[k]);
        if (cls == ARG_REFUSED || cls == ARG_HALVES) {
            refuse(e, unsupported(e, params[k]));
            return;
        }
        place_param(e, in, params[k], cls);
        place_param(e, out, params[k], cls);
    }
    if (8 * in[2] > ADAPTER_STACK_LIMIT || 8 * out[2] > ADAPTER_STACK_LIMIT) {
        e->as.error = "a callback for C needs over 4064 bytes of stack "
                      "arguments";
        return;
    }

    u32 frame = (8 * out[2] + 15) & ~15u;
    assert(frame || in[2] == 0);
    if (frame) {
        push_reg(&e->as, RBP);
        mov_rr(&e->as, 1, RBP, RSP);
        sub_rsp(&e->as, frame);
    }
    u32 shifted = 0;
    u8 float_from[FLOAT_ARGS];
    u32 int_loads[INT_ARGS] = { 0 };
    u32 float_loads[FLOAT_ARGS] = { 0 };
    memset(float_from, NO_REG, sizeof float_from);
    in[0] = hidden;
    in[1] = in[2] = 0;
    out[0] = FIRST_INT_ARG + hidden;
    out[1] = out[2] = 0;
    for (u32 k = 0; k < list[0]; k++) {
        u32 cls = arg_class(e, params[k]);
        u32 from = place_param(e, in, params[k], cls);
        u32 to = place_param(e, out, params[k], cls);
        for (u32 w = 0; w < word_count(e, params[k], cls); w++) {
            u32 a = word_location(e, params[k], cls, from, w);
            u32 b = word_location(e, params[k], cls, to, w);
            if (b & STACK_ARG) {
                adapter_store(e, a, b & ~STACK_ARG);
            } else if (a & STACK_ARG) {
                *(b & WORD_FLOAT ? &float_loads[b & ~WORD_FLOAT] : &int_loads[b]) = (a & ~STACK_ARG) + 1;
            } else if (b & WORD_FLOAT) {
                float_from[b & ~WORD_FLOAT] = (u8)(a & ~WORD_FLOAT);
            } else {
                assert(b == a + 1 && b < INT_ARGS);
                shifted |= 1u << a;
            }
        }
    }
    for (u32 r = INT_ARGS; r-- > 0;) {
        if (shifted >> r & 1) {
            mov_rr(&e->as, 1, INT_ARG_REGS[r + 1], INT_ARG_REGS[r]);
        }
    }
    for (u32 x = 0; x < FLOAT_ARGS; x++) {
        if (float_from[x] != NO_REG && float_from[x] != x) {
            move_reg(&e->as, x, float_from[x], true);
        }
    }
    for (u32 r = 0; r < INT_ARGS; r++) {
        if (int_loads[r]) {
            rm(&e->as, 0, OP_MOV_R_RM, 1, INT_ARG_REGS[r], RBP, (int32_t)(8 + 8 * int_loads[r]), false);
        }
    }
    for (u32 x = 0; x < FLOAT_ARGS; x++) {
        if (float_loads[x]) {
            rm(&e->as, precision(true), OP_MOVSD_LOAD, 0, x, RBP, (int32_t)(8 + 8 * float_loads[x]), false);
        }
    }
    load_absolute(&e->as, INT_ARG_REGS[hidden], (u64)(uintptr_t)(n->entries + e->c->decls.count));
    if (!frame) {
        jump_through(&e->as, (u64)(uintptr_t)(n->entries + decl));
        return;
    }
    call_through(&e->as, (u64)(uintptr_t)(n->entries + decl));
    put(&e->as, OP_LEAVE);
    u32 popped = here(&e->as);
    put(&e->as, OP_RET);
    if (e->symfile) {
        Cfa f = start_frame(e, 0);
        frame_advance(&f, 1);
        frame_cfa_offset(&f, 16);
        frame_saved(&f, DWARF_RBP, 16);
        frame_advance(&f, 4);
        frame_cfa_register(&f, DWARF_RBP);
        frame_advance(&f, popped);
        frame_cfa(&f, DWARF_SP, 8);
        frame_restore(&f, DWARF_RBP);
        end_frame(e, f);
    }
}
