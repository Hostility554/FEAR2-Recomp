// msvcr80.dll's old "_CI*" x87 math helpers. These take no stack args: the
// single operand arrives in ST(0) (the real x87 register stack, via `fld`
// before the call) and the result replaces it in place. Callers are
// generated code using the macro call form `imp_msvcr80__CIxxx(c)`.
#include <cmath>
#include <cstring>

#include "../shim.h"

namespace {
// double arg i (two consecutive 32-bit stack slots, low then high) -- the
// plain cdecl double-argument ABI, unlike the FPU-stack-only _CI* family
// above: these functions (ceil/floor/_finite) take their argument on the
// ordinary stack and return through ST(0) like any CRT function returning
// double.
double arg_f64(const shim::Args& a, int i) {
    const uint64_t bits = (uint64_t(a[i + 1]) << 32) | a[i];
    double v;
    std::memcpy(&v, &bits, 8);
    return v;
}
}  // namespace

CDECL(msvcr80, ceil) {
    fpush(c, std::ceil(arg_f64(a, 0)));
    return 0;
}
CDECL(msvcr80, floor) {
    fpush(c, std::floor(arg_f64(a, 0)));
    return 0;
}
CDECL(msvcr80, _finite) { return std::isfinite(arg_f64(a, 0)) ? 1u : 0u; }

CDECL(msvcr80, _CIcos) { ST(0) = std::cos(ST(0)); return 0; }
CDECL(msvcr80, _CIsin) { ST(0) = std::sin(ST(0)); return 0; }
CDECL(msvcr80, _CItan) { ST(0) = std::tan(ST(0)); return 0; }
CDECL(msvcr80, _CIasin) { ST(0) = std::asin(ST(0)); return 0; }
CDECL(msvcr80, _CIacos) { ST(0) = std::acos(ST(0)); return 0; }
CDECL(msvcr80, _CIatan) { ST(0) = std::atan(ST(0)); return 0; }
CDECL(msvcr80, _CIexp) { ST(0) = std::exp(ST(0)); return 0; }
CDECL(msvcr80, _CIlog) { ST(0) = std::log(ST(0)); return 0; }
CDECL(msvcr80, _CIlog10) { ST(0) = std::log10(ST(0)); return 0; }
CDECL(msvcr80, _CIsqrt) { ST(0) = std::sqrt(ST(0)); return 0; }
CDECL(msvcr80, _CIsinh) { ST(0) = std::sinh(ST(0)); return 0; }
CDECL(msvcr80, _CIcosh) { ST(0) = std::cosh(ST(0)); return 0; }
CDECL(msvcr80, _CItanh) { ST(0) = std::tanh(ST(0)); return 0; }

// MSVC x87 binary helpers receive both operands on the guest x87 stack.
// The top value is the second C argument; return one result in ST(0).
CDECL(msvcr80, _CIfmod) {
    ST(1) = std::fmod(ST(1), ST(0));
    fpop(c);
    return 0;
}
CDECL(msvcr80, _CIpow) {
    ST(1) = std::pow(ST(1), ST(0));
    fpop(c);
    return 0;
}
CDECL(msvcr80, _CIatan2) {
    ST(1) = std::atan2(ST(1), ST(0));
    fpop(c);
    return 0;
}
