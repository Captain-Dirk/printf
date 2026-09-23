///////////////////////////////////////////////////////////////////////////////
// \author (c) Marco Paland (info@paland.com)
//             2014-2019, PALANDesign Hannover, Germany
//
// \license The MIT License (MIT)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
// THE SOFTWARE.
//
// \brief Tiny printf, sprintf and (v)snprintf implementation, optimized for speed on
//        embedded systems with a very limited resources. These routines are thread
//        safe and reentrant!
//        Use this instead of the bloated standard/newlib printf cause these use
//        malloc for printf (and may not be thread safe).
//
///////////////////////////////////////////////////////////////////////////////

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "printf.h"


// define this globally (e.g. gcc -DPRINTF_INCLUDE_CONFIG_H ...) to include the
// printf_config.h header file
// default: undefined
#ifdef PRINTF_INCLUDE_CONFIG_H
#include "printf_config.h"
#endif


// 'ntoa' conversion buffer size, this must be big enough to hold one converted
// numeric number including padded zeros (dynamically created on stack)
// default: 32 byte
#ifndef PRINTF_NTOA_BUFFER_SIZE
#define PRINTF_NTOA_BUFFER_SIZE    32U
#endif

// support for the floating point type (%f)
// default: activated
#ifndef PRINTF_DISABLE_SUPPORT_FLOAT
#define PRINTF_SUPPORT_FLOAT 1
#endif

// support for exponential floating point notation (%e/%g)
// default: activated
#ifndef PRINTF_DISABLE_SUPPORT_EXPONENTIAL
#define PRINTF_SUPPORT_EXPONENTIAL 1
#endif

// define the default floating point precision
// default: 6 digits
#ifndef PRINTF_DEFAULT_FLOAT_PRECISION
#define PRINTF_DEFAULT_FLOAT_PRECISION  6U
#endif

// define largest number of decimal digits for %f; %g may need 17 for values near 1e-4.
// default: 17
#ifndef PRINTF_MAX_FTOA_PREC
#define PRINTF_MAX_FTOA_PREC  17
#endif

// define the largest float suitable to print with %f; the whole part must fit uint64_t
// default: 1e19
#ifndef PRINTF_MAX_FLOAT_WHOLE_DIGS
#define PRINTF_MAX_FLOAT_WHOLE_DIGS  19
#endif

#ifndef PRINTF_MAX_FLOAT
#define CONCAT_(x, y) x##y
#define CONCAT(x, y) CONCAT_(x,y)
#define PRINTF_MAX_FLOAT  CONCAT (1e, PRINTF_MAX_FLOAT_WHOLE_DIGS)
#endif

// 'ftoa' conversion buffer size, this must be big enough to hold one converted
// float number including padded zeros (dynamically created on stack)
#ifndef PRINTF_FTOA_BUFFER_SIZE
#define PRINTF_FTOA_BUFFER_SIZE  (PRINTF_MAX_FLOAT_WHOLE_DIGS + PRINTF_MAX_FTOA_PREC + 3)
#endif


// support for the long long types (%llu or %p)
// default: activated
#ifndef PRINTF_DISABLE_SUPPORT_LONG_LONG
#define PRINTF_SUPPORT_LONG_LONG 1
#endif

// support for the ptrdiff_t type (%t)
// ptrdiff_t is normally defined in <stddef.h> as long or long long type
// default: activated
#ifndef PRINTF_DISABLE_SUPPORT_PTRDIFF_T
#define PRINTF_SUPPORT_PTRDIFF_T 1
#endif

// Bitwise not-a-number test, immune to -ffinite-math-only.
#if PRINTF_SUPPORT_FLOAT
static bool is_nan(double x) {
  union { double f; uint64_t u; } c = { x };
  return (c.u & 0x7fffffffffffffffull) > 0x7ff0000000000000ull; }
static bool sign_bit(double x) {
  union { double f; uint64_t u; } c = { x };
  return (c.u >> 63U) != 0U; }
#endif

///////////////////////////////////////////////////////////////////////////////

// internal flag definitions
#define FLAGS_ZEROPAD   (1U <<  0U)
#define FLAGS_LEFT      (1U <<  1U)
#define FLAGS_PLUS      (1U <<  2U)
#define FLAGS_SPACE     (1U <<  3U)
#define FLAGS_HASH      (1U <<  4U)
#define FLAGS_UPPERCASE (1U <<  5U)
#define FLAGS_CHAR      (1U <<  6U)
#define FLAGS_SHORT     (1U <<  7U)
#define FLAGS_LONG      (1U <<  8U)
#define FLAGS_LONG_LONG (1U <<  9U)
#define FLAGS_PRECISION (1U << 10U)
#define FLAGS_ADAPT_EXP (1U << 11U)


// import float.h for DBL_MAX
#if defined(PRINTF_SUPPORT_FLOAT)
#include <float.h>
#endif


// output sink: a bounded buffer, or a character callback for printf/fctprintf
typedef struct {
  char*  buf;    // direct destination, NULL for a callback sink
  size_t idx;    // characters produced so far, the return value
  size_t max;    // capacity of buf, 0 for a callback sink
  void (*fct)(char character, void* arg);
  void*  arg;
} Sink;


static inline void _put(Sink* s, char character)
{
  if (s->idx < s->max) {
    s->buf[s->idx] = character;
  }
  else if (s->fct && character) {
    s->fct(character, s->arg);
  }
  s->idx++;
}


// room left in the direct buffer
static inline size_t _room(const Sink* s)
{
  return s->idx < s->max ? s->max - s->idx : 0U;
}


static inline void _put_n(Sink* s, const char* str, size_t n)
{
  if (n <= _room(s)) {
    memcpy(s->buf + s->idx, str, n);
    s->idx += n;
  }
  else {
    for (size_t i = 0U; i < n; i++) {
      _put(s, str[i]);
    }
  }
}


static inline void _put_fill(Sink* s, char character, size_t n)
{
  if (n <= _room(s)) {
    memset(s->buf + s->idx, character, n);
    s->idx += n;
  }
  else {
    for (size_t i = 0U; i < n; i++) {
      _put(s, character);
    }
  }
}


// output buf[n-1] .. buf[0]
static inline void _put_rev(Sink* s, const char* buf, size_t n)
{
  if (n <= _room(s)) {
    char* d = s->buf + s->idx;
    s->idx += n;
    while (n) {
      *d++ = buf[--n];
    }
  }
  else {
    while (n) {
      _put(s, buf[--n]);
    }
  }
}


// internal secure strlen
// \return The length of the string (excluding the terminating 0) limited by 'maxsize'
static inline size_t _strnlen_s(const char* str, size_t maxsize)
{
  const char* e;
  for (e = str; *e && maxsize--; ++e);
  return (size_t)(e - str);
}


// internal test if char is a digit (0-9)
// \return true if char is a digit
static inline bool _is_digit(char ch)
{
  return (ch >= '0') && (ch <= '9');
}


// internal ASCII string to unsigned int conversion
static unsigned int _atoi(const char** str)
{
  unsigned int i = 0U;
  while (_is_digit(**str)) {
    i = i * 10U + (unsigned int)(*((*str)++) - '0');
  }
  return i;
}


// fill buf[len, upto) with ch, bounded by the buffer size; returns the new length
static inline size_t _fill(char* buf, size_t len, size_t bufsize, size_t upto, char ch)
{
  if (upto > bufsize) {
    upto = bufsize;
  }
  if (upto > len) {
    memset(buf + len, ch, upto - len);
    len = upto;
  }
  return len;
}


// output the specified string in reverse, taking care of any zero-padding
static void _out_rev(Sink* s, const char* buf, size_t len, unsigned int width, unsigned int flags)
{
  const size_t start_idx = s->idx;

  // pad spaces up to given width
  if (!(flags & FLAGS_LEFT) && !(flags & FLAGS_ZEROPAD) && (len < width)) {
    _put_fill(s, ' ', width - len);
  }

  _put_rev(s, buf, len);

  // append pad spaces up to given width
  if ((flags & FLAGS_LEFT) && (s->idx - start_idx < width)) {
    _put_fill(s, ' ', width - (s->idx - start_idx));
  }
}


// internal itoa format
static void _ntoa_format(Sink* s, char* buf, size_t len, bool negative, unsigned int base, unsigned int prec, unsigned int width, unsigned int flags)
{
  // pad leading zeros
  if (!(flags & FLAGS_LEFT)) {
    if (width && (flags & FLAGS_ZEROPAD) && (negative || (flags & (FLAGS_PLUS | FLAGS_SPACE)))) {
      width--;
    }
    len = _fill(buf, len, PRINTF_NTOA_BUFFER_SIZE, prec, '0');
    if (flags & FLAGS_ZEROPAD) {
      len = _fill(buf, len, PRINTF_NTOA_BUFFER_SIZE, width, '0');
    }
  }

  // handle hash
  if (flags & FLAGS_HASH) {
    if (!(flags & FLAGS_PRECISION) && len && ((len == prec) || (len == width))) {
      len--;
      if (len && (base == 16U)) {
        len--;
      }
    }
    if ((base == 16U) && !(flags & FLAGS_UPPERCASE) && (len < PRINTF_NTOA_BUFFER_SIZE)) {
      buf[len++] = 'x';
    }
    else if ((base == 16U) && (flags & FLAGS_UPPERCASE) && (len < PRINTF_NTOA_BUFFER_SIZE)) {
      buf[len++] = 'X';
    }
    else if ((base == 2U) && (len < PRINTF_NTOA_BUFFER_SIZE)) {
      buf[len++] = 'b';
    }
    if (len < PRINTF_NTOA_BUFFER_SIZE) {
      buf[len++] = '0';
    }
  }

  if (len < PRINTF_NTOA_BUFFER_SIZE) {
    if (negative) {
      buf[len++] = '-';
    }
    else if (flags & FLAGS_PLUS) {
      buf[len++] = '+';  // ignore the space if the '+' exists
    }
    else if (flags & FLAGS_SPACE) {
      buf[len++] = ' ';
    }
  }

  _out_rev(s, buf, len, width, flags);
}


// "00".."99", for two digits per division
static const char _digit_pairs[201] =
  "00010203040506070809"
  "10111213141516171819"
  "20212223242526272829"
  "30313233343536373839"
  "40414243444546474849"
  "50515253545556575859"
  "60616263646566676869"
  "70717273747576777879"
  "80818283848586878889"
  "90919293949596979899";


// internal itoa for 'long' type
#if defined(PRINTF_SUPPORT_LONG_LONG)
static void _ntoa_long_long(Sink* s, unsigned long long value, bool negative, unsigned long long base, unsigned int prec, unsigned int width, unsigned int flags);
static inline void _ntoa_long(Sink* s, unsigned long value, bool negative, unsigned long base, unsigned int prec, unsigned int width, unsigned int flags)
{
  _ntoa_long_long(s, value, negative, base, prec, width, flags);
}
#else
static void _ntoa_long(Sink* s, unsigned long value, bool negative, unsigned long base, unsigned int prec, unsigned int width, unsigned int flags)
{
  char buf[PRINTF_NTOA_BUFFER_SIZE];
  size_t len = 0U;

  // no hash for 0 values
  if (!value) {
    flags &= ~FLAGS_HASH;
  }

  // write if precision != 0 and value is != 0
  if (!(flags & FLAGS_PRECISION) || value) {
    if (base == 10U) {
      // two digits per division; a 64-bit value has at most 20 digits, the buffer holds 32
      while (value >= 100U) {
        const unsigned int d = (unsigned int)(value % 100U);
        value /= 100U;
        buf[len++] = _digit_pairs[2U * d + 1U];
        buf[len++] = _digit_pairs[2U * d];
      }
      if (value >= 10U) {
        buf[len++] = _digit_pairs[2U * (unsigned int)value + 1U];
        buf[len++] = _digit_pairs[2U * (unsigned int)value];
      }
      else {
        buf[len++] = (char)('0' + (unsigned int)value);
      }
    }
    else do {
      const char digit = (char)(value % base);
      buf[len++] = digit < 10 ? '0' + digit : (flags & FLAGS_UPPERCASE ? 'A' : 'a') + digit - 10;
      value /= base;
    } while (value && (len < PRINTF_NTOA_BUFFER_SIZE));
  }

  _ntoa_format(s, buf, len, negative, (unsigned int)base, prec, width, flags);
}


#endif  // PRINTF_SUPPORT_LONG_LONG


// internal itoa for 'long long' type
#if defined(PRINTF_SUPPORT_LONG_LONG)
static void _ntoa_long_long(Sink* s, unsigned long long value, bool negative, unsigned long long base, unsigned int prec, unsigned int width, unsigned int flags)
{
  char buf[PRINTF_NTOA_BUFFER_SIZE];
  size_t len = 0U;

  // no hash for 0 values
  if (!value) {
    flags &= ~FLAGS_HASH;
  }

  // write if precision != 0 and value is != 0
  if (!(flags & FLAGS_PRECISION) || value) {
    if (base == 10U) {
      // two digits per division; a 64-bit value has at most 20 digits, the buffer holds 32
      while (value >= 100U) {
        const unsigned int d = (unsigned int)(value % 100U);
        value /= 100U;
        buf[len++] = _digit_pairs[2U * d + 1U];
        buf[len++] = _digit_pairs[2U * d];
      }
      if (value >= 10U) {
        buf[len++] = _digit_pairs[2U * (unsigned int)value + 1U];
        buf[len++] = _digit_pairs[2U * (unsigned int)value];
      }
      else {
        buf[len++] = (char)('0' + (unsigned int)value);
      }
    }
    else do {
      const char digit = (char)(value % base);
      buf[len++] = digit < 10 ? '0' + digit : (flags & FLAGS_UPPERCASE ? 'A' : 'a') + digit - 10;
      value /= base;
    } while (value && (len < PRINTF_NTOA_BUFFER_SIZE));
  }

  _ntoa_format(s, buf, len, negative, (unsigned int)base, prec, width, flags);
}
#endif  // PRINTF_SUPPORT_LONG_LONG


#if defined(PRINTF_SUPPORT_FLOAT)

// powers of ten, exact up to 1e22
#define PRINTF_POW10_MAX 22
static const double pow10_tbl[PRINTF_POW10_MAX + 1] = {
  1e00, 1e01, 1e02, 1e03, 1e04, 1e05, 1e06, 1e07, 1e08, 1e09,
  1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19,
  1e20, 1e21, 1e22 };

#if defined(PRINTF_SUPPORT_EXPONENTIAL)
// forward declaration so that _ftoa can switch to exp notation for values > PRINTF_MAX_FLOAT
static void _etoa(Sink* s, double value, unsigned int prec, unsigned int width, unsigned int flags);
#endif

// internal ftoa for fixed decimal floating point
static void _ftoa(Sink* s, double value, unsigned int prec, unsigned int width, unsigned int flags)
{
  char buf[PRINTF_FTOA_BUFFER_SIZE];
  size_t len  = 0U;
  double diff = 0.0;

  // test for special values
  if (is_nan (value)) {
    _out_rev(s, "nan", 3, width, flags);
    return;
  }
  if (value < -DBL_MAX) {
    _out_rev(s, "fni-", 4, width, flags);
    return;
  }
  if (value > DBL_MAX) {
    _out_rev(s, (flags & FLAGS_PLUS) ? "fni+" : "fni", (flags & FLAGS_PLUS) ? 4U : 3U, width, flags);
    return;
  }

#ifdef PRINTF_MAX_FLOAT
  // test for very large values
  // standard printf behavior is to print EVERY whole number digit -- which could be 100s of characters overflowing your buffers == bad
  if ((value >= PRINTF_MAX_FLOAT) || (value <= -PRINTF_MAX_FLOAT)) {
#if defined(PRINTF_SUPPORT_EXPONENTIAL)
    _etoa(s, value, prec, width, flags);
#endif
    return;
  }
#endif

  // test for negative
  bool negative = false;
  if (sign_bit(value)) {
    negative = true;
    value = 0 - value;
  }

  // set default precision, if not set explicitly
  if (!(flags & FLAGS_PRECISION)) {
    prec = PRINTF_DEFAULT_FLOAT_PRECISION;
  }
  else if (prec > PRINTF_MAX_FTOA_PREC) {
    // limit precision where only noise can be expected
    len = _fill(buf, len, PRINTF_FTOA_BUFFER_SIZE, prec - PRINTF_MAX_FTOA_PREC, '0');
    prec = PRINTF_MAX_FTOA_PREC;
  }

  uint64_t whole = (uint64_t)value;
  double tmp = (value - (double)whole) * pow10_tbl[prec];
  uint64_t frac = (uint64_t)tmp;
  diff = tmp - frac;

  if (diff > 0.5) {
    ++frac;
    // handle rollover, e.g. case 0.99 with prec 1 is 1.0
    if (frac >= pow10_tbl[prec]) {
      frac = 0;
      ++whole;
    }
  }
  else if (diff < 0.5) {
  }
  else if ((frac == 0U) || (frac & 1U)) {
    // if halfway, round up if odd OR if last digit is 0
    ++frac;
  }

  if (prec == 0U) {
    diff = value - (double)whole;
    if ((!(diff < 0.5) || (diff > 0.5)) && (whole & 1)) {
      // exactly 0.5 and ODD, then round up
      // 1.5 -> 2, but 2.5 -> 2
      ++whole;
    }
    if ((flags & FLAGS_HASH) && (len < PRINTF_FTOA_BUFFER_SIZE)) {
      buf[len++] = '.';
    }
  }
  else {
    unsigned int count = prec;
    // now do fractional part, as an unsigned number
    while (len < PRINTF_FTOA_BUFFER_SIZE) {
      --count;
      buf[len++] = (char)(48U + (frac % 10U));
      if (!(frac /= 10U)) {
        break;
      }
    }
    // add extra 0s
    len = _fill(buf, len, PRINTF_FTOA_BUFFER_SIZE, len + count, '0');
    if (len < PRINTF_FTOA_BUFFER_SIZE) {
      // add decimal
      buf[len++] = '.';
    }
  }

  // do whole part, number is reversed
  while (len < PRINTF_FTOA_BUFFER_SIZE) {
    buf[len++] = (char)(48 + (whole % 10));
    if (!(whole /= 10)) {
      break;
    }
  }

  // %g: drop trailing zeros of the fraction and a then-bare decimal point
  if ((flags & FLAGS_ADAPT_EXP) && !(flags & FLAGS_HASH) && prec) {
    size_t z = 0U;
    while ((z < len) && (buf[z] == '0')) {
      ++z;
    }
    if ((z < len) && (buf[z] == '.')) {
      ++z;
    }
    len -= z;
    for (size_t i = 0U; i < len; i++) {
      buf[i] = buf[i + z];
    }
  }

  // pad leading zeros
  if (!(flags & FLAGS_LEFT) && (flags & FLAGS_ZEROPAD)) {
    if (width && (negative || (flags & (FLAGS_PLUS | FLAGS_SPACE)))) {
      width--;
    }
    len = _fill(buf, len, PRINTF_FTOA_BUFFER_SIZE, width, '0');
  }

  if (len < PRINTF_FTOA_BUFFER_SIZE) {
    if (negative) {
      buf[len++] = '-';
    }
    else if (flags & FLAGS_PLUS) {
      buf[len++] = '+';  // ignore the space if the '+' exists
    }
    else if (flags & FLAGS_SPACE) {
      buf[len++] = ' ';
    }
  }

  _out_rev(s, buf, len, width, flags);
}


#if defined(PRINTF_SUPPORT_EXPONENTIAL)
// value * 10^-expval; beyond the table in steps, only reached by extreme values
static double _mantissa(double value, int expval)
{
  if (expval >= 0) {
    while (expval > PRINTF_POW10_MAX) {
      value /= pow10_tbl[PRINTF_POW10_MAX];
      expval -= PRINTF_POW10_MAX;
    }
    return value / pow10_tbl[expval];
  }
  expval = -expval;
  while (expval > PRINTF_POW10_MAX) {
    value *= pow10_tbl[PRINTF_POW10_MAX];
    expval -= PRINTF_POW10_MAX;
  }
  return value * pow10_tbl[expval];
}

// internal ftoa variant for exponential floating-point type, contributed by Martijn Jasperse <m.jasperse@gmail.com>
static void _etoa(Sink* s, double value, unsigned int prec, unsigned int width, unsigned int flags)
{
  // check for NaN and special values
  if (is_nan (value) || (value > DBL_MAX) || (value < -DBL_MAX)) {
    _ftoa(s, value, prec, width, flags);
    return;
  }

  // determine the sign
  const bool negative = sign_bit(value);
  if (negative) {
    value = -value;
  }

  // default precision; _ftoa must not default it again
  if (!(flags & FLAGS_PRECISION)) {
    prec = PRINTF_DEFAULT_FLOAT_PRECISION;
    flags |= FLAGS_PRECISION;
  }

  // in "%g" mode, "prec" is the number of *significant figures* not decimals; 0 means 1
  unsigned int sigfigs = prec;
  if (flags & FLAGS_ADAPT_EXP) {
    sigfigs = prec ? prec : 1U;
    prec = sigfigs - 1U;
  }

  // determine the decimal exponent and the mantissa in [1, 10)
  int expval = 0;
  double mant = value;
  if (value != 0) {
    union {
      uint64_t U;
      double   F;
    } conv;
    conv.F = value;
    int exp2 = (int)((conv.U >> 52U) & 0x07FFU) - 1023;           // effectively log2
    conv.U = (conv.U & ((1ULL << 52U) - 1U)) | (1023ULL << 52U);  // drop the exponent so conv.F is now in [1,2)
    // estimate log10 from the log2 integer part and an expansion of ln around 1.5, exact lookup corrects it
    expval = (int)(0.1760912590558 + exp2 * 0.301029995663981 + (conv.F - 1.5) * 0.289529654602168);
    mant = _mantissa(value, expval);
    while (mant < 1.0) {
      --expval;
      mant = _mantissa(value, expval);
    }
    while (mant >= 10.0) {
      ++expval;
      mant = _mantissa(value, expval);
    }
    // rounding to the requested decimals may carry into a new leading digit
    const unsigned int rprec = prec < PRINTF_MAX_FTOA_PREC ? prec : PRINTF_MAX_FTOA_PREC;
    if (mant >= 10.0 - 0.5 / pow10_tbl[rprec]) {
      ++expval;
      mant = _mantissa(value, expval);
    }
  }

  // the exponent format is "%+03d" and largest value is "307", so set aside 4-5 characters
  unsigned int minwidth = ((expval < 100) && (expval > -100)) ? 4U : 5U;

  // "%g" mode: use "%f" style when P > X >= -4, with P - 1 - X decimals
  if ((flags & FLAGS_ADAPT_EXP) && (expval >= -4) && (expval < (int)sigfigs) && (value < PRINTF_MAX_FLOAT)) {
    prec = (unsigned int)((int)sigfigs - 1 - expval);
    // no characters in exponent
    minwidth = 0U;
    expval   = 0;
    mant     = value;
  }

  // will everything fit?
  unsigned int fwidth = width;
  if (width > minwidth) {
    // we didn't fall-back so subtract the characters required for the exponent
    fwidth -= minwidth;
  } else {
    // not enough characters, so go back to default sizing
    fwidth = 0U;
  }
  if ((flags & FLAGS_LEFT) && minwidth) {
    // if we're padding on the right, DON'T pad the floating part
    fwidth = 0U;
  }

  // output the floating part
  const size_t start_idx = s->idx;
  _ftoa(s, negative ? -mant : mant, prec, fwidth, flags);

  // output the exponent part
  if (minwidth) {
    // output the exponential symbol
    _put(s, (flags & FLAGS_UPPERCASE) ? 'E' : 'e');
    // output the exponent value
    _ntoa_long(s, (expval < 0) ? -expval : expval, expval < 0, 10, 0, minwidth-1, FLAGS_ZEROPAD | FLAGS_PLUS);
    // might need to right-pad spaces
    if ((flags & FLAGS_LEFT) && (s->idx - start_idx < width)) {
      _put_fill(s, ' ', width - (s->idx - start_idx));
    }
  }
}
#endif  // PRINTF_SUPPORT_EXPONENTIAL
#endif  // PRINTF_SUPPORT_FLOAT


// internal vsnprintf
static void _vsnprintf(Sink* s, const char* format, va_list va)
{
  unsigned int flags, width, precision, n;

  while (*format)
  {
    // format specifier?  %[flags][width][.precision][length]
    if (*format != '%') {
      // no: copy the literal run
      const char* run = format;
      while (*format && (*format != '%')) {
        format++;
      }
      _put_n(s, run, (size_t)(format - run));
      continue;
    }
    else {
      // yes, evaluate it
      format++;
    }

    // evaluate flags
    flags = 0U;
    do {
      switch (*format) {
        case '0': flags |= FLAGS_ZEROPAD; format++; n = 1U; break;
        case '-': flags |= FLAGS_LEFT;    format++; n = 1U; break;
        case '+': flags |= FLAGS_PLUS;    format++; n = 1U; break;
        case ' ': flags |= FLAGS_SPACE;   format++; n = 1U; break;
        case '#': flags |= FLAGS_HASH;    format++; n = 1U; break;
        default :                                   n = 0U; break;
      }
    } while (n);

    // evaluate width field
    width = 0U;
    if (_is_digit(*format)) {
      width = _atoi(&format);
    }
    else if (*format == '*') {
      const int w = va_arg(va, int);
      if (w < 0) {
        flags |= FLAGS_LEFT;    // reverse padding
        width = (unsigned int)-w;
      }
      else {
        width = (unsigned int)w;
      }
      format++;
    }

    // evaluate precision field
    precision = 0U;
    if (*format == '.') {
      flags |= FLAGS_PRECISION;
      format++;
      if (_is_digit(*format)) {
        precision = _atoi(&format);
      }
      else if (*format == '*') {
        const int prec = (int)va_arg(va, int);
        precision = prec > 0 ? (unsigned int)prec : 0U;
        format++;
      }
    }

    // evaluate length field
    switch (*format) {
      case 'l' :
        flags |= FLAGS_LONG;
        format++;
        if (*format == 'l') {
          flags |= FLAGS_LONG_LONG;
          format++;
        }
        break;
      case 'h' :
        flags |= FLAGS_SHORT;
        format++;
        if (*format == 'h') {
          flags |= FLAGS_CHAR;
          format++;
        }
        break;
#if defined(PRINTF_SUPPORT_PTRDIFF_T)
      case 't' :
        flags |= (sizeof(ptrdiff_t) == sizeof(long) ? FLAGS_LONG : FLAGS_LONG_LONG);
        format++;
        break;
#endif
      case 'j' :
        flags |= (sizeof(intmax_t) == sizeof(long) ? FLAGS_LONG : FLAGS_LONG_LONG);
        format++;
        break;
      case 'z' :
        flags |= (sizeof(size_t) == sizeof(long) ? FLAGS_LONG : FLAGS_LONG_LONG);
        format++;
        break;
      default :
        break;
    }

    // evaluate specifier
    switch (*format) {
      case 'd' :
      case 'i' :
      case 'u' :
      case 'x' :
      case 'X' :
      case 'o' :
      case 'b' : {
        // set the base
        unsigned int base;
        if (*format == 'x' || *format == 'X') {
          base = 16U;
        }
        else if (*format == 'o') {
          base =  8U;
        }
        else if (*format == 'b') {
          base =  2U;
        }
        else {
          base = 10U;
          flags &= ~FLAGS_HASH;   // no hash for dec format
        }
        // uppercase
        if (*format == 'X') {
          flags |= FLAGS_UPPERCASE;
        }

        // no plus or space flag for u, x, X, o, b
        if ((*format != 'i') && (*format != 'd')) {
          flags &= ~(FLAGS_PLUS | FLAGS_SPACE);
        }

        // ignore '0' flag when precision is given
        if (flags & FLAGS_PRECISION) {
          flags &= ~FLAGS_ZEROPAD;
        }

        // convert the integer
        if ((*format == 'i') || (*format == 'd')) {
          // signed
          if (flags & FLAGS_LONG_LONG) {
#if defined(PRINTF_SUPPORT_LONG_LONG)
            const long long value = va_arg(va, long long);
            _ntoa_long_long(s, (unsigned long long)(value > 0 ? value : 0 - value), value < 0, base, precision, width, flags);
#endif
          }
          else if (flags & FLAGS_LONG) {
            const long value = va_arg(va, long);
            _ntoa_long(s, (unsigned long)(value > 0 ? value : 0 - value), value < 0, base, precision, width, flags);
          }
          else {
            const int value = (flags & FLAGS_CHAR) ? (char)va_arg(va, int) : (flags & FLAGS_SHORT) ? (short int)va_arg(va, int) : va_arg(va, int);
            _ntoa_long(s, (unsigned int)(value > 0 ? value : 0 - value), value < 0, base, precision, width, flags);
          }
        }
        else {
          // unsigned
          if (flags & FLAGS_LONG_LONG) {
#if defined(PRINTF_SUPPORT_LONG_LONG)
            _ntoa_long_long(s, va_arg(va, unsigned long long), false, base, precision, width, flags);
#endif
          }
          else if (flags & FLAGS_LONG) {
            _ntoa_long(s, va_arg(va, unsigned long), false, base, precision, width, flags);
          }
          else {
            const unsigned int value = (flags & FLAGS_CHAR) ? (unsigned char)va_arg(va, unsigned int) : (flags & FLAGS_SHORT) ? (unsigned short int)va_arg(va, unsigned int) : va_arg(va, unsigned int);
            _ntoa_long(s, value, false, base, precision, width, flags);
          }
        }
        format++;
        break;
      }
#if defined(PRINTF_SUPPORT_FLOAT)
      case 'f' :
      case 'F' :
        if (*format == 'F') flags |= FLAGS_UPPERCASE;
        _ftoa(s, va_arg(va, double), precision, width, flags);
        format++;
        break;
#if defined(PRINTF_SUPPORT_EXPONENTIAL)
      case 'e':
      case 'E':
      case 'g':
      case 'G':
        if ((*format == 'g')||(*format == 'G')) flags |= FLAGS_ADAPT_EXP;
        if ((*format == 'E')||(*format == 'G')) flags |= FLAGS_UPPERCASE;
        _etoa(s, va_arg(va, double), precision, width, flags);
        format++;
        break;
#endif  // PRINTF_SUPPORT_EXPONENTIAL
#endif  // PRINTF_SUPPORT_FLOAT
      case 'c' : {
        // pre padding
        if (!(flags & FLAGS_LEFT) && (width > 1U)) {
          _put_fill(s, ' ', width - 1U);
        }
        // char output
        _put(s, (char)va_arg(va, int));
        // post padding
        if ((flags & FLAGS_LEFT) && (width > 1U)) {
          _put_fill(s, ' ', width - 1U);
        }
        format++;
        break;
      }

      case 's' : {
        const char* p = va_arg(va, char*);
        if (!p) {
          p = "(null)";
        }
        const size_t l = _strnlen_s(p, (flags & FLAGS_PRECISION) ? precision : (size_t)-1);
        // pre padding
        if (!(flags & FLAGS_LEFT) && (l < width)) {
          _put_fill(s, ' ', width - l);
        }
        // string output
        _put_n(s, p, l);
        // post padding
        if ((flags & FLAGS_LEFT) && (l < width)) {
          _put_fill(s, ' ', width - l);
        }
        format++;
        break;
      }

      case 'p' : {
        width = sizeof(void*) * 2U;
        flags |= FLAGS_ZEROPAD | FLAGS_UPPERCASE;
#if defined(PRINTF_SUPPORT_LONG_LONG)
        const bool is_ll = sizeof(uintptr_t) == sizeof(long long);
        if (is_ll) {
          _ntoa_long_long(s, (uintptr_t)va_arg(va, void*), false, 16U, precision, width, flags);
        }
        else {
#endif
          _ntoa_long(s, (unsigned long)((uintptr_t)va_arg(va, void*)), false, 16U, precision, width, flags);
#if defined(PRINTF_SUPPORT_LONG_LONG)
        }
#endif
        format++;
        break;
      }

      case '%' :
        _put(s, '%');
        format++;
        break;

      default :
        _put(s, *format);
        format++;
        break;
    }
  }

  // termination
  if (s->max) {
    s->buf[s->idx < s->max ? s->idx : s->max - 1U] = (char)0;
  }
}


///////////////////////////////////////////////////////////////////////////////

static void _putchar_sink(char character, void* arg)
{
  (void)arg;
  _putchar(character);
}


int printf(const char* format, ...)
{
  va_list va;
  va_start(va, format);
  Sink s = { NULL, 0U, 0U, _putchar_sink, NULL };
  _vsnprintf(&s, format, va);
  va_end(va);
  return (int)s.idx;
}


int sprintf(char* buffer, const char* format, ...)
{
  va_list va;
  va_start(va, format);
  Sink s = { buffer, 0U, (size_t)-1, NULL, NULL };
  _vsnprintf(&s, format, va);
  va_end(va);
  return (int)s.idx;
}


int snprintf(char* buffer, size_t count, const char* format, ...)
{
  va_list va;
  va_start(va, format);
  Sink s = { buffer, 0U, buffer ? count : 0U, NULL, NULL };
  _vsnprintf(&s, format, va);
  va_end(va);
  return (int)s.idx;
}


int vprintf(const char* format, va_list va)
{
  Sink s = { NULL, 0U, 0U, _putchar_sink, NULL };
  _vsnprintf(&s, format, va);
  return (int)s.idx;
}


int vsnprintf(char* buffer, size_t count, const char* format, va_list va)
{
  Sink s = { buffer, 0U, buffer ? count : 0U, NULL, NULL };
  _vsnprintf(&s, format, va);
  return (int)s.idx;
}


int fctprintf(void (*out)(char character, void* arg), void* arg, const char* format, ...)
{
  va_list va;
  va_start(va, format);
  Sink s = { NULL, 0U, 0U, out, arg };
  _vsnprintf(&s, format, va);
  va_end(va);
  return (int)s.idx;
}
