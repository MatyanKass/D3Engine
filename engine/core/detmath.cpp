#include "core/detmath.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>

namespace d3::detmath {
namespace {

// pi/2 split into 33-bit chunks (fdlibm e_rem_pio2.c).
constexpr double kInvPio2 = 6.36619772367581382433e-01;
constexpr double kPio2_1 = 1.57079632673412561417e+00;
constexpr double kPio2_2 = 6.07710050630396597660e-11;
constexpr double kPio2_2t = 2.02226624879595063154e-21;
constexpr double kPio2_3 = 2.02226624871116645580e-21;
constexpr double kPio2_3t = 8.47842766036889956997e-32;
constexpr double kPio4 = 7.85398163397448278999e-01;

// FreeBSD k_sin.c: sin(x+y) on [-pi/4, pi/4], y is the tail of x.
double kernel_sin(double x, double y, bool has_tail) {
  constexpr double S1 = -1.66666666666666324348e-01;
  constexpr double S2 = 8.33333333332248946124e-03;
  constexpr double S3 = -1.98412698298579493134e-04;
  constexpr double S4 = 2.75573137070700676789e-06;
  constexpr double S5 = -2.50507602534068634195e-08;
  constexpr double S6 = 1.58969099521155010221e-10;
  const double z = x * x;
  const double w = z * z;
  const double r = S2 + z * (S3 + z * S4) + z * w * (S5 + z * S6);
  const double v = z * x;
  if (!has_tail) return x + v * (S1 + z * r);
  return x - ((z * (0.5 * y - v * r) - y) - v * S1);
}

// FreeBSD k_cos.c: cos(x+y) on [-pi/4, pi/4].
double kernel_cos(double x, double y) {
  constexpr double C1 = 4.16666666666666019037e-02;
  constexpr double C2 = -1.38888888888741095749e-03;
  constexpr double C3 = 2.48015872894767294178e-05;
  constexpr double C4 = -2.75573143513906633035e-07;
  constexpr double C5 = 2.08757232129817482790e-09;
  constexpr double C6 = -1.13596475577881948265e-11;
  const double z = x * x;
  double w = z * z;
  const double r = z * (C1 + z * (C2 + z * C3)) + w * w * (C4 + z * (C5 + z * C6));
  const double hz = 0.5 * z;
  w = 1.0 - hz;
  return w + (((1.0 - w) - hz) + (z * r - x * y));
}

// x = n*(pi/2) + (y0 + y1), |y0 + y1| <= ~pi/4. Returns n mod 4.
// fdlibm "medium" path with all three rounds always taken (exact while
// |n| < 2^20 because each pi/2 chunk has only 33 significant bits).
int reduce(double x, double& y0, double& y1) {
  // Beyond 2^31 rad the quotient no longer fits the exact path (and would not
  // fit an integer at all): fold by an exact fmod first. The value is then only
  // roughly right (double(2*pi) is not 2*pi), but finite and the same everywhere.
  if (std::fabs(x) >= 2147483648.0) x = std::fmod(x, 6.283185307179586);
  const double fn = std::floor(x * kInvPio2 + 0.5);
  double r = x - fn * kPio2_1;
  double t = r;
  double w = fn * kPio2_2;
  r = t - w;
  w = fn * kPio2_2t - ((t - r) - w);
  t = r;
  w = fn * kPio2_3;
  r = t - w;
  w = fn * kPio2_3t - ((t - r) - w);
  y0 = r - w;
  y1 = (r - y0) - w;
  const auto n = static_cast<std::int64_t>(fn);
  return static_cast<int>(((n % 4) + 4) % 4);
}

}  // namespace

double sin(double x) {
  if (std::isnan(x) || std::isinf(x)) return std::numeric_limits<double>::quiet_NaN();
  if (std::fabs(x) <= kPio4) return kernel_sin(x, 0.0, false);
  double y0 = 0.0, y1 = 0.0;
  switch (reduce(x, y0, y1)) {
    case 0: return kernel_sin(y0, y1, true);
    case 1: return kernel_cos(y0, y1);
    case 2: return -kernel_sin(y0, y1, true);
    default: return -kernel_cos(y0, y1);
  }
}

double cos(double x) {
  if (std::isnan(x) || std::isinf(x)) return std::numeric_limits<double>::quiet_NaN();
  if (std::fabs(x) <= kPio4) return kernel_cos(x, 0.0);
  double y0 = 0.0, y1 = 0.0;
  switch (reduce(x, y0, y1)) {
    case 0: return kernel_cos(y0, y1);
    case 1: return -kernel_sin(y0, y1, true);
    case 2: return -kernel_cos(y0, y1);
    default: return kernel_sin(y0, y1, true);
  }
}

double sqrt(double x) { return std::sqrt(x); }

// ---- fdlibm part: atan, atan2, exp, log, log10, pow, tan kernel -----------------
namespace fd {

using u_int32_t = std::uint32_t;
using int32_t = std::int32_t;

inline double fabs(double v) { return std::fabs(v); }  // exact (clears the sign bit)
inline double fd_inf() { return std::numeric_limits<double>::infinity(); }
inline double fd_nan() { return std::numeric_limits<double>::quiet_NaN(); }
inline std::uint64_t bits_of(double d) {
  std::uint64_t u;
  std::memcpy(&u, &d, sizeof u);
  return u;
}
inline double from_bits(std::uint64_t u) {
  double d;
  std::memcpy(&d, &u, sizeof d);
  return d;
}

#define EXTRACT_WORDS(ix0, ix1, d)                                    \
  do {                                                                \
    const std::uint64_t ew_u = bits_of(d);                            \
    (ix0) = static_cast<decltype(ix0)>(static_cast<u_int32_t>(ew_u >> 32)); \
    (ix1) = static_cast<decltype(ix1)>(static_cast<u_int32_t>(ew_u)); \
  } while (0)
#define GET_HIGH_WORD(i, d) (i) = static_cast<decltype(i)>(static_cast<u_int32_t>(bits_of(d) >> 32))
#define GET_LOW_WORD(i, d) (i) = static_cast<decltype(i)>(static_cast<u_int32_t>(bits_of(d)))
#define SET_HIGH_WORD(d, v) \
  (d) = from_bits((static_cast<std::uint64_t>(static_cast<u_int32_t>(v)) << 32) | (bits_of(d) & 0xffffffffull))
#define SET_LOW_WORD(d, v) \
  (d) = from_bits((bits_of(d) & 0xffffffff00000000ull) | static_cast<std::uint64_t>(static_cast<u_int32_t>(v)))

#if defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4127 4146 4244 4245 4389 4456 4457 4701 4703 4756)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#pragma GCC diagnostic ignored "-Wmaybe-uninitialized"
#pragma GCC diagnostic ignored "-Wmisleading-indentation"
#pragma GCC diagnostic ignored "-Wshadow"
#endif
#include "core/detmath_fdlibm.inc"
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#undef EXTRACT_WORDS
#undef GET_HIGH_WORD
#undef GET_LOW_WORD
#undef SET_HIGH_WORD
#undef SET_LOW_WORD

}  // namespace fd

double tan(double x) {
  if (std::isnan(x) || std::isinf(x)) return std::numeric_limits<double>::quiet_NaN();
  if (std::fabs(x) <= kPio4) return fd::fd_kernel_tan(x, 0.0, 1);
  double y0 = 0.0, y1 = 0.0;
  const int n = reduce(x, y0, y1);
  return fd::fd_kernel_tan(y0, y1, 1 - ((n & 1) << 1));  // odd quadrant: -1/tan
}

double atan(double x) { return fd::fd_atan(x); }
double atan2(double y, double x) { return fd::fd_atan2(y, x); }

// asin/acos through atan2 and sqrt (both deterministic): a few ulp, not the
// fdlibm kernels, but the same bits everywhere.
double asin(double x) {
  if (std::isnan(x) || std::fabs(x) > 1.0) return std::numeric_limits<double>::quiet_NaN();
  return fd::fd_atan2(x, std::sqrt((1.0 - x) * (1.0 + x)));
}
double acos(double x) {
  if (std::isnan(x) || std::fabs(x) > 1.0) return std::numeric_limits<double>::quiet_NaN();
  return fd::fd_atan2(std::sqrt((1.0 - x) * (1.0 + x)), x);
}

double exp(double x) { return fd::fd_exp(x); }
double log(double x) { return fd::fd_log(x); }
double log10(double x) { return fd::fd_log10(x); }
double log2(double x) {
  if (!(x > 0.0) || std::isinf(x)) return fd::fd_log(x);  // NaN, -inf, +inf like log
  int e = 0;
  double m = std::frexp(x, &e);  // exact: x = m * 2^e, m in [0.5, 1)
  if (m < 0.70710678118654752) {  // keep m near 1 so e + log2(m) does not cancel
    m *= 2.0;
    --e;
  }
  if (m == 1.0) return static_cast<double>(e);  // powers of two are exact
  constexpr double kInvLn2 = 1.44269504088896338700e+00;
  return static_cast<double>(e) + fd::fd_log(m) * kInvLn2;
}
double pow(double x, double y) { return fd::fd_pow(x, y); }

}  // namespace d3::detmath
