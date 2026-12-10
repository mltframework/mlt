# Copyright (C) 2026 Meltytech, LLC
#
# Source of truth for shaders/movit/blur.hook, diffusion.hook, and glow.hook.
# The prefilter body, its WHEN expression, and its output-size rule are each
# written once. The logistic kernel is written once and emitted for the
# horizontal and vertical passes. libplacebo user shaders have no include and
# no data-dependent pass count, so this script repeats the prefilter pass. Edit
# this file, then run it; do not edit the generated hooks.
#
#   cmake -P src/modules/placebo/shaders/movit/gen_blur_hook.cmake
#   cmake -DHOOK_KIND=diffusion -P src/modules/placebo/shaders/movit/gen_blur_hook.cmake
#   cmake -DHOOK_KIND=glow -P src/modules/placebo/shaders/movit/gen_blur_hook.cmake
#
# HOOK_KIND=blur (the default) writes blur.hook. HOOK_KIND=diffusion writes
# diffusion.hook: the same blur, then a white-diffusion overlay.
# HOOK_KIND=glow writes glow.hook: highlight cutoff, the same blur, then an
# additive mix onto the original picture.

cmake_minimum_required(VERSION 3.16)

if(NOT HOOK_KIND)
  set(HOOK_KIND blur)
endif()
if(NOT HOOK_KIND STREQUAL "blur" AND NOT HOOK_KIND STREQUAL "diffusion" AND NOT HOOK_KIND STREQUAL "glow")
  message(FATAL_ERROR "HOOK_KIND must be blur, diffusion, or glow, not '${HOOK_KIND}'")
endif()

# 2^14 = 16384, which is the largest profile dimension MLT accepts. One pass
# per halving brings that width down to a single pixel.
set(prefilter_passes 14)

# True while some dimension is still larger than one pixel and the radius,
# scaled into the current texture, is wider than the 16-tap kernel can hold
# (adjusted_radius * 1.5 > num_taps/2). Identical at every level: CUR is the
# texture the previous pass saved, or the linearize pass when this one skips.
set(prefilter_when "CUR.w 1 > CUR.h 1 > + 0 > radius CUR.w * HOOKED.w / 1.5 * 8 > *")

# Output size of one 2x box: max(floor(n / 2), 1). RPN has no floor. a = n/2 -
# 0.1 is in [k, k+1) for integer n = 2k or 2k+1, and roundf of the expression
# below is max(floor(n / 2), 1). The fragment body uses that same rule.
function(halve_rpn component out_var)
  set(a "${component} 2 / 0.1 -")
  set(${out_var} "${a} 1 > ${a} * ${a} 1 > ! 1 * +" PARENT_SCOPE)
endfunction()
halve_rpn("CUR.w" prefilter_width)
halve_rpn("CUR.h" prefilter_height)

set(prefilter_body [=[
vec4 hook() {
    vec2 out_size = max(floor(CUR_size * 0.5), vec2(1.0));
    vec2 halve = vec2(greaterThan(CUR_size, vec2(1.5)));
    vec2 src = floor(CUR_pos * out_size - 0.4) * 2.0;
    vec2 t00 = (src + 0.5) * CUR_pt;
    vec2 ox = vec2(halve.x * CUR_pt.x, 0.0);
    vec2 oy = vec2(0.0, halve.y * CUR_pt.y);
    vec4 sum = textureLod(CUR_raw, t00, 0.0) + textureLod(CUR_raw, t00 + ox, 0.0)
        + textureLod(CUR_raw, t00 + oy, 0.0) + textureLod(CUR_raw, t00 + ox + oy, 0.0);
    return sum * CUR_mul * 0.25;
}
]=])

# @SRC@, @DX@, and @DY@ select the sampled texture and the texel step.
# @EPILOGUE@ is empty on the horizontal pass. The vertical pass unpremultiplies.
set(kernel_body [=[
#define NUM_TAPS 16

float tap_weight(float dist, float sigma) {
    float s = sigma * sqrt(3.0) / 3.141592653589793;
    float z = dist / (2.0 * s);
    float c = cosh(z);
    return 1.0 / (c * c);
}

vec4 hook() {
    float sigma = radius * @SRC@_size.x / HOOKED_size.x;
    vec4 center = textureLod(@SRC@_raw, @SRC@_pos, 0.0) * @SRC@_mul;
    vec4 acc = center;
    if (sigma >= 1e-3) {
        float sum = 0.0;
        for (int i = 0; i <= NUM_TAPS; i++) {
            float w = tap_weight(float(i), sigma);
            sum += (i == 0) ? w : 2.0 * w;
        }

        acc = vec4(tap_weight(0.0, sigma) / sum) * center;
        for (int i = 1; i <= NUM_TAPS / 2; i++) {
            float base = float(i * 2 - 1);
            float w1 = tap_weight(base, sigma) / sum;
            float w2 = tap_weight(base + 1.0, sigma) / sum;
            float z = (abs(w1 + w2) < 1e-6) ? 0.5 : w2 / (w1 + w2);
            float pix = base + z;
            vec2 d = vec2(pix * @DX@, pix * @DY@);
            vec4 pair = (textureLod(@SRC@_raw, @SRC@_pos - d, 0.0)
                            + textureLod(@SRC@_raw, @SRC@_pos + d, 0.0))
                * @SRC@_mul;
            acc += vec4(w1 + w2) * pair;
        }
    }
@EPILOGUE@
}
]=])

set(horizontal_epilogue "    return acc;")
# Diffusion and glow keep this pass premultiplied in linear light. Their final
# overlay/mix pass unpremultiplies, delinearizes, and re-premultiplies for MAIN
# output.
if(HOOK_KIND STREQUAL "diffusion" OR HOOK_KIND STREQUAL "glow")
  set(vertical_epilogue "    return acc;")
else()
  set(vertical_epilogue [=[
    if (acc.a > 1e-6)
        acc.rgb /= acc.a;
    else
        acc.rgb = vec3(0.0);
    acc = delinearize(acc);
    acc.rgb *= acc.a;
    return acc;]=])
endif()

function(emit_kernel out_var src dx dy epilogue)
  set(text "${kernel_body}")
  string(REPLACE "@SRC@" "${src}" text "${text}")
  string(REPLACE "@DX@" "${dx}" text "${text}")
  string(REPLACE "@DY@" "${dy}" text "${text}")
  string(REPLACE "@EPILOGUE@" "${epilogue}" text "${text}")
  set(${out_var} "${text}" PARENT_SCOPE)
endfunction()

emit_kernel(horizontal_kernel "CUR" "CUR_pt.x" "0.0" "${horizontal_epilogue}")
emit_kernel(vertical_kernel "H" "0.0" "H_pt.y" "${vertical_epilogue}")

if(HOOK_KIND STREQUAL "diffusion")
  set(pass_prefix "movit diffusion")
  set(radius_default "3.0")
  set(header_comment [=[
// Generated by shaders/movit/gen_blur_hook.cmake. Do not edit.
// Copyright (C) 2026 Meltytech, LLC
//
// White diffusion following Movit's DiffusionEffect. The picture is blurred
// with the same logistic kernel as movit.blur, then mixed toward that blur by
// the original Rec.709 luminance times mix_amount. Sixteen taps are packed into
// bilinear samples. Wider radii are reduced by 2x box passes until the
// adjusted radius fits those taps.
//
// MAIN is already premultiplied in the encoded transfer, and the renderer
// divides by alpha once on the way out. This hook unpremultiplies, linearizes,
// premultiplies in linear light, blurs and overlays, then writes encoded
// premultiplied samples.]=])
  # mix is a GLSL built-in. libplacebo #defines //!PARAM names before linearize,
  # which calls mix(), so the parameter is mix_amount.
  set(extra_params [=[

//!PARAM mix_amount
//!DESC How much of the blur is overlaid, scaled by the original luminance
//!TYPE DYNAMIC float
//!MINIMUM 0.0
//!MAXIMUM 1.0
0.3]=])
  set(linearize_epilogue "")
elseif(HOOK_KIND STREQUAL "glow")
  set(pass_prefix "movit glow")
  set(radius_default "20.0")
  set(header_comment [=[
// Generated by shaders/movit/gen_blur_hook.cmake. Do not edit.
// Copyright (C) 2026 Meltytech, LLC
//
// Glow following Movit's GlowEffect. Highlights above highlight_cutoff are cut
// out in linear premultiplied light, blurred with the same logistic kernel as
// movit.blur, and added back onto the original picture scaled by blur_mix with
// alpha clamped to [0, 1]. Sixteen taps are packed into bilinear samples. Wider
// radii are reduced by 2x box passes until the adjusted radius fits those taps.
//
// MAIN is already premultiplied in the encoded transfer, and the renderer
// divides by alpha once on the way out. This hook unpremultiplies, linearizes,
// premultiplies in linear light, cuts out and blurs highlights, mixes onto the
// original, then writes encoded premultiplied samples.]=])
  set(extra_params [=[


//!PARAM blur_mix
//!DESC Strength of the blurred highlights added onto the original picture
//!TYPE DYNAMIC float
//!MINIMUM 0.0
//!MAXIMUM 1.0
1.0

//!PARAM highlight_cutoff
//!DESC Highlight cutoff threshold subtracted before blurring
//!TYPE DYNAMIC float
//!MINIMUM 0.0
//!MAXIMUM 1.0
0.2]=])
  set(linearize_epilogue "    c = max(c - vec4(highlight_cutoff), 0.0);\n")
else()
  set(pass_prefix "movit blur")
  set(radius_default "3.0")
  set(header_comment [=[
// Generated by shaders/movit/gen_blur_hook.cmake. Do not edit.
// Copyright (C) 2026 Meltytech, LLC
//
// Logistic separable blur following Movit's BlurEffect. The kernel is not a
// Gaussian: each tap is sech^2, with scale s = sigma * sqrt(3) / pi so the
// variance matches a Gaussian of the given radius. Sixteen taps are packed
// into bilinear samples. Wider radii are reduced by 2x box passes until the
// adjusted radius fits those taps, which is the mipmap step in blur_effect.cpp.
//
// MAIN is already premultiplied in the encoded transfer, and the renderer
// divides by alpha once on the way out. This hook unpremultiplies, linearizes,
// premultiplies in linear light, blurs, then writes encoded premultiplied
// samples.]=])
  set(extra_params "")
  set(linearize_epilogue "")
endif()

set(hook "${header_comment}

//!PARAM radius
//!DESC Blur radius (sigma of the logistic kernel)
//!TYPE DYNAMIC float
//!MINIMUM 0.0
${radius_default}${extra_params}

//!HOOK MAIN
//!BIND HOOKED
//!SAVE CUR
//!DESC ${pass_prefix} linearize

vec4 hook() {
    vec4 c = textureLod(HOOKED_raw, HOOKED_pos, 0.0) * HOOKED_mul;
    if (c.a > 1e-6)
        c.rgb /= c.a;
    else
        c.rgb = vec3(0.0);
    c = linearize(c);
    c.rgb *= c.a;
${linearize_epilogue}    return c;
}
")

set(prefilter_pass
"//!HOOK MAIN
//!BIND CUR
//!SAVE CUR
//!DESC ${pass_prefix} prefilter
//!WHEN ${prefilter_when}
//!WIDTH ${prefilter_width}
//!HEIGHT ${prefilter_height}
${prefilter_body}")

foreach(i RANGE 1 ${prefilter_passes})
  string(APPEND hook "${prefilter_pass}")
endforeach()

string(APPEND hook
"//!HOOK MAIN
//!BIND HOOKED
//!BIND CUR
//!SAVE H
//!DESC ${pass_prefix} horizontal
//!WIDTH CUR.w
//!HEIGHT CUR.h

")
string(APPEND hook "${horizontal_kernel}")
if(HOOK_KIND STREQUAL "diffusion" OR HOOK_KIND STREQUAL "glow")
  string(APPEND hook "//!HOOK MAIN
//!BIND HOOKED
//!BIND H
//!SAVE V
//!DESC ${pass_prefix} vertical

")
else()
  string(APPEND hook [=[
//!HOOK MAIN
//!BIND HOOKED
//!BIND H
//!DESC movit blur vertical

]=])
endif()
string(APPEND hook "${vertical_kernel}")

if(HOOK_KIND STREQUAL "diffusion")
  string(APPEND hook [=[
//!HOOK MAIN
//!BIND HOOKED
//!BIND V
//!DESC movit diffusion overlay

vec4 hook() {
    vec4 orig = textureLod(HOOKED_raw, HOOKED_pos, 0.0) * HOOKED_mul;
    if (orig.a > 1e-6)
        orig.rgb /= orig.a;
    else
        orig.rgb = vec3(0.0);
    orig = linearize(orig);
    orig.rgb *= orig.a;
    vec4 blurred = textureLod(V_raw, V_pos, 0.0) * V_mul;
    float luma = clamp(dot(orig.rgb, vec3(0.2126, 0.7152, 0.0722)), 0.0, 1.0);
    float t = luma * mix_amount;
    vec4 acc = orig * (1.0 - t) + blurred * t;
    if (acc.a > 1e-6)
        acc.rgb /= acc.a;
    else
        acc.rgb = vec3(0.0);
    acc = delinearize(acc);
    acc.rgb *= acc.a;
    return acc;
}
]=])
elseif(HOOK_KIND STREQUAL "glow")
  string(APPEND hook [=[
//!HOOK MAIN
//!BIND HOOKED
//!BIND V
//!DESC movit glow mix

vec4 hook() {
    vec4 orig = textureLod(HOOKED_raw, HOOKED_pos, 0.0) * HOOKED_mul;
    if (orig.a > 1e-6)
        orig.rgb /= orig.a;
    else
        orig.rgb = vec3(0.0);
    orig = linearize(orig);
    orig.rgb *= orig.a;
    vec4 blurred = textureLod(V_raw, V_pos, 0.0) * V_mul;
    vec4 acc = orig + vec4(blur_mix) * blurred;
    acc.a = clamp(acc.a, 0.0, 1.0);
    if (acc.a > 1e-6)
        acc.rgb /= acc.a;
    else
        acc.rgb = vec3(0.0);
    acc = delinearize(acc);
    acc.rgb *= acc.a;
    return acc;
}
]=])
endif()

if(HOOK_KIND STREQUAL "diffusion")
  set(out_path "${CMAKE_CURRENT_LIST_DIR}/diffusion.hook")
elseif(HOOK_KIND STREQUAL "glow")
  set(out_path "${CMAKE_CURRENT_LIST_DIR}/glow.hook")
else()
  set(out_path "${CMAKE_CURRENT_LIST_DIR}/blur.hook")
endif()
set(tmp_path "${out_path}.tmp")
# Bracket strings keep the script file's newlines, and file(WRITE) uses the
# platform newline. Both produce CRLF on Windows, so the hook would differ
# from the LF file on every build. Normalize to LF before comparing.
string(REPLACE "\r" "" hook "${hook}")
file(WRITE "${tmp_path}" "${hook}")
configure_file("${tmp_path}" "${tmp_path}.lf" @ONLY NEWLINE_STYLE LF)
execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${tmp_path}.lf" "${out_path}")
file(REMOVE "${tmp_path}" "${tmp_path}.lf")
