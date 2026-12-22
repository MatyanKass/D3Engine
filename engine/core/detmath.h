// Kinex (D3 Engine) — deterministic math for simulation code.
// Same bits on every platform/compiler (built with /fp:strict, no FMA
// contraction): own range reduction + fdlibm/FreeBSD minimax kernels.
// Accurate to ~1 ulp for |x| < ~1.6e6 rad; beyond that still deterministic but
// less accurate. Use these (not std::sin/cos) inside physics/logic steps.
#pragma once

namespace d3::detmath {

double sin(double x);
double cos(double x);
// IEEE-754 sqrt is correctly rounded on all targets, so this is std::sqrt.
double sqrt(double x);

// fdlibm ports (core/detmath_fdlibm.inc): only + - * / sqrt and bit moves, so
// the same bits everywhere; accuracy as fdlibm (< 1 ulp) for atan, atan2, exp,
// log, log10, pow. tan uses the fdlibm kernel on this file's range reduction
// (same accuracy note as sin/cos). asin, acos and log2 are composed from the
// others: deterministic, a few ulp.
double tan(double x);
double atan(double x);
double atan2(double y, double x);
double asin(double x);
double acos(double x);
double exp(double x);
double log(double x);
double log10(double x);
double log2(double x);
double pow(double x, double y);

}  // namespace d3::detmath
