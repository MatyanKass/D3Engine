# Compiler flags for engine targets.
# Determinism (spec 4.11): no fast-math, no FMA contraction in core/physics code.
# Floating-point rules alone (no warning flags): for third-party code whose
# arithmetic is part of the simulation (Luau VM and compiler: number semantics,
# constant folding). Same switches as d3_engine_flags.
#
# MSVC: Luau's headers switch the floating-point mode locally with
# `#pragma float_control(precise, off, push)` (LUAU_FASTMATH_BEGIN in luaconf.h, around
# floor/mod helpers), and MSVC rejects that pragma under /fp:strict (error C3199). So
# third-party targets get /fp:precise there: no fast-math, and no FMA contraction on
# x64 unless /arch:AVX2 is given, which Kinex never passes.
function(d3_deterministic_fp target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /fp:precise)
  else()
    target_compile_options(${target} PRIVATE -ffp-contract=off -fno-fast-math)
  endif()
endfunction()

function(d3_engine_flags target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /W4 /permissive- /utf-8 /fp:strict /Zc:__cplusplus /EHsc)
    target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS NOMINMAX)
  else()
    target_compile_options(${target} PRIVATE -Wall -Wextra -ffp-contract=off -fno-fast-math)
  endif()
endfunction()
