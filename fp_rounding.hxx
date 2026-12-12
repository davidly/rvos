#pragma once

// Floating-point math for the rounding modes a guest can select with fesetround(). Results are computed with integers
// because not every host can change its rounding mode, and those that can make it slow and fragile. Rounding to nearest
// is what hosts do by default, so emulators should only come here for the other modes. Each function takes the host's
// rounded-to-nearest result and returns it as-is for NaNs, infinities, and other cases where rounding doesn't matter.

#include <math.h>
#include <stdint.h>
#include <string.h>

// The first four have the values Arm64 uses in fpcr

enum fp_round_mode { fp_round_nearest, fp_round_up, fp_round_down, fp_round_zero, fp_round_nearest_away };

// A finite, nonzero value: sig * 2^(e - 63), with bit 63 of sig set. Bit 0 is also set if any lower bits were lost
// (round to odd). A float or double has at least 11 fewer bits, so rounding that to one is the same as rounding the
// exact value.

struct exact_fp
{
    bool sign;
    int32_t e;
    uint64_t sig;
};

template <typename T> struct fp_format;

template <> struct fp_format<float>
{
    static const int precision = 24;
    static const int32_t emin = -126;
    static const int32_t emax = 127;
    typedef uint32_t bits_t;
};

template <> struct fp_format<double>
{
    static const int precision = 53;
    static const int32_t emin = -1022;
    static const int32_t emax = 1023;
    typedef uint64_t bits_t;
};

template <typename T> inline uint64_t fp_to_bits( T x )
{
    typename fp_format<T>::bits_t bits;
    memcpy( &bits, &x, sizeof( bits ) );
    return bits;
} //fp_to_bits

template <typename T> inline T fp_from_bits( uint64_t x )
{
    typename fp_format<T>::bits_t bits = (typename fp_format<T>::bits_t) x;
    T result;
    memcpy( &result, &bits, sizeof( result ) );
    return result;
} //fp_from_bits

template <typename T> inline uint64_t fp_sign_bit() { return ( (uint64_t) 1 ) << ( sizeof( T ) * 8 - 1 ); }

template <typename T> inline T fp_signed_zero( bool negative ) { return fp_from_bits<T>( negative ? fp_sign_bit<T>() : 0 ); }

template <typename T> inline bool fp_is_zero( T x ) { return 0 == ( fp_to_bits( x ) & ( fp_sign_bit<T>() - 1 ) ); }

template <typename T> inline bool fp_is_negative( T x ) { return 0 != ( fp_to_bits( x ) & fp_sign_bit<T>() ); }

template <typename T> inline bool fp_is_finite( T x )
{
    const uint64_t infinity = ( (uint64_t) ( 2 * fp_format<T>::emax + 1 ) ) << ( fp_format<T>::precision - 1 );
    return ( fp_to_bits( x ) & infinity ) != infinity;
} //fp_is_finite

inline void exact_normalize( exact_fp & x )
{
    while ( 0 == ( x.sig >> 56 ) )
    {
        x.sig <<= 8;
        x.e -= 8;
    }
    while ( 0 == ( x.sig >> 63 ) )
    {
        x.sig <<= 1;
        x.e--;
    }
} //exact_normalize

template <typename T> inline exact_fp exact_from( T x ) // x is finite and not zero
{
    const int fraction_bits = fp_format<T>::precision - 1;
    uint64_t bits = fp_to_bits( x );
    int32_t biased = (int32_t) ( ( bits & ( fp_sign_bit<T>() - 1 ) ) >> fraction_bits );
    exact_fp r;
    r.sign = fp_is_negative( x );
    r.sig = bits & ( ( ( (uint64_t) 1 ) << fraction_bits ) - 1 );
    if ( 0 != biased )
        r.sig |= ( (uint64_t) 1 ) << fraction_bits;
    r.sig <<= ( 63 - fraction_bits );
    r.e = ( biased ? biased : 1 ) - fp_format<T>::emax;
    exact_normalize( r );
    return r;
} //exact_from

inline uint64_t shift_right_odd( uint64_t x, int32_t shift )
{
    if ( 0 == shift )
        return x;
    if ( shift > 63 )
        return ( 0 != x );
    return ( x >> shift ) | ( 0 != ( x << ( 64 - shift ) ) );
} //shift_right_odd

// Round to a float or double, once

template <typename T> inline T round_exact( const exact_fp & x, fp_round_mode mode )
{
    const int fraction_bits = fp_format<T>::precision - 1;
    const int32_t emin = fp_format<T>::emin;
    const uint64_t infinity = ( (uint64_t) ( 2 * fp_format<T>::emax + 1 ) ) << fraction_bits;
    const bool directed_away = ( x.sign ? fp_round_down : fp_round_up ) == mode;
    const bool nearest = ( fp_round_nearest == mode || fp_round_nearest_away == mode );
    uint64_t bits;

    if ( x.e > fp_format<T>::emax )
        bits = ( nearest || directed_away ) ? infinity : ( infinity - 1 );
    else
    {
        int32_t drop = 63 - fraction_bits;
        if ( x.e < emin ) // denormal results have fewer bits
            drop += emin - x.e;
        uint64_t sig = x.sig;
        if ( drop > 62 )
        {
            sig = shift_right_odd( sig, drop - 62 );
            drop = 62;
        }

        uint64_t lost = sig & ( ( ( (uint64_t) 1 ) << drop ) - 1 );
        uint64_t half = ( (uint64_t) 1 ) << ( drop - 1 );
        bits = sig >> drop;
        bool increment = directed_away && ( 0 != lost );
        if ( nearest )
            increment = ( lost > half ) || ( lost == half && ( fp_round_nearest_away == mode || ( bits & 1 ) ) );

        // the implicit bit adds one to the exponent of normal results. a carry out of the fraction does too.
        if ( x.e > emin )
            bits += ( (uint64_t) ( x.e - emin ) ) << fraction_bits;
        bits += increment;
    }

    return fp_from_bits<T>( bits | ( x.sign ? fp_sign_bit<T>() : 0 ) );
} //round_exact

inline void multiply_64x64( uint64_t a, uint64_t b, uint64_t & hi, uint64_t & lo )
{
    uint64_t al = (uint32_t) a, ah = a >> 32, bl = (uint32_t) b, bh = b >> 32;
    uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    uint64_t mid = ( ll >> 32 ) + (uint32_t) lh + (uint32_t) hl;
    hi = hh + ( lh >> 32 ) + ( hl >> 32 ) + ( mid >> 32 );
    lo = ( mid << 32 ) | (uint32_t) ll;
} //multiply_64x64

// op1 * op2 + addend. A product has at most 106 bits and is exact in hi:lo.

template <typename T> inline T round_muladd( T addend, T op1, T op2, T nearest, fp_round_mode mode )
{
    if ( !fp_is_finite( op1 ) || !fp_is_finite( op2 ) || addend != addend )
        return nearest;
    if ( !fp_is_finite( addend ) ) // the product is finite even if it's too large for T
        return addend;

    bool product_sign = ( fp_is_negative( op1 ) != fp_is_negative( op2 ) );
    if ( fp_is_zero( op1 ) || fp_is_zero( op2 ) )
    {
        if ( !fp_is_zero( addend ) )
            return addend;
        bool addend_sign = fp_is_negative( addend );
        return fp_signed_zero<T>( ( product_sign == addend_sign ) ? addend_sign : ( fp_round_down == mode ) );
    }

    exact_fp x = exact_from( op1 );
    exact_fp y = exact_from( op2 );
    uint64_t hi, lo;
    multiply_64x64( x.sig, y.sig, hi, lo );
    exact_fp r;
    r.sign = product_sign;
    r.e = x.e + y.e + 1;
    if ( 0 == ( hi >> 63 ) )
    {
        hi = ( hi << 1 ) | ( lo >> 63 );
        lo <<= 1;
        r.e--;
    }

    if ( !fp_is_zero( addend ) )
    {
        // a is the operand with the larger magnitude. Shift the smaller one right to line them up
        exact_fp z = exact_from( addend );
        uint64_t bhi = z.sig, blo = 0;
        bool bsign = z.sign;
        int32_t shift = r.e - z.e;
        if ( shift < 0 || ( 0 == shift && hi < bhi ) )
        {
            bhi = hi;
            blo = lo;
            bsign = r.sign;
            hi = z.sig;
            lo = 0;
            r.sign = z.sign;
            r.e = z.e;
            shift = -shift;
        }

        if ( shift >= 64 )
        {
            blo = shift_right_odd( bhi, shift - 64 ) | ( 0 != blo );
            bhi = 0;
        }
        else if ( 0 != shift )
        {
            blo = shift_right_odd( blo, shift ) | ( bhi << ( 64 - shift ) );
            bhi >>= shift;
        }

        if ( r.sign == bsign )
        {
            uint64_t sum = lo + blo;
            uint64_t carry = ( sum < lo );
            lo = sum;
            uint64_t sum_hi = hi + bhi + carry;
            bool overflow = ( sum_hi < hi ) || ( carry && sum_hi == hi );
            hi = sum_hi;
            if ( overflow )
            {
                lo = ( hi << 63 ) | ( lo >> 1 ) | ( lo & 1 );
                hi = 0x8000000000000000ull | ( hi >> 1 );
                r.e++;
            }
        }
        else
        {
            uint64_t borrow = ( lo < blo );
            lo -= blo;
            hi -= bhi + borrow;
            if ( 0 == hi )
            {
                if ( 0 == lo )
                    return fp_signed_zero<T>( fp_round_down == mode );
                hi = lo;
                lo = 0;
                r.e -= 64;
            }
            while ( 0 == ( hi >> 63 ) )
            {
                hi = ( hi << 1 ) | ( lo >> 63 );
                lo <<= 1;
                r.e--;
            }
        }
    }

    r.sig = hi | ( 0 != lo );
    return round_exact<T>( r, mode );
} //round_muladd

inline float host_fma( float a, float b, float c ) { return fmaf( a, b, c ); }
inline double host_fma( double a, double b, double c ) { return fma( a, b, c ); }

// Not every host's fma() rounds once: newlib's multiplies then adds, and some C runtimes depend on floating-point
// status flags that emulators may not update. These products are halfway between two values, and the tiny addend
// decides which way to round.

inline bool is_host_fma_fused()
{
    volatile double da = 1.0 + 1.0 / ( 1 << 26 ), db = 1.0 + 1.0 / ( 1 << 27 ), dc = 1e-200;
    volatile double dr = host_fma( (double) da, (double) db, (double) dc );
    volatile float fa = 1.0f + 1.0f / ( 1 << 12 ), fc = 1e-30f;
    volatile float fr = host_fma( (float) fa, (float) fa, (float) fc );
    return ( 0x3ff0000006000001 == fp_to_bits( (double) dr ) ) && ( 0x3f801001 == fp_to_bits( (float) fr ) );
} //is_host_fma_fused

static const bool host_fma_fused = is_host_fma_fused();

// op1 * op2 + addend, rounded once in any mode. op1 and op2 are finite and addend isn't a NaN.

template <typename T> inline T fused_muladd( T addend, T op1, T op2, fp_round_mode mode )
{
    if ( host_fma_fused && ( fp_round_nearest == mode ) )
        return host_fma( op1, op2, addend );
    return round_muladd( addend, op1, op2, addend, mode );
} //fused_muladd

template <typename T> inline T round_add( T a, T b, T nearest, fp_round_mode mode )
{
    return round_muladd<T>( b, a, (T) 1, nearest, mode );
} //round_add

template <typename T> inline T round_sub( T a, T b, T nearest, fp_round_mode mode )
{
    return round_muladd<T>( -b, a, (T) 1, nearest, mode );
} //round_sub

template <typename T> inline T round_mul( T a, T b, T nearest, fp_round_mode mode )
{
    if ( fp_is_zero( a ) || fp_is_zero( b ) )
        return nearest;
    return round_muladd<T>( (T) 0, a, b, nearest, mode );
} //round_mul

template <typename T> inline T round_div( T a, T b, T nearest, fp_round_mode mode )
{
    if ( !fp_is_finite( a ) || !fp_is_finite( b ) || fp_is_zero( a ) || fp_is_zero( b ) )
        return nearest;

    exact_fp x = exact_from( a );
    exact_fp y = exact_from( b );
    exact_fp r;
    r.sign = ( x.sign != y.sign );
    r.e = x.e - y.e;
    r.sig = 0;
    uint64_t rem = x.sig >> 1, div = y.sig >> 1; // the low bits are 0. this leaves room to shift the remainder
    if ( rem < div )
    {
        rem <<= 1;
        r.e--;
    }
    for ( int i = 63; i >= 0; i-- )
    {
        if ( rem >= div )
        {
            rem -= div;
            r.sig |= ( (uint64_t) 1 ) << i;
        }
        rem <<= 1;
    }
    r.sig |= ( 0 != rem );
    return round_exact<T>( r, mode );
} //round_div

template <typename T> inline T round_sqrt( T a, T nearest, fp_round_mode mode )
{
    if ( !fp_is_finite( a ) || fp_is_zero( a ) || fp_is_negative( a ) )
        return nearest;

    // Find the root one bit at a time. 56 bits and a sticky bit are enough for a double, and everything fits in 64 bits.
    // The radicand is x.sig scaled to be in [1,4), two bits at a time, followed by zeroes.
    const int bits = 56;
    exact_fp x = exact_from( a );
    bool odd = ( 0 != ( x.e & 1 ) );
    uint64_t radicand = odd ? x.sig : ( x.sig >> 1 ); // the low bit is 0. The binary point is after the top two bits.
    uint64_t root = 0, rem = 0;
    for ( int i = 0; i < bits; i++ )
    {
        rem = ( rem << 2 ) | ( radicand >> 62 );
        radicand <<= 2;
        uint64_t trial = ( root << 2 ) | 1;
        root <<= 1;
        if ( rem >= trial )
        {
            rem -= trial;
            root |= 1;
        }
    }

    exact_fp r;
    r.sign = false;
    r.e = ( x.e - ( odd ? 1 : 0 ) ) / 2;
    r.sig = ( root << ( 64 - bits ) ) | ( 0 != rem );
    return round_exact<T>( r, mode );
} //round_sqrt

inline float round_narrow( double d, float nearest, fp_round_mode mode )
{
    if ( !fp_is_finite( d ) || fp_is_zero( d ) )
        return nearest;
    return round_exact<float>( exact_from( d ), mode );
} //round_narrow

// integer / 2^fraction_bits

template <typename T> inline T round_from_uint64( uint64_t magnitude, bool negative, int fraction_bits, fp_round_mode mode )
{
    if ( 0 == magnitude )
        return (T) 0;
    exact_fp x;
    x.sign = negative;
    x.e = 63 - fraction_bits;
    x.sig = magnitude;
    exact_normalize( x );
    return round_exact<T>( x, mode );
} //round_from_uint64

template <typename T> inline T round_from_int64( int64_t value, int fraction_bits, fp_round_mode mode )
{
    return round_from_uint64<T>( ( value < 0 ) ? ( 0 - (uint64_t) value ) : (uint64_t) value, value < 0, fraction_bits, mode );
} //round_from_int64
