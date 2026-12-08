# Compiler flags for engine targets.
# Determinism (spec 4.11): no fast-math, no FMA contraction in core/physics code.
# Floating-point rules alone (no warning flags): for third-party code whose
# arithmetic is part of the simulation (Luau VM and compiler: number semantics,
# constant folding). Same switches as d3_engine_flags.
function(d3_deterministic_fp target)
  if(MSVC)
    target_compile_options(${target} PRIVATE /fp:strict)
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
