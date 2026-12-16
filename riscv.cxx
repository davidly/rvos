/*
    This is a simplistic 64-bit RISC-V emulator.
    Only physical memory is supported.
    The core set of instructions "rv64imadfc" are implemented: integer, multiply/divide, atomic, double, float, compressed
    I tested with a variety of Rust, C, and C++ apps compiled with four different versions of g++ (each exposed different bugs)
    I also tested with the BASIC test suite for my compiler BA, which targets risc-v.
    It's slightly faster than the 400Mhz K210 processor on my AMD 5950x machine.

    Written by David Lee in February 2023

    Useful: https://luplab.gitlab.io/rvcodecjs/#q=c00029f3&abi=false&isa=AUTO
            https://github.com/riscv-non-isa/riscv-elf-psabi-doc/blob/master/riscv-cc.adoc#abi-lp64d
            https://en.wikipedia.org/wiki/Executable_and_Linkable_Format#:~:text=In%20computing%2C%20the%20Executable%20and,shared%20libraries%2C%20and%20core%20dumps.
            https://jemu.oscc.cc/AUIPC
            https://inst.eecs.berkeley.edu/~cs61c/resources/su18_lec/Lecture7.pdf
            https://riscv.org/wp-content/uploads/2019/06/riscv-spec.pdf
*/

#define NOMINMAX // otherwise windows.h overrides things like std::numeric_limits<T>::max()

#include <stdint.h>
#include <inttypes.h>
#include <memory.h>
#include <stdio.h>
#include <stdlib.h>
#include <assert.h>
#include <math.h>
#include <chrono>

#include <djl_128.hxx>
#include <fp_rounding.hxx>
#include <djltrace.hxx>

#include "riscv.hxx"

using namespace std;
using namespace std::chrono;

// conditional move and conditional return instruction extensions

#define USE_DJL_RISCV_EXTENSIONS 0

// set to 1 to use the instruction decompression lookup table
// set to 0 to use the C code or to generate the table

#define USE_RVCTABLE 1

static const uint64_t g_ui64_NAN = 0x7ff8000000000000;

#define MY_NAN ( * (double *) & g_ui64_NAN )

// these instruction types are mostly just useful for debugging

const uint8_t IllType = 0;
const uint8_t UType = 1;
const uint8_t JType = 2;
const uint8_t IType = 3;
const uint8_t BType = 4;
const uint8_t SType = 5;
const uint8_t RType = 6;
const uint8_t CsrType = 7;
const uint8_t R4Type = 8;
const uint8_t ShiftType = 9;
const uint8_t CType = 10; // risc-v extension for cmvxx instructions

static const char instruction_types[] =
{
    '!', 'U', 'J', 'I', 'B', 'S', 'R', 'C', 'r', 's', 'c',
};

static uint32_t g_State = 0;

const uint32_t stateTraceInstructions = 1;
const uint32_t stateEndEmulation = 2;

bool RiscV::trace_instructions( bool t )
{
    bool prev = ( 0 != ( g_State & stateTraceInstructions ) );
    if ( t )
        g_State |= stateTraceInstructions;
    else
        g_State &= ~stateTraceInstructions;
    return prev;
} //trace_instructions

void RiscV::end_emulation() { g_State |= stateEndEmulation; }

// for the 32 opcode_types ( ( opcode >> 2 ) & 0x1f )

static const uint8_t riscv_types[ 32 ] =
{
    IType,   //  0
    IType,   //  1
    CType,   //  2  // risc-v extension for cmvxx instructions
    IType,   //  3
    IType,   //  4
    UType,   //  5
    IType,   //  6
    IllType, //  7
    SType,   //  8
    SType,   //  9
    RType,   //  a // risc-v extension for jrxx instructions
    RType,   //  b
    RType,   //  c
    UType,   //  d
    RType,   //  e
    IllType, //  f
    RType,   // 10
    RType,   // 11
    RType,   // 12
    IllType, // 13
    RType,   // 14
    IllType, // 15
    IllType, // 16
    IllType, // 17
    BType,   // 18
    IType,   // 19
    IllType, // 1a
    JType,   // 1b
    IType,   // 1c
    IllType, // 1d
    IllType, // 1e
    IllType, // 1f
};

#define rm_RNE 0 // Nearest, ties to Even
#define rm_RTZ 1 // Round towards Zero                        trunc()
#define rm_RDN 2 // Round Down (towards)                      floor()
#define rm_RUP 3 // Round Up (towards)                        ceil()
#define rm_RMM 4 // Round to Nearest, ties to Max Magnitude   round_ties_to_max_maagnitude()

const char * get_rm( uint64_t rm )
{
    if ( rm_RNE == rm )
        return "rne";
    if ( rm_RTZ == rm )
        return "rtz";
    if ( rm_RDN == rm )
        return "rdn";
    if ( rm_RUP == rm )
        return "rup";
    return "rmm";
} //get_rm

float set_float_sign( float f, bool sign )
{
    uint32_t val = sign ? ( ( * (uint32_t *) &f ) | 0x80000000 ) : ( ( * (uint32_t *) &f ) & 0x7fffffff );
    return * (float *) &val;
} //set_float_sign

double set_double_sign( double d, bool sign )
{
    uint64_t val = sign ? ( ( * (uint64_t *) &d ) | 0x8000000000000000 ) : ( ( * (uint64_t *) &d ) & 0x7fffffffffffffff );
    return * (double *) &val;
} //set_double_sign

double round_ties_to_max_magnitude( double x )
{
    // If the number is exactly halfway between two integers, round towards the integer with the larger magnitude

    double rounded = round( x );
    if ( 0.5 == fabs( x - rounded ) )
    {
         if ( x > 0 )
             rounded = ceil( x );
         else
             rounded = floor( x );
    }
    return rounded;
} //round_ties_to_max_magnitide

// fflags invalid-operation (NV) support. Signaling NaN checks look at the raw bits because
// converting a float to a double quiets a signaling NaN on every host.

static const uint8_t fflag_NV = 0x10;

static bool is_snan( double d )
{
    uint64_t bits;
    memcpy( &bits, &d, sizeof( bits ) );
    return ( 0x7ff0000000000000 == ( bits & 0x7ff0000000000000 ) ) && ( 0 == ( bits & 0x0008000000000000 ) ) && ( 0 != ( bits & 0x0007ffffffffffff ) );
} //is_snan

static bool is_snan( float f )
{
    uint32_t bits;
    memcpy( &bits, &f, sizeof( bits ) );
    return ( 0x7f800000 == ( bits & 0x7f800000 ) ) && ( 0 == ( bits & 0x00400000 ) ) && ( 0 != ( bits & 0x003fffff ) );
} //is_snan

// Called when an arithmetic result is a NaN. NV is raised when an input is a signaling NaN or when the
// operation itself is invalid (no input is a NaN, as with inf - inf, 0 * inf, 0 / 0, or sqrt of a negative).

template <typename T> static bool nan_result_invalid( T a )
{
    return is_snan( a ) || !isnan( a );
} //nan_result_invalid

template <typename T> static bool nan_result_invalid( T a, T b )
{
    return is_snan( a ) || is_snan( b ) || ( !isnan( a ) && !isnan( b ) );
} //nan_result_invalid

template <typename T> static bool fma_nan_result_invalid( T a, T b, T c )
{
    // inf * 0 raises NV even when the addend is a quiet NaN
    if ( ( isinf( a ) && ( 0 == b ) ) || ( ( 0 == a ) && isinf( b ) ) )
        return true;
    return is_snan( a ) || is_snan( b ) || is_snan( c ) || ( !isnan( a ) && !isnan( b ) && !isnan( c ) );
} //fma_nan_result_invalid

double round_double_from_double( double d, uint64_t rm )
{
    if ( isnan( d ) || isinf( d ) )
        return d;

    if ( rm_RNE == rm )
    {
        double lower = floor( d );
        double fraction = d - lower;
        if ( fraction < 0.5 )
            return lower;
        if ( fraction > 0.5 )
            return lower + 1.0;
        return ( 0.0 == fmod( lower, 2.0 ) ) ? lower : lower + 1.0;
    }
    if ( rm_RTZ == rm )
        return trunc( d );
    if ( rm_RDN == rm )
        return floor( d );
    if ( rm_RUP == rm )
        return ceil( d );
    assert( rm_RMM == rm );
    return round_ties_to_max_magnitude( d );
} //round_double_from_double

template <typename T> T round_int_from_double( double d, uint64_t rm, uint8_t & fflags ) // works for both signed and unsigned integer types
{
    static_assert(std::is_integral<T>::value, "Type must be an integral type.");

    d = round_double_from_double( d, rm );

    if ( isnan( d ) )
    {
        fflags |= fflag_NV;
        return std::numeric_limits<T>::max();
    }

    // the rounded value is valid in [ -2^digits, 2^digits ) for signed types and [ 0, 2^digits ) for unsigned.
    // out-of-range values (including infinities) saturate and raise NV.

    const double limit = ldexp( 1.0, std::numeric_limits<T>::digits );
    const double lower = std::numeric_limits<T>::is_signed ? -limit : 0.0;

    if ( d >= limit )
    {
        fflags |= fflag_NV;
        return std::numeric_limits<T>::max();
    }

    if ( d < lower )
    {
        fflags |= fflag_NV;
        return std::numeric_limits<T>::min();
    }

    return (T) d;
} //round_int_from_double

#pragma warning(disable: 4100)
void RiscV::assert_type( uint8_t t ) { assert( t == riscv_types[ opcode_type ] ); }

static const char * register_names[ 32 ] =
{
    "zero", "ra", "sp",  "gp",  "tp", "t0", "t1", "t2",
    "s0",   "s1", "a0",  "a1",  "a2", "a3", "a4", "a5",
    "a6",   "a7", "s2",  "s3",  "s4", "s5", "s6", "s7",
    "s8",   "s9", "s10", "s11", "t3", "t4", "t5", "t6",
};

static const char * fregister_names[ 32 ] =
{
    "ft0", "ft1", "ft2",  "ft3",  "ft4", "ft5", "ft6",  "ft7",
    "fs0", "fs1", "fa0",  "fa1",  "fa2", "fa3", "fa4",  "fa5",
    "fa6", "fa7", "fs2",  "fs3",  "fs4", "fs5", "fs6",  "fs7",
    "fs8", "fs9", "fs10", "fs11", "ft8", "ft9", "ft10", "ft11",
};

const char * RiscV::reg_name( uint64_t reg )
{
    if ( reg >= 32 )
        return "invalid register";

    return register_names[ reg ];
} //reg_name

const char * RiscV::freg_name( uint64_t reg )
{
    if ( reg >= 32 )
        return "invalid f register";

    return fregister_names[ reg ];
} //freg_name

float RiscV::get_freg_float( uint64_t reg ) const
{
    uint32_t bits = 0x7fc00000; // canonical quiet NaN for an invalid NaN box
    if ( UINT32_MAX == (uint32_t) ( fregs[ reg ].u >> 32 ) )
        bits = (uint32_t) fregs[ reg ].u;
    float result;
    memcpy( &result, &bits, sizeof( result ) );
    return result;
} //get_freg_float

void RiscV::set_freg_float( uint64_t reg, float value )
{
    uint32_t bits;
    memcpy( &bits, &value, sizeof( bits ) );
    fregs[ reg ].u = UINT64_C( 0xffffffff00000000 ) | bits;
} //set_freg_float

static uint64_t classify_float_bits( uint32_t bits )
{
    uint32_t sign = bits >> 31;
    uint32_t exponent = ( bits >> 23 ) & 0xff;
    uint32_t fraction = bits & 0x7fffff;
    if ( 0xff == exponent )
    {
        if ( 0 == fraction ) return sign ? 1 : 0x80;
        return ( fraction & 0x400000 ) ? 0x200 : 0x100;
    }
    if ( 0 == exponent )
    {
        if ( 0 == fraction ) return sign ? 8 : 0x10;
        return sign ? 4 : 0x20;
    }
    return sign ? 2 : 0x40;
}

static uint64_t classify_double_bits( uint64_t bits )
{
    uint64_t sign = bits >> 63;
    uint64_t exponent = ( bits >> 52 ) & 0x7ff;
    uint64_t fraction = bits & UINT64_C( 0xfffffffffffff );
    if ( 0x7ff == exponent )
    {
        if ( 0 == fraction ) return sign ? 1 : 0x80;
        return ( fraction & UINT64_C( 0x8000000000000 ) ) ? 0x200 : 0x100;
    }
    if ( 0 == exponent )
    {
        if ( 0 == fraction ) return sign ? 8 : 0x10;
        return sign ? 4 : 0x20;
    }
    return sign ? 2 : 0x40;
}

static void unhandled_op16( uint16_t x )
{
    printf( "compressed opcode not handled: %04x\n", x );
    tracer.Trace( "compressed opcode not handled: %04x\n", x );
    exit( 1 );
} //unhandled_op16

static bool g_failOnUncompressError = true;

#if USE_RVCTABLE

    #include "rvctable.txt"
    
    uint32_t RiscV::uncompress_rvc( uint16_t x )
    {
        uint32_t op32 = rvc_lookup[ x ];
        if ( 0 == op32 )
            unhandled_op16( x );
    
        return op32;
    } //uncompress_rvc

#else // code, not a table

static uint32_t compose_I( uint32_t funct3, uint32_t rd, uint32_t rs1, uint32_t imm, uint32_t opcode_type )
{
    //if ( g_State & stateTraceInstructions )
    //    tracer.Trace( "  composing I funct3 %02x, rd %x, rs1 %x, imm %d, opcode_type %x\n", funct3, rd, rs1, imm, opcode_type );

    return ( funct3 << 12 ) | ( rd << 7 ) | ( rs1 << 15 ) | ( imm << 20 ) | ( opcode_type << 2 ) | 3;
} //compose_I

static uint32_t compose_R( uint32_t funct3, uint32_t funct7, uint32_t rd, uint32_t rs1, uint32_t rs2, uint32_t opcode_type )
{
    //if ( g_State & stateTraceInstructions )
    //    tracer.Trace( "  composing R funct3 %02x, funct7 %02x, rd %x, rs1 %x, rs2 %x, opcode_type %x\n", funct3, funct7, rd, rs1, rs2, opcode_type );

    return ( funct3 << 12 ) | ( funct7 << 25 ) | ( rd << 7 ) | ( rs1 << 15 ) | ( rs2 << 20 ) | ( opcode_type << 2 ) | 3;
} //compose_R

static uint32_t compose_S( uint32_t funct3, uint32_t rs1, uint32_t rs2, uint32_t imm, uint32_t opcode_type )
{
    //if ( g_State & stateTraceInstructions )
    //    tracer.Trace( "  composing S funct3 %02x, rs1 %x, rs2 %x, imm %d, opcode_type %x\n", funct3, rs1, rs2, imm, opcode_type );

    uint32_t i = ( ( imm << 7 ) & 0xf80 ) | ( ( imm << 20 ) & 0xfe000000 );

    return ( funct3 << 12 ) | ( rs1 << 15 ) | ( rs2 << 20 ) | i | ( opcode_type << 2 ) | 3;
} //compose_S

static uint32_t compose_U( uint32_t rd, uint32_t imm, uint32_t opcode_type )
{
    return ( rd << 7 ) | ( imm << 12 ) | ( opcode_type << 2 ) | 3;
} //compose_U

static uint32_t compose_J( uint32_t offset, uint32_t opcode_type )
{
    //                                            31 30   20 19
    // j itself decodes from upper 20 bits as imm[20|10:1|11|19:12]

    offset = ( ( offset << 11 ) & 0x80000000 ) |
             ( ( offset << 20 ) & 0x7fe00000 ) |
             ( ( offset << 9 )  & 0x00100000 ) |
             ( offset &           0x000ff000 );
    //tracer.Trace( "j offset re-encoded as %x = %d\n", offset, offset );
    return offset | ( opcode_type << 2 ) | 3;
} //compose_J

static uint32_t compose_B( uint32_t funct3, uint32_t rs1, uint32_t rs2, uint32_t imm, uint32_t opcode_type )
{
    // offset 12..1

    uint32_t offset = ( ( imm << 19 ) & 0x80000000 ) | ( ( imm << 20 ) & 0x7e000000 ) |
                      ( ( imm << 7 ) & 0xf00 )       | ( ( imm >> 4 ) & 0x80 );
    //tracer.Trace( "offset before %x and after composing: %x\n", imm, offset );
    return ( funct3 << 12 ) | ( rs1 << 15 ) | ( rs2 << 20 ) | offset | ( opcode_type << 2 ) | 3;
} //compose_B

uint32_t RiscV::uncompress_rvc( uint16_t x )
{
    uint32_t op32 = 0;
    uint16_t op2 = x & 3;
    const uint32_t rprime_offset = 8; // add this to r' to get a final r
    uint16_t p_funct3 = ( x >> 13 ) & 0x7;   // p_ for prime -- the compressed version
    uint16_t bit12 = ( x >> 12 ) & 1;

    if ( g_State & stateTraceInstructions )
        tracer.Trace( "rvc op %04x op2 %d funct3 %d bit12 %d\n", x, op2, p_funct3, bit12 );

    /*
        From https://riscv.org/wp-content/uploads/2019/06/riscv-spec.pdf
        There are many exceptions to these rules.

        Format Meaning           15  14 13  12  11 10 9 8 7  6 5 4 3 2  1 0
        CR Register              funct3         rd/rs1       rs2        op
        CI Immediate             funct3     imm rd/rs1       imm        op
        CSS Stack-relative Store funct3     imm              rs2        op
        CIW Wide Immediate       funct3     imm                  rd     op
        CL Load                  funct3     imm       rs1 x  imm rd     op
        CS Store                 funct3     imm       rs1 x  imm rs2    op
        CB Branch                funct3     offset    rs1    offset     op
        CJ Jump                  funct3     jump-target                 op
    */

    switch ( op2 )
    {
        case 0:
        {
            uint32_t p_imm = ( ( x >> 7 ) & 0x38 ) | ( ( x << 1 ) & 0xc0 );
            uint32_t p_rs1 = ( ( x >> 7 ) & 7 ) + rprime_offset;
            uint32_t p_rdrs2 = ( ( x >> 2 ) & 7 ) + rprime_offset;

            switch( p_funct3 )
            {
                case 0: // c.addi4spn
                {
                    uint32_t amount = ( ( x >> 7 ) & 0x30 ) | ( ( x >> 1 ) & 0x3c0 ) | ( ( x >> 4 ) & 0x4 ) | ( ( x >> 2 ) & 0x8 );
                    //tracer.Trace( "adjusting pointer to sp-offset using addi, amount %d\n", amount );

                    // addi funct3 = 0, rd = p_rdrs2, rs1 = sp, i_imm = amount
                    op32 = compose_I( 0, p_rdrs2, sp, amount, 0x4 );
                    break;
                }
                case 1: // c.fld
                {
                    op32 = compose_I( 3, p_rdrs2, p_rs1, p_imm, 1 );
                    break;
                }
                case 2: // c.lw
                {
                    p_imm = ( ( x >> 7 ) & 0x38 ) | ( ( x >> 4 ) & 0x4 ) | ( ( x << 1 ) & 0x40 );
                    op32 = compose_I( 2, p_rdrs2, p_rs1, p_imm, 0 );
                    break;
                }
                case 3: // c.ld
                {
                    op32 = compose_I( 3, p_rdrs2, p_rs1, p_imm, 0 );
                    break;
                }
                case 4: // reserved
                {
                    break;
                }
                case 5: // c.fsd
                {
                    op32 = compose_S( 3, p_rs1, p_rdrs2, p_imm, 9 );
                    break;
                }
                case 6: // c.sw
                {
                    p_imm = ( ( x >> 7 ) & 0x38 ) | ( ( x >> 4 ) & 0x4 ) | ( ( x << 1 ) & 0x40 );
                    op32 = compose_S( 2, p_rs1, p_rdrs2, p_imm, 8 );
                    break;
                }
                case 7: // c.sd
                {
                    op32 = compose_S( 3, p_rs1, p_rdrs2, p_imm, 8 );
                    break;
                }
            }
            break;
        }
        case 1:
        {
            uint32_t p_imm = (uint32_t) sign_extend( ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x1f ), 5 );
            uint32_t p_rs1rd = ( ( x >> 7 ) & 0x1f );

            switch( p_funct3 )
            {
                case 0: // c.addi
                {
                    op32 = compose_I( 0, p_rs1rd, p_rs1rd, p_imm, 4 );
                    break;
                }
                case 1: // c.addiw
                {
                    op32 = compose_I( 0, p_rs1rd, p_rs1rd, p_imm, 6 );
                    break;
                }
                case 2: // c.li
                {
                    op32 = compose_I( 0, p_rs1rd, zero, p_imm, 4 ); // addi rd, zero, imm
                    break;
                }
                case 3:
                {
                    if ( 2 == p_rs1rd ) // c.addi16sp
                    {
                        uint32_t amount = ( ( x >> 3 ) & 0x200 ) | ( ( x >> 2 ) & 0x10 ) | ( ( x << 1 ) & 0x40 ) |
                                          ( ( x << 4 ) & 0x180 ) | ( ( x << 3 ) & 0x20 );
                        amount = (uint32_t) sign_extend( amount, 9 );
                        op32 = compose_I( 0, sp, sp, amount, 0x4 );
                    }
                    else // c.lui
                    {
                        uint32_t amount = ( ( x << 5 ) & 0x20000 ) | ( ( x << 10 ) & 0x1f000 );
                        amount = (uint32_t) sign_extend( amount, 17 );
                        amount >>= 12;
                        op32 = compose_U( p_rs1rd, amount, 0xd );
                    }
                    break;
                }
                case 4: // many
                {
                    uint16_t funct11_10 = ( x >> 10 ) & 3;
                    p_rs1rd = ( ( x >> 7 ) & 0x7 ) + rprime_offset;
                    uint32_t p_rs2 = ( ( x >> 2 ) & 0x7 ) + rprime_offset;

                    switch ( funct11_10 )
                    {
                        case 0: // c.srli + c.srli64
                        {
                            uint32_t amount = ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x1f );
                            op32 = compose_I( 5, p_rs1rd, p_rs1rd, amount, 4 );
                            break;
                        }
                        case 1: // c.srai + c.srai64
                        {
                            uint32_t amount = ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x1f );
                            amount |= 0x400; // set this bit so it's srai, not srli
                            op32 = compose_I( 5, p_rs1rd, p_rs1rd, amount, 4 );
                            break;
                        }
                        case 2: // c.andi
                        {
                            op32 = compose_I( 7, p_rs1rd, p_rs1rd, p_imm, 4 );
                            break;
                        }
                        case 3:
                        {
                            uint16_t funct6_5 = ( x >> 5 ) & 3;

                            if ( 0 == bit12 )
                            {
                                if ( 0 == funct6_5 ) // c.sub
                                    op32 = compose_R( 0, 0x20, p_rs1rd, p_rs1rd, p_rs2, 0xc );
                                else if ( 1 == funct6_5 ) // c.xor
                                    op32 = compose_R( 4, 0, p_rs1rd, p_rs1rd, p_rs2, 0xc );
                                else if ( 2 == funct6_5 ) // c.or
                                    op32 = compose_R( 6, 0, p_rs1rd, p_rs1rd, p_rs2, 0xc );
                                else if ( 3 == funct6_5 ) // c.and
                                    op32 = compose_R( 7, 0, p_rs1rd, p_rs1rd, p_rs2, 0xc );
                            }
                            else
                            {
                                if ( 0 == funct6_5 ) // c.subw
                                    op32 = compose_R( 0, 0x20, p_rs1rd, p_rs1rd, p_rs2, 0xe );
                                else if ( 1 == funct6_5 ) // c.addw
                                    op32 = compose_R( 0, 0, p_rs1rd, p_rs1rd, p_rs2, 0xe );
                            }
                        }
                    }
                    break;
                }
                case 5: // c.j
                {
                    // j offset. J type. opcode_type 0x1b
                    //                                             12 11 10 8  7 6 5   2
                    // bits 12:2 should be decoded as 12 bits: imm[11|4|9:8|10|6|7|3:1|5]

                    uint32_t offset = ( ( x >> 1 ) & 0x800 ) | ( ( x >> 7 ) & 0x10 ) | ( ( x >> 1 ) & 0x300 ) | ( ( x << 2 ) & 0x400 ) |
                                      ( ( x >> 1 ) & 0x40 )  | ( ( x << 1 ) & 0x80 ) | ( ( x >> 2 ) & 0xe )   | ( ( x << 3 ) & 0x20 );
                    offset = (uint32_t) sign_extend( offset, 11 );
                    op32 = compose_J( offset, 0x1b );
                    break;
                }
                case 6: // c.beqz
                {
                    uint32_t p_rs1 = ( ( x >> 7 ) & 0x7 ) + rprime_offset;
                    uint32_t offset = ( ( x >> 4 ) & 0x100 ) | ( ( x >> 7 ) & 0x18 ) | ( ( x << 1 ) & 0xc0 ) |
                                      ( ( x >> 2 ) & 0x6 )   | ( ( x << 3 ) & 0x20 );
                    offset = (uint32_t) sign_extend( offset, 8 );
                    op32 = compose_B( 0, p_rs1, zero, offset, 0x18 );
                    break;
                }
                case 7: // c.bnez
                {
                    uint32_t p_rs1 = ( ( x >> 7 ) & 0x7 ) + rprime_offset;
                    uint32_t offset = ( ( x >> 4 ) & 0x100 ) | ( ( x >> 7 ) & 0x18 ) | ( ( x << 1 ) & 0xc0 ) |
                                      ( ( x >> 2 ) & 0x6 )   | ( ( x << 3 ) & 0x20 );
                    offset = (uint32_t) sign_extend( offset, 8 );
                    op32 = compose_B( 1, p_rs1, zero, offset, 0x18 );
                    break;
                }
            }
            break;
        }
        case 2:
        {
            uint32_t p_rs1rd = ( ( x >> 7 ) & 0x1f );
            uint32_t p_rs2 = ( ( x >> 2 ) & 0x1f );

            switch( p_funct3 )
            {
                case 0: // c.slli (shamt==0 is the RV128-only c.slli64 encoding; on rv64 it's a reserved
                        // HINT that must still decode as a harmless slli rd, rd, 0, not fault)
                {
                    uint32_t amount = ( ( x >> 7 ) & 0x20 ) | p_rs2;
                    op32 = compose_I( 1, p_rs1rd, p_rs1rd, amount, 4 );
                    break;
                }
                case 1: // c.fldsp
                {
                    uint32_t i = ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x18 ) | ( ( x << 4 ) & 0x1c0 );
                    op32 = compose_I( 3, p_rs1rd, sp, i, 1 );                    
                    break;
                }
                case 2: // c.lwsp
                {
                    uint32_t i = ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x1c ) | ( ( x << 4 ) & 0x0c0 );
                    op32 = compose_I( 2, p_rs1rd, sp, i, 0 );
                    break;
                }
                case 3: // c.ldsp
                {
                    uint32_t i = ( ( x >> 7 ) & 0x20 ) | ( ( x >> 2 ) & 0x18 ) | ( ( x << 4 ) & 0x1c0 );
                    op32 = compose_I( 3, p_rs1rd, sp, i, 0 );
                    break;
                }
                case 4: // several
                {
                    if ( 0 == bit12 )
                    {
                        if ( 0 == p_rs2 ) // c.jr
                            op32 = compose_I( 0, 0, p_rs1rd, 0, 0x19 ); // I type jalr (p_rs1rd) + 0
                        else // c.mv
                            op32 = compose_I( 0, p_rs1rd, p_rs2, 0, 4 ); // add rd, rs, zero
                    }
                    else if ( 0 == p_rs1rd ) // c.ebreak;
                        op32 = 0x00100073;
                    else if ( 0 == p_rs2 ) // c.jalr
                        op32 = compose_I( 0, 1, p_rs1rd, 0, 0x19 ); // always store ra in ra/x1
                    else // c.add
                        op32 = compose_R( 0, 0, p_rs1rd, p_rs1rd, p_rs2, 0xc );
                    break;
                }
                case 5: // c.fsdsp
                {
                    uint32_t p_imm = ( ( x >> 7 ) & 0x38 ) | ( ( x >> 1 ) & 0x1c0 );
                    op32 = compose_S( 3, sp, p_rs2, p_imm, 9 );
                    break;
                }
                case 6: // c.swsp
                {
                    uint32_t p_imm = ( ( x >> 7 ) & 0x3c ) | ( ( x >> 1 ) & 0xc0 );
                    op32 = compose_S( 2, sp, p_rs2, p_imm, 8 );
                    break;
                }
                case 7: // c.sdsp
                {
                    uint32_t p_imm = ( ( x >> 7 ) & 0x38 ) | ( ( x >> 1 ) & 0x1c0 );
                    op32 = compose_S( 3, sp, p_rs2, p_imm, 8 );
                    break;
                }
            }
            break;
        }
        default:
        {
            assert( !"opcode does not appear to be compressed\n" );
            break;
        }
    }

    if ( 0 == op32 && g_failOnUncompressError )
        unhandled_op16( x );

    return op32;
} //uncompress_rvc

#endif // use code for rvc decompression, not a table

bool RiscV::generate_rvc_table( const char * path )
{
    g_failOnUncompressError = false;

    FILE * fp = fopen( path, "w" );
    if ( fp )
    {
        fprintf( fp, "static const uint32_t rvc_lookup[65536] = \n{" );

        for ( uint32_t i = 0; i <= 0xffff; i++ )
        {
            if ( 0 == ( i % 16 ) )
                fprintf( fp, "\n  " );

            uint32_t op32 = 0;
            if ( 3 != ( i & 3 ) )
                op32 = uncompress_rvc( (uint16_t) i );

            fprintf( fp, ( 0 == op32 ) ? "%x, " : "0x%x, ", op32 );
        }

        fprintf( fp, "\n};" );
        fclose( fp );
    }
    else
        return false;

    return true;
} //generate_rvc_table

static const char * comparison_types[] =
{
    "eq", "ne", "error-le?", "error-gt?", "lt", "ge", "ltu", "geu", 
};

static const char * cmp_type( uint64_t t )
{
    assert( t < _countof( comparison_types ) );
    return comparison_types[ t ];
} //cmp_type

// Arm64 returns negative NAN in some cases for +-*/ math.
// RISC-V64 always returns positive NAN in these cases.

double do_fsub( double a, double b )
{
    bool ainf = isinf( a );
    bool binf = isinf( b );

    if ( ainf && binf )
    {
        if ( signbit( a ) != signbit( b ) )
            return a;
        return MY_NAN; // msft C will return -nan if this check isn't here
    }

    double result = a - b;
    if ( isnan( result ) ) // never return -NAN
        return MY_NAN;

    return result;
} //do_fsub

double do_fadd( double a, double b )
{
    bool ainf = isinf( a );
    bool binf = isinf( b );

    if ( ainf && binf )
    {
        if ( signbit( a ) == signbit( b ) )
            return a;
        return MY_NAN; // msft C will return -nan if this check isn't here
    }

    if ( isnan( a ) )
        return MY_NAN;

    if ( isnan( b ) )
        return MY_NAN;

    if ( ainf )
        return a;

    if ( binf )
        return b;

    return a + b;
} //do_fadd

double do_fmul( double a, double b )
{
    if ( isnan( a ) )
        return MY_NAN;

    if ( isnan( b ) )
        return MY_NAN;

    bool ainf = isinf( a );
    bool binf = isinf( b );
    bool azero = ( 0.0 == a );
    bool bzero = ( 0.0 == b );

    if ( ( ainf && bzero ) || ( azero && binf ) )
        return MY_NAN;

    if ( ainf || binf )
        return set_double_sign( INFINITY, signbit( a ) != signbit( b ) );

    if ( azero || bzero )
        return set_double_sign( 0.0, signbit( a ) != signbit( b ) );

    return a * b;
} //do_fmul

double do_fdiv( double a, double b )
{
    if ( isnan( a ) )
        return MY_NAN;

    if ( isnan( b ) )
        return MY_NAN;

    bool ainf = isinf( a );
    bool binf = isinf( b );
    bool azero = ( 0.0 == a );
    bool bzero = ( 0.0 == b );

    if ( ( ainf && binf ) || ( azero && bzero ) )
        return MY_NAN;

    if ( ainf )
        return set_double_sign( INFINITY, signbit( a ) != signbit( b ) );

    if ( binf || azero )
        return set_double_sign( 0.0, signbit( a ) != signbit( b ) );

    return a / b;
} //do_fdiv

// RISC-V hardware returns the canonical NaN for every arithmetic and conversion result
// that is a NaN (unlike Arm64/x86, which propagate payloads or use a negative default NaN)

static double canonical_nan_d( double d )
{
    return isnan( d ) ? MY_NAN : d;
} //canonical_nan_d

static float canonical_nan_f( float f )
{
    if ( !isnan( f ) )
        return f;
    uint32_t bits = 0x7fc00000;
    memcpy( &f, &bits, sizeof( f ) );
    return f;
} //canonical_nan_f

// Every instruction that rounds has a rounding mode in funct3. 7 means use the one in csr_frm, which fesetround() sets.

static fp_round_mode fp_mode( uint64_t funct3, uint8_t frm )
{
    uint64_t rm = ( 7 == funct3 ) ? frm : funct3;
    if ( rm_RTZ == rm )
        return fp_round_zero;
    if ( rm_RDN == rm )
        return fp_round_down;
    if ( rm_RUP == rm )
        return fp_round_up;
    if ( rm_RMM == rm )
        return fp_round_nearest_away;
    return fp_round_nearest;
} //fp_mode

static float narrow_to_float( double d, fp_round_mode mode )
{
    return ( fp_round_nearest == mode ) ? (float) d : round_narrow( d, (float) d, mode );
} //narrow_to_float

template <typename T> static T from_int64( int64_t value, fp_round_mode mode )
{
    return ( fp_round_nearest == mode ) ? (T) value : round_from_int64<T>( value, 0, mode );
} //from_int64

template <typename T> static T from_uint64( uint64_t value, fp_round_mode mode )
{
    return ( fp_round_nearest == mode ) ? (T) value : round_from_uint64<T>( value, false, 0, mode );
} //from_uint64

static float do_fma_s( float a, float b, float c, fp_round_mode mode, uint8_t & fflags )
{
    if ( fp_is_finite( a ) && fp_is_finite( b ) && !isnan( c ) )
        return fused_muladd( c, a, b, mode ); // never a NaN

    float result = fmaf( a, b, c );
    if ( isnan( result ) )
    {
        if ( fma_nan_result_invalid( a, b, c ) )
            fflags |= fflag_NV;
        return canonical_nan_f( result );
    }
    return result;
} //do_fma_s

static double do_fma_d( double a, double b, double c, fp_round_mode mode, uint8_t & fflags )
{
    if ( fp_is_finite( a ) && fp_is_finite( b ) && !isnan( c ) )
        return fused_muladd( c, a, b, mode ); // never a NaN

    double result = fma( a, b, c );
    if ( isnan( result ) )
    {
        if ( fma_nan_result_invalid( a, b, c ) )
            fflags |= fflag_NV;
        return MY_NAN;
    }
    return result;
} //do_fma_d

// add, sub, mul, and div. single-precision math is done in double then narrowed.

static float arith_s( double ( * op )( double, double ), float ( * round_op )( float, float, float, fp_round_mode ), float a, float b, fp_round_mode mode, uint8_t & fflags )
{
    float result = (float) op( a, b );
    if ( isnan( result ) && nan_result_invalid( a, b ) )
        fflags |= fflag_NV;
    return ( fp_round_nearest == mode ) ? result : round_op( a, b, result, mode );
} //arith_s

static double arith_d( double ( * op )( double, double ), double ( * round_op )( double, double, double, fp_round_mode ), double a, double b, fp_round_mode mode, uint8_t & fflags )
{
    double result = op( a, b );
    if ( isnan( result ) && nan_result_invalid( a, b ) )
        fflags |= fflag_NV;
    return ( fp_round_nearest == mode ) ? result : round_op( a, b, result, mode );
} //arith_d

double do_fmin( double a, double b )
{
    if ( ( 0.0 == a ) && ( 0.0 == b ) )
    {
        if ( signbit( a ) )
            return a;
        return b;
    }

    bool anan = isnan( a );
    bool bnan = isnan( b );

    if ( anan && bnan )
        return MY_NAN; // canonical NAN in this case

    if ( anan )
        return b;

    if ( bnan )
        return a;

    return get_min( a, b );
} //do_fmin

double do_fmax( double a, double b )
{
    if ( ( 0.0 == a ) && ( 0.0 == b ) )
    {
        if ( signbit( a ) )
            return b;
        return a;
    }

    bool anan = isnan( a );
    bool bnan = isnan( b );

    if ( anan && bnan )
        return MY_NAN; // canonical NAN in this case

    if ( anan )
        return b;

    if ( bnan )
        return a;

    return get_max( a, b );
} //do_fmax

#if defined( __GNUC__ ) && !defined( __APPLE__ ) && !defined( __clang__ )     // bogus warning in g++ (Ubuntu 11.4.0-1ubuntu1~22.04) 11.4.0
#pragma GCC diagnostic ignored "-Wformat="
#endif

void RiscV::trace_state()
{
    uint8_t optype = riscv_types[ opcode_type ];

    static const char * previous_symbol = 0;
    uint64_t offset;
    const char * symbol_name = emulator_symbol_lookup( pc, offset );
    if ( symbol_name == previous_symbol )
        symbol_name = "";
    else
        previous_symbol = symbol_name;

    char symbol_offset[40];
    symbol_offset[ 0 ] = 0;

    if ( 0 != symbol_name[ 0 ] )
    {
        if ( 0 != offset )
            snprintf( symbol_offset, _countof( symbol_offset ), " + %" PRIx64, offset );
        strcat( symbol_offset, "\n            " );
    }

    static char reg_string[ 32 * 32 ];
    reg_string[ 0 ] = 0;
    int len = 0;
    for ( int r = 3; r <= 31; r++ ) // skip over zero, ra, and sp
        if ( 0 != regs[ r ] )
            len += snprintf( & reg_string[ len ], 32, "%s:%" PRIx64 " ", register_names[ r ], regs[ r ] );

    tracer.Trace( "pc %8llx %s%s op %8llx %sra:%llx sp:%llx => ", pc, symbol_name, symbol_offset, op, reg_string, regs[ ra ], regs[ sp ] );

    switch ( optype )
    {
        case IllType:
        {
            tracer.Trace( "illegal optype!\n" );
            break;
        }
        case UType:
        {
            decode_U();
            if ( 0x5 == opcode_type )
                tracer.Trace( "auipc %s, %lld  # %llx\n", reg_name( rd ), ( (uint64_t) u_imm << 12 ), pc + ( (uint64_t) u_imm << 12 ) );
            else if ( 0xd == opcode_type )
                tracer.Trace( "lui %s, %lld  # %llx\n", reg_name( rd ), (uint64_t) u_imm << 12, (uint64_t) u_imm << 12 );
            break;
        }
        case JType:
        {
            decode_J();
            if ( 0x1b == opcode_type )
                tracer.Trace( "jal %lld # %8llx\n", j_imm_u, pc + j_imm_u );
            break;
        }
        case IType:
        {
            decode_I();
            //tracer.Trace( "\ni_imm %llx, i_imm_u %llx, rs1 %s, funct3 %llx, rd %s\n", i_imm, i_imm_u, reg_name( rs1 ), funct3, reg_name( rd ) );
            if ( 0x0 == opcode_type )
            {
                switch( funct3 )
                {
                    case 0: tracer.Trace( "lb %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                    case 1: tracer.Trace( "lh %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                    case 2: tracer.Trace( "lw %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                    case 3: tracer.Trace( "ld %s, %lld(%s)  # %lld(%llx)\n", reg_name( rd ), i_imm, reg_name( rs1 ), i_imm, regs[ rs1 ] ); break;
                    case 4: tracer.Trace( "lbu %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                    case 5: tracer.Trace( "lhu %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                    case 6: tracer.Trace( "lwu %s, %lld(%s)\n", reg_name( rd ), i_imm, reg_name( rs1 ) ); break;
                }
            }
            else if ( 1 == opcode_type )
            {
                if ( 2 == funct3 )
                    tracer.Trace( "flw %s, %lld(%s)  # %.2f\n", freg_name( rd ), i_imm, reg_name( rs1 ), getfloat( i_imm + regs[ rs1 ] ) );
                else if ( 3 == funct3 )
                    tracer.Trace( "fld %s, %lld(%s)  # %.2lf\n", freg_name( rd ), i_imm, reg_name( rs1 ), getdouble( i_imm + regs[ rs1 ] ) );
            }
            else if ( 3 == opcode_type )
            {
                if ( 0 == funct3 || 1 == funct3 )
                    tracer.Trace( "fence\n" );
            }
            else if ( 4 == opcode_type )
            {
                decode_I_shift();

                switch( funct3 )
                {
                    case 0: tracer.Trace( "addi %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                    case 1: tracer.Trace( "slli %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_shamt6 ); break;
                    case 2: tracer.Trace( "slti %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                    case 3: tracer.Trace( "sltiu %s, %s, %llu\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                    case 4: tracer.Trace( "xori %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                    case 5:
                    {
                        if ( 0 == i_top2 )
                            tracer.Trace( "srli %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_shamt6 );
                        else if ( 1 == i_top2 )
                            tracer.Trace( "srai %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_shamt6 );
                        break;
                    }
                    case 6: tracer.Trace( "ori %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                    case 7: tracer.Trace( "andi %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm ); break;
                }
            }
            else if ( 6 == opcode_type )
            {
                decode_I_shift();

                if ( 0 == funct3 )
                {
                    uint32_t x = (uint32_t) ( ( 0xffffffff & regs[ rs1 ] ) + i_imm );
                    uint64_t ext = sign_extend( x, 31 );
                    tracer.Trace( "addiw %s, %s, %lld  # %d + %d = %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm, regs[ rs1 ], i_imm, ext );
                }
                else if ( 1 == funct3 )
                {
                    if ( 0 == i_top2 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ];
                        tracer.Trace( "slliw %s, %s, %lld  # %llx << %lld\n", reg_name( rd ), reg_name( rs1 ), i_shamt5, (uint64_t) val, i_shamt5 );
                    }
                }
                else if ( 5 == funct3 )
                {
                    if ( 0 == i_top2 )
                        tracer.Trace( "srliw %s, %s, %lld  # %llx >> %lld = %x\n", reg_name( rd ), reg_name( rs1 ), i_shamt5, regs[ rs1 ], i_shamt5,
                                      ( ( 0xffffffff & regs[ rs1 ] ) >> i_shamt5 )  );
                    else if ( 1 == i_top2 )
                        tracer.Trace( "sraiw %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_shamt5  );
                }
            }
            else if ( 0x19 == opcode_type )
            {
                if ( 0 == funct3 )
                    tracer.Trace( "jalr %s, %s, %lld\n", reg_name( rd ), reg_name( rs1 ), i_imm );
            }
            else if ( 0x1c == opcode_type )
            {
                uint64_t csr = i_imm_u;

                // funct3
                //    000  system (ecall / ebreak / sfence / hfence)
                //    001  csrrw write csr
                //    010  csrrs read csr
                //    011  csrrc clear bits in csr
                //    101  csrrwi write csr immediate
                //    110  csrrsi set bits in csr immediate
                //    111  csrrci clear bits in csr immediate

                if ( 0 == funct3 ) // system
                {
                    if ( 0x73 == op ) 
                        tracer.Trace( "ecall\n" );
                    else if ( 0x100073 == op )
                        tracer.Trace( "ebreak\n" );
                    else
                        tracer.Trace( "unknown system e instruction\n" );
                }
                else if ( 1 == funct3 ) // write csr
                {
                    if ( 1 == csr )
                        tracer.Trace( "csrrw %s, fflags, %s  # read fp exception flags\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 2 == csr )
                        tracer.Trace( "csrrw %s, frm, %s  # read fp rounding mode\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xc00 == csr )
                        tracer.Trace( "csrrw %s, cycle, %s\n", reg_name( rd ), reg_name( rs1 ) );
                    else
                        tracer.Trace( "csrrw unknown\n" );
                }
                else if ( 2 == funct3 ) // read csr
                {
                    if ( 1 == csr )
                        tracer.Trace( "csrrs %s, fflags, %s  # read fp exception flags\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 2 == csr )
                        tracer.Trace( "csrrs %s, frm, %s  # read fp rounding mode\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x100 == csr )
                        tracer.Trace( "csrrs %s, sstatus, %s  # supervisor status\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x104 == csr )
                        tracer.Trace( "csrrs %s, sie, %s  # supervisor interrupt-enable\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x105 == csr )
                        tracer.Trace( "csrrs %s, stvec, %s  # supervisor trap handler base address\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x140 == csr )
                        tracer.Trace( "csrrs %s, sscratch, %s  # supervisor scratch register for trap handlers\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x141 == csr )
                        tracer.Trace( "csrrs %s, sepc, %s  # supervisor exception program counter\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x142 == csr )
                        tracer.Trace( "csrrs %s, scause, %s  # supervisor trap cause\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x143 == csr )
                        tracer.Trace( "csrrs %s, stval, %s  # supervisor bad address or instruction\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x180 == csr )
                        tracer.Trace( "csrrs %s, satp, %s  # supervisor adress translation and protection\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x302 == csr )
                        tracer.Trace( "csrrs %s, medeleg, %s  # machine exception delegation\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x303 == csr )
                        tracer.Trace( "csrrs %s, mideleg, %s  # machine interrupt delegation\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x304 == csr )
                        tracer.Trace( "csrrs %s, mie, %s  # machine interrupt-enable\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x305 == csr )
                        tracer.Trace( "csrrs %s, mtvec, %s  # machine trap-handler base addess\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x306 == csr )
                        tracer.Trace( "csrrs %s, mcounteren, %s  # machine counter enable\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x340 == csr )
                        tracer.Trace( "csrrs %s, mscratch, %s  # machine scratch for trap handlers\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0x341 == csr )
                        tracer.Trace( "csrrs %s, mepc, %s  # machine exception program counter\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xb00 == csr )
                        tracer.Trace( "csrrs %s, mcycle, %s  # rdmcycle read machine cycle counter\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xb02 == csr )
                        tracer.Trace( "csrrs %s, minstret, %s  # rdminstret read machine instrutions retired\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xc00 == csr )
                        tracer.Trace( "csrrs %s, cycle, %s  # rdcycle read cycle counter\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xc01 == csr )
                        tracer.Trace( "csrrs %s, time, %s  # rdtime read time\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xc02 == csr )
                        tracer.Trace( "csrrs %s, instret, %s  # rdinstret read instrutions retired\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xf11 == csr ) // mvendorid vendor
                        tracer.Trace( "csrrs %s, mvendorid, %s  # vendor id\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xf12 == csr ) // marchid architecture
                        tracer.Trace( "csrrs %s, marchid, %s  # architecture id\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 0xf13 == csr ) // mimpid implementation
                        tracer.Trace( "csrrs %s, mimpid, %s  # implementation id\n", reg_name( rd ), reg_name( rs1 ) );
                    else
                        tracer.Trace( "csrrs unknown\n" );
                }
                else if ( 6 == funct3 ) // set bits in csr immediate
                {
                    if ( 1 == csr )
                        tracer.Trace( "csrrsi %s, fflags, %d  # set fp crs flags\n", reg_name( rd ), rs1 );
                    else
                        tracer.Trace( "unknown csr set bit instruction\n" );
                }
            }
            break;
        }
        case BType:
        {
            decode_B();
            if ( 0x18 == opcode_type )
                tracer.Trace( "b%s %s, %s, %lld  # %8llx\n", cmp_type( funct3 ), reg_name( rs1 ), reg_name( rs2 ), b_imm, pc + b_imm );
            break;
        }
        case SType:
        {
            decode_S();
            //tracer.Trace( "s_imm %llx, rs2 %s, rs1 %s, funct3 %llx\n", s_imm, reg_name( rs2 ), reg_name( rs1 ), funct3 );

            if ( 8 == opcode_type )
            {
                if ( 0 == funct3 )
                    tracer.Trace( "sb %s, %lld(%s)  #  %2llx, %lld(%llx)\n", reg_name( rs2 ), s_imm, reg_name( rs1 ), (uint64_t) (uint8_t) regs[ rs2 ], s_imm, regs[ rs1 ] );
                else if ( 1 == funct3 )
                    tracer.Trace( "sh %s, %lld(%s)  #  %4llx, %lld(%llx)\n", reg_name( rs2 ), s_imm, reg_name( rs1 ), (uint64_t) (uint16_t) regs[ rs2 ], s_imm, regs[ rs1 ] );
                else if ( 2 == funct3 )
                    tracer.Trace( "sw %s, %lld(%s)\n", reg_name( rs2 ), s_imm, reg_name( rs1 ) );
                else if ( 3 == funct3 )
                    tracer.Trace( "sd %s, %lld(%s)  # %lld(%llx)\n", reg_name( rs2 ), s_imm, reg_name( rs1 ), s_imm, regs[ rs1 ] );
            }
            else if ( 9 == opcode_type )
            {
                if ( 2 == funct3 )
                    tracer.Trace( "fsw %s, %lld(%s)  # %.2f\n", freg_name( rs2 ), s_imm, reg_name( rs1 ), get_freg_float( rs2 ) );
                else if ( 3 == funct3 )
                    tracer.Trace( "fsd %s, %lld(%s), # %.2lf\n", freg_name( rs2 ), s_imm, reg_name( rs1 ), fregs[ rs2 ].d );
            }
            break;
        }
        case ShiftType:
        {
            break;
        }
        case RType:
        {
            decode_R();
            //tracer.Trace( "\nfunct7 %llx, rs2 %llx, rs1 %llx, funct3 %llx, rd %llx\n", funct7, rs2, rs1, funct3, rd );

            if ( 0xa == opcode_type )
            {
                if ( 0 == funct7 )
                    tracer.Trace( "jr%s %s, %s, %s\n", cmp_type( funct3 ), reg_name( rs1 ), reg_name( rs2 ), reg_name( rd ) );
            }
            else if ( 0xb == opcode_type )
            {
                uint32_t top5 = (uint32_t) ( funct7 >> 2 );
                if ( 0 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amoadd.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amoadd.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 1 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amoswap.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amoswap.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 2 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "lr.w %s, (%s)\n", reg_name( rd ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "lr.d %s, (%s)\n", reg_name( rd ), reg_name( rs1 ) );
                }
                else if ( 3 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "sc.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                   else if ( 3 == funct3 )
                        tracer.Trace( "sc.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 4 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amoxor.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amoxor.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 8 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amoor.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amoor.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 0xc == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amoand.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amoand.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 0x10 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amomin.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amomin.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 0x14 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amomax.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amomax.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 0x18 == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amominu.w %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amominu.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
                else if ( 0x1c == top5 )
                {
                    if ( 2 == funct3 )
                        tracer.Trace( "amomaxu.w %s, %s, (%s)  # max( %u, %u )\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ),
                                      (uint32_t) regs[ rs2 ], getui32( regs[ rs1 ] ) );
                    else if ( 3 == funct3 )
                        tracer.Trace( "amomaxu.d %s, %s, (%s)\n", reg_name( rd ), reg_name( rs2 ), reg_name( rs1 ) );
                }
            }
            else if ( 0xc == opcode_type )
            {
                if ( 0 == funct7 )
                {
                    if ( 0 == funct3  )
                        tracer.Trace( "add %s, %s, %s # %llx + %llx\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 1 == funct3  )
                        tracer.Trace( "sll %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 2 == funct3 )
                        tracer.Trace( "slt %s, %s, %s # %lld == %lld < %lld\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ),
                                      (int64_t) regs[rs1] < (int64_t) regs[rs2], regs[rs1], regs[rs2] );
                    else if ( 3 == funct3  )
                        tracer.Trace( "sltu %s, %s, %s # %d == %llu < %llu\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ),
                                      regs[rs1] < regs[rs2], regs[rs1], regs[rs2] );
                    else if ( 4 == funct3  )
                        tracer.Trace( "xor %s, %s, %s # %lld == %llx\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[rs1] ^ regs[rs2], regs[rs1] ^ regs[rs2] );
                    else if ( 5 == funct3  )
                        tracer.Trace( "srl %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 6 == funct3 )
                        tracer.Trace( "or  %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 7 == funct3 )
                        tracer.Trace( "and %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                 }
                 else if ( 1 == funct7 )
                 {
                    if ( 0 == funct3 )
                        tracer.Trace( "mul %s, %s, %s # %llx * %llx\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 1 == funct3 )
                        tracer.Trace( "mulh %s, %s, %s  # %lld * %lld\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 2 == funct3 )
                        tracer.Trace( "mulhsu %s, %s, %s  # %lld * %llu\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 3 == funct3 )
                        tracer.Trace( "mulhu %s, %s, %s  # %llu * %llu\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 4 == funct3 )
                        tracer.Trace( "div %s, %s, %s  # %lld / %lld\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 5 == funct3 )
                        tracer.Trace( "udiv %s, %s, %s  # %llu / %llu\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ] );
                    else if ( 6 == funct3 )
                        tracer.Trace( "rem %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 7 == funct3 )
                        tracer.Trace( "remu %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "sub %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 5== funct3 )
                        tracer.Trace( "sra %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                }
            }
            else if ( 0x0e == opcode_type )
            {
                if ( 0 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        int32_t val = (int32_t) ( 0xffffffff & regs[ rs1 ] ) + (int32_t) ( 0xffffffff & regs[ rs2 ] );
                        uint64_t result = val;
                        tracer.Trace( "addw %s, %s, %s  # %lld + %lld = %lld\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ),
                                      ( 0xffffffff & regs[ rs1 ] ), ( 0xffffffff & regs[ rs2 ] ), result );
                    }
                    else if ( 1 == funct3 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ];
                        uint32_t amount = 0x1f & regs[ rs2 ];
                        uint32_t result = val << amount;
                        uint64_t result64 = (int32_t) result;
                        tracer.Trace( "sllw %s, %s, %s  # %x << %d = %llx\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), val, amount, result64 );
                    }
                    else if ( 5 == funct3 )
                        tracer.Trace( "srlw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                }
                else if ( 1 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        uint32_t x = ( 0xffffffff & regs[ rs1 ] ) * ( 0xffffffff & regs[ rs2 ] );
                        uint64_t ext = (int32_t) x;
                        tracer.Trace( "mulw %s, %s, %s  # %d * %d = %lld\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ), regs[ rs1 ], regs[ rs2 ], ext );
                    }
                    else if ( 4 == funct3 )
                        tracer.Trace( "divw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 5 == funct3 )
                        tracer.Trace( "divuw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 6 == funct3 )
                        tracer.Trace( "remw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 7 == funct3 )
                        tracer.Trace( "remuw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "subw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                    else if ( 5 == funct3 )
                        tracer.Trace( "sraw %s, %s, %s\n", reg_name( rd ), reg_name( rs1 ), reg_name( rs2 ) );
                }
            }
            else if ( 0x10 == opcode_type )
            {
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );

                if ( 0 == fmt )
                {
                    float result = ( get_freg_float( rs1 ) * get_freg_float( rs2 ) ) + get_freg_float( rs3 );
                    tracer.Trace( "fmadd.s %s, %s, %s, %s  # %.2f = %.2f * %.2f + %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ) );
                }
                else if ( 1 == fmt )
                {
                    double result = ( fregs[ rs1 ].d * fregs[ rs2 ].d ) + fregs[ rs3 ].d;
                    tracer.Trace( "fmadd.d %s, %s, %s, %s  # %.2f = %.2f * %.2f + %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d );
                }
            }
            else if ( 0x11 == opcode_type )
            {
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );

                if ( 0 == fmt )
                {
                    float result = ( get_freg_float( rs1 ) * get_freg_float( rs2 ) ) - get_freg_float( rs3 );
                    tracer.Trace( "fmsub.s %s, %s, %s, %s  # %.2f = %.2f * %.2f - %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ) );
                }
                else if ( 1 == fmt )
                {
                    double result = ( fregs[ rs1 ].d * fregs[ rs2 ].d ) - fregs[ rs3 ].d;
                    tracer.Trace( "fmsub.d %s, %s, %s, %s  # %.2f = %.2f * %.2f - %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d );                        
                }
            }
            else if ( 0x12 == opcode_type ) 
            {
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );

                // fnmsub == add rs3

                if ( 0 == fmt )
                {
                    float result = ( -1.0f * ( get_freg_float( rs1 ) * get_freg_float( rs2 ) ) ) + get_freg_float( rs3 );
                    tracer.Trace( "fnmsub.s %s, %s, %s, %s  # %.2f = %.2f * %.2f + %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ) );
                }
                else if ( 1 == fmt )
                {
                    double result = ( -1.0 * ( fregs[ rs1 ].d * fregs[ rs2 ].d ) ) + fregs[ rs3 ].d;
                    tracer.Trace( "fnmsub.d %s, %s, %s, %s  # %.2f = %.2f * %.2f + %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d );                        
                }
            }
            else if ( 0x13 == opcode_type ) 
            {
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );

                // fnmsub == subtract rs3

                if ( 0 == fmt )
                {
                    float result = ( -1.0f * ( get_freg_float( rs1 ) * get_freg_float( rs2 ) ) ) - get_freg_float( rs3 );
                    tracer.Trace( "fnmadd.s %s, %s, %s, %s  # %.2f = %.2f * %.2f - %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ) );
                }
                else if ( 1 == fmt )
                {
                    double result = ( -1.0 * ( fregs[ rs1 ].d * fregs[ rs2 ].d ) ) - fregs[ rs3 ].d;
                    tracer.Trace( "fnmadd.d %s, %s, %s, %s  # %.2f = %.2f * %.2f - %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ), freg_name( rs3 ),
                                  result, fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d );                        
                }
            }
            else if ( 0x14 == opcode_type )
            {
                if ( 0 == funct7 )
                    tracer.Trace( "fadd.s %s, %s, %s  # %.2f = %.2f + %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                  (float) do_fadd( get_freg_float( rs1 ), get_freg_float( rs2 ) ), get_freg_float( rs1 ), get_freg_float( rs2 ) );
                else if ( 1 == funct7 )
                    tracer.Trace( "fadd.d %s, %s, %s  # %.2lf = %.2lf + %.2lf\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                  do_fadd( fregs[ rs1 ].d, fregs[ rs2 ].d ), fregs[ rs1 ].d, fregs[ rs2 ].d );
                else if ( 4 == funct7 )
                    tracer.Trace( "fsub.s %s, %s, %s  # %.2f = %.2f - %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                   (float) do_fsub( get_freg_float( rs1 ), get_freg_float( rs2 ) ), get_freg_float( rs1 ), get_freg_float( rs2 ) );
                else if ( 5 == funct7 )
                    tracer.Trace( "fsub.d %s, %s, %s  # %.2lf = %.2lf - %.2lf\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                   do_fsub( fregs[ rs1 ].d, fregs[ rs2 ].d ), fregs[ rs1 ].d, fregs[ rs2 ].d );
                else if ( 8 == funct7 )
                    tracer.Trace( "fmul.s %s, %s, %s\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) );
                else if ( 9 == funct7 )
                    tracer.Trace( "fmul.d %s, %s, %s  # %.2lf = %.2lf * %.2lf\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                  do_fmul( fregs[ rs1 ].d, fregs[ rs2 ].d ), fregs[ rs1 ].d, fregs[ rs2 ].d );
                else if ( 0xc == funct7 )
                    tracer.Trace( "fdiv.s %s, %s, %s  # %.2f == %.2f / %.2f\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                  get_freg_float( rs1 ) / get_freg_float( rs2 ), get_freg_float( rs1 ), get_freg_float( rs2 ) );
                else if ( 0xd == funct7 )
                    tracer.Trace( "fdiv.d %s, %s, %s  # %.2lf == %.2lf / %.2lf\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ),
                                  do_fdiv( fregs[ rs1 ].d, fregs[ rs2 ].d ), fregs[ rs1 ].d, fregs[ rs2 ].d );
                else if ( 0x10 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        // put rs1's absolute value in rd and use rs2's sign bit
                        float f = set_float_sign( get_freg_float( rs1 ), signbit( get_freg_float( rs2 ) ) ); // fsgnj.s rd, rs1, rs2
                        tracer.Trace( "fsgnj.s %s, %s, %s  # %.2f\n", freg_name( rd), freg_name( rs1) , freg_name( rs2 ), f );
                    }
                    else if ( 1 == funct3 )
                    {
                        // put rs1's absolute value in rd and use opposite of rs2's sign bit
                        float f = set_float_sign( get_freg_float( rs1 ), !signbit( get_freg_float( rs2 ) )); // fsgnjn.s rd, rs1, rs2
                        tracer.Trace( "fsgnjn.s %s, %s, %s  # %.2f\n", freg_name( rd), freg_name( rs1) , freg_name( rs2 ), f );
                    }
                    else if ( 2 == funct3 )
                    {
                        // put rs1's absolute value in rd and use the xor of the two sign bits
                        bool result_negative = ( signbit( get_freg_float( rs1 ) ) ^ signbit( get_freg_float( rs2 ) ) );
                        float f = set_float_sign( get_freg_float( rs1 ), result_negative ); // fsgnjnx.s rd, rs1, rs2
                        tracer.Trace( "fsgnjnx.s %s, %s, %s  # %.2f\n", freg_name( rd), freg_name( rs1) , freg_name( rs2 ), f );
                    }
                }
                else if ( 0x11 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        // put rs1's absolute value in rd and use rs2's sign bit
                        double d = set_double_sign( fregs[ rs1 ].d, signbit( fregs[ rs2 ].d ) ); // fsgnj.d rd, rs1, rs2
                        tracer.Trace( "fsgnj.d %s, %s, %s  # %.2lf\n", freg_name( rd), freg_name( rs1) , freg_name( rs2 ), d );
                    }
                    else if ( 1 == funct3 )
                    {
                        // put rs1's absolute value in rd and use opposite of rs2's sign bit
                        double d = set_double_sign( fregs[ rs1 ].d, !signbit( fregs[ rs2 ].d ) ); // fsgnjn.d rd, rs1, rs2
                        tracer.Trace( "fsgnjn.d %s, %s, %s  # %.2lf\n", freg_name( rd), freg_name( rs1) , freg_name( rs2 ), d );
                    }
                    else if ( 2 == funct3 )
                    {
                        // put rs1's absolute value in rd and use the xor of the two sign bits
                        bool result_negative = ( signbit( fregs[ rs1 ].d ) ^ signbit( fregs[ rs2 ].d ) );
                        double d = set_double_sign( fregs[ rs1 ].d, result_negative ); // fsgnjnx.d rd, rs1, rs2
                        tracer.Trace( "fsgnjnx.d %s, %s, %s  # %.2f\n", freg_name( rd ), freg_name( rs1 ) , freg_name( rs2 ), d );
                    }
                }
                else if ( 0x14 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "fmin.s %s, %s, %s\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) );
                    else if ( 1 == funct3 )
                        tracer.Trace( "fmax.s %s, %s, %s\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) );
                }
                else if ( 0x15 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "fmin.d %s, %s, %s\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) );
                    else if ( 1 == funct3 )
                        tracer.Trace( "fmax.d %s, %s, %s\n", freg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) );
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 1 == rs2 )
                        tracer.Trace( "fcvt.s.d %s, %s\n", freg_name( rd ), freg_name( rs1 ) ); // convert double to single
                }                
                else if ( 0x21 == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fcvt.d.s %s, %s\n", freg_name( rd ), freg_name( rs1 ) ); // convert single to double
                }                
                else if ( 0x2c == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fsqrt.s %s, %s\n", freg_name( rd ), freg_name( rs1 ) );
                }
                else if ( 0x2d == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fsqrt.d %s, %s\n", freg_name( rd ), freg_name( rs1 ) );
                }
                else if ( 0x50 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "fle.s %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // float less than or equal
                    else if ( 1 == funct3 )
                        tracer.Trace( "flt.s %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // float less than
                    else if ( 2 == funct3 )
                        tracer.Trace( "feq.s %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // float eq
                }
                else if ( 0x51 == funct7 )
                {
                    if ( 0 == funct3 )
                        tracer.Trace( "fle.d %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // double less than or equal
                    else if ( 1 == funct3 )
                        tracer.Trace( "flt.d %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // double less than
                    else if ( 2 == funct3 )
                        tracer.Trace( "feq.d %s, %s, %s\n", reg_name( rd ), freg_name( rs1 ), freg_name( rs2 ) ); // double eq
                }                
                else if ( 0x60 == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fcvt.w.s %s, %s, %s  # %ld = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (int32_t) get_freg_float( rs1 ), get_freg_float( rs1 ) ); // float to i32
                    else if ( 1 == rs2 )
                        tracer.Trace( "fcvt.wu.s %s, %s, %s  # %lu = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (uint32_t) get_freg_float( rs1 ), get_freg_float( rs1 ) ); // float to ui32
                    else if ( 2 == rs2 )
                        tracer.Trace( "fcvt.l.s %s, %s, %s  # %lld = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (int64_t) get_freg_float( rs1 ), get_freg_float( rs1 ) ); // float to i64
                    else if ( 3 == rs2 )
                        tracer.Trace( "fcvt.lu.s %s, %s, %s  # %llu = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (uint64_t) get_freg_float( rs1 ), get_freg_float( rs1 ) ); // float to ui64
                }
                else if ( 0x61 == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fcvt.w.d %s, %s, %s  # %lld = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (int64_t) fregs[ rs1 ].d, fregs[ rs1 ].d ); // double to i32
                    else if ( 1 == rs2 )
                        tracer.Trace( "fcvt.wu.d %s, %s, %s  # %llu = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (uint64_t) fregs[ rs1 ].d, fregs[ rs1 ].d ); // double to ui32
                    else if ( 2 == rs2 )
                        tracer.Trace( "fcvt.l.d %s, %s, %s  # %lld = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (int64_t) fregs[ rs1 ].d, fregs[ rs1 ].d ); // double to i64
                    else if ( 3 == rs2 )
                        tracer.Trace( "fcvt.lu.d %s, %s, %s  # %llu = %.2f\n", reg_name( rd ), freg_name( rs1 ), get_rm( funct3 ), (uint64_t) fregs[ rs1 ].d, fregs[ rs1 ].d ); // double to ui64
                }                
                else if ( 0x68 == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fcvt.s.w %s, %s  # %.2f = %d\n", freg_name( rd ), reg_name( rs1 ), (float) regs[ rs1 ], (int32_t) regs[ rs1 ] ); // i32 to float
                    else if ( 1 == rs2 )
                        tracer.Trace( "fcvt.s.wu %s, %s  # %.2f = %u\n", freg_name( rd ), reg_name( rs1 ), (float) regs[ rs1 ], (uint32_t) regs[ rs1 ] ); // u32 to float
                    else if ( 2 == rs2 )
                        tracer.Trace( "fcvt.s.l %s, %s  # %.2f = %lld\n", freg_name( rd ), reg_name( rs1 ), (float) regs[ rs1 ], regs[ rs1 ] ); // i64 to float
                    else if ( 3 == rs2 )
                        tracer.Trace( "fcvt.s.lu %s, %s  # %.2f = %llu\n", freg_name( rd ), reg_name( rs1 ), (float) regs[ rs1 ], regs[ rs1 ] ); // ui64 to float
                }
                else if ( 0x69 == funct7 )
                {
                    if ( 0 == rs2 )
                        tracer.Trace( "fcvt.d.w %s, %s  # %ld = %.2f\n", freg_name( rd ), reg_name( rs1 ), (int32_t) regs[ rs1 ], (double) (int32_t) regs[ rs1 ] );
                    else if ( 1 == rs2 )
                        tracer.Trace( "fcvt.d.wu %s, %s  # %lu = %.2f\n", freg_name( rd ), reg_name( rs1 ), (uint32_t) regs[ rs1 ], (double) (int32_t) regs[ rs1 ] );
                    else if ( 2 == rs2 )
                        tracer.Trace( "fcvt.d.l %s, %s  # %lld = %.2f\n", freg_name( rd ), reg_name( rs1 ), (int64_t) regs[ rs1 ], (double) (int64_t) regs[ rs1 ] );
                    else if ( 3 == rs2 )
                        tracer.Trace( "fcvt.d.lu %s, %s  # %llu = %.2f\n", freg_name( rd ), reg_name( rs1 ), (uint64_t) regs[ rs1 ], (double) (int64_t) regs[ rs1 ] );
                }
                else if ( 0x70 == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        if ( 0 == funct3 )
                            tracer.Trace( "fmv.x.w %s, %s  # %.2f\n", reg_name( rd ), freg_name( rs1 ), get_freg_float( rs1 ) );
                        else if ( 1 == funct3 )
                            tracer.Trace( "fclass.s %s, %s  # %.2f\n", reg_name( rd ), freg_name( rs1 ), get_freg_float( rs1 ) );
                     }
                }
                else if ( 0x71 == funct7 )
                {
                    if ( 0 == rs2 && 0 == funct3 )
                        tracer.Trace( "fmv.x.d %s, %s  # %.2lf\n", reg_name( rd ), freg_name( rs1 ), fregs[ rs1 ].d );
                }
                else if ( 0x78 == funct7 )
                {
                    if ( 0 == rs2 && 0 == funct3 )
                    {
                        float f;
                        memcpy( &f, & regs[ rs1 ], 4 );
                        tracer.Trace( "fmv.w.x %s, %s  # %llx = %.2f\n", freg_name( rd ), reg_name( rs1 ), 0xffffffff & regs[ rs1 ], f ); // copy ui32 to float as-is bit for bit
                    }
                }
                else if ( 0x79 == funct7 )
                {
                    if ( 0 == rs2 && 0 == funct3 )
                    {
                        double d;
                        memcpy( &d, & regs[ rs1 ], 8 );
                        tracer.Trace( "fmv.d.x %s, %s  # %llx = %.2lf\n", freg_name( rd ), reg_name( rs1 ), regs[ rs1 ], d ); // copy ui64 to double as-is bit for bit
                    }
                }
            }
            break;
        }
#if USE_DJL_RISCV_EXTENSIONS
        case CType: // risc-v extension cmvxx instructions
        {
            decode_C();

            int64_t rs1_imm = sign_extend( rs1, 4 );
            int64_t rc2_imm = sign_extend( c_rc2, 4 );

            if ( 0 == c_imm_flags )
                tracer.Trace( "cmv%s %s, %s, %s, %s\n", cmp_type( funct3 ), reg_name( rd ), reg_name( rs1 ), reg_name( c_rc1 ), reg_name( c_rc2 ) );
            else if ( 1 == c_imm_flags )
                tracer.Trace( "cmv%s %s, %lld, %s, %s\n", cmp_type( funct3 ), reg_name( rd ), rs1_imm, reg_name( c_rc1 ), reg_name( c_rc2 ) );
            else if ( 2 == c_imm_flags )
            {
                if ( funct3 >= 6 )
                    tracer.Trace( "cmv%s %s, %s, %s, %llu\n", cmp_type( funct3 ), reg_name( rd ), reg_name( rs1 ), reg_name( c_rc1 ), c_rc2 );
                else
                    tracer.Trace( "cmv%s %s, %s, %s, %lld\n", cmp_type( funct3 ), reg_name( rd ), reg_name( rs1 ), reg_name( c_rc1 ), rc2_imm );
            }
            else // ( 3 == c_imm_flags )
            {
                if ( funct3 >= 6 )
                    tracer.Trace( "cmv%s %s, %lld, %s, %llu\n", cmp_type( funct3 ), reg_name( rd ), rs1_imm, reg_name( c_rc1 ), c_rc2 );
                else
                    tracer.Trace( "cmv%s %s, %lld, %s, %lld\n", cmp_type( funct3 ), reg_name( rd ), rs1_imm, reg_name( c_rc1 ), rc2_imm );
            }
            break;
        }
#else
        case CType: // generic risc-v extensions
        {
            // See the comment in run() about T-Head extension instructions

            if ( 0x01a0000b == op ) // th.sync.i
                tracer.Trace( "th.sync.i\n" );
            else if ( ( 0x02400000 == ( op & 0xfff00000 ) ) && ( 0 == ( op & 0x7ff0 ) ) ) // th.dcache.isw rs1
            {
                uint64_t dcache_rs1 = ( ( op >> 15 ) & 0x1f );
                tracer.Trace( "th.dcache.isw %s\n", reg_name( dcache_rs1 ) );
            }
            else
                tracer.Trace( "unknown risc-v extension\n" );
            break;
        }
#endif
        case CsrType:
            break;
        case R4Type:
            break;
        default:
            break;
    }

#if 0
    tracer.Trace( "float: fs0 %lf, fs1 %lf, fs2 %lf, fs3 %lf, fs4 %lf, fs5 %lf, fa0 %lf, fa5 %lf\n",
                  get_freg_float( fs0 ), get_freg_float( fs1 ), get_freg_float( fs2 ), get_freg_float( fs3 ),
                  get_freg_float( fs4 ), get_freg_float( fs5 ), get_freg_float( fa0 ), get_freg_float( fa5 ) );
    tracer.Trace( "double: fs0 %lf, fs1 %lf, fs2 %lf, fs3 %lf, fs4 %lf, fs5 %lf, fa0 %lf, fa5 %lf\n",
                  fregs[ fs0 ].d, fregs[ fs1 ].d, fregs[ fs2 ].d, fregs[ fs3 ].d, fregs[ fs4 ].d, fregs[ fs5 ].d,
                  fregs[ fa0 ].d, fregs[ fa5 ].d );
    tracer.Trace( "fs0 %#llx, fs1 %#llx, fs2 %#llx, fs3 %#llx, fs4 %#llx, fs5 %#llx, fa0 %#llx, fa5 %#llx\n",
                  fregs[ fs0 ].u, fregs[ fs1 ].u, fregs[ fs2 ].u, fregs[ fs3 ].u,
                  fregs[ fs4 ].u, fregs[ fs5 ].u, fregs[ fa0 ].u, fregs[ fa5 ].u );
#endif
} //trace_state

#ifdef _WIN32
__declspec(noinline)
#endif
void RiscV::unhandled()
{
    printf( "unhandled op %" PRIx64 " optype %" PRIx64 " == %c\n", op, opcode_type, instruction_types[ riscv_types[ opcode_type ] ] );
    printf( "  funct3 %" PRIx64 ", funct7 %" PRIx64 ", rs1 %" PRIx64 ", rs2 %" PRIx64 ", rd %" PRIx64 ", i_imm %" PRIx64 ", u_imm %" PRIx64 ", s_imm %" PRIx64 "\n",
            funct3, funct7, rs1, rs2, rd, (uint64_t) i_imm, (uint64_t) u_imm, (uint64_t) s_imm );
    tracer.Trace( "unhandled op %" PRIx64 " optype %" PRIx64 " == %c\n", op, opcode_type, instruction_types[ riscv_types[ opcode_type ] ] );
    tracer.Trace( "  funct3 %" PRIx64 ", funct7 %" PRIx64 ", rs1 %" PRIx64 ", rs2 %" PRIx64 ", rd %" PRIx64 ", i_imm %" PRIx64 ", u_imm %" PRIx64 ", s_imm %" PRIx64 "\n",
                  funct3, funct7, rs1, rs2, rd, (uint64_t) i_imm, (uint64_t) u_imm, (uint64_t) s_imm );
    printf( "  pc %" PRIx64 ", opcode %x, base %" PRIx64 ", mem_size %" PRIx64 ", stack_top %" PRIx64 ", stack_size %" PRIx64 "\n", pc, getui32( pc ), base, mem_size, stack_top, stack_size );
    tracer.Trace( "  pc %" PRIx64 ", opcode %x, base %" PRIx64 ", mem_size %" PRIx64 ", stack_top %" PRIx64 ", stack_size %" PRIx64 "\n", pc, getui32( pc ), base, mem_size, stack_top, stack_size );
    emulator_hard_termination( *this, "opcode not handled:", op );
} //unhandled

#if defined( RV_FAST_TIER ) && USE_RVCTABLE
    #define USE_FAST_TIER 1
#else
    #define USE_FAST_TIER 0
#endif

#if USE_FAST_TIER

/*
    The fast tier: a compact interpreter loop for the instructions that dominate most apps. It's purely an optimization.

    run() calls run_fast(), which executes instructions until it reaches one it doesn't implement. It then stores pc and
    returns so run() can execute that one instruction (and report it if it's invalid), after which the fast tier resumes.
    Only run() handles tracing, ending emulation, and syscalls, so g_State can't change while the fast tier is running.

    It's faster than the main loop for these reasons:
        * pc and decoded fields are locals in host registers. In the main loop they're members, so each is written to memory.
        * One jump through a table selects the instruction using both the opcode type and funct3.
        * Each instruction ends with its own jump to the next one. Host CPUs predict many jumps better than one shared jump.

    Finding the length of an instruction looks like it'd be better without a branch, but that's much slower. With a branch,
    the host CPU predicts the length and starts on the next instruction before it has read this one.

    There is nothing here that isn't also in run(). To add an instruction, implement it there first. Build with -DRV_NO_FAST_TIER
    to check whether the fast tier is responsible for a bug. Debug builds don't use it, so they validate memory references and
    the stack for every instruction.
*/

// Guest memory is little-endian and may be unaligned

#ifdef TARGET_BIG_ENDIAN
    static always_inlined uint8_t guest_endian( uint8_t x ) { return x; }
    static always_inlined uint16_t guest_endian( uint16_t x ) { return flip_endian16( x ); }
    static always_inlined uint32_t guest_endian( uint32_t x ) { return flip_endian32( x ); }
    static always_inlined uint64_t guest_endian( uint64_t x ) { return flip_endian64( x ); }
#else
    template <typename T> static always_inlined T guest_endian( T x ) { return x; }
#endif

template <typename T> static always_inlined T ld( const uint8_t * p ) { T x; memcpy( &x, p, sizeof( x ) ); return guest_endian( x ); }
template <typename T> static always_inlined void st( uint8_t * p, T x ) { x = guest_endian( x ); memcpy( p, &x, sizeof( x ) ); }

// fields of an instruction. Immediates are sign-extended.

static always_inlined uint32_t op_rd( uint32_t op ) { return ( op >> 7 ) & 0x1f; }
static always_inlined uint32_t op_funct3( uint32_t op ) { return ( op >> 12 ) & 7; }
static always_inlined uint32_t op_rs1( uint32_t op ) { return ( op >> 15 ) & 0x1f; }
static always_inlined uint32_t op_rs2( uint32_t op ) { return ( op >> 20 ) & 0x1f; } // also the shift amount for slliw, srliw, and sraiw
static always_inlined uint32_t op_funct7( uint32_t op ) { return op >> 25; }

static always_inlined int64_t i_imm_of( uint32_t op ) { return (int32_t) op >> 20; }
static always_inlined int64_t u_imm_of( uint32_t op ) { return (int32_t) ( op & 0xfffff000 ); }
static always_inlined int64_t s_imm_of( uint32_t op ) { return ( ( (int32_t) op >> 25 ) * 32 ) | (int32_t) op_rd( op ); }

static always_inlined int64_t b_imm_of( uint32_t op )
{
    return ( ( (int32_t) op >> 31 ) * 4096 ) | (int32_t) ( ( ( op >> 7 ) & 0x1e ) | ( ( op << 4 ) & 0x800 ) | ( ( op >> 20 ) & 0x7e0 ) );
} //b_imm_of

static always_inlined int64_t j_imm_of( uint32_t op )
{
    return ( ( (int32_t) op >> 31 ) * 0x100000 ) | (int32_t) ( ( op & 0xff000 ) | ( ( op >> 9 ) & 0x800 ) | ( ( op >> 20 ) & 0x7fe ) );
} //j_imm_of

static always_inlined uint64_t fast_mulhu( uint64_t a, uint64_t b )
{
    uint64_t high;
    CMultiply128::mul_u64_u64( a, b, &high );
    return high;
} //fast_mulhu

// The functions below return false, without changing anything, for instructions left to run()

template <typename T> always_inlined bool RiscV::fast_atomic( uint32_t op )
{
    uint32_t top5 = op >> 27;
    if ( top5 > 3 )
        return false;

    uint64_t address = regs[ op_rs1( op ) ];
    T src = (T) regs[ op_rs2( op ) ];
    uint8_t * p = membase + address;
    uint64_t result;

    if ( 3 == top5 ) // sc
    {
        bool success = ( sizeof( T ) == reservation_size ) && ( address == reservation_address );
        reservation_size = 0;
        if ( success )
            st<T>( p, src );
        result = success ? 0 : 1;
    }
    else
    {
        T val = ld<T>( p );
        if ( 0 == top5 ) // amoadd
            st<T>( p, (T) ( val + src ) );
        else if ( 1 == top5 ) // amoswap
            st<T>( p, src );
        else // lr
        {
            reservation_address = address;
            reservation_size = sizeof( T );
        }
        result = ( 4 == sizeof( T ) ) ? (uint64_t) (int64_t) (int32_t) val : (uint64_t) val;
    }

    if ( 0 != op_rd( op ) )
        regs[ op_rd( op ) ] = result;
    return true;
} //fast_atomic

// csrrw and csrrs for fflags, frm, and fcsr

always_inlined bool RiscV::fast_float_csr( uint32_t op )
{
    uint32_t csr = op >> 20;
    if ( csr < 1 || csr > 3 )
        return false;

    uint32_t old = ( 1 == csr ) ? csr_fflags : ( 2 == csr ) ? csr_frm : ( ( (uint32_t) csr_frm << 5 ) | csr_fflags );
    uint32_t value = (uint32_t) regs[ op_rs1( op ) ];
    if ( 2 == op_funct3( op ) )
        value |= old;

    if ( 2 != csr )
        csr_fflags = (uint8_t) ( value & 0x1f );
    if ( 1 != csr )
        csr_frm = (uint8_t) ( ( ( 2 == csr ) ? value : ( value >> 5 ) ) & 7 );

    if ( 0 != op_rd( op ) )
        regs[ op_rd( op ) ] = old;
    return true;
} //fast_float_csr

// Arithmetic is just for results that round to nearest and aren't NaN, so fflags isn't affected

always_inlined bool RiscV::fast_float( uint32_t op )
{
    uint32_t funct3 = op_funct3( op );
    uint32_t funct7 = op_funct7( op );
    uint32_t rd = op_rd( op );
    uint32_t rs1 = op_rs1( op );
    uint32_t rs2 = op_rs2( op );

    if ( funct7 <= 0xd )
    {
        if ( ( funct7 & 2 ) || ( fp_round_nearest != fp_mode( funct3, csr_frm ) ) )
            return false;

        bool is_double = ( 0 != ( funct7 & 1 ) );
        double a = is_double ? fregs[ rs1 ].d : get_freg_float( rs1 );
        double b = is_double ? fregs[ rs2 ].d : get_freg_float( rs2 );
        double result;
        uint32_t math = funct7 >> 2;
        if ( 0 == math )
            result = a + b;
        else if ( 1 == math )
            result = a - b;
        else if ( 2 == math )
            result = a * b;
        else
            result = a / b;

        if ( isnan( result ) )
            return false;
        if ( is_double )
            fregs[ rd ].d = result;
        else
            set_freg_float( rd, (float) result );
        return true;
    }

    switch ( funct7 )
    {
        case 0x10: // fsgnj.s, fsgnjn.s, and fsgnjx.s
        case 0x11: // fsgnj.d, fsgnjn.d, and fsgnjx.d
        {
            if ( funct3 > 2 )
                return false;
            uint64_t a = fregs[ rs1 ].u;
            uint64_t b = fregs[ rs2 ].u;
            const uint64_t sign = ( 0x11 == funct7 ) ? UINT64_C( 0x8000000000000000 ) : UINT64_C( 0x80000000 );
            if ( ( 0x10 == funct7 ) && ( ( UINT32_MAX != (uint32_t) ( a >> 32 ) ) || ( UINT32_MAX != (uint32_t) ( b >> 32 ) ) ) )
                return false; // an invalid NaN box
            if ( 1 == funct3 )
                b = ~b;
            else if ( 2 == funct3 )
                b ^= a;
            fregs[ rd ].u = ( a & ~sign ) | ( b & sign );
            return true;
        }
        case 0x20: // fcvt.s.d
        case 0x21: // fcvt.d.s
        {
            bool narrow = ( 0x20 == funct7 );
            if ( ( rs2 != ( narrow ? 1 : 0 ) ) || ( narrow && ( fp_round_nearest != fp_mode( funct3, csr_frm ) ) ) )
                return false;
            double val = narrow ? fregs[ rs1 ].d : get_freg_float( rs1 );
            if ( isnan( val ) )
                return false;
            if ( narrow )
                set_freg_float( rd, (float) val );
            else
                fregs[ rd ].d = val;
            return true;
        }
        case 0x50: // fle.s, flt.s, and feq.s
        case 0x51: // fle.d, flt.d, and feq.d
        {
            if ( funct3 > 2 )
                return false;
            double a = ( 0x51 == funct7 ) ? fregs[ rs1 ].d : get_freg_float( rs1 );
            double b = ( 0x51 == funct7 ) ? fregs[ rs2 ].d : get_freg_float( rs2 );
            if ( isnan( a ) || isnan( b ) )
                return false;
            if ( 0 != rd )
                regs[ rd ] = ( 0 == funct3 ) ? ( a <= b ) : ( 1 == funct3 ) ? ( a < b ) : ( a == b );
            return true;
        }
        case 0x61: // fcvt.w.d and fcvt.l.d
        {
            uint64_t rm = ( 7 == funct3 ) ? csr_frm : funct3;
            uint64_t result;
            if ( 0 == rs2 )
                result = round_int_from_double<int32_t>( fregs[ rs1 ].d, rm, csr_fflags );
            else if ( 2 == rs2 )
                result = round_int_from_double<int64_t>( fregs[ rs1 ].d, rm, csr_fflags );
            else
                return false;
            if ( 0 != rd )
                regs[ rd ] = result;
            return true;
        }
        case 0x69: // fcvt.d.w, fcvt.d.wu, fcvt.d.l, and fcvt.d.lu
        {
            uint64_t val = regs[ rs1 ];
            if ( 0 == rs2 )
                fregs[ rd ].d = (double) (int32_t) val;
            else if ( 1 == rs2 )
                fregs[ rd ].d = (double) (uint32_t) val;
            else if ( ( rs2 > 3 ) || ( fp_round_nearest != fp_mode( funct3, csr_frm ) ) )
                return false;
            else
                fregs[ rd ].d = ( 2 == rs2 ) ? (double) (int64_t) val : (double) val;
            return true;
        }
        case 0x70: // fmv.x.w
        case 0x71: // fmv.x.d
        {
            if ( ( 0 != rs2 ) || ( 0 != funct3 ) )
                return false;
            uint64_t val = fregs[ rs1 ].u;
            if ( 0 != rd )
                regs[ rd ] = ( 0x71 == funct7 ) ? val : (uint64_t) (int64_t) (int32_t) val;
            return true;
        }
        case 0x78: // fmv.w.x
        case 0x79: // fmv.d.x
        {
            if ( ( 0 != rs2 ) || ( 0 != funct3 ) )
                return false;
            uint64_t val = regs[ rs1 ];
            fregs[ rd ].u = ( 0x79 == funct7 ) ? val : ( UINT64_C( 0xffffffff00000000 ) | (uint32_t) val );
            return true;
        }
        default:
            return false;
    }
} //fast_float

// Read and jump to the instruction at rpc. The table index is the opcode type and funct3.

// Compilers otherwise merge most computed-goto tails into a shared branch. Keep
// each dispatch site distinct so the host branch predictor can use the preceding
// instruction. The unique immediate is only an optimizer barrier; the empty asm
// emits no instructions.

#define DISPATCH \
    { \
        op = ld<uint32_t>( mbase + rpc ); \
        op_len = 4; \
        if ( 3 != ( op & 3 ) ) \
        { \
            op = rvc_lookup[ (uint16_t) op ]; \
            op_len = 2; \
        } \
        count++; \
        const void * target = handlers[ ( ( op & 0x7c ) << 1 ) | ( ( op >> 12 ) & 7 ) ]; \
        asm volatile( "" : "+r"( target ) : "i"( __COUNTER__ ) ); \
        goto *target; \
    }

#define NEXT { rpc += op_len; DISPATCH }

not_inlined uint64_t RiscV::run_fast()
{
    static const void * const handlers[ 256 ] =
    {
        // funct3: 0   1             2             3             4             5             6             7                opcode type
        &&op_lb,      &&op_lh,      &&op_lw,      &&op_ld,      &&op_lbu,     &&op_lhu,     &&op_lwu,     &&leave,     //  0
        &&leave,      &&leave,      &&op_flw,     &&op_fld,     &&leave,      &&leave,      &&leave,      &&leave,     //  1
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     //  2
        &&op_fence,   &&op_fence,   &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     //  3
        &&op_addi,    &&op_slli,    &&op_slti,    &&op_sltiu,   &&op_xori,    &&op_srli,    &&op_ori,     &&op_andi,   //  4
        &&op_auipc,   &&op_auipc,   &&op_auipc,   &&op_auipc,   &&op_auipc,   &&op_auipc,   &&op_auipc,   &&op_auipc,  //  5
        &&op_addiw,   &&op_slliw,   &&leave,      &&leave,      &&leave,      &&op_srliw,   &&leave,      &&leave,     //  6
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     //  7
        &&op_sb,      &&op_sh,      &&op_sw,      &&op_sd,      &&leave,      &&leave,      &&leave,      &&leave,     //  8
        &&leave,      &&leave,      &&op_fsw,     &&op_fsd,     &&leave,      &&leave,      &&leave,      &&leave,     //  9
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     //  a
        &&leave,      &&leave,      &&op_amow,    &&op_amod,    &&leave,      &&leave,      &&leave,      &&leave,     //  b
        &&op_add,     &&op_sll,     &&op_slt,     &&op_sltu,    &&op_xor,     &&op_srl,     &&op_or,      &&op_and,    //  c
        &&op_lui,     &&op_lui,     &&op_lui,     &&op_lui,     &&op_lui,     &&op_lui,     &&op_lui,     &&op_lui,    //  d
        &&op_addw,    &&op_sllw,    &&leave,      &&leave,      &&op_divw,    &&op_srlw,    &&op_remw,    &&op_remuw,  //  e
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     //  f
        &&op_fmadd,   &&op_fmadd,   &&op_fmadd,   &&op_fmadd,   &&op_fmadd,   &&op_fmadd,   &&op_fmadd,   &&op_fmadd,  // 10
        &&op_fmsub,   &&op_fmsub,   &&op_fmsub,   &&op_fmsub,   &&op_fmsub,   &&op_fmsub,   &&op_fmsub,   &&op_fmsub,  // 11
        &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub,  &&op_fnmsub, // 12
        &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd,  &&op_fnmadd, // 13
        &&op_fp,      &&op_fp,      &&op_fp,      &&leave,      &&leave,      &&leave,      &&leave,      &&op_fp,     // 14
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 15
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 16
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 17
        &&op_beq,     &&op_bne,     &&leave,      &&leave,      &&op_blt,     &&op_bge,     &&op_bltu,    &&op_bgeu,   // 18
        &&op_jalr,    &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 19
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 1a
        &&op_jal,     &&op_jal,     &&op_jal,     &&op_jal,     &&op_jal,     &&op_jal,     &&op_jal,     &&op_jal,    // 1b
        &&leave,      &&op_fcsr,    &&op_fcsr,    &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 1c
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 1d
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 1e
        &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,      &&leave,     // 1f
    };

    uint64_t * const r = regs;
    uint8_t * const mbase = membase;
    uint64_t rpc = pc;
    uint64_t count = 0;         // instructions started here, including the one that's left for run()
    uint64_t op_len;            // 2 or 4 bytes
    uint32_t op;

    DISPATCH

    // loads. The decompression table has 0 for invalid instructions, which looks like lb x0, so leave that for run()
    op_lb: // lb rd, imm(rs1)
    {
        if ( 0 == op_rd( op ) )
            goto leave;
        r[ op_rd( op ) ] = (int8_t) ld<uint8_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_lh: // lh rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int16_t) ld<uint16_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_lw: // lw rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) ld<uint32_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_ld: // ld rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ld<uint64_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_lbu: // lbu rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ld<uint8_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_lhu: // lhu rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ld<uint16_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_lwu: // lwu rd, imm(rs1)
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ld<uint32_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_flw: // flw frd, imm(rs1)
    {
        fregs[ op_rd( op ) ].u = UINT64_C( 0xffffffff00000000 ) | ld<uint32_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    op_fld: // fld frd, imm(rs1)
    {
        fregs[ op_rd( op ) ].u = ld<uint64_t>( mbase + r[ op_rs1( op ) ] + i_imm_of( op ) );
        NEXT
    }

    // stores

    op_sb: // sb rs2, imm(rs1)
    {
        st<uint8_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), (uint8_t) r[ op_rs2( op ) ] );
        NEXT
    }

    op_sh: // sh rs2, imm(rs1)
    {
        st<uint16_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), (uint16_t) r[ op_rs2( op ) ] );
        NEXT
    }

    op_sw: // sw rs2, imm(rs1)
    {
        st<uint32_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), (uint32_t) r[ op_rs2( op ) ] );
        NEXT
    }

    op_sd: // sd rs2, imm(rs1)
    {
        st<uint64_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), (uint64_t) r[ op_rs2( op ) ] );
        NEXT
    }

    op_fsw: // fsw frs2, imm(rs1)
    {
        st<uint32_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), (uint32_t) fregs[ op_rs2( op ) ].u );
        NEXT
    }

    op_fsd: // fsd frs2, imm(rs1)
    {
        st<uint64_t>( mbase + r[ op_rs1( op ) ] + s_imm_of( op ), fregs[ op_rs2( op ) ].u );
        NEXT
    }

    // math with immediates

    op_addi: // addi rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = r[ op_rs1( op ) ] + i_imm_of( op );
        NEXT
    }

    op_slli: // slli rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = r[ op_rs1( op ) ] << ( ( op >> 20 ) & 0x3f );
        NEXT
    }

    op_slti: // slti rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ( (int64_t) r[ op_rs1( op ) ] < i_imm_of( op ) );
        NEXT
    }

    op_sltiu: // sltiu rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = ( r[ op_rs1( op ) ] < (uint64_t) i_imm_of( op ) );
        NEXT
    }

    op_xori: // xori rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = r[ op_rs1( op ) ] ^ i_imm_of( op );
        NEXT
    }

    op_ori: // ori rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = r[ op_rs1( op ) ] | i_imm_of( op );
        NEXT
    }

    op_andi: // andi rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = r[ op_rs1( op ) ] & i_imm_of( op );
        NEXT
    }

    op_srli: // srli and srai rd, rs1, shamt
    {
        uint32_t top2 = op >> 30;
        if ( top2 > 1 )
            goto leave;
        uint32_t shift = ( op >> 20 ) & 0x3f;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = top2 ? (uint64_t) ( (int64_t) r[ op_rs1( op ) ] >> shift ) : ( r[ op_rs1( op ) ] >> shift );
        NEXT
    }

    op_addiw: // addiw rd, rs1, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) ( (uint32_t) r[ op_rs1( op ) ] + (uint32_t) i_imm_of( op ) );
        NEXT
    }

    op_slliw: // slliw rd, rs1, shamt
    {
        if ( 0 != ( op >> 30 ) )
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) ( (uint32_t) r[ op_rs1( op ) ] << op_rs2( op ) );
        NEXT
    }

    op_srliw: // srliw and sraiw rd, rs1, shamt
    {
        uint32_t top2 = op >> 30;
        if ( top2 > 1 )
            goto leave;
        uint32_t val = (uint32_t) r[ op_rs1( op ) ];
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = top2 ? ( (int32_t) val >> op_rs2( op ) ) : (int32_t) ( val >> op_rs2( op ) );
        NEXT
    }

    op_auipc: // auipc rd, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = rpc + u_imm_of( op );
        NEXT
    }

    op_lui: // lui rd, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = u_imm_of( op );
        NEXT
    }

    // math with registers. funct7 selects among instructions

    op_add: // add, sub, and mul
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a + b;
        else if ( 0x20 == op_funct7( op ) )
            result = a - b;
        else if ( 1 == op_funct7( op ) )
            result = a * b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_sll: // sll
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a << ( b & 0x3f );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_slt: // slt
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = ( (int64_t) a < (int64_t) b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_sltu: // sltu and mulhu
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = ( a < b );
        else if ( 1 == op_funct7( op ) )
            result = fast_mulhu( a, b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_xor: // xor and div
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a ^ b;
        else if ( 1 == op_funct7( op ) && b + 1 > 1 ) // run() handles division by 0 and -1
            result = (uint64_t) ( (int64_t) a / (int64_t) b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_srl: // srl, sra, and divu
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a >> ( b & 0x3f );
        else if ( 0x20 == op_funct7( op ) )
            result = (uint64_t) ( (int64_t) a >> ( b & 0x3f ) );
        else if ( 1 == op_funct7( op ) )
            result = ( 0 == b ) ? UINT64_MAX : a / b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_or: // or and rem
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a | b;
        else if ( 1 == op_funct7( op ) && b + 1 > 1 ) // run() handles division by 0 and -1
            result = (uint64_t) ( (int64_t) a % (int64_t) b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_and: // and and remu
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        uint64_t result;
        if ( 0 == op_funct7( op ) )
            result = a & b;
        else if ( 1 == op_funct7( op ) )
            result = ( 0 == b ) ? a : a % b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = result;
        NEXT
    }

    op_addw: // addw, subw, and mulw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 0 == op_funct7( op ) )
            result = a + b;
        else if ( 0x20 == op_funct7( op ) )
            result = a - b;
        else if ( 1 == op_funct7( op ) )
            result = a * b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    op_sllw: // sllw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 0 == op_funct7( op ) )
            result = a << ( b & 0x1f );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    op_divw: // divw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 1 == op_funct7( op ) && b + 1 > 1 ) // run() handles division by 0 and -1
            result = (uint32_t) ( (int32_t) a / (int32_t) b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    op_srlw: // srlw, sraw, and divuw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 0 == op_funct7( op ) )
            result = a >> ( b & 0x1f );
        else if ( 0x20 == op_funct7( op ) )
            result = (uint32_t) ( (int32_t) a >> ( b & 0x1f ) );
        else if ( 1 == op_funct7( op ) )
            result = ( 0 == b ) ? UINT32_MAX : a / b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    op_remw: // remw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 1 == op_funct7( op ) && b + 1 > 1 ) // run() handles division by 0 and -1
            result = (uint32_t) ( (int32_t) a % (int32_t) b );
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    op_remuw: // remuw
    {
        uint32_t a = (uint32_t) r[ op_rs1( op ) ];
        uint32_t b = (uint32_t) r[ op_rs2( op ) ];
        uint32_t result;
        if ( 1 == op_funct7( op ) )
            result = ( 0 == b ) ? a : a % b;
        else
            goto leave;
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = (int32_t) result;
        NEXT
    }

    // branches

    op_beq: // beq rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( a == b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_bne: // bne rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( a != b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_blt: // blt rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( (int64_t) a < (int64_t) b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_bge: // bge rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( (int64_t) a >= (int64_t) b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_bltu: // bltu rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( a < b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_bgeu: // bgeu rs1, rs2, imm
    {
        uint64_t a = r[ op_rs1( op ) ];
        uint64_t b = r[ op_rs2( op ) ];
        if ( a >= b )
        {
            rpc += b_imm_of( op );
            DISPATCH
        }
        NEXT
    }

    op_jal: // jal rd, imm
    {
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = rpc + op_len;
        rpc += j_imm_of( op );
        DISPATCH
    }

    op_jalr: // jalr rd, rs1, imm
    {
        uint64_t target = ( r[ op_rs1( op ) ] + i_imm_of( op ) ) & ~UINT64_C( 1 ); // rd can be rs1
        if ( 0 != op_rd( op ) )
            r[ op_rd( op ) ] = rpc + op_len;
        rpc = target;
        DISPATCH
    }

    // everything else

    op_fence: // fence and fence.i. Instructions aren't cached, so do nothing
    {
        NEXT
    }

    op_amow: // 32-bit atomics
    {
        if ( !fast_atomic<uint32_t>( op ) )
            goto leave;
        NEXT
    }

    op_amod: // 64-bit atomics
    {
        if ( !fast_atomic<uint64_t>( op ) )
            goto leave;
        NEXT
    }

    op_fcsr: // csrrw and csrrs
    {
        if ( !fast_float_csr( op ) )
            goto leave;
        NEXT
    }

    op_fp: // floating point with one or two operands
    {
        if ( !fast_float( op ) )
            goto leave;
        NEXT
    }

    op_fmadd: // fmadd.d frd, frs1, frs2, frs3
    {
        if ( 1 != ( op_funct7( op ) & 3 ) || fp_round_nearest != fp_mode( op_funct3( op ), csr_frm ) )
            goto leave;
        fregs[ op_rd( op ) ].d = do_fma_d( fregs[ op_rs1( op ) ].d, fregs[ op_rs2( op ) ].d, fregs[ op >> 27 ].d, fp_round_nearest, csr_fflags );
        NEXT
    }

    op_fmsub: // fmsub.d frd, frs1, frs2, frs3
    {
        if ( 1 != ( op_funct7( op ) & 3 ) || fp_round_nearest != fp_mode( op_funct3( op ), csr_frm ) )
            goto leave;
        fregs[ op_rd( op ) ].d = do_fma_d( fregs[ op_rs1( op ) ].d, fregs[ op_rs2( op ) ].d, -fregs[ op >> 27 ].d, fp_round_nearest, csr_fflags );
        NEXT
    }

    op_fnmsub: // fnmsub.d frd, frs1, frs2, frs3
    {
        if ( 1 != ( op_funct7( op ) & 3 ) || fp_round_nearest != fp_mode( op_funct3( op ), csr_frm ) )
            goto leave;
        fregs[ op_rd( op ) ].d = do_fma_d( -fregs[ op_rs1( op ) ].d, fregs[ op_rs2( op ) ].d, fregs[ op >> 27 ].d, fp_round_nearest, csr_fflags );
        NEXT
    }

    op_fnmadd: // fnmadd.d frd, frs1, frs2, frs3
    {
        if ( 1 != ( op_funct7( op ) & 3 ) || fp_round_nearest != fp_mode( op_funct3( op ), csr_frm ) )
            goto leave;
        fregs[ op_rd( op ) ].d = do_fma_d( -fregs[ op_rs1( op ) ].d, fregs[ op_rs2( op ) ].d, -fregs[ op >> 27 ].d, fp_round_nearest, csr_fflags );
        NEXT
    }

leave:
    pc = rpc;
    return count - 1;
} //run_fast

#undef NEXT
#undef DISPATCH

#endif //USE_FAST_TIER

uint64_t RiscV::run()
{
    uint64_t cycles = 0;

    for ( ;; )
    {
        #if USE_FAST_TIER
            if ( 0 == g_State )     // run as much as possible in the fast tier, then execute the instruction that stopped it here
                cycles += run_fast();
        #endif

        #ifndef NDEBUG
            if ( 0 != regs[ 0 ] )
                emulator_hard_termination( *this, "zero register isn't 0:", regs[ zero ] );
            if ( regs[ sp ] <= ( stack_top - stack_size ) )
                emulator_hard_termination( *this, "stack pointer is below stack memory:", regs[ sp ] );
            if ( regs[ sp ] > stack_top )
                emulator_hard_termination( *this, "stack pointer is above the top of its starting point:", regs[ sp ] );
            if ( pc < base )
                emulator_hard_termination( *this, "pc is lower than memory:", pc );
            if ( pc >= ( base + mem_size - stack_size ) )
                emulator_hard_termination( *this, "pc is higher than it should be:", pc );
            if ( 0 != ( regs[ sp ] & 0xf ) ) // by convention, risc-v stacks are 16-byte aligned
                emulator_hard_termination( *this, "the stack pointer isn't 16-byte aligned:", regs[ sp ] );
            //memset( &op, 0xff, offsetof( RiscV, past_decoded_data ) - offsetof( RiscV, op ) ); // to help debug broken decoding
        #endif

        uint64_t pcnext = decode();   // 18% of runtime

        if ( 0 != g_State )           // 1.1% of runtime
        {
            if ( g_State & stateEndEmulation )
            {
                g_State &= ~stateEndEmulation;
                break;
            }

            if ( ( g_State & stateTraceInstructions ) && tracer.IsEnabled() )
                trace_state();
        }

        cycles++;

        switch( opcode_type )         // 18.5% of runtime setting up for the jump table
        {
            case 0:
            {
                assert_type( IType );
                decode_I();
                if ( 0 == rd )
                    break;
    
                if ( 0 == funct3 ) // lb rd, imm(rs1)
                    regs[ rd ] = (int8_t) getui8( regs[ rs1 ] + i_imm ); // sign extend
                else if ( 1 == funct3 ) // lh rd, imm(rs1)
                    regs[ rd ] = (int16_t) getui16( regs[ rs1 ] + i_imm ); // sign extend
                else if ( 2 == funct3 ) // lw rd, imm(rs1)
                    regs[ rd ] = (int32_t) getui32( regs[ rs1 ] + i_imm ); // sign extend
                else if ( 3 == funct3 ) // ld rd, imm(rs1)
                    regs[ rd ] = getui64( regs[ rs1 ] + i_imm );
                else if ( 4 == funct3 ) // lbu rd, imm(rs1)
                    regs[ rd ] = getui8( regs[ rs1 ] + i_imm );
                else if ( 5 == funct3 ) // lhu rd, imm(rs1)
                    regs[ rd ] = getui16( regs[ rs1 ] + i_imm );
                else if ( 6 == funct3 ) // lwu rd, imm(rs1)
                    regs[ rd ] = getui32( regs[ rs1 ] + i_imm );
                else
                    unhandled();
                break;
            }
            case 1:
            {
                assert_type( IType );
                decode_I();
    
                if ( 2 == funct3 ) // flw rd, i_imm(rs1)
                    set_freg_float( rd, getfloat( regs[ rs1 ] + i_imm ) );
                else if ( 3 == funct3 ) // fld rd, i_imm(rs1)
                    fregs[ rd ].d = getdouble( regs[ rs1 ] + i_imm );
                else
                    unhandled();
                break;
            }
#if USE_DJL_RISCV_EXTENSIONS
            case 2: // risc-v extension cmvxx conditional move
            {
                assert_type( CType );
                decode_C();
    
                if ( 0 == rd )
                    break;
    
                // cmvXX are risc-v extension conditional-move instructions. They yield about 1% faster perf for some benchmarks
                // cmvXX rd, rs1, rc1, rc2  -- if ( rc1 XX rc2 ) rd = rs1
                // 31: 1 if rc2 is an immediate value (signed/unsigned depending on the compare) or 0 if a register
                // 30: 1 if rs1 is an immediate value (always signed) or 0 if a register
                // 29-25: rc1
                // 24-20: rc2
                // 19-15: rs1
                // 14-12: funct3 XX comparison 0 = eq, 1 = ne, 4 = lt, 5 = ge, 6 = ltu, 7 = geu
                // 11-7:  rd
                // 6-2:   2 (opcode type cmv)
                // 1-0:   3 (4-byte instruction)

                uint64_t source = ( 0 == ( c_imm_flags & 1 ) ) ? regs[ rs1 ] : sign_extend( rs1, 4 );
                uint64_t cmp_right = ( 0 == ( c_imm_flags & 2 ) ) ? regs[ c_rc2 ] : ( 6 == funct3 || 7 == funct3 ) ? c_rc2 : sign_extend( c_rc2, 4 );

                if ( 0 == funct3 ) // cmveq
                {
                    if ( regs[ c_rc1 ] == cmp_right )
                        regs[ rd ] = source;
                }
                else if ( 1 == funct3 ) // cmvne
                {
                    if ( regs[ c_rc1 ] != cmp_right )
                        regs[ rd ] = source;
                }
                else if ( 4 == funct3 ) // cmvlt
                {
                    if ( (int64_t) regs[ c_rc1 ] < (int64_t) cmp_right )
                        regs[ rd ] = source;
                }
                else if ( 5 == funct3 ) // cmvge
                {
                    if ( (int64_t) regs[ c_rc1 ] >= (int64_t) cmp_right )
                        regs[ rd ] = source;
                }
                else if ( 6 == funct3 ) // cmvltu
                {
                    if ( regs[ c_rc1 ] >= cmp_right )
                        regs[ rd ] = source;
                }
                else if ( 7 == funct3 ) // cmvgtu
                {
                    if ( regs[ c_rc1 ] >= cmp_right )
                        regs[ rd ] = source;
                }
                else
                    unhandled();
                
                break;
            }
#else
            case 2: // risc-v extension instructions.
            {
                // The rust compiler's libc I'm using uses these extension instructions in tcache_init.part.0, called by __malloc.
                // I think these are the T-Head / Alibaba extensions:
                //   0x01a0000b: th.sync.i. all instructions retire prior to this one and the instruction pipeline is flushed.
                //       https://github.com/T-head-Semi/thead-extension-spec/blob/master/xtheadsync/sync_i.adoc
                //   0x024xx00b: th.dcache.isw. invalidate D-cache by set/way
                //       https://github.com/T-head-Semi/thead-extension-spec/blob/master/xtheadcmo/dcache_isw.adoc
                // There is no pipelining or caching in the emulator, so just ignore them.

                if ( 0x01a0000b == op ) // th.sync.i
                    break;

                if ( ( 0x02400000 == ( op & 0xfff00000 ) ) && ( 0 == ( op & 0x7ff0 ) ) ) // th.dcache.isw rs1
                    break;

                // I can't figure out what these extension instructions are supposed to do, but g++ emits them,
                // gdb shows them as injected data instead of instructions, and real risc-v CPUs execute them.

                //if ( ( 0x3023318b == op ) || ( 0x0785310b ) == op )
                //    break;

                // crash on anything else so it can be debugged

                unhandled();
                break;
            }
#endif
            case 3:
            {
                assert_type( IType );
                decode_I();
    
                if ( 0 == funct3 || 1 == funct3 ) // fence or fence.i
                {
                    // fence -- do nothing
                }
                else
                    unhandled();
                break;
            }
            case 4:
            {
                assert_type( IType );
                decode_I();
                if ( 0 == rd )
                    break;

                if ( 0 == funct3 ) // addi rd, rs1, imm
                    regs[ rd ] =  i_imm + regs[ rs1 ];
                else if ( 1 == funct3 ) // slli rd, rs1, imm
                {
                    decode_I_shift();
                    regs[ rd ] =  regs[ rs1 ] << i_shamt6;
                }
                else if ( 2 == funct3 ) // slti rd, rs1, imm
                    regs[ rd ] = ( (int64_t) regs[ rs1 ] < i_imm );
                else if ( 3 == funct3 ) // sltiu rd, rs1, imm
                    regs[ rd ] = ( regs[ rs1 ] < (uint64_t) i_imm ); // treat the sign-extended immediate as an unsigned quantity, not the non-sign-extended i_imm_u
                else if ( 4 == funct3 ) // xori rd, rs1, imm
                    regs[ rd ] =  i_imm ^ regs[ rs1 ];
                else if ( 5 == funct3 )
                {
                    decode_I_shift();
                    if ( 0 == i_top2 ) // srli rd, rs1, i_shamt
                        regs[ rd ] = ( regs[ rs1 ] >> i_shamt6 );
                    else if ( 1 == i_top2 ) // srai rd, rs1, i_shamt
                    {
                        // The old g++ for RISC-V doesn't sign extend on right shifts for signed integers.
                        // The new g++ does for amd64 code gen. work around this.
    
                        uint64_t result = regs[ rs1 ] >> i_shamt6;
                        regs[ rd ] = sign_extend( result, 63 - i_shamt6 );
                    }
                    else
                        unhandled();
                }
                else if ( 6 == funct3 ) // ori rd, rs1, imm
                    regs[ rd ] =  i_imm | regs[ rs1 ];
                else if ( 7 == funct3 ) // andi rd, rs1, imm
                    regs[ rd ] =  i_imm & regs[ rs1 ];
                else
                    unhandled();
                break;
            }
            case 5:
            {
                assert_type( UType );
                decode_U();
                if ( 0 == rd )
                    break;
    
                regs[ rd ] = pc + ( (uint64_t) u_imm << 12 ); // auipc imm.    rd <= pc + ( imm << 12 )
                break;
            }
            case 6:
            {
                assert_type( IType );
                decode_I();
                decode_I_shift();
                if ( 0 == rd )
                    break;
    
                if ( 0 == funct3 ) // addiw rd, rs1, i_imm  (sign-extend both i_imm and rd)
                {
                    uint32_t result = (uint32_t) regs[ rs1 ] + (uint32_t) i_imm;
                    regs[ rd ] = (int32_t) result;
                }
                else if ( 1 == funct3 )
                {
                    // 5, not 6 per https://riscv.org/wp-content/uploads/2019/06/riscv-spec.pdf
                    if ( 0 == i_top2 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ];
                        uint32_t result = val << i_shamt5;
                        uint64_t result64 = (int32_t) result;
                        regs[ rd ] = result64;  // slliw rd, rs1, i_shamt5
                    }
                    else
                        unhandled();
                }
                else if ( 5 == funct3 )
                {
                    if ( 0 == i_top2 )
                        regs[ rd ] = (int32_t) ( (uint32_t) regs[ rs1 ] >> i_shamt5 ); // srliw rd, rs1, i_imm
                    else if ( 1 == i_top2 )
                    {
                        // the old g++ compiler that targets RISC-V doesn't sign-extend right shifts on signed numbers.
                        // msvc and the g++ compiler that targets AMD64 both do sign-extend right shifts on signed numbers
                        // work around this by manually sign extending the result.
    
                        uint32_t t = regs[ rs1 ] & 0xffffffff;
                        uint64_t result = sign_extend( t >> i_shamt5, 31 - i_shamt5 );
                        regs[ rd ] = result; // sraiw rd, rs1, i_imm
                    }
                    else
                        unhandled();
                }
                else
                    unhandled();
                break;
            }
            case 8:
            {
                assert_type( SType );
                decode_S();
    
                if ( 0 == funct3 ) // sb   rs2, imm(rs1)
                    setui8( regs[ rs1 ] + s_imm, (uint8_t) regs[ rs2 ] );
                else if ( 1 == funct3 ) // sh   rs2, imm(rs1)
                    setui16( regs[ rs1 ] + s_imm, (uint16_t) regs[ rs2 ] );
                else if ( 2 == funct3 ) // sw   rs2, imm(rs1)
                    setui32( regs[ rs1 ] + s_imm, (uint32_t) regs[ rs2 ] );
                else if ( 3 == funct3 ) // sd   rs2, imm(rs1)
                    setui64( regs[ rs1 ] + s_imm, regs[ rs2 ] );
                else
                    unhandled();
                break;
            }
            case 9:
            {
                assert_type( SType );
                decode_S();
    
                if ( 2 == funct3 ) // fsw   rs2, imm(rs1)
                    setui32( regs[ rs1 ] + s_imm, (uint32_t) fregs[ rs2 ].u );
                else if ( 3 == funct3 ) // fsd  rs2, imm(rs1)
                    setui64( regs[ rs1 ] + s_imm, fregs[ rs2 ].u );
                else
                    unhandled();
                break;
            }
#if USE_DJL_RISCV_EXTENSIONS
            case 0xa:
            {
                assert_type( RType );
                decode_R();

                // conditional return. If the condition is true, jump to the address in rreturn (typically ra)
                // jrXX rleft, rright, rreturn
                // if ( rleft XX rright ) pc = rreturn
                // R-type instruction
                //    rs1 -- rleft
                //    rs2 -- rright
                //    rd -- typically ra
                //    funct3 -- 0 = eq, 1 = ne, 4 = lt, 5 = ge, 6 = ltu, 7 = gtu
                //    funct7 -- 0
                //    opcode -- lower 7 bits 0x2b. opcode type -- 0xa

                if ( 0 == funct7 )
                {
                    if ( 0 == funct3 ) // jreq
                    {
                        if ( regs[ rs1 ] == regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else if ( 1 == funct3 ) // jrne
                    {
                        if ( regs[ rs1 ] != regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else if ( 4 == funct3 ) // jrlt
                    {
                        if ( (int64_t) regs[ rs1 ] < (int64_t) regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else if ( 5 == funct3 ) // jrge
                    {
                        if ( (int64_t) regs[ rs1 ] >= (int64_t) regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else if ( 6 == funct3 ) // jrltu
                    {
                        if ( regs[ rs1 ] < regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else if ( 7 == funct3 ) // jrgtu
                    {
                        if ( regs[ rs1 ] > regs[ rs2 ] )
                            pcnext = regs[ rd ];
                    }
                    else
                        unhandled();
                }
                else
                    unhandled();
                
                break;
            }
#endif
            case 0xb:
            {
                assert_type( RType );
                decode_R();
    
                uint32_t top5 = (uint32_t) ( funct7 >> 2 );

                // with just one hart in this emulator, these can be ignored
                //bool aq = ( 0 != ( 2 & funct7 ) );
                //bool rl = ( 0 != ( 1 & funct7 ) );
    
                if ( 0 == top5 )
                {
                    if ( 2 == funct3 ) // amoadd.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], (uint32_t) ( regs[ rs2 ] + memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amoadd.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], regs[ rs2 ] + memval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 1 == top5 )
                {
                    if ( 2 == funct3 ) // amoswap.w rd, rs2, (rs1)
                    {
                        uint64_t memval = (int32_t) getui32( regs[ rs1 ] );
                        uint32_t regval = (uint32_t) regs[ rs2 ];
                        setui32( regs[ rs1 ], regval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else if ( 3 == funct3 ) // amoswap.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        uint64_t regval = regs[ rs2 ];
                        setui64( regs[ rs1 ], regval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 2 == top5 )
                {
                    if ( 2 == funct3 ) // lr.w rd, (rs1)
                    {
                        int32_t memval = (int32_t) getui32( regs[ rs1 ] );
                        reservation_address = regs[ rs1 ];
                        reservation_size = 4;
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else if ( 3 == funct3 ) // lr.d rd, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        reservation_address = regs[ rs1 ];
                        reservation_size = 8;
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 3 == top5 )
                {
                    if ( 2 == funct3 ) // sc.w rd, rs2, (rs1)
                    {
                        bool success = 4 == reservation_size && reservation_address == regs[ rs1 ];
                        reservation_size = 0;
                        if ( success )
                            setui32( regs[ rs1 ], (uint32_t) regs[ rs2 ] );
                        if ( 0 != rd )
                            regs[ rd ] = success ? 0 : 1;
                    }
                    else if ( 3 == funct3 ) // sc.d rd, rs2, (rs1)
                    {
                        bool success = 8 == reservation_size && reservation_address == regs[ rs1 ];
                        reservation_size = 0;
                        if ( success )
                            setui64( regs[ rs1 ], regs[ rs2 ] );
                        if ( 0 != rd )
                            regs[ rd ] = success ? 0 : 1;
                    }
                    else
                        unhandled();
                }
                else if ( 4 == top5 )
                {
                    if ( 2 == funct3 ) // amoxor.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], (uint32_t) ( regs[ rs2 ] ^ memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amoxor.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], regs[ rs2 ] ^ memval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 8 == top5 )
                {
                    if ( 2 == funct3 ) // amoor.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], (uint32_t) ( regs[ rs2 ] | memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amoor.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], regs[ rs2 ] | memval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 0xc == top5 )
                {
                    if ( 2 == funct3 ) // amoand.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], regs[ rs2 ] & memval );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amoand.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], regs[ rs2 ] & memval );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 0x10 == top5 )
                {
                    if ( 2 == funct3 ) // amomin.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], get_min( (int32_t) regs[ rs2 ], (int32_t) memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amomin.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], get_min( (int64_t) regs[ rs2 ], (int64_t) memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 0x14 == top5 )
                {
                    if ( 2 == funct3 ) // amomax.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], get_max( (int32_t) regs[ rs2 ], (int32_t) memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval;
                    }
                    else if ( 3 == funct3 ) // amomax.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], get_max( (int64_t) regs[ rs2 ], (int64_t) memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 0x18 == top5 )
                {
                    if ( 2 == funct3 ) // amominu.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], get_min( (uint32_t) regs[ rs2 ], memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval; // AMOs always sign-extend value placed in rd
                    }
                    else if ( 3 == funct3 ) // amominu.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], get_min( regs[ rs2 ], memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else if ( 0x1c == top5 )
                {
                    if ( 2 == funct3 ) // amomaxu.w rd, rs2, (rs1)
                    {
                        uint32_t memval = getui32( regs[ rs1 ] );
                        setui32( regs[ rs1 ], get_max( (uint32_t) regs[ rs2 ], memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = (int32_t) memval; // AMOs always sign-extend value placed in rd
                    }
                    else if ( 3 == funct3 ) // amomaxu.d rd, rs2, (rs1)
                    {
                        uint64_t memval = getui64( regs[ rs1 ] );
                        setui64( regs[ rs1 ], get_max( regs[ rs2 ], memval ) );
                        if ( 0 != rd )
                            regs[ rd ] = memval;
                    }
                    else
                        unhandled();
                }
                else
                    unhandled();
    
                break;
            }
            case 0xc:
            {
                assert_type( RType );
                decode_R();
    
                if ( 0 == rd )
                    break;
    
                if ( 0 == funct7 )
                {
                    if ( 0 == funct3 )
                        regs[ rd ] = regs[ rs1 ] + regs[ rs2 ]; // add rd, rs1, rs2
                    else if ( 1 == funct3 )
                        //  n.b. the risc-v spec says lower 5 bits of rs2. Gnu floating point code assumes lower 6 bits.
                        regs[ rd ] = ( regs[ rs1 ] << ( regs[ rs2 ] & 0x3f ) ); // sll rd, rs1, rs2  // slr rd, rs1, rs2
                    else if ( 2 == funct3 )
                        regs[ rd ] = ( (int64_t) regs[ rs1 ] < (int64_t) regs[ rs2 ] ); // slt rd, rs1, rs2
                    else if ( 3 == funct3 )
                        regs[ rd ] = ( regs[ rs1 ] < regs[ rs2 ] ); // sltu rd, rs1, rs2
                    else if ( 4 == funct3 )
                        regs[ rd ] = ( regs[ rs1 ] ^ regs[ rs2 ] ); // xor rd, rs1, rs2
                    else if ( 5 == funct3 )
                        //  n.b. the risc-v spec says lower 5 bits of rs2. Gnu floating point code assumes lower 6 bits.
                        regs[ rd ] = ( regs[ rs1 ] >> ( regs[ rs2 ] & 0x3f ) ); // slr rd, rs1, rs2
                    else if ( 6 == funct3 )
                        regs[ rd ] = regs[ rs1 ] | regs[ rs2 ]; // or rd, rs1, rs2
                    else if ( 7 == funct3 )
                        regs[ rd ] = regs[ rs1 ] & regs[ rs2 ]; // and rd, rs1, rs2
                    else
                        unhandled();
                }
                else if ( 1 == funct7 )
                {
                    if ( 0 == funct3 )
                        regs[ rd ] = regs[ rs1 ] * regs[ rs2 ]; // mul rd, rs1, rs2
                    else if ( 1 == funct3 ) // mulh rd, rs1, rs2     signed * signed
                    {
                        int64_t high;
                        CMultiply128::mul_s64_s64( regs[ rs1 ], regs[ rs2 ], &high );
                        regs[ rd ] = high;
                    }
                    else if ( 2 == funct3 ) // mulhsu rd, rs1, rs2    signed rs1 * unsigned rs2
                    {
                        uint64_t high;
                        CMultiply128::mul_u64_u64( regs[ rs1 ], regs[ rs2 ], &high );
                        if ( (int64_t) regs[ rs1 ] < 0 )
                            high -= regs[ rs2 ];
                        regs[ rd ] = high;
                    }
                    else if ( 3 == funct3 ) // mulhu rd, rs1, rs2    unsigned * unsigned
                    {
                        uint64_t high;
                        CMultiply128::mul_u64_u64( regs[ rs1 ], regs[ rs2 ], &high );
                        regs[ rd ] = high;
                    }
                    else if ( 4 == funct3 )
                    {
                        int64_t dividend = (int64_t) regs[ rs1 ];
                        int64_t divisor = (int64_t) regs[ rs2 ];
                        if ( 0 == divisor )
                            regs[ rd ] = UINT64_MAX;
                        else if ( INT64_MIN == dividend && -1 == divisor )
                            regs[ rd ] = (uint64_t) INT64_MIN;
                        else
                            regs[ rd ] = dividend / divisor;
                    }
                    else if ( 5 == funct3 )
                        regs[ rd ] = ( 0 == regs[ rs2 ] ) ? UINT64_MAX : regs[ rs1 ] / regs[ rs2 ]; // divu rd, rs1, rs2
                    else if ( 6 == funct3 )
                    {
                        int64_t dividend = (int64_t) regs[ rs1 ];
                        int64_t divisor = (int64_t) regs[ rs2 ];
                        if ( 0 == divisor )
                            regs[ rd ] = regs[ rs1 ];
                        else if ( INT64_MIN == dividend && -1 == divisor )
                            regs[ rd ] = 0;
                        else
                            regs[ rd ] = dividend % divisor;
                    }
                    else if ( 7 == funct3 )
                         regs[ rd ] = ( 0 == regs[ rs2 ] ) ? regs[ rs1 ] : regs[ rs1 ] % regs[ rs2 ]; // remu rd, rs1, rs2
                    else
                        unhandled();
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 0 == funct3 )
                        regs[ rd ] = regs[ rs1 ] - regs[ rs2 ]; // sub rd, rs1, rs2
                    else if ( 5 == funct3 )
                    {
                        uint64_t shift = ( 0x3f & regs[ rs2 ] );
                        uint64_t result = regs[ rs1 ] >> shift;
                        regs[ rd ] = sign_extend( result, 63 - shift ); // sra rd, rs1, rs2
                    }
                    else
                        unhandled();
                }
                else
                    unhandled();
                break;
            }
            case 0xd: // lui rd, uimm
            {
                assert_type( UType );
                decode_U();
                if ( 0 == rd )
                    break;
                regs[ rd ] = ( (uint64_t) u_imm << 12 );
                break;
            }
            case 0xe:
            {
                assert_type( RType );
                decode_R();
                if ( 0 == rd )
                    break;
    
                if ( 0 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ] + (uint32_t) regs[ rs2 ];
                        regs[ rd ] = (int32_t) val; // addw rd, rs1, rs2
                    }
                    else if ( 1 == funct3 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ];
                        uint32_t amount = 0x1f & regs[ rs2 ];
                        uint32_t result = val << amount;
                        uint64_t result64 = (int32_t) result;
                        regs[ rd ] = result64; // sllw rd, rs1, rs2
                    }
                    else if ( 5 == funct3 )
                        regs[ rd ] = (int32_t) ( (uint32_t) regs[ rs1 ] >> ( 0x1f & regs[ rs2 ] ) ); // srlw rd, rs1, rs2
                    else
                        unhandled();
                }
                else if ( 1 == funct7 )
                {
                    if ( 0 == funct3 )
                    {
                        int32_t x = (int32_t) ( ( 0xffffffff & regs[ rs1 ] ) * ( 0xffffffff & regs[ rs2 ] ) );
                        uint64_t ext = x;
                        regs[ rd ] = ext; // mulw rd, rs1, rs2
                    }
                    else if ( 4 == funct3 )
                    {
                        int32_t val1 = (int32_t) ( 0xffffffff & regs[ rs1 ] );
                        int32_t val2 = (int32_t) ( 0xffffffff & regs[ rs2 ] );
                        if ( 0 == val2 )
                            regs[ rd ] = UINT64_MAX;
                        else if ( INT32_MIN == val1 && -1 == val2 )
                            regs[ rd ] = static_cast<uint64_t>( INT32_MIN );
                        else
                            regs[ rd ] = (int64_t) ( val1 / val2 ); // divw rd, rs1, rs2
                    }
                    else if ( 5 == funct3 )
                    {
                        uint32_t val1 = ( 0xffffffff & regs[ rs1 ] );
                        uint32_t val2 = ( 0xffffffff & regs[ rs2 ] );
                        uint32_t result = ( 0 == val2 ) ? UINT32_MAX : val1 / val2;
                        regs[ rd ] = (int32_t) result; // divuw rd, rs1, rs2
                    }
                    else if ( 6 == funct3 )
                    {
                        int32_t val1 = (int32_t) ( 0xffffffff & regs[ rs1 ] );
                        int32_t val2 = (int32_t) ( 0xffffffff & regs[ rs2 ] );
                        if ( 0 == val2 )
                            regs[ rd ] = (int64_t) val1;
                        else if ( INT32_MIN == val1 && -1 == val2 )
                            regs[ rd ] = 0;
                        else
                            regs[ rd ] = (int64_t) ( val1 % val2 ); // remw rd, rs1, rs2
                    }
                    else if ( 7 == funct3 )
                    {
                        uint32_t val1 = ( 0xffffffff & regs[ rs1 ] );
                        uint32_t val2 = ( 0xffffffff & regs[ rs2 ] );
                        uint32_t result = ( 0 == val2 ) ? val1 : ( val1 % val2 );
                        regs[ rd ] = (int32_t) result; // remuw rd, rs1, rs2
                    }
                    else
                        unhandled();
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 0 == funct3 )
                        regs[ rd ] = (int32_t) ( (uint32_t) regs[ rs1 ] - (uint32_t) regs[ rs2 ] ); // subw rd, rs1, rs2
                    else if ( 5 == funct3 )
                    {
                        uint64_t shift = ( 0x1f & regs[ rs2 ] );
                        uint64_t result = ( 0xffffffff & regs[ rs1 ] ) >> shift;
                        result = sign_extend( result, 31 - shift );
                        regs[ rd ] = result; // sraw rd, rs1, rs2
                    }
                    else
                        unhandled();
                }
                else
                    unhandled();
                break;
            }
            case 0x10:
            {
                assert_type( RType );
                decode_R();
    
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );
    
                if ( 0 == fmt )
                    set_freg_float( rd, do_fma_s( get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fmadd.s frd, frs1, frs2, frs3
                else if ( 1 == fmt )
                    fregs[ rd ].d = do_fma_d( fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fmadd.d frd, frs1, frs2, frs3
                else
                    unhandled();
                break;
            }
            case 0x11:
            {
                assert_type( RType );
                decode_R();
    
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );
    
                if ( 0 == fmt )
                    set_freg_float( rd, do_fma_s( get_freg_float( rs1 ), get_freg_float( rs2 ), -get_freg_float( rs3 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fmsub.s frd, frs1, frs2, frs3
                else if ( 1 == fmt )
                    fregs[ rd ].d = do_fma_d( fregs[ rs1 ].d, fregs[ rs2 ].d, -fregs[ rs3 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fmsub.d frd, frs1, frs2, frs3
                else
                    unhandled();
                break;
            }
            case 0x12:
            {
                assert_type( RType );
                decode_R();
    
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );
    
                if ( 0 == fmt )
                    set_freg_float( rd, do_fma_s( -get_freg_float( rs1 ), get_freg_float( rs2 ), get_freg_float( rs3 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fnmsub.s frd, frs1, frs2, frs3
                else if ( 1 == fmt )
                    fregs[ rd ].d = do_fma_d( -fregs[ rs1 ].d, fregs[ rs2 ].d, fregs[ rs3 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fnmsub.d frd, frs1, frs2, frs3
                else
                    unhandled();
                break;
            }
            case 0x13:
            {
                assert_type( RType );
                decode_R();
    
                uint32_t rs3 = ( ( funct7 >> 2 ) & 0x1f );
                uint32_t fmt = ( funct7 & 3 );
    
                if ( 0 == fmt )
                    set_freg_float( rd, do_fma_s( -get_freg_float( rs1 ), get_freg_float( rs2 ), -get_freg_float( rs3 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fnmadd.s frd, frs1, frs2, frs3
                else if ( 1 == fmt )
                    fregs[ rd ].d = do_fma_d( -fregs[ rs1 ].d, fregs[ rs2 ].d, -fregs[ rs3 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fnmadd.d frd, frs1, frs2, frs3
                else
                    unhandled();
                break;
            }
            case 0x14:
            {
                assert_type( RType );
                decode_R();
    
                if ( 0 == funct7 )
                    set_freg_float( rd, arith_s( do_fadd, round_add, get_freg_float( rs1 ), get_freg_float( rs2 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fadd.s frd, frs1, frs2
                else if ( 1 == funct7 )
                    fregs[ rd ].d = arith_d( do_fadd, round_add, fregs[ rs1 ].d, fregs[ rs2 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fadd.d frd, frs1, frs2
                else if ( 4 == funct7 )
                    set_freg_float( rd, arith_s( do_fsub, round_sub, get_freg_float( rs1 ), get_freg_float( rs2 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fsub.s frd, frs1, frs2
                else if ( 5 == funct7 )
                    fregs[ rd ].d = arith_d( do_fsub, round_sub, fregs[ rs1 ].d, fregs[ rs2 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fsub.d frd, frs1, frs2
                else if ( 8 == funct7 )
                    set_freg_float( rd, arith_s( do_fmul, round_mul, get_freg_float( rs1 ), get_freg_float( rs2 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fmul.s frd, frs1, frs2
                else if ( 9 == funct7 )
                    fregs[ rd ].d = arith_d( do_fmul, round_mul, fregs[ rs1 ].d, fregs[ rs2 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fmul.d frd, frs1, frs2
                else if ( 0xc == funct7 )
                    set_freg_float( rd, arith_s( do_fdiv, round_div, get_freg_float( rs1 ), get_freg_float( rs2 ), fp_mode( funct3, csr_frm ), csr_fflags ) ); // fdiv.s frd, frs1, frs2
                else if ( 0xd == funct7 )
                    fregs[ rd ].d = arith_d( do_fdiv, round_div, fregs[ rs1 ].d, fregs[ rs2 ].d, fp_mode( funct3, csr_frm ), csr_fflags ); // fdiv.d frd, frs1, frs2
                else if ( 0x10 == funct7 )
                {
                    if ( 0 == funct3 ) // put rs1's absolute value in rd and use rs2's sign bit
                        set_freg_float( rd, set_float_sign( get_freg_float( rs1 ), signbit( get_freg_float( rs2 ) ) ) ); // fsgnj.s rd, rs1, rs2
                    else if ( 1 == funct3 ) // put rs1's absolute value in rd and use opposite of rs2's sign bit
                        set_freg_float( rd, set_float_sign( get_freg_float( rs1 ), !signbit( get_freg_float( rs2 ) ) ) ); // fsgnjn.s rd, rs1, rs2
                    else if ( 2 == funct3 ) // put rs1's absolute value in rd and use the xor of the two sign bits
                    {
                        bool result_negative = ( signbit( get_freg_float( rs1 ) ) ^ signbit( get_freg_float( rs2 ) ) );
                        set_freg_float( rd, set_float_sign( get_freg_float( rs1 ), result_negative ) ); // fsgnjx.s rd, rs1, rs2
                    }
                    else
                        unhandled();
                }
                else if ( 0x11 == funct7 )
                {
                    if ( 0 == funct3 ) // put rs1's absolute value in rd and use rs2's sign bit
                        fregs[ rd ].d = set_double_sign( fregs[ rs1 ].d, signbit( fregs[ rs2 ].d ) ); // fsgnj.d rd, rs1, rs2
                    else if ( 1 == funct3 ) // put rs1's absolute value in rd and use opposite of rs2's sign bit
                        fregs[ rd ].d = set_double_sign( fregs[ rs1 ].d, !signbit( fregs[ rs2 ].d ) ); // fsgnjn.d rd, rs1, rs2
                    else if ( 2 == funct3 ) // put rs1's absolute value in rd and use the xor of the two sign bits
                    {
                        bool result_negative = ( signbit( fregs[ rs1 ].d ) ^ signbit( fregs[ rs2 ].d ) );
                        fregs[ rd ].d = set_double_sign( fregs[ rs1 ].d, result_negative ); // fsgnjnx.d rd, rs1, rs2
                    }
                    else
                        unhandled();
                }
                else if ( 0x14 == funct7 )
                {
                    if ( is_snan( get_freg_float( rs1 ) ) || is_snan( get_freg_float( rs2 ) ) )
                        csr_fflags |= fflag_NV;

                    if ( 0 == funct3 )
                        set_freg_float( rd, (float) do_fmin( get_freg_float( rs1 ), get_freg_float( rs2 ) ) ); // fmin.s rd, rs1, rs2
                    else if ( 1 == funct3 )
                        set_freg_float( rd, (float) do_fmax( get_freg_float( rs1 ), get_freg_float( rs2 ) ) ); // fmax.s rd, rs1, rs2
                    else
                        unhandled();
                }
                else if ( 0x15 == funct7 )
                {
                    if ( is_snan( fregs[ rs1 ].d ) || is_snan( fregs[ rs2 ].d ) )
                        csr_fflags |= fflag_NV;

                    if ( 0 == funct3 )
                        fregs[ rd ].d = do_fmin( fregs[ rs1 ].d, fregs[ rs2 ].d ); // fmin.d rd, rs1, rs2
                    else if ( 1 == funct3 )
                        fregs[ rd ].d = do_fmax( fregs[ rs1 ].d, fregs[ rs2 ].d ); // fmax.d rd, rs1, rs2
                    else
                        unhandled();
                }
                else if ( 0x20 == funct7 )
                {
                    if ( 1 == rs2 )
                    {
                        if ( is_snan( fregs[ rs1 ].d ) )
                            csr_fflags |= fflag_NV;
                        set_freg_float( rd, canonical_nan_f( narrow_to_float( fregs[ rs1 ].d, fp_mode( funct3, csr_frm ) ) ) ); // fcvt.s.d rd, rs1
                    }
                    else
                        unhandled();
                }                
                else if ( 0x21 == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        if ( is_snan( get_freg_float( rs1 ) ) )
                            csr_fflags |= fflag_NV;
                        fregs[ rd ].d = canonical_nan_d( get_freg_float( rs1 ) ); // fcvt.d.s rd, rs1
                    }
                    else
                        unhandled();
                }     
                else if ( 0x2c == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        float result = sqrtf( get_freg_float( rs1 ) ); // fsqrt.s frd, frs1
                        if ( isnan( result ) )
                        {
                            if ( nan_result_invalid( get_freg_float( rs1 ) ) )
                                csr_fflags |= fflag_NV;
                            result = (float) MY_NAN;
                        } // RISC-V hardware sets positive NAN while some C implementations set -NAN
                        else if ( fp_round_nearest != fp_mode( funct3, csr_frm ) )
                            result = round_sqrt( get_freg_float( rs1 ), result, fp_mode( funct3, csr_frm ) );
                        set_freg_float( rd, result );
                    }
                    else
                        unhandled();
                }
                else if ( 0x2d == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        double result = sqrt( fregs[ rs1 ].d ); // fsqrt.d rd, rs1
                        if ( isnan( result ) )
                        {
                            if ( nan_result_invalid( fregs[ rs1 ].d ) )
                                csr_fflags |= fflag_NV;
                            result = MY_NAN;
                        }
                        else if ( fp_round_nearest != fp_mode( funct3, csr_frm ) )
                            result = round_sqrt( fregs[ rs1 ].d, result, fp_mode( funct3, csr_frm ) );
                        fregs[ rd ].d = result; // RISC-V hardware sets positive NAN while some C implementations set -NAN
                    }
                    else
                        unhandled();
                }
                else if ( 0x50 == funct7 )
                {
                    if ( funct3 > 2 )
                        unhandled();

                    float a = get_freg_float( rs1 );
                    float b = get_freg_float( rs2 );

                    // feq raises NV only for signaling NaNs. flt and fle raise it for any NaN.
                    if ( isnan( a ) || isnan( b ) )
                        if ( ( 2 != funct3 ) || is_snan( a ) || is_snan( b ) )
                            csr_fflags |= fflag_NV;

                    if ( 0 == rd )
                        break;

                    if ( 0 == funct3 )
                        regs[ rd ] = ( a <= b ); // fle.s rd, frs1, frs2
                    else if ( 1 == funct3 )
                        regs[ rd ] = ( a < b ); // flt.s rd, frs1, frs2
                    else // if ( 2 == funct3 )
                        regs[ rd ] = ( a == b ); // feq.s rd, frs1, frs2
                }
                else if ( 0x51 == funct7 )
                {
                    if ( funct3 > 2 )
                        unhandled();

                    double a = fregs[ rs1 ].d;
                    double b = fregs[ rs2 ].d;

                    // feq raises NV only for signaling NaNs. flt and fle raise it for any NaN.
                    if ( isnan( a ) || isnan( b ) )
                        if ( ( 2 != funct3 ) || is_snan( a ) || is_snan( b ) )
                            csr_fflags |= fflag_NV;

                    if ( 0 == rd )
                        break;

                    if ( 0 == funct3 )
                        regs[ rd ] = ( a <= b ); // fle.d rd, frs1, frs2
                    else if ( 1 == funct3 )
                        regs[ rd ] = ( a < b ); // flt.d rd, frs1, frs2
                    else // if ( 2 == funct3 )
                        regs[ rd ] = ( a == b ); // feq.d rd, frs1, frs2
                }            
                else if ( 0x60 == funct7 )
                {
                    if ( rs2 > 3 )
                        unhandled();

                    // compute even when rd is x0 so fflags is updated
                    uint64_t rm = ( 7 == funct3 ) ? csr_frm : funct3;
                    uint64_t result;
                    if ( 0 == rs2 )
                        result = round_int_from_double<int32_t>( get_freg_float( rs1 ), rm, csr_fflags ); // fcvt.w.s rd, frs1
                    else if ( 1 == rs2 )
                        result = (int32_t) round_int_from_double<uint32_t>( get_freg_float( rs1 ), rm, csr_fflags ); // fcvt.wu.s rd, frs1
                    else if ( 2 == rs2 )
                        result = round_int_from_double<int64_t>( get_freg_float( rs1 ), rm, csr_fflags ); // fcvt.l.s rd, frs1
                    else // if ( 3 == rs2 )
                        result = round_int_from_double<uint64_t>( get_freg_float( rs1 ), rm, csr_fflags ); // fcvt.lu.s rd, frs1

                    if ( 0 != rd )
                        regs[ rd ] = result;
                }
                else if ( 0x61 == funct7 )
                {
                    if ( rs2 > 3 )
                        unhandled();

                    // compute even when rd is x0 so fflags is updated
                    uint64_t rm = ( 7 == funct3 ) ? csr_frm : funct3;
                    uint64_t result;
                    if ( 0 == rs2 )
                        result = round_int_from_double<int32_t>( fregs[ rs1 ].d, rm, csr_fflags ); // fcvt.w.d rd, frs1
                    else if ( 1 == rs2 )
                        result = (int32_t) round_int_from_double<uint32_t>( fregs[ rs1 ].d, rm, csr_fflags ); // fcvt.wu.d rd, frs1
                    else if ( 2 == rs2 )
                        result = round_int_from_double<int64_t>( fregs[ rs1 ].d, rm, csr_fflags ); // fcvt.l.d rd, frs1
                    else // if ( 3 == rs2 )
                        result = round_int_from_double<uint64_t>( fregs[ rs1 ].d, rm, csr_fflags ); // fcvt.lu.d rd, frs1

                    if ( 0 != rd )
                        regs[ rd ] = result;
                }
                else if ( 0x68 == funct7 )
                {
                    if ( 0 == rs2 )
                        set_freg_float( rd, from_int64<float>( (int32_t) regs[ rs1 ], fp_mode( funct3, csr_frm ) ) ); // fcvt.s.w frd, rs1
                    else if ( 1 == rs2 )
                        set_freg_float( rd, from_uint64<float>( (uint32_t) regs[ rs1 ], fp_mode( funct3, csr_frm ) ) ); // fcvt.s.wu frd, rs1
                    else if ( 2 == rs2 )
                        set_freg_float( rd, from_int64<float>( (int64_t) regs[ rs1 ], fp_mode( funct3, csr_frm ) ) ); // fcvt.s.l frd, rs1
                    else if ( 3 == rs2 )
                        set_freg_float( rd, from_uint64<float>( regs[ rs1 ], fp_mode( funct3, csr_frm ) ) ); // fcvt.s.lu frd, rs1
                    else
                        unhandled();
                }
                else if ( 0x69 == funct7 )
                {
                    if ( 0 == rs2 ) // fcvt.d.w rd, rs1   -- converts i32 to double
                        fregs[ rd ].d = (double) (int32_t) regs[ rs1 ];
                    else if ( 1 == rs2 ) // fcvt.d.wu rd, rs1   -- converts ui32 to double
                        fregs[ rd ].d = (double) (uint32_t) regs[ rs1 ];
                    else if ( 2 == rs2 ) // fcvt.d.l rd, rs1   -- converts i64 to double
                        fregs[ rd ].d = from_int64<double>( (int64_t) regs[ rs1 ], fp_mode( funct3, csr_frm ) );
                    else if ( 3 == rs2 ) // fcvt.d.lu rd, rs1   -- converts ui64 to double
                        fregs[ rd ].d = from_uint64<double>( (uint64_t) regs[ rs1 ], fp_mode( funct3, csr_frm ) );
                    else
                        unhandled();
                }
                else if ( 0x70 == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        if ( 0 == funct3 ) // fmv.x.w rd, frs1
                        {
                            if ( 0 != rd )
                                regs[ rd ] = (int32_t) (uint32_t) fregs[ rs1 ].u;
                        }
                        else if ( 1 == funct3 ) // fclass.s
                        {
                            // rd bit Meaning
                            // 0 rs1 is - infinity
                            // 1 rs1 is a negative normal number.
                            // 2 rs1 is a negative subnormal number.
                            // 3 rs1 is -0
                            // 4 rs1 is +0
                            // 5 rs1 is a positive subnormal number.
                            // 6 rs1 is a positive normal number.
                            // 7 rs1 is + infinity
                            // 8 rs1 is a signaling NaN.
                            // 9 rs1 is a quiet NaN
    
                            uint64_t result = ( UINT32_MAX == (uint32_t) ( fregs[ rs1 ].u >> 32 ) )
                                              ? classify_float_bits( (uint32_t) fregs[ rs1 ].u ) : 0x200;
                            if ( 0 != rd )
                                regs[ rd ] = result;
                        }
                        else
                            unhandled();
                    }
                    else
                        unhandled();
                }
                else if ( 0x71 == funct7 )
                {
                    if ( 0 == rs2 )
                    {
                        if ( 0 == funct3 ) // fmv.x.d rd, frs1
                        {
                            if ( 0 != rd )
                                regs[ rd ] = fregs[ rs1 ].u;
                        }
                        else if ( 1 == funct3 ) // fclass.d
                        {
                            uint64_t result = classify_double_bits( fregs[ rs1 ].u );
                            if ( 0 != rd )
                                regs[ rd ] = result;
                        }
                        else
                            unhandled();
                    }
                    else
                        unhandled();
                }            
                else if ( 0x78 == funct7 )
                {
                    if ( 0 == rs2 && 0 == funct3 )
                    {
                        uint32_t val = (uint32_t) regs[ rs1 ];
                        float f;
                        memcpy( &f, &val, 4 );
                        set_freg_float( rd, f ); // fmv.w.x frd, rs1
                    }
                    else
                        unhandled();
                }
                else if ( 0x79 == funct7 )
                {
                    if ( 0 == rs2 && 0 == funct3 )
                        fregs[ rd ].u = regs[ rs1 ]; // fmv.d.x frd, rs1
                    else
                        unhandled();
                }
                else
                    unhandled();
                break;
            }
            case 0x18:
            {
                assert_type( BType );
                decode_B();
                bool branch = false;
    
                if ( 0 == funct3 )  // beq rs1, rs2, bimm
                    branch = ( regs[ rs1 ] == regs[ rs2 ] );
                else if ( 1 == funct3 )  // bne rs1, rs2, bimm
                    branch = ( regs[ rs1 ] != regs[ rs2 ] );
                else if ( 4 == funct3 )  // blt rs1, rs2, bimm
                    branch = ( (int64_t) regs[ rs1 ] < (int64_t) regs[ rs2 ] );
                else if ( 5 == funct3 ) // bge rs1, rs2, b_imm
                    branch = ( (int64_t) regs[ rs1 ] >= (int64_t) regs[ rs2 ] );
                else if ( 6 == funct3 )  // bltu rs1, rs2, bimm
                    branch = ( regs[ rs1 ] < regs[ rs2 ] );
                else if ( 7 == funct3 )  // bgeu rs1, rs2, bimm
                    branch = ( regs[ rs1 ] >= regs[ rs2 ] );
                else
                    unhandled();
    
                if ( branch )
                    pcnext = pc + b_imm;
                break;
            }
            case 0x19:
            {
                assert_type( IType );
                decode_I();
    
                if ( 0 == funct3 )
                {
                    uint64_t temp = ( regs[ rs1 ] + i_imm ) & ~UINT64_C( 1 ); // jalr (rs1) + i_imm
                    if ( 0 != rd )
                        regs[ rd ] = pcnext;
                    pcnext = temp;
                }
                else
                    unhandled();
                break;
            }
            case 0x1b: 
            {
                assert_type( JType );
                decode_J();
    
                if ( 0 != rd )
                    regs[ rd ] = pcnext;
    
                int64_t offset = j_imm_u;
                pcnext = pc + offset; // jal offset
                break;
            }
            case 0x1c:
            {
                assert_type( IType );
                decode_I();
                uint64_t csr = i_imm_u;

                // funct3
                //    000  system (ecall / ebreak)
                //    001  csrrw write csr
                //    010  csrrs read csr
                //    011  csrrc clear bits in csr
                //    101  csrrwi write csr immediate
                //    110  csrrsi set bits in csr immediate
                //    111  csrrci clear bits in csr immediate

                if ( 0 == funct3 ) // system
                {
                    if ( 0x73 == op )
                        emulator_invoke_svc( *this ); // ecall. don't route through mtvec as a simplification
                    else if ( 0x100073 == op )
                    {
                        // ebreak.  Ignore for now
                    }
                    else
                        unhandled();
                }
                else if ( csr >= 1 && csr <= 3 && 4 != funct3 )
                {
                    // fcsr aliases frm in bits 7:5 and fflags in bits 4:0.
                    // Capture both operands before writing rd (which may equal rs1).
                    uint64_t old = ( 1 == csr ) ? csr_fflags :
                                   ( 2 == csr ) ? csr_frm :
                                   ( (uint64_t) csr_frm << 5 ) | csr_fflags;
                    uint64_t source = ( funct3 & 4 ) ? rs1 : regs[ rs1 ];
                    uint64_t value;
                    switch ( funct3 & 3 )
                    {
                        case 1: value = source; break;       // csrrw / csrrwi
                        case 2: value = old | source; break; // csrrs / csrrsi
                        default: value = old & ~source; break; // csrrc / csrrci
                    }
                    if ( 1 == csr )
                        csr_fflags = (uint8_t) ( value & 0x1f );
                    else if ( 2 == csr )
                        csr_frm = (uint8_t) ( value & 7 );
                    else
                    {
                        csr_fflags = (uint8_t) ( value & 0x1f );
                        csr_frm = (uint8_t) ( ( value >> 5 ) & 7 );
                    }
                    if ( 0 != rd ) regs[ rd ] = old;
                }
                else if ( 1 == funct3 ) // csrrw. csr write
                {
                    if ( 0xc00 == csr ) // csrrw rd, cycle, rs1
                    {
                        if ( 0 != rd ) regs[ rd ] = 1000 * clock();
                    }
                    else
                        unhandled();
                }
                else if ( 2 == funct3 ) // csrrs. csr read
                {
                    if ( 0 == rd ) break;
                    if ( 0xb00 == csr ) // csrrs rd, mcycle, rs1. rdmcycle
                        regs[ rd ] = cycles;
                    else if ( 0xb02 == csr ) // csrrs rd, minstret, rs1. rdminstret
                        regs[ rd ] = cycles; // assumes one cycle per instruction
                    else if ( 0xc00 == csr ) // csrrs rd, cycle, rs1. rdcycle
                        regs[ rd ] = cycles;
                    else if ( 0xc01 == csr ) // csrrs rd, time, rs1. rdtime
                    {
                        system_clock::duration d = system_clock::now().time_since_epoch();
                        regs[ rd ] = duration_cast<nanoseconds>( d ).count();
                    }
                    else if ( 0xc02 == csr ) // csrrs rd, instret, rs1. rdinstret
                        regs[ rd ] = cycles; // assumes one cycle per instruction
                    else if ( 0xf11 == csr ) // mvendorid vendor
                        regs[ rd ] = 0xbeabad00bee;
                    else if ( 0xf12 == csr ) // marchid architecture
                        regs[ rd ] = 0xbeabad00bee;
                    else if ( 0xf13 == csr ) // mimpid implementation
                        regs[ rd ] = 0xbeabad00bee;
                    else if ( 0xf14 == csr ) // mhardid
                        regs[ rd ] = 0; // only one hart is supported and one must have id 0
                    else
                    {
                        tracer.Trace( "attempt to read csr %x\n", csr );
                        unhandled();
                    }
                }
                else
                    unhandled();
                break;
            }
            default:
                unhandled();
        } // switch( opcode_type )

        pc = pcnext;
    } // for

    return cycles;
} //run

