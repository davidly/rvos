/*
    Differential tester for the two instruction loops in riscv.cxx. tests/test_fast_tier.py drives it.

    Build this file twice: with -DNDEBUG (the fast tier) and with -DNDEBUG -DRV_NO_FAST_TIER (only the original loop).
        fuzz dump file count seed    write random programs and their starting registers
        fuzz play file               run them, printing one hash per program of registers, floating-point flags,
                                     pc, instruction count, and memory
        fuzz play file N             run only program N, and print its instructions and final registers
    Both builds must print the same hashes.

    Programs are saved to a file instead of being regenerated because C++ leaves argument evaluation order, and so the
    sequence of random numbers, up to the compiler. That also allows the same file to be played on big-endian hosts:
    cross-compile with -DTARGET_BIG_ENDIAN and run under m68 or sparcos.
*/
#include "riscv.cxx"
#include <random>

CDJLTrace tracer;
void emulator_invoke_svc( RiscV & cpu ) { cpu.end_emulation(); }
const char * emulator_symbol_lookup( uint64_t, uint64_t & offset ) { offset = 0; return ""; }
void emulator_hard_termination( RiscV &, const char * message, uint64_t value )
{
    printf( "HARD %s %llx\n", message, (unsigned long long) value );
    exit( 1 );
} //emulator_hard_termination

static mt19937_64 rng;
static uint32_t rnd( uint32_t n ) { return (uint32_t) ( rng() % n ); }

// Programs load and store only near the pointer registers, so they can't overwrite themselves.

const uint64_t guest_base = 0x400000, guest_size = 0x40000;
const uint64_t data_start = 0x11000, data_size = 0xe000;
const uint32_t ecall = 0x73;
static const uint32_t pointers[] = { 2, 8, 15 }; // compressed instructions can use these as bases
static bool points_to_data( uint32_t reg ) { return 2 == reg || 8 == reg || 15 == reg; }

static uint32_t rd_of( uint32_t op ) { return ( op >> 7 ) & 0x1f; }
static uint32_t rs1_of( uint32_t op ) { return ( op >> 15 ) & 0x1f; }

static vector<uint8_t> code;

static void emit16( uint32_t x )
{
    code.push_back( (uint8_t) x );
    code.push_back( (uint8_t) ( x >> 8 ) );
} //emit16

static void emit( uint32_t x )
{
    emit16( x & 0xffff );
    emit16( x >> 16 );
} //emit

static uint32_t enc( uint32_t type, uint32_t rd, uint32_t f3, uint32_t rs1, uint32_t top12 )
{
    return 3 | ( type << 2 ) | ( rd << 7 ) | ( f3 << 12 ) | ( rs1 << 15 ) | ( top12 << 20 );
} //enc

static uint32_t enc_b( uint32_t f3, uint32_t rs1, uint32_t rs2, int32_t imm )
{
    uint32_t u = (uint32_t) imm;
    return enc( 0x18, ( u & 0x1e ) | ( ( u >> 11 ) & 1 ), f3, rs1, ( ( ( u >> 12 ) & 1 ) << 11 ) | ( ( ( u >> 5 ) & 0x3f ) << 5 ) | rs2 );
} //enc_b

static uint32_t enc_j( uint32_t rd, int32_t imm )
{
    uint32_t u = (uint32_t) imm;
    return 0x6f | ( rd << 7 ) | ( u & 0xff000 ) | ( ( ( u >> 11 ) & 1 ) << 20 ) | ( ( ( u >> 1 ) & 0x3ff ) << 21 ) | ( ( ( u >> 20 ) & 1 ) << 31 );
} //enc_j

// loads a value that fits in 31 bits

static void load_constant( uint32_t reg, uint32_t value )
{
    emit( ( ( value + 0x800 ) & 0xfffff000 ) | ( reg << 7 ) | 0x37 ); // lui
    emit( enc( 4, reg, 0, reg, value & 0xfff ) );                     // addi
} //load_constant

static void set_pointer( uint32_t reg ) { load_constant( reg, (uint32_t) ( guest_base + data_start + rnd( data_size ) ) ); }

// integer register values, biased toward boundary cases

static uint64_t edge()
{
    static const uint64_t e[] = { 0, 1, 2, 0x7f, 0x80, 0xff, 0x7fff, 0x8000, 0xffff, 0x7fffffff, 0x80000000, 0xffffffff, 0xffffffff80000000,
                                  0x100000000, 0x7fffffffffffffff, 0x8000000000000000, ~0ull, ~1ull, 0x1f, 0x20, 0x3f, 0x40 };
    switch ( rnd( 4 ) )
    {
        case 0: return e[ rnd( _countof( e ) ) ];
        case 1: return rnd( 256 );
        case 2: return rng() & 0xffffffff;
        default: return rng();
    }
} //edge

// floating-point register values: doubles, NaN-boxed floats, and noise

static uint64_t float_edge()
{
    static const uint32_t f[] = { 0, 0x80000000, 0x3f800000, 0xbf800000, 0x7f800000, 0xff800000, 0x7fc00000, 0xffc00001, 0x7f800001, 1, 0x807fffff, 0x7f7fffff, 0x4f000000, 0xcf000000 };
    static const uint64_t d[] = { 0, 0x8000000000000000, 0x3ff0000000000000, 0xbff0000000000000, 0x7ff0000000000000, 0xfff0000000000000, 0x7ff8000000000000, 0xfff8000000000001,
                                  0x7ff0000000000001, 1, 0x800fffffffffffff, 0x7fefffffffffffff, 0x41e0000000000000, 0xc1e0000000000000, 0x43e0000000000000, 0xc3e0000000000000 };
    const uint64_t box = 0xffffffff00000000;
    uint64_t u;
    double x;
    float y;
    uint32_t y32;
    switch ( rnd( 8 ) )
    {
        case 0: return d[ rnd( _countof( d ) ) ];
        case 1: return box | f[ rnd( _countof( f ) ) ];
        case 2: case 3:
            x = ( (int) rnd( 20000 ) - 10000 ) / 3.0;
            memcpy( &u, &x, 8 );
            return u;
        case 4: case 5:
            y = (float) ( (int) rnd( 20000 ) - 10000 ) / 7;
            memcpy( &y32, &y, 4 );
            return box | y32;
        case 6: return box | (uint32_t) rng();
        default: return rng();
    }
} //float_edge

static uint32_t random_rm() { return rnd( 3 ) ? ( rnd( 2 ) ? 7 : 0 ) : rnd( 5 ); }

// Emit the compressed form of an instruction

static void emit_compressed( uint32_t op )
{
    for ( uint32_t x = 1; x < 0x10000; x++ )
        if ( 3 != ( x & 3 ) && op == rvc_lookup[ x ] )
        {
            emit16( x );
            return;
        }
    printf( "no compressed form of %08x\n", op );
    exit( 1 );
} //emit_compressed

// Emit an instruction that isn't a jump or branch. For those that use memory, make rs1 a pointer. Then fix pointers it changes.

static void emit_fixed( uint32_t op )
{
    emit( op );
    if ( points_to_data( rd_of( op ) ) )
        set_pointer( rd_of( op ) );
} //emit_fixed

static void one_float()
{
    uint32_t rd = rnd( 32 ), rs1 = rnd( 32 ), rs2 = rnd( 32 ), fmt = rnd( 2 );
    uint32_t f7, f3 = random_rm(), second = rs2;
    switch ( rnd( 14 ) )
    {
        case 0: case 1: case 2: case 3: f7 = rnd( 4 ) << 2; break;                      // add, sub, mul, and div
        case 4: f7 = 0x10; f3 = rnd( 3 ); break;                                        // fsgnj
        case 5: f7 = 0x14; f3 = rnd( 2 ); break;                                        // fmin and fmax
        case 6: f7 = 0x20; second = 1 - fmt; break;                                     // fcvt.s.d and fcvt.d.s
        case 7: f7 = 0x2c; second = 0; break;                                           // fsqrt
        case 8: case 9: f7 = 0x50; f3 = rnd( 3 ); break;                                // compares
        case 10: f7 = 0x60; second = rnd( 4 ); break;                                   // float to integer
        case 11: f7 = 0x68; second = rnd( 4 ); break;                                   // integer to float
        case 12: f7 = 0x70; second = 0; f3 = rnd( 2 ); break;                           // fmv.x and fclass
        default: f7 = 0x78; second = 0; f3 = 0; break;                                  // fmv.w.x and fmv.d.x
    }
    emit_fixed( enc( 0x14, rd, f3, rs1, ( ( f7 | fmt ) << 5 ) | second ) );
} //one_float

static void one()
{
    static const uint32_t math_f3[][ 2 ] = { { 0, 0 }, { 1, 0 }, { 2, 0 }, { 3, 0 }, { 4, 0 }, { 5, 0 }, { 6, 0 }, { 7, 0 }, { 0, 0x20 }, { 5, 0x20 } };
    static const uint32_t wide_f3[][ 2 ] = { { 0, 0 }, { 1, 0 }, { 5, 0 }, { 0, 0x20 }, { 5, 0x20 }, { 0, 1 }, { 4, 1 }, { 5, 1 }, { 6, 1 }, { 7, 1 } };
    static const uint32_t branches[] = { 0, 1, 4, 5, 6, 7 };
    uint32_t rd = rnd( 32 ), rs1 = rnd( 32 ), rs2 = rnd( 32 ), imm = rnd( 4096 );
    uint32_t pointer = pointers[ rnd( _countof( pointers ) ) ];
    uint32_t i;

    switch ( rnd( 25 ) )
    {
        case 0: case 1: emit_fixed( enc( 0, rd, rnd( 7 ), pointer, imm ) ); break;      // loads
        case 2: case 3:                                                                 // stores. rd is part of the immediate
            emit( enc( 8, rd, rnd( 4 ), pointer, ( imm & 0xfe0 ) | rs2 ) );
            break;
        case 4: emit( enc( 1, rd, 2 + rnd( 2 ), pointer, imm ) ); break;                // flw and fld
        case 5: emit( enc( 9, rd, 2 + rnd( 2 ), pointer, ( imm & 0xfe0 ) | rs2 ) ); break; // fsw and fsd
        case 6: case 7:                                                                 // addi, etc.
            i = rnd( 8 );
            if ( 1 == i )
                imm &= 0x3f;
            else if ( 5 == i )
                imm = ( imm & 0x3f ) | ( rnd( 2 ) << 10 );
            emit_fixed( enc( 4, rd, i, rs1, imm ) );
            break;
        case 8:                                                                         // addiw, etc.
            i = rnd( 3 );
            if ( 1 == i )
                emit_fixed( enc( 6, rd, 1, rs1, imm & 0x1f ) );
            else if ( 2 == i )
                emit_fixed( enc( 6, rd, 5, rs1, ( imm & 0x1f ) | ( rnd( 2 ) << 10 ) ) );
            else
                emit_fixed( enc( 6, rd, 0, rs1, imm ) );
            break;
        case 9: emit_fixed( ( (uint32_t) rng() & 0xfffff000 ) | ( rd << 7 ) | ( rnd( 2 ) ? 0x37 : 0x17 ) ); break; // lui and auipc
        case 10: case 11:                                                               // add, etc.
            i = rnd( _countof( math_f3 ) );
            emit_fixed( enc( 0xc, rd, math_f3[ i ][ 0 ], rs1, ( math_f3[ i ][ 1 ] << 5 ) | rs2 ) );
            break;
        case 12: emit_fixed( enc( 0xc, rd, rnd( 8 ), rs1, 0x20 | rs2 ) ); break;        // mul, div, and rem
        case 13:                                                                        // 32-bit math
            i = rnd( _countof( wide_f3 ) );
            emit_fixed( enc( 0xe, rd, wide_f3[ i ][ 0 ], rs1, ( wide_f3[ i ][ 1 ] << 5 ) | rs2 ) );
            break;
        case 14:                                                                        // a branch over an instruction
            emit( enc_b( branches[ rnd( 6 ) ], rs1, rnd( 4 ) ? rs2 : rs1, 8 ) );
            emit( enc( 4, 1 == rd ? rd : 10, 0, rs1, imm ) );
            break;
        case 15:                                                                        // jumps forward, back, then forward
            emit( enc_j( 5, 8 ) );
            emit( enc_j( 0, 8 ) );
            emit( rnd( 2 ) ? enc_j( 6, -4 ) : enc_b( 0, 0, 0, -4 ) );
            break;
        case 16:                                                                        // jalr, with rd the same as rs1 or not
            emit( enc( 5, 7, 0, 0, 0 ) );                                               // auipc t2, 0
            emit( enc( 0x19, rnd( 2 ) ? 7 : 0, 0, 7, 12 + rnd( 2 ) ) );                 // the low bit of the target is ignored
            emit( enc( 4, 10, 0, 10, 1 ) );
            break;
        case 17:                                                                        // atomics. rs1 is the address
        {
            static const uint32_t top5[] = { 0, 1, 2, 3, 4, 8, 0xc, 0x10, 0x14, 0x18, 0x1c };
            i = rnd( 2 ) ? rnd( 4 ) : rnd( _countof( top5 ) );
            uint32_t f3 = 2 + rnd( 2 );
            if ( 3 == i && rnd( 3 ) ) // make most sc instructions succeed
                emit( enc( 0xb, 11, f3, pointer, 2 << 7 ) );
            emit_fixed( enc( 0xb, rd, f3, pointer, ( top5[ i ] << 7 ) | ( rnd( 4 ) << 5 ) | ( 2 == i ? 0 : rs2 ) ) );
            break;
        }
        case 18:                                                                        // multiply-add
            emit( enc( 0x10 + rnd( 4 ), rd, random_rm(), rs1, ( rnd( 32 ) << 7 ) | ( rnd( 2 ) << 5 ) | rs2 ) );
            break;
        case 19:                                                                        // fflags, frm, fcsr, and fences
            i = rnd( 7 );
            if ( 6 == i )
                emit( enc( 3, 0, rnd( 2 ), 0, 0xff ) );
            else
                emit_fixed( enc( 0x1c, rd, ( i < 3 ) ? i + 1 : i + 2, rnd( 2 ) ? 0 : rs1, 1 + rnd( 3 ) ) );
            break;
        case 20: case 21: one_float(); break;
        case 22:                                                                        // compressed jumps over an instruction
            i = rnd( 4 );
            if ( i < 2 )
                emit_compressed( enc_b( i, 8 + rnd( 8 ), 0, 6 ) );                      // c.beqz and c.bnez
            else if ( 2 == i )
                emit_compressed( enc_j( 0, 6 ) );                                       // c.j
            else
            {
                emit( enc( 5, 7, 0, 0, 0 ) );                                           // auipc t2, 0
                emit( enc( 4, 7, 0, 7, 14 ) );                                          // addi t2, t2, 14
                emit_compressed( enc( 0x19, rnd( 2 ), 0, 7, 0 ) );                      // c.jr and c.jalr
            }
            emit( enc( 4, 10, 0, 10, 1 ) );
            break;
        default:                                                                        // any compressed instruction that's safe
            for ( int tries = 0; tries < 100; tries++ )
            {
                uint32_t x = rnd( 0x10000 );
                uint32_t op = rvc_lookup[ x ];
                uint32_t type = ( op >> 2 ) & 0x1f;
                if ( 3 == ( x & 3 ) || 0 == op || type >= 0x18 )
                    continue;
                if ( ( type <= 1 || 8 == type || 9 == type ) && !points_to_data( rs1_of( op ) ) )
                    continue;
                emit16( x );
                if ( points_to_data( rd_of( op ) ) )
                    set_pointer( rd_of( op ) );
                break;
            }
            break;
    }
} //one

// The program file is little-endian on every host.

static FILE * program_file;

static void put_file( uint64_t v, int n )
{
    for ( int i = 0; i < n; i++ )
        fputc( (int) ( v >> ( 8 * i ) ) & 255, program_file );
} //put_file

static uint64_t get_file( int n )
{
    uint64_t v = 0;
    for ( int i = 0; i < n; i++ )
        v |= (uint64_t) (uint8_t) fgetc( program_file ) << ( 8 * i );
    return v;
} //get_file

static void dump_program()
{
    // Finish with a jump to an ecall that's far away, in either direction, to test large offsets
    bool low = rnd( 2 );
    uint64_t start = low ? 0x2000 : 0x30000 + 2 * rnd( 0x1000 );
    code.clear();
    for ( uint32_t i = 0; i < _countof( pointers ); i++ )
        set_pointer( pointers[ i ] );
    for ( int k = 1 + rnd( 40 ); k > 0; k-- )
        one();

    uint64_t here = start + code.size();
    uint64_t target;
    uint32_t kind = rnd( 3 );
    if ( 0 == kind ) // within 4k
    {
        target = low ? here + 16 + 2 * rnd( 2030 ) : start - 8 - 2 * rnd( 2040 );
        if ( !low && here - target > 4096 )
            target = here - 4096;       // the limit
        if ( !low && target > start - 8 )
        {
            target = start - 8;
            kind = 1;                   // the program is too long for a branch
        }
        else
            emit( enc_b( 0, 0, 0, (int32_t) ( target - here ) ) );
    }
    else
        target = low ? ( rnd( 2 ) ? 0x20800 + 2 * rnd( 0xf000 ) : here + 16 + 2 * rnd( 0x3000 ) ) : ( rnd( 2 ) ? 0x100 + 2 * rnd( 0x7000 ) : start - 8 - 2 * rnd( 0x6000 ) );
    if ( 1 == kind )
        emit( enc_j( rnd( 32 ), (int32_t) ( target - here ) ) );
    else if ( 2 == kind )
    {
        load_constant( 9, (uint32_t) ( guest_base + target ) );
        emit( enc( 0x19, rnd( 32 ), 0, 9, 0 ) );
    }

    put_file( start, 4 );
    put_file( target, 4 );
    put_file( code.size(), 4 );
    for ( size_t i = 0; i < code.size(); i++ )
        put_file( code[ i ], 1 );
    for ( int i = 0; i < 32; i++ )
        put_file( 0 == i ? 0 : edge(), 8 );
    for ( int i = 0; i < 32; i++ )
        put_file( float_edge(), 8 );
    put_file( rnd( 4 ) ? 0 : rnd( 5 ), 1 ); // frm
} //dump_program

static void play_program( const vector<uint8_t> & initial, bool run, bool show )
{
    uint64_t start = get_file( 4 );
    uint64_t target = get_file( 4 );
    code.resize( (size_t) get_file( 4 ) );
    for ( size_t i = 0; i < code.size(); i++ )
        code[ i ] = (uint8_t) get_file( 1 );
    uint64_t regs[ 32 ], fregs[ 32 ];
    for ( int i = 0; i < 32; i++ )
        regs[ i ] = get_file( 8 );
    for ( int i = 0; i < 32; i++ )
        fregs[ i ] = get_file( 8 );
    uint8_t frm = (uint8_t) get_file( 1 );
    if ( !run )
        return;

    vector<uint8_t> mem = initial;
    memcpy( &mem[ (size_t) start ], code.data(), code.size() );
    for ( int i = 0; i < 4; i++ )
        mem[ (size_t) target + i ] = (uint8_t) ( ecall >> ( 8 * i ) );
    for ( int i = 0; i < 4; i++ ) // emulation ends after reading, but not executing, the next instruction
        mem[ (size_t) target + 4 + i ] = (uint8_t) ( 0x13 >> ( 8 * i ) );

    RiscV cpu( mem, guest_base, guest_base + start, 0x1000, guest_base + guest_size );
    for ( int i = 0; i < 32; i++ )
    {
        cpu.regs[ i ] = regs[ i ];
        cpu.fregs[ i ].u = fregs[ i ];
    }
    cpu.csr_frm = frm;
    uint64_t count = cpu.run();

    uint64_t h = 1469598103934665603ull;
    #define MIX( v ) h = ( h ^ (uint64_t) ( v ) ) * 1099511628211ull, h ^= h >> 29
    for ( int i = 0; i < 32; i++ )
    {
        MIX( cpu.regs[ i ] );
        MIX( cpu.fregs[ i ].u );
    }
    MIX( cpu.pc );
    MIX( count );
    MIX( cpu.csr_fflags );
    MIX( cpu.csr_frm );
    MIX( cpu.reservation_size );
    MIX( cpu.reservation_address );
    for ( uint64_t i = 0; i < guest_size; i += 8 )
        MIX( cpu.getui64( guest_base + i ) );

    if ( !show )
    {
        printf( "%016llx\n", (unsigned long long) h );
        return;
    }
    for ( size_t i = 0; i < code.size(); i += 2 )
        printf( "%02x%02x ", code[ i + 1 ], code[ i ] );
    printf( "\n" );
    for ( int i = 0; i < 32; i++ )
        printf( "x%d %016llx f%d %016llx\n", i, (unsigned long long) cpu.regs[ i ], i, (unsigned long long) cpu.fregs[ i ].u );
    printf( "pc %llx count %llu fflags %x frm %x reservation %x at %llx hash %016llx\n", (unsigned long long) cpu.pc, (unsigned long long) count,
            cpu.csr_fflags, cpu.csr_frm, cpu.reservation_size, (unsigned long long) cpu.reservation_address, (unsigned long long) h );
} //play_program

int main( int argc, char ** argv )
{
    bool dump = argc > 1 && !strcmp( argv[ 1 ], "dump" );
    if ( argc < ( dump ? 5 : 3 ) )
    {
        printf( "usage: fuzz dump file count seed | fuzz play file [program]\n" );
        return 1;
    }
    program_file = fopen( argv[ 2 ], dump ? "wb" : "rb" );
    if ( !program_file )
    {
        printf( "can't open %s\n", argv[ 2 ] );
        return 1;
    }

    if ( dump )
    {
        uint64_t count = strtoull( argv[ 3 ], 0, 10 );
        uint64_t seed = strtoull( argv[ 4 ], 0, 10 );
        put_file( count, 4 );
        for ( uint64_t i = 0; i < count; i++ )
        {
            rng.seed( seed * 1000003 + i );
            dump_program();
        }
    }
    else
    {
        vector<uint8_t> initial( (size_t) guest_size );
        uint32_t x = 12345;
        for ( size_t i = 0; i < initial.size(); i++ )
        {
            x = x * 1103515245u + 12345u;
            initial[ i ] = (uint8_t) ( x >> 16 );
        }
        uint64_t count = get_file( 4 );
        uint64_t show = argc > 3 ? strtoull( argv[ 3 ], 0, 10 ) : count;
        for ( uint64_t i = 0; i < count; i++ )
            play_program( initial, show == count || show == i, show == i );
    }
    fclose( program_file );
    return 0;
} //main
