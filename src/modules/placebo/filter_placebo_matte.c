/*
 * filter_placebo_matte.c -- GPU procedural shape/gradient matte and crop filter
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include "color_space.h"
#include "convert.h"
#include "gpu_context.h"
#include "gpu_frame.h"
#include "render_cache.h"
#include "tex_pool.h"
#include "transition_common.h"
#include "vulkan_frame.h"
#include "vulkan_publish.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>

#include <libplacebo/dispatch.h>
#include <libplacebo/gpu.h>
#include <libplacebo/shaders/custom.h>

#include <math.h>
#include <stdlib.h>
#include <string.h>

enum matte_shape {
    MATTE_SHAPE_RECTANGLE = 0,
    MATTE_SHAPE_CIRCLE = 1,
    MATTE_SHAPE_ELLIPSE = 2,
    MATTE_SHAPE_TRIANGLE = 3,
    MATTE_SHAPE_DIAMOND = 4,
    MATTE_SHAPE_LINEAR_GRADIENT = 5,
    MATTE_SHAPE_RADIAL_GRADIENT = 6,
};

enum matte_op {
    MATTE_OP_FILL = 0,
    MATTE_OP_OVERWRITE = 1,
    MATTE_OP_MAXIMUM = 2,
    MATTE_OP_MINIMUM = 3,
    MATTE_OP_ADD = 4,
    MATTE_OP_SUBTRACT = 5,
};

struct matte_params
{
    int shape;
    int op;
    int invert;
    float out_size[2];
    float center[2];
    float half_size[2];
    float radius_px;
    float cos_rot;
    float sin_rot;
    float softness;
    float bg_color[4];
};

static const char *k_matte_header
    = "float matte_eval(vec2 p) {\n"
      "    if (shape == 1) {\n"
      "        if (radius_px <= 1e-6)\n"
      "            return 0.0;\n"
      "    } else if (shape != 5) {\n"
      "        if (half_size.x <= 1e-6 || half_size.y <= 1e-6)\n"
      "            return 0.0;\n"
      "    }\n"
      "    vec2 hs = max(half_size, vec2(1e-4));\n"
      "    if (shape == 5) {\n"
      "        float span = max(hs.x * softness, 0.5);\n"
      "        return smoothstep(span, -span, p.x);\n"
      "    }\n"
      "    if (shape == 6) {\n"
      "        float rn = length(p / hs);\n"
      "        if (softness <= 1e-6) {\n"
      "            vec2 u = p / hs;\n"
      "            float k1 = length(u / hs);\n"
      "            float d = k1 > 1e-6 ? rn * (rn - 1.0) / k1 : -min(hs.x, hs.y);\n"
      "            return smoothstep(0.5, -0.5, d);\n"
      "        }\n"
      "        float r_in = clamp(1.0 - softness, 0.0, 1.0);\n"
      "        return 1.0 - smoothstep(r_in, 1.0, rn);\n"
      "    }\n"
      "    float d = 0.0;\n"
      "    float ref_size = min(hs.x, hs.y);\n"
      "    if (shape == 0) {\n"
      "        float r = clamp(radius_px, 0.0, ref_size);\n"
      "        vec2 q = abs(p) - max(hs - vec2(r), vec2(0.0));\n"
      "        d = length(max(q, vec2(0.0))) + min(max(q.x, q.y), 0.0) - r;\n"
      "    } else if (shape == 1) {\n"
      "        float r = max(radius_px, 0.0);\n"
      "        ref_size = max(r, 1.0);\n"
      "        d = length(p) - r;\n"
      "    } else if (shape == 2) {\n"
      "        vec2 u = p / hs;\n"
      "        float k0 = length(u);\n"
      "        float k1 = length(u / hs);\n"
      "        d = k1 > 1e-6 ? k0 * (k0 - 1.0) / k1 : -ref_size;\n"
      "    } else if (shape == 3) {\n"
      "        vec2 tp = vec2(abs(p.x), p.y + hs.y);\n"
      "        vec2 q = vec2(hs.x, 2.0 * hs.y);\n"
      "        vec2 a = tp - q * clamp(dot(tp, q) / max(dot(q, q), 1e-6), 0.0, 1.0);\n"
      "        vec2 b = tp - q * vec2(clamp(tp.x / max(q.x, 1e-6), 0.0, 1.0), 1.0);\n"
      "        float dd = min(dot(a, a), dot(b, b));\n"
      "        float s = max(tp.x * q.y - tp.y * q.x, tp.y - q.y);\n"
      "        d = sqrt(dd) * sign(s);\n"
      "    } else {\n"
      "        vec2 ap = abs(p);\n"
      "        vec2 e = vec2(-hs.x, hs.y);\n"
      "        vec2 v = ap - vec2(hs.x, 0.0);\n"
      "        float t = clamp(dot(v, e) / max(dot(e, e), 1e-6), 0.0, 1.0);\n"
      "        vec2 closest = vec2(hs.x, 0.0) + e * t;\n"
      "        d = length(ap - closest) * sign(ap.x * hs.y + ap.y * hs.x - hs.x * hs.y);\n"
      "    }\n"
      "    float feather = softness * ref_size;\n"
      "    if (feather <= 0.5)\n"
      "        return smoothstep(0.5, -0.5, d);\n"
      "    return smoothstep(0.5, -feather, d);\n"
      "}\n";

static const char *k_matte_body
    = "vec4 src = texture(src_tex, uv);\n"
      "vec2 rel = uv * out_size - center;\n"
      "vec2 p = vec2(rel.x * cos_rot + rel.y * sin_rot, -rel.x * sin_rot + rel.y * cos_rot);\n"
      "float m = matte_eval(p);\n"
      "if (invert != 0)\n"
      "    m = 1.0 - m;\n"
      "if (op == 0) {\n"
      "    // Invert weights the padding by the matte, not by source alpha.\n"
      "    float src_cover = src.a * m;\n"
      "    float bg_cover = (invert != 0) ? (1.0 - m) : (1.0 - src_cover);\n"
      "    float out_a = src_cover + bg_color.a * bg_cover;\n"
      "    vec3 out_rgb = out_a > 1e-6 ? (src.rgb * src_cover + bg_color.rgb * bg_color.a * "
      "bg_cover) / out_a : vec3(0.0);\n"
      "    color = vec4(out_rgb, clamp(out_a, 0.0, 1.0));\n"
      "} else {\n"
      "    float out_a = m;\n"
      "    if (op == 2)\n"
      "        out_a = max(src.a, m);\n"
      "    else if (op == 3)\n"
      "        out_a = min(src.a, m);\n"
      "    else if (op == 4)\n"
      "        out_a = min(src.a + m, 1.0);\n"
      "    else if (op == 5)\n"
      "        out_a = max(src.a - m, 0.0);\n"
      "    color = vec4(src.rgb, clamp(out_a, 0.0, 1.0));\n"
      "}\n";

static float srgb_to_linear(float v)
{
    if (v <= 0.04045f)
        return v / 12.92f;
    return powf((v + 0.055f) / 1.055f, 2.4f);
}

static int parse_shape(const char *s)
{
    if (!s || !*s)
        return MATTE_SHAPE_RECTANGLE;
    if (!strcmp(s, "circle"))
        return MATTE_SHAPE_CIRCLE;
    if (!strcmp(s, "ellipse"))
        return MATTE_SHAPE_ELLIPSE;
    if (!strcmp(s, "triangle"))
        return MATTE_SHAPE_TRIANGLE;
    if (!strcmp(s, "diamond"))
        return MATTE_SHAPE_DIAMOND;
    if (!strcmp(s, "linear_gradient"))
        return MATTE_SHAPE_LINEAR_GRADIENT;
    if (!strcmp(s, "radial_gradient"))
        return MATTE_SHAPE_RADIAL_GRADIENT;
    return MATTE_SHAPE_RECTANGLE;
}

static int parse_operation(const char *s)
{
    if (!s || !*s)
        return MATTE_OP_FILL;
    if (!strcmp(s, "overwrite"))
        return MATTE_OP_OVERWRITE;
    if (!strcmp(s, "maximum"))
        return MATTE_OP_MAXIMUM;
    if (!strcmp(s, "minimum"))
        return MATTE_OP_MINIMUM;
    if (!strcmp(s, "add"))
        return MATTE_OP_ADD;
    if (!strcmp(s, "subtract"))
        return MATTE_OP_SUBTRACT;
    return MATTE_OP_FILL;
}

static int dispatch_matte(
    pl_gpu gpu, pl_dispatch dispatch, pl_tex src, pl_tex target, const struct matte_params *mp)
{
    pl_fmt uv_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    struct pl_shader_desc desc = {0};
    struct pl_shader_var vars[11] = {0};
    struct pl_shader_va uv = {0};
    struct pl_custom_shader custom = {0};
    pl_shader shader;

    if (!uv_fmt || !dispatch)
        return 1;

    desc.desc.name = "src_tex";
    desc.desc.type = PL_DESC_SAMPLED_TEX;
    desc.binding.object = src;
    desc.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    desc.binding.sample_mode = PL_TEX_SAMPLE_NEAREST;

    uv.attr.name = "uv";
    uv.attr.fmt = uv_fmt;
    for (int i = 0; i < 4; i++)
        uv.data[i] = placebo_transition_uv[i];

    vars[0].var = pl_var_int("shape");
    vars[0].data = (void *) &mp->shape;
    vars[0].dynamic = true;
    vars[1].var = pl_var_int("op");
    vars[1].data = (void *) &mp->op;
    vars[1].dynamic = true;
    vars[2].var = pl_var_int("invert");
    vars[2].data = (void *) &mp->invert;
    vars[2].dynamic = true;
    vars[3].var = pl_var_vec2("out_size");
    vars[3].data = (void *) mp->out_size;
    vars[3].dynamic = true;
    vars[4].var = pl_var_vec2("center");
    vars[4].data = (void *) mp->center;
    vars[4].dynamic = true;
    vars[5].var = pl_var_vec2("half_size");
    vars[5].data = (void *) mp->half_size;
    vars[5].dynamic = true;
    vars[6].var = pl_var_float("radius_px");
    vars[6].data = (void *) &mp->radius_px;
    vars[6].dynamic = true;
    vars[7].var = pl_var_float("cos_rot");
    vars[7].data = (void *) &mp->cos_rot;
    vars[7].dynamic = true;
    vars[8].var = pl_var_float("sin_rot");
    vars[8].data = (void *) &mp->sin_rot;
    vars[8].dynamic = true;
    vars[9].var = pl_var_float("softness");
    vars[9].data = (void *) &mp->softness;
    vars[9].dynamic = true;
    vars[10].var = pl_var_vec4("bg_color");
    vars[10].data = (void *) mp->bg_color;
    vars[10].dynamic = true;

    custom.header = k_matte_header;
    custom.body = k_matte_body;
    custom.description = "placebo.matte";
    custom.input = PL_SHADER_SIG_NONE;
    custom.output = PL_SHADER_SIG_COLOR;
    custom.descriptors = &desc;
    custom.num_descriptors = 1;
    custom.variables = vars;
    custom.num_variables = 11;
    custom.vertex_attribs = &uv;
    custom.num_vertex_attribs = 1;

    shader = pl_dispatch_begin(dispatch);
    if (!shader)
        return 1;
    if (!pl_shader_custom(shader, &custom)) {
        pl_dispatch_abort(dispatch, &shader);
        return 1;
    }
    struct pl_dispatch_params dparams = {0};
    dparams.shader = &shader;
    dparams.target = target;
    return pl_dispatch_finish(dispatch, &dparams) ? 0 : 1;
}

static int get_image(mlt_frame frame,
                     uint8_t **image,
                     mlt_image_format *format,
                     int *width,
                     int *height,
                     int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_service service = MLT_FILTER_SERVICE(filter);
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_profile profile = mlt_service_profile(service);
    pl_gpu gpu = placebo_gpu_get();
    pl_dispatch dispatch = placebo_dispatch_get();
    mlt_image_format requested = *format;
    mlt_image_format src_format = requested;
    uint8_t *src_image = NULL;
    int out_w = *width;
    int out_h = *height;
    int src_owned = 0;
    pl_tex src_tex = NULL;
    pl_tex work = NULL;
    pl_tex result = NULL;
    struct pl_color_space output_color = pl_color_space_srgb;
    struct pl_color_space working_color;
    pl_fmt output_fmt = NULL;
    pl_fmt working_fmt;
    mlt_color_trc trc;

    if (!gpu || !dispatch) {
        mlt_log_error(service, "GPU not available for placebo.matte\n");
        return 1;
    }
    if (placebo_frame_get_gpu_image(frame, &src_image, &src_format, &out_w, &out_h, writable)) {
        mlt_log_error(service, "Failed to obtain input image\n");
        return 1;
    }
    if (out_w < 1 || out_h < 1) {
        mlt_log_error(service, "Invalid image size: %dx%d\n", out_w, out_h);
        return 1;
    }

    mlt_position position = mlt_filter_get_position(filter, frame);
    mlt_position length = mlt_filter_get_length2(filter, frame);

    struct matte_params mp = {0};
    mp.shape = parse_shape(mlt_properties_get(properties, "shape"));
    mp.op = parse_operation(mlt_properties_get(properties, "operation"));
    mp.invert = mlt_properties_get_int(properties, "invert") != 0;
    mp.out_size[0] = (float) out_w;
    mp.out_size[1] = (float) out_h;

    mlt_rect rect = mlt_properties_anim_get_rect(properties, "rect", position, length);
    const char *rect_str = mlt_properties_get(properties, "rect");
    if (rect_str && strchr(rect_str, '%')) {
        rect.x *= out_w;
        rect.w *= out_w;
        rect.y *= out_h;
        rect.h *= out_h;
    } else if (profile) {
        double sx = mlt_profile_scale_width(profile, out_w);
        double sy = mlt_profile_scale_height(profile, out_h);
        rect.x *= sx;
        rect.y *= sy;
        rect.w *= sx;
        rect.h *= sy;
    }
    mp.center[0] = (float) (rect.x + rect.w * 0.5);
    mp.center[1] = (float) (rect.y + rect.h * 0.5);
    mp.half_size[0] = (float) (rect.w > 0.0 ? rect.w * 0.5 : 0.0);
    mp.half_size[1] = (float) (rect.h > 0.0 ? rect.h * 0.5 : 0.0);

    double radius = mlt_properties_anim_get_double(properties, "radius", position, length);
    if (radius < 0.0)
        radius = 0.0;
    else if (radius > 1.0)
        radius = 1.0;
    if (mp.shape == MATTE_SHAPE_CIRCLE) {
        double hypot_len = hypot((double) out_w, (double) out_h);
        mp.radius_px = (float) (radius * 0.5 * hypot_len);
    } else {
        double min_half = mp.half_size[0] < mp.half_size[1] ? mp.half_size[0] : mp.half_size[1];
        mp.radius_px = (float) (radius * min_half);
    }

    double rot_deg = mlt_properties_anim_get_double(properties, "rotation", position, length);
    double rot_rad = rot_deg * (M_PI / 180.0);
    mp.cos_rot = (float) cos(rot_rad);
    mp.sin_rot = (float) sin(rot_rad);

    double softness = mlt_properties_anim_get_double(properties, "softness", position, length);
    if (softness < 0.0)
        softness = 0.0;
    else if (softness > 1.0)
        softness = 1.0;
    mp.softness = (float) softness;

    mlt_color bg = mlt_properties_anim_get_color(properties, "color", position, length);
    mp.bg_color[0] = srgb_to_linear((float) bg.r / 255.0f);
    mp.bg_color[1] = srgb_to_linear((float) bg.g / 255.0f);
    mp.bg_color[2] = srgb_to_linear((float) bg.b / 255.0f);
    mp.bg_color[3] = (float) bg.a / 255.0f;

    placebo_output_format(gpu, frame, requested, &output_color, &output_fmt);
    working_fmt = placebo_linear_format(gpu);
    if (!output_fmt || !working_fmt
        || (requested == mlt_image_rgba64 && !placebo_rgba16_format(gpu))) {
        mlt_log_error(service, "GPU does not support the required RGBA formats\n");
        return 1;
    }
    working_color = output_color;
    working_color.transfer = PL_COLOR_TRC_LINEAR;
    trc = placebo_frame_color_trc(frame, src_image, src_format);

    placebo_render_lock();
    if (placebo_transition_normalize(gpu,
                                     frame,
                                     src_image,
                                     src_format,
                                     requested,
                                     out_w,
                                     out_h,
                                     &working_color,
                                     working_fmt,
                                     &src_tex,
                                     &src_owned)) {
        mlt_log_error(service, "Failed to normalize input image\n");
        goto fail_locked;
    }

    work = placebo_acquire_output(gpu, out_w, out_h, working_fmt, requested, PLACEBO_TEX_STORABLE);
    if (!work || dispatch_matte(gpu, dispatch, src_tex, work, &mp)) {
        mlt_log_error(service, "placebo.matte shader failed\n");
        goto fail_locked;
    }

    if (output_fmt == working_fmt && pl_color_space_equal(&output_color, &working_color)) {
        result = work;
        work = NULL;
    } else {
        result
            = placebo_acquire_output(gpu, out_w, out_h, output_fmt, requested, PLACEBO_TEX_STORABLE);
        if (!result) {
            mlt_log_error(service, "Failed to create output texture\n");
            goto fail_locked;
        }
        struct pl_frame src = placebo_rgba_frame(work, &working_color);
        struct pl_frame dst = placebo_rgba_frame(result, &output_color);
        if (placebo_render_fast(PLACEBO_SITE_SHADER, &src, &dst)) {
            mlt_log_error(service, "Failed to encode output\n");
            goto fail_locked;
        }
    }

    if (src_owned)
        placebo_tex_recycle(gpu, &src_tex);
    if (work)
        placebo_tex_recycle(gpu, &work);
    placebo_render_unlock();

    *width = out_w;
    *height = out_h;
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "width", out_w);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "height", out_h);
    if (placebo_frame_publish_tex(frame, result, requested, image, format, trc)) {
        mlt_log_error(service, "Failed to publish output\n");
        return 1;
    }
    return 0;

fail_locked:
    if (src_owned)
        placebo_tex_recycle(gpu, &src_tex);
    if (work)
        placebo_tex_recycle(gpu, &work);
    if (result)
        placebo_tex_recycle(gpu, &result);
    placebo_render_unlock();
    return 1;
}

static mlt_frame process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_prepend_convert_image(frame, placebo_convert_image);
    if (mlt_frame_push_service(frame, filter))
        return frame;
    if (mlt_frame_push_get_image(frame, get_image)) {
        mlt_frame_pop_service(frame);
        return frame;
    }
    return frame;
}

mlt_filter filter_placebo_matte_init(mlt_profile profile,
                                     mlt_service_type type,
                                     const char *id,
                                     char *arg)
{
    mlt_filter filter = mlt_filter_new();
    (void) profile;
    (void) type;
    (void) id;
    if (!filter)
        return NULL;

    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_properties_set(properties, "shape", arg && *arg ? arg : "rectangle");
    mlt_properties_set(properties, "rect", "0%/0%:100%x100%");
    mlt_properties_set_double(properties, "radius", 0.0);
    mlt_properties_set_double(properties, "rotation", 0.0);
    mlt_properties_set_double(properties, "softness", 0.0);
    mlt_properties_set_int(properties, "invert", 0);
    mlt_properties_set(properties, "operation", "fill");
    mlt_properties_set(properties, "color", "#00000000");

    filter->process = process;
    if (placebo_gpu_get())
        placebo_vulkan_publish();
    return filter;
}
