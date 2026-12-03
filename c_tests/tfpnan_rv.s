# Validates RISC-V floating point NaN results and the fflags invalid-operation (NV) flag.
# RISC-V returns the canonical NaN (0x7fc00000 / 0x7ff8000000000000) for every arithmetic and
# conversion result that is a NaN, and raises NV for signaling NaN inputs and invalid operations.
# Only the NV bit is checked since rvos doesn't model the other exception flags.
# Uses libc printf so the expected values can also be validated on real RISC-V hardware.

.section .rodata
  passString:
   .string "fp nan and fflags.NV test passed\n"

  failString:
   .string "fp nan and fflags.NV test failed at check %ld\n"

# float bit patterns
.equ S_ONE,    0x3f800000
.equ S_TWO,    0x40000000
.equ S_NEGQTR, 0xbe800000
.equ S_ZERO,   0x00000000
.equ S_INF,    0x7f800000
.equ S_NINF,   0xff800000
.equ S_QNAN,   0x7fc00123     # quiet NaN with a payload
.equ S_SNAN,   0x7fa00000     # signaling NaN
.equ S_CNAN,   0x7fc00000     # canonical NaN

# double bit patterns
.equ D_ONE,    0x3ff0000000000000
.equ D_TWO,    0x4000000000000000
.equ D_NEGONE, 0xbff0000000000000
.equ D_ZERO,   0x0000000000000000
.equ D_INF,    0x7ff0000000000000
.equ D_QNAN,   0x7ff8000000000123
.equ D_SNAN,   0x7ff4000000000000
.equ D_CNAN,   0x7ff8000000000000
.equ D_3E9,    0x41e65a0bc0000000
.equ D_I32MAX, 0x41dfffffffc00000  # 2147483647.0
.equ D_2P63,   0x43e0000000000000  # 2^63

.macro LDS freg, bits
    li       t0, \bits
    fmv.w.x  \freg, t0
.endm

.macro LDD freg, bits
    li       t0, \bits
    fmv.d.x  \freg, t0
.endm

# each EXPECT is a numbered check; s1 holds the number of the current check
.macro EXPECT reg, value
    addi     s1, s1, 1
    li       t0, \value
    bne      \reg, t0, test_failed
.endm

.macro EXPECT_NV value
    frflags  t1
    srli     t1, t1, 4
    andi     t1, t1, 1
    EXPECT   t1, \value
.endm

.macro EXPECT_S freg, bits
    fmv.x.w  t1, \freg
    slli     t1, t1, 32
    srli     t1, t1, 32
    EXPECT   t1, \bits
.endm

.macro EXPECT_D freg, bits
    fmv.x.d  t1, \freg
    EXPECT   t1, \bits
.endm

.text
.align 3

.globl main
.type main, @function
main:
    .cfi_startproc
    addi     sp, sp, -32
    sd       ra, 16(sp)
    sd       s1, 24(sp)
    li       s1, 0

    # arithmetic with a quiet NaN input: canonical result, no NV
    fsflags  zero
    LDS      fa0, S_QNAN
    LDS      fa1, S_ONE
    fadd.s   fa2, fa0, fa1
    EXPECT_S fa2, S_CNAN                     # 1
    EXPECT_NV 0                              # 2

    # signaling NaN input: canonical result, NV
    fsflags  zero
    LDS      fa0, S_SNAN
    fadd.s   fa2, fa1, fa0
    EXPECT_S fa2, S_CNAN                     # 3
    EXPECT_NV 1                              # 4

    # inf - inf is invalid
    fsflags  zero
    LDS      fa0, S_INF
    LDS      fa1, S_NINF
    fadd.s   fa2, fa0, fa1
    EXPECT_S fa2, S_CNAN                     # 5
    EXPECT_NV 1                              # 6

    # 0 * inf is invalid
    fsflags  zero
    LDD      fa0, D_ZERO
    LDD      fa1, D_INF
    fmul.d   fa2, fa0, fa1
    EXPECT_D fa2, D_CNAN                     # 7
    EXPECT_NV 1                              # 8

    # 0 / 0 is invalid
    fsflags  zero
    fdiv.d   fa2, fa0, fa0
    EXPECT_D fa2, D_CNAN                     # 9
    EXPECT_NV 1                              # 10

    # 1 / 0 is divide by zero, not invalid
    fsflags  zero
    LDS      fa0, S_ONE
    LDS      fa1, S_ZERO
    fdiv.s   fa2, fa0, fa1
    EXPECT_S fa2, S_INF                      # 11
    EXPECT_NV 0                              # 12

    # quiet NaN payloads don't propagate through fsub.d, and there's no NV
    fsflags  zero
    LDD      fa0, D_QNAN
    LDD      fa1, D_ONE
    fsub.d   fa2, fa1, fa0
    EXPECT_D fa2, D_CNAN                     # 13
    EXPECT_NV 0                              # 14

    # sqrt of a negative is invalid
    fsflags  zero
    LDD      fa0, D_NEGONE
    fsqrt.d  fa2, fa0
    EXPECT_D fa2, D_CNAN                     # 15
    EXPECT_NV 1                              # 16

    # sqrt of a quiet NaN is not
    fsflags  zero
    LDS      fa0, S_QNAN
    fsqrt.s  fa2, fa0
    EXPECT_S fa2, S_CNAN                     # 17
    EXPECT_NV 0                              # 18

    # fma: inf * 0 raises NV even when the addend is a quiet NaN
    fsflags  zero
    LDD      fa0, D_INF
    LDD      fa1, D_ZERO
    LDD      fa2, D_QNAN
    fmadd.d  fa3, fa0, fa1, fa2
    EXPECT_D fa3, D_CNAN                     # 19
    EXPECT_NV 1                              # 20

    # fma: quiet NaN addend alone gives a canonical NaN and no NV
    fsflags  zero
    LDS      fa0, S_ONE
    LDS      fa1, S_TWO
    LDS      fa2, S_QNAN
    fmadd.s  fa3, fa0, fa1, fa2
    EXPECT_S fa3, S_CNAN                     # 21
    EXPECT_NV 0                              # 22

    # fma: signaling NaN addend raises NV
    fsflags  zero
    LDS      fa2, S_SNAN
    fnmsub.s fa3, fa0, fa1, fa2
    EXPECT_S fa3, S_CNAN                     # 23
    EXPECT_NV 1                              # 24

    # feq with a quiet NaN: false, no NV
    fsflags  zero
    LDS      fa0, S_QNAN
    LDS      fa1, S_ONE
    feq.s    a0, fa0, fa1
    EXPECT   a0, 0                           # 25
    EXPECT_NV 0                              # 26

    # feq with a signaling NaN: NV
    fsflags  zero
    LDD      fa0, D_SNAN
    LDD      fa1, D_ONE
    feq.d    a0, fa0, fa1
    EXPECT   a0, 0                           # 27
    EXPECT_NV 1                              # 28

    # flt and fle with a quiet NaN: NV
    fsflags  zero
    LDS      fa0, S_QNAN
    LDS      fa1, S_ONE
    flt.s    a0, fa1, fa0
    EXPECT   a0, 0                           # 29
    EXPECT_NV 1                              # 30

    fsflags  zero
    LDD      fa0, D_QNAN
    LDD      fa1, D_ONE
    fle.d    a0, fa0, fa1
    EXPECT   a0, 0                           # 31
    EXPECT_NV 1                              # 32

    # the flag is raised even when the destination is x0
    fsflags  zero
    feq.d    zero, fa0, fa1                  # quiet NaN: no NV
    EXPECT_NV 0                              # 33
    fle.d    zero, fa0, fa1                  # NV
    EXPECT_NV 1                              # 34

    # fmin/fmax return the non-NaN operand; NV only for a signaling NaN
    fsflags  zero
    LDS      fa0, S_SNAN
    LDS      fa1, S_TWO
    fmin.s   fa2, fa0, fa1
    EXPECT_S fa2, S_TWO                      # 35
    EXPECT_NV 1                              # 36

    fsflags  zero
    LDD      fa0, D_QNAN
    LDD      fa1, D_TWO
    fmax.d   fa2, fa1, fa0
    EXPECT_D fa2, D_TWO                      # 37
    EXPECT_NV 0                              # 38

    # fmin of two NaNs is the canonical NaN
    fsflags  zero
    LDD      fa1, D_QNAN
    fmin.d   fa2, fa0, fa1
    EXPECT_D fa2, D_CNAN                     # 39
    EXPECT_NV 0                              # 40

    # fcvt.s.d and fcvt.d.s: quiet NaN payloads are dropped without NV
    fsflags  zero
    LDD      fa0, D_QNAN
    fcvt.s.d fa1, fa0
    EXPECT_S fa1, S_CNAN                     # 41
    EXPECT_NV 0                              # 42

    fsflags  zero
    LDS      fa0, S_QNAN
    fcvt.d.s fa1, fa0
    EXPECT_D fa1, D_CNAN                     # 43
    EXPECT_NV 0                              # 44

    # and signaling NaNs raise NV
    fsflags  zero
    LDD      fa0, D_SNAN
    fcvt.s.d fa1, fa0
    EXPECT_S fa1, S_CNAN                     # 45
    EXPECT_NV 1                              # 46

    fsflags  zero
    LDS      fa0, S_SNAN
    fcvt.d.s fa1, fa0
    EXPECT_D fa1, D_CNAN                     # 47
    EXPECT_NV 1                              # 48

    # fp -> int: NaN gives the max value and NV
    fsflags  zero
    LDS      fa0, S_QNAN
    fcvt.w.s a0, fa0, rtz
    EXPECT   a0, 0x7fffffff                  # 49
    EXPECT_NV 1                              # 50

    # out of range saturates with NV
    fsflags  zero
    LDD      fa0, D_3E9
    fcvt.w.d a0, fa0, rtz
    EXPECT   a0, 0x7fffffff                  # 51
    EXPECT_NV 1                              # 52

    fsflags  zero
    LDD      fa0, D_NEGONE
    fcvt.wu.d a0, fa0, rtz
    EXPECT   a0, 0                           # 53
    EXPECT_NV 1                              # 54

    fsflags  zero
    LDD      fa0, D_2P63
    fcvt.l.d a0, fa0, rtz
    EXPECT   a0, 0x7fffffffffffffff          # 55
    EXPECT_NV 1                              # 56

    fsflags  zero
    LDS      fa0, S_INF
    fcvt.lu.s a0, fa0, rtz
    EXPECT   a0, -1                          # 57
    EXPECT_NV 1                              # 58

    # in range values don't raise NV, including the exact int32 max and a negative that rounds to 0
    fsflags  zero
    LDD      fa0, D_I32MAX
    fcvt.w.d a0, fa0, rtz
    EXPECT   a0, 0x7fffffff                  # 59
    EXPECT_NV 0                              # 60

    fsflags  zero
    LDS      fa0, S_NEGQTR
    fcvt.wu.s a0, fa0, rtz
    EXPECT   a0, 0                           # 61
    EXPECT_NV 0                              # 62

    # the flag is raised even when the destination is x0
    fsflags  zero
    LDS      fa0, S_QNAN
    fcvt.w.s zero, fa0, rtz
    EXPECT_NV 1                              # 63

    # raw moves and sign injection keep signaling NaNs as-is and don't raise NV
    fsflags  zero
    LDS      fa0, S_SNAN
    fsgnjn.s fa1, fa0, fa0
    EXPECT_S fa1, 0xffa00000                 # 64
    fmv.s    fa2, fa0
    EXPECT_S fa2, S_SNAN                     # 65
    EXPECT_NV 0                              # 66

    # NV is sticky: a valid operation doesn't clear it
    fsflags  zero
    LDD      fa0, D_SNAN
    LDD      fa1, D_ONE
    fadd.d   fa2, fa0, fa1
    fadd.d   fa2, fa1, fa1
    EXPECT_D fa2, D_TWO                      # 67
    EXPECT_NV 1                              # 68

    # fsflags returns the old flags and clears them
    fsflags  a0, zero
    andi     a0, a0, 0x10
    EXPECT   a0, 0x10                        # 69
    EXPECT_NV 0                              # 70

    lla      a0, passString
    call     printf
    li       a0, 0
    j        main_exit

  test_failed:
    lla      a0, failString
    mv       a1, s1
    call     printf
    li       a0, 1

  main_exit:
    ld       ra, 16(sp)
    ld       s1, 24(sp)
    addi     sp, sp, 32
    ret
    .cfi_endproc
