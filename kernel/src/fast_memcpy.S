// Position-independent, leaf, overlap-safe ARM64 memcpy/memmove replacement for ntdll.dll.
// Preserves x18 (Windows TEB), x19..x30, and sp; never issues svc; copied into an anonymous RX
// page so any guest bad-pointer fault unwinds cleanly through Windows SEH instead of host_pc.
.text
.align 4
.global pn_fast_memcpy_start
.global pn_fast_memcpy_end
pn_fast_memcpy_start:
    // x0 = dst, x1 = src, x2 = len
    cbz     x2, .Lret
    cmp     x0, x1
    b.eq    .Lret

    // Overlap check: if (dst - src) < len (unsigned), copy backwards.
    sub     x3, x0, x1
    cmp     x3, x2
    b.lo    .Lbwd

    // Forward copy.
    mov     x3, x0
    cmp     x2, #128
    b.lo    .Lfwd_small
    // Large (>= 1 MiB): streaming prefetch + non-temporal stnp to avoid cache thrashing.
    movz    x5, #0x10, lsl #16    // 1 MiB (1 << 20)
    cmp     x2, x5
    b.hs    .Lfwd_nt

.Lfwd_128:
    ldp     q0, q1, [x1, #0]
    ldp     q2, q3, [x1, #32]
    ldp     q4, q5, [x1, #64]
    ldp     q6, q7, [x1, #96]
    stp     q0, q1, [x3, #0]
    stp     q2, q3, [x3, #32]
    stp     q4, q5, [x3, #64]
    stp     q6, q7, [x3, #96]
    add     x1, x1, #128
    add     x3, x3, #128
    sub     x2, x2, #128
    cmp     x2, #128
    b.hs    .Lfwd_128
    cbz     x2, .Lret
    b       .Lfwd_small

.Lfwd_nt:
    // Align destination only if already 16-byte aligned; otherwise stay on normal stp.
    orr     x5, x3, x1
    tst     x5, #15
    b.ne    .Lfwd_128
.Lfwd_nt_loop:
    prfm    pldl1strm, [x1, #512]
    ldp     q0, q1, [x1, #0]
    ldp     q2, q3, [x1, #32]
    ldp     q4, q5, [x1, #64]
    ldp     q6, q7, [x1, #96]
    stnp    q0, q1, [x3, #0]
    stnp    q2, q3, [x3, #32]
    stnp    q4, q5, [x3, #64]
    stnp    q6, q7, [x3, #96]
    add     x1, x1, #128
    add     x3, x3, #128
    sub     x2, x2, #128
    cmp     x2, #128
    b.hs    .Lfwd_nt_loop
    dmb     ishst
    cbz     x2, .Lret

.Lfwd_small:
    cmp     x2, #16
    b.lo    .Lfwd_lt16
    // Copy overlapping head/tail for 16..127 bytes.
    cmp     x2, #32
    b.hi    .Lfwd_32_127
    ldr     q0, [x1]
    add     x4, x1, x2
    ldr     q1, [x4, #-16]
    str     q0, [x3]
    add     x5, x3, x2
    str     q1, [x5, #-16]
    ret

.Lfwd_32_127:
    cmp     x2, #64
    b.hi    .Lfwd_64_127
    ldp     q0, q1, [x1]
    add     x4, x1, x2
    ldp     q2, q3, [x4, #-32]
    stp     q0, q1, [x3]
    add     x5, x3, x2
    stp     q2, q3, [x5, #-32]
    ret

.Lfwd_64_127:
    ldp     q0, q1, [x1, #0]
    ldp     q2, q3, [x1, #32]
    add     x4, x1, x2
    ldp     q4, q5, [x4, #-64]
    ldp     q6, q7, [x4, #-32]
    stp     q0, q1, [x3, #0]
    stp     q2, q3, [x3, #32]
    add     x5, x3, x2
    stp     q4, q5, [x5, #-64]
    stp     q6, q7, [x5, #-32]
    ret

.Lfwd_lt16:
    tbz     x2, #3, .Lfwd_lt8
    ldr     x4, [x1]
    add     x5, x1, x2
    ldr     x6, [x5, #-8]
    str     x4, [x3]
    add     x7, x3, x2
    str     x6, [x7, #-8]
    ret

.Lfwd_lt8:
    tbz     x2, #2, .Lfwd_lt4
    ldr     w4, [x1]
    add     x5, x1, x2
    ldr     w6, [x5, #-4]
    str     w4, [x3]
    add     x7, x3, x2
    str     w6, [x7, #-4]
    ret

.Lfwd_lt4:
    tbz     x2, #1, .Lfwd_1
    ldrh    w4, [x1]
    add     x5, x1, x2
    ldrb    w6, [x5, #-1]
    strh    w4, [x3]
    add     x7, x3, x2
    strb    w6, [x7, #-1]
    ret

.Lfwd_1:
    ldrb    w4, [x1]
    strb    w4, [x3]
    ret

.Lbwd:
    add     x4, x1, x2
    add     x5, x0, x2
    cmp     x2, #128
    b.lo    .Lbwd_small
.Lbwd_128:
    sub     x4, x4, #128
    sub     x5, x5, #128
    ldp     q0, q1, [x4, #0]
    ldp     q2, q3, [x4, #32]
    ldp     q4, q5, [x4, #64]
    ldp     q6, q7, [x4, #96]
    stp     q0, q1, [x5, #0]
    stp     q2, q3, [x5, #32]
    stp     q4, q5, [x5, #64]
    stp     q6, q7, [x5, #96]
    sub     x2, x2, #128
    cmp     x2, #128
    b.hs    .Lbwd_128
    cbz     x2, .Lret

.Lbwd_small:
    cmp     x2, #16
    b.lo    .Lbwd_lt16
.Lbwd_16:
    sub     x4, x4, #16
    sub     x5, x5, #16
    ldr     q0, [x4]
    str     q0, [x5]
    sub     x2, x2, #16
    cmp     x2, #16
    b.hs    .Lbwd_16
    cbz     x2, .Lret
.Lbwd_lt16:
    // Load remaining 1..15 bytes from start (safe because x4/x5 point to remaining prefix).
    b       .Lfwd_lt16_reset
.Lfwd_lt16_reset:
    mov     x3, x0
    b       .Lfwd_lt16

.Lret:
    ret
pn_fast_memcpy_end:
