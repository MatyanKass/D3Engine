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

}  // namespace d3::detmath
