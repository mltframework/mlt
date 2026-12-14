/*
 * filter_placebo_rect.c -- GPU position and size via libplacebo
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
#include "rect_geom.h"
#include "render_cache.h"
#include "render_params.h"
#include "tex_pool.h"
#include "transition_common.h"
#include "vulkan_frame.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>

#include <libplacebo/dispatch.h>
#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>

#include <math.h>
#include <string.h>

#define PLACEBO_RECT_MAX_SAMPLES 64

struct rect_pose
{
    mlt_rect rect;
    double rotate;
};

struct rect_rotate_params
{
    float out_size[2];
    float center[2];
    float rect_size[2];
    float cos_rot;
    float sin_rot;
    float sar;
};

struct rect_blur_params
{
    float out_size[2];
    float center0[2];
    float center_step[2];
    float rect_size0[2];
    float rect_size_step[2];
    float rot0;
    float rot_step;
    float sar;
    int num_samples;
};

static const char *k_rotate_body
    = "vec2 p = uv * out_size - center;\n"
      "vec2 p_sq = vec2(p.x * sar, p.y);\n"
      "vec2 local_sq = vec2(p_sq.x * cos_rot + p_sq.y * sin_rot,\n"
      "                     -p_sq.x * sin_rot + p_sq.y * cos_rot);\n"
      "vec2 local = vec2(local_sq.x / sar, local_sq.y);\n"
      "vec2 half_size = rect_size * 0.5;\n"
      "vec2 d = abs(local) - half_size;\n"
      "float cov = smoothstep(0.5, -0.5, d.x) * smoothstep(0.5, -0.5, d.y);\n"
      "if (cov <= 0.0) {\n"
      "    color = vec4(0.0);\n"
      "} else {\n"
      "    vec2 src_uv = clamp(local / rect_size + vec2(0.5), vec2(0.0), vec2(1.0));\n"
      "    vec4 c = texture(src_tex, src_uv);\n"
      "    color = vec4(c.rgb, c.a * cov);\n"
      "}\n";

static const char *k_blur_body
    = "vec2 out_p = uv * out_size;\n"
      "vec4 acc = vec4(0.0);\n"
      "for (int i = 0; i < num_samples; i++) {\n"
      "    float fi = float(i);\n"
      "    vec2 rsize = rect_size0 + rect_size_step * fi;\n"
      "    if (rsize.x <= 0.0 || rsize.y <= 0.0)\n"
      "        continue;\n"
      "    vec2 p = out_p - (center0 + center_step * fi);\n"
      "    float ang = rot0 + rot_step * fi;\n"
      "    float c_rot = cos(ang);\n"
      "    float s_rot = sin(ang);\n"
      "    vec2 p_sq = vec2(p.x * sar, p.y);\n"
      "    vec2 local_sq = vec2(p_sq.x * c_rot + p_sq.y * s_rot,\n"
      "                         -p_sq.x * s_rot + p_sq.y * c_rot);\n"
      "    vec2 local = vec2(local_sq.x / sar, local_sq.y);\n"
      "    vec2 half_size = rsize * 0.5;\n"
      "    vec2 d = abs(local) - half_size;\n"
      "    float cov = smoothstep(0.5, -0.5, d.x) * smoothstep(0.5, -0.5, d.y);\n"
      "    if (cov > 0.0) {\n"
      "        vec2 src_uv = clamp(local / rsize + vec2(0.5), vec2(0.0), vec2(1.0));\n"
      "        vec4 col = texture(src_tex, src_uv);\n"
      "        float a = col.a * cov;\n"
      "        acc += vec4(col.rgb * a, a);\n"
      "    }\n"
      "}\n"
      "acc /= float(num_samples);\n"
      "color = acc.a > 1e-6 ? vec4(acc.rgb / acc.a, acc.a) : vec4(0.0);\n";

static struct rect_pose read_pose(mlt_properties filter_props,
                                  mlt_position position,
                                  mlt_position length,
                                  int norm_w,
                                  int norm_h)
{
    struct rect_pose pose;
    const char *rect_str = mlt_properties_get(filter_props, "rect");
    if (rect_str && *rect_str) {
        pose.rect = mlt_properties_anim_get_rect(filter_props, "rect", position, length);
        if (strchr(rect_str, '%') && norm_w > 0 && norm_h > 0) {
            pose.rect.x *= norm_w;
            pose.rect.w *= norm_w;
            pose.rect.y *= norm_h;
            pose.rect.h *= norm_h;
        }
    } else {
        pose.rect = (mlt_rect){0.0, 0.0, (double) norm_w, (double) norm_h, 1.0};
    }
    pose.rotate = mlt_properties_anim_get_double(filter_props, "rotate", position, length);
    return pose;
}

static int read_blur(mlt_properties filter_props,
                     mlt_position position,
                     mlt_position length,
                     int norm_w,
                     int norm_h,
                     struct rect_pose current,
                     struct rect_pose *end_pose,
                     int *out_samples)
{
    double shutter_deg = mlt_properties_anim_get_double(filter_props,
                                                        "shutter_angle",
                                                        position,
                                                        length);
    if (shutter_deg < 0.0)
        shutter_deg = 0.0;
    else if (shutter_deg > 360.0)
        shutter_deg = 360.0;
    int samples = mlt_properties_get_int(filter_props, "samples");
    if (samples < 0)
        samples = 0;
    else if (samples > PLACEBO_RECT_MAX_SAMPLES)
        samples = PLACEBO_RECT_MAX_SAMPLES;

    if (!(shutter_deg > 0.0) || samples <= 1)
        return 0;

    double shutter = shutter_deg / 360.0;
    int forward = position <= 0;
    struct rect_pose neighbor = read_pose(filter_props,
                                          forward ? position + 1 : position - 1,
                                          length,
                                          norm_w,
                                          norm_h);
    const struct rect_pose *to = forward ? &neighbor : &current;
    const struct rect_pose *from = forward ? &current : &neighbor;
    double dx = to->rect.x - from->rect.x;
    double dy = to->rect.y - from->rect.y;
    double dw = to->rect.w - from->rect.w;
    double dh = to->rect.h - from->rect.h;
    double drot = to->rotate - from->rotate;
    if (!(fabs(dx) + fabs(dy) + fabs(dw) + fabs(dh) + fabs(drot) > 1e-3))
        return 0;

    if (end_pose) {
        end_pose->rect.x = current.rect.x - dx * shutter;
        end_pose->rect.y = current.rect.y - dy * shutter;
        end_pose->rect.w = current.rect.w - dw * shutter;
        end_pose->rect.h = current.rect.h - dh * shutter;
        end_pose->rect.o = current.rect.o;
        end_pose->rotate = current.rotate - drot * shutter;
    }
    if (out_samples)
        *out_samples = samples;
    return 1;
}

static int dispatch_rotate(pl_gpu gpu,
                           pl_dispatch dispatch,
                           pl_tex src,
                           pl_tex target,
                           const struct rect_rotate_params *rp,
                           int nearest)
{
    pl_fmt uv_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    struct pl_shader_desc desc = {0};
    struct pl_shader_var vars[6] = {0};
    struct pl_shader_va uv = {0};
    struct pl_custom_shader custom = {0};
    pl_shader shader;

    if (!uv_fmt || !dispatch)
        return 1;

    desc.desc.name = "src_tex";
    desc.desc.type = PL_DESC_SAMPLED_TEX;
    desc.binding.object = src;
    desc.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    desc.binding.sample_mode = nearest ? PL_TEX_SAMPLE_NEAREST : PL_TEX_SAMPLE_LINEAR;

    uv.attr.name = "uv";
    uv.attr.fmt = uv_fmt;
    for (int i = 0; i < 4; i++)
        uv.data[i] = placebo_transition_uv[i];

    vars[0].var = pl_var_vec2("out_size");
    vars[0].data = (void *) rp->out_size;
    vars[0].dynamic = true;
    vars[1].var = pl_var_vec2("center");
    vars[1].data = (void *) rp->center;
    vars[1].dynamic = true;
    vars[2].var = pl_var_vec2("rect_size");
    vars[2].data = (void *) rp->rect_size;
    vars[2].dynamic = true;
    vars[3].var = pl_var_float("cos_rot");
    vars[3].data = (void *) &rp->cos_rot;
    vars[3].dynamic = true;
    vars[4].var = pl_var_float("sin_rot");
    vars[4].data = (void *) &rp->sin_rot;
    vars[4].dynamic = true;
    vars[5].var = pl_var_float("sar");
    vars[5].data = (void *) &rp->sar;
    vars[5].dynamic = true;

    custom.body = k_rotate_body;
    custom.description = "placebo.rect.rotate";
    custom.input = PL_SHADER_SIG_NONE;
    custom.output = PL_SHADER_SIG_COLOR;
    custom.descriptors = &desc;
    custom.num_descriptors = 1;
    custom.variables = vars;
    custom.num_variables = 6;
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

static int dispatch_blur(pl_gpu gpu,
                         pl_dispatch dispatch,
                         pl_tex src,
                         pl_tex target,
                         const struct rect_blur_params *bp,
                         int nearest)
{
    pl_fmt uv_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    struct pl_shader_desc desc = {0};
    struct pl_shader_var vars[9] = {0};
    struct pl_shader_va uv = {0};
    struct pl_custom_shader custom = {0};
    pl_shader shader;

    if (!uv_fmt || !dispatch)
        return 1;

    desc.desc.name = "src_tex";
    desc.desc.type = PL_DESC_SAMPLED_TEX;
    desc.binding.object = src;
    desc.binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    desc.binding.sample_mode = nearest ? PL_TEX_SAMPLE_NEAREST : PL_TEX_SAMPLE_LINEAR;

    uv.attr.name = "uv";
    uv.attr.fmt = uv_fmt;
    for (int i = 0; i < 4; i++)
        uv.data[i] = placebo_transition_uv[i];

    vars[0].var = pl_var_vec2("out_size");
    vars[0].data = (void *) bp->out_size;
    vars[0].dynamic = true;
    vars[1].var = pl_var_vec2("center0");
    vars[1].data = (void *) bp->center0;
    vars[1].dynamic = true;
    vars[2].var = pl_var_vec2("center_step");
    vars[2].data = (void *) bp->center_step;
    vars[2].dynamic = true;
    vars[3].var = pl_var_vec2("rect_size0");
    vars[3].data = (void *) bp->rect_size0;
    vars[3].dynamic = true;
    vars[4].var = pl_var_vec2("rect_size_step");
    vars[4].data = (void *) bp->rect_size_step;
    vars[4].dynamic = true;
    vars[5].var = pl_var_float("rot0");
    vars[5].data = (void *) &bp->rot0;
    vars[5].dynamic = true;
    vars[6].var = pl_var_float("rot_step");
    vars[6].data = (void *) &bp->rot_step;
    vars[6].dynamic = true;
    vars[7].var = pl_var_float("sar");
    vars[7].data = (void *) &bp->sar;
    vars[7].dynamic = true;
    vars[8].var = pl_var_int("num_samples");
    vars[8].data = (void *) &bp->num_samples;
    vars[8].dynamic = true;

    custom.body = k_blur_body;
    custom.description = "placebo.rect.blur";
    custom.input = PL_SHADER_SIG_NONE;
    custom.output = PL_SHADER_SIG_COLOR;
    custom.descriptors = &desc;
    custom.num_descriptors = 1;
    custom.variables = vars;
    custom.num_variables = 9;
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

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_properties frame_props = MLT_FRAME_PROPERTIES(frame);
    mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE(filter));
    mlt_image_format requested = *format;

    if (requested == mlt_image_none)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    const char *rescale = mlt_properties_get(frame_props, "consumer.rescale");
    if (rescale && !strcmp(rescale, "none"))
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    if (*width <= 0 || *height <= 0) {
        if (profile) {
            if (*width <= 0)
                *width = profile->width;
            if (*height <= 0)
                *height = profile->height;
        }
    }
    int out_w = *width;
    int out_h = *height;

    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, 1);
    if (error || !*image)
        return error;

    /* Upstream placebo.scale already scaled and positioned directly from the
       native source resolution in a single pass for this filter instance. */
    if (mlt_properties_get_data(frame_props, "_placebo_rect_owner", NULL) == filter
        && mlt_properties_get_int(frame_props, "_placebo_rect_handled"))
        return 0;

    if (out_w < 1 || out_h < 1)
        return 0;

    pl_gpu gpu = placebo_gpu_get();
    pl_fmt rgba_fmt = gpu ? pl_find_named_fmt(gpu, "rgba8") : NULL;
    if (!gpu || !rgba_fmt) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "GPU not available, passing frame through\n");
        return 0;
    }

    int is_tex = placebo_frame_is_tex(frame, *format);
    int is_vulkan = placebo_frame_is_vulkan(frame, *format);
    if (!is_tex && !is_vulkan) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Expected a placebo texture or Vulkan texture, got %s (%s)\n",
                      mlt_image_format_name(*format),
                      mlt_properties_get(frame_props, MLT_PLACEBO_IMAGE_PRIVATE));
        return 1;
    }
    if (is_tex && !placebo_image_get_tex(*image))
        return 1;

    mlt_properties filter_props = MLT_FILTER_PROPERTIES(filter);
    int is_owner = mlt_properties_get_data(frame_props, "_placebo_rect_owner", NULL) == filter;
    mlt_position position = mlt_filter_get_position(filter, frame);
    mlt_position length = mlt_filter_get_length2(filter, frame);
    mlt_rect rect;
    int fill = 1;
    int distort = 0;
    const char *halign = NULL;
    const char *valign = NULL;
    double rotate = 0.0;
    int norm_w = profile ? profile->width : out_w;
    int norm_h = profile ? profile->height : out_h;
    if (is_owner) {
        rect = mlt_properties_get_rect(frame_props, "resize.rect");
        if (mlt_properties_get(frame_props, "resize.fill"))
            fill = mlt_properties_get_int(frame_props, "resize.fill");
        distort = mlt_properties_get_int(frame_props, "resize.distort");
        halign = mlt_properties_get(frame_props, "resize.halign");
        valign = mlt_properties_get(frame_props, "resize.valign");
        rotate = mlt_properties_get_double(frame_props, "resize.rotate");
    } else {
        struct rect_pose current = read_pose(filter_props, position, length, norm_w, norm_h);
        rect = current.rect;
        rotate = current.rotate;
        if (mlt_properties_get(filter_props, "fill"))
            fill = mlt_properties_get_int(filter_props, "fill");
        distort = mlt_properties_get_int(filter_props, "distort");
        halign = mlt_properties_get(filter_props, "halign");
        valign = mlt_properties_get(filter_props, "valign");
    }

    struct rect_pose current_pose = {rect, rotate};
    struct rect_pose end_pose = current_pose;
    int blur_samples = 0;
    int has_blur = read_blur(filter_props,
                             position,
                             length,
                             norm_w,
                             norm_h,
                             current_pose,
                             &end_pose,
                             &blur_samples);

    double consumer_aspect = profile ? mlt_profile_sar(profile) : 0.0;
    double aspect_ratio = mlt_frame_get_aspect_ratio(frame);
    if (aspect_ratio <= 0.0)
        aspect_ratio = consumer_aspect > 0.0 ? consumer_aspect : 1.0;
    if (consumer_aspect <= 0.0)
        consumer_aspect = aspect_ratio;

    int meta_w = mlt_properties_get_int(frame_props, "meta.media.width");
    int meta_h = mlt_properties_get_int(frame_props, "meta.media.height");
    int src_is_scaled = !(meta_w > 0 && meta_h > 0 && *width == meta_w && *height == meta_h);
    pl_rect2df dst_crop = {0};
    int content_w = 0;
    int content_h = 0;
    int visible = placebo_rect_compute(out_w,
                                       out_h,
                                       *width,
                                       *height,
                                       src_is_scaled,
                                       aspect_ratio,
                                       consumer_aspect,
                                       norm_w,
                                       norm_h,
                                       rect,
                                       fill,
                                       distort,
                                       halign,
                                       valign,
                                       &dst_crop,
                                       &content_w,
                                       &content_h);
    int has_rotate = !placebo_rect_is_zero_rotation(rotate);
    pl_rect2df dst_crop_end = dst_crop;
    int content_w_end = content_w;
    int content_h_end = content_h;
    if (has_blur) {
        placebo_rect_compute(out_w,
                             out_h,
                             *width,
                             *height,
                             src_is_scaled,
                             aspect_ratio,
                             consumer_aspect,
                             norm_w,
                             norm_h,
                             end_pose.rect,
                             fill,
                             distort,
                             halign,
                             valign,
                             &dst_crop_end,
                             &content_w_end,
                             &content_h_end);
        float c0x = 0.5f * (dst_crop.x0 + dst_crop.x1);
        float c0y = 0.5f * (dst_crop.y0 + dst_crop.y1);
        float c1x = 0.5f * (dst_crop_end.x0 + dst_crop_end.x1);
        float c1y = 0.5f * (dst_crop_end.y0 + dst_crop_end.y1);
        float s0x = dst_crop.x1 - dst_crop.x0;
        float s0y = dst_crop.y1 - dst_crop.y0;
        float s1x = dst_crop_end.x1 - dst_crop_end.x0;
        float s1y = dst_crop_end.y1 - dst_crop_end.y0;
        visible = 0;
        for (int i = 0; i < blur_samples; i++) {
            float t = (float) i / (float) (blur_samples - 1);
            float cx = c0x + (c1x - c0x) * t;
            float cy = c0y + (c1y - c0y) * t;
            float sx = s0x + (s1x - s0x) * t;
            float sy = s0y + (s1y - s0y) * t;
            pl_rect2df sc = {cx - 0.5f * sx, cy - 0.5f * sy, cx + 0.5f * sx, cy + 0.5f * sy};
            double rot_i = rotate + (end_pose.rotate - rotate) * (double) t;
            if (placebo_rect_rotated_visible(out_w, out_h, sc, consumer_aspect, rot_i)) {
                visible = 1;
                break;
            }
        }
    } else if (has_rotate) {
        visible = placebo_rect_rotated_visible(out_w, out_h, dst_crop, consumer_aspect, rotate);
    }

    struct pl_color_space dst_color = pl_color_space_srgb;
    pl_fmt dst_fmt = rgba_fmt;
    pl_fmt encoded = NULL;
    placebo_output_format(gpu, frame, requested, &dst_color, &encoded);
    if (encoded)
        dst_fmt = encoded;

    int identity = !has_rotate && !has_blur && *width == out_w && *height == out_h && visible
                   && fabsf(dst_crop.x0) < 1e-3f && fabsf(dst_crop.y0) < 1e-3f
                   && fabsf(dst_crop.x1 - (float) out_w) < 1e-3f
                   && fabsf(dst_crop.y1 - (float) out_h) < 1e-3f;
    if (identity && requested == *format && !is_vulkan
        && placebo_tex_is(placebo_image_get_tex(*image), dst_fmt)) {
        if (!distort)
            mlt_frame_set_aspect_ratio(frame, consumer_aspect);
        mlt_properties_set_int(frame_props, "_placebo_rect_handled", 1);
        return 0;
    }

    placebo_render_lock();
    int dst_use = PLACEBO_TEX_BLIT_DST;
    if ((has_rotate || has_blur) && (dst_fmt->caps & PL_FMT_CAP_STORABLE))
        dst_use |= PLACEBO_TEX_STORABLE;
    pl_tex dst_tex = placebo_acquire_output(gpu, out_w, out_h, dst_fmt, requested, dst_use);
    if (!dst_tex) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create dest texture\n");
        placebo_render_unlock();
        return 1;
    }

    if (!has_rotate && !has_blur) {
        struct pl_frame src = {0};
        int mapped_vulkan = 0;
        if (visible
            && !placebo_map_source(gpu, *image, is_vulkan, &dst_color, &src, &mapped_vulkan)) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to map GPU source frame\n");
            placebo_tex_recycle(gpu, &dst_tex);
            placebo_render_unlock();
            return 1;
        }

        struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &dst_color);
        const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
        pl_frame_clear_rgba(gpu, &pl_dst, transparent);
        pl_dst.crop = dst_crop;

        if (visible) {
            struct pl_render_params params = placebo_render_params(frame);
            placebo_render_params_preserve_alpha(&params);
            if (!placebo_render(PLACEBO_SITE_RECT, &src, &pl_dst, &params)) {
                mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image failed\n");
                placebo_unmap_source(gpu, &src, mapped_vulkan);
                placebo_tex_recycle(gpu, &dst_tex);
                placebo_render_unlock();
                return 1;
            }
            placebo_unmap_source(gpu, &src, mapped_vulkan);
        }
    } else if (!visible) {
        struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &dst_color);
        const float transparent[4] = {0.f, 0.f, 0.f, 0.f};
        pl_frame_clear_rgba(gpu, &pl_dst, transparent);
    } else {
        pl_dispatch dispatch = placebo_dispatch_get();
        if (!dispatch) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "GPU dispatch not available\n");
            placebo_tex_recycle(gpu, &dst_tex);
            placebo_render_unlock();
            return 1;
        }

        int max_cw = content_w > content_w_end ? content_w : content_w_end;
        int max_ch = content_h > content_h_end ? content_h : content_h_end;
        int work_w = (max_cw > 0 && max_cw < *width) ? max_cw : *width;
        int work_h = (max_ch > 0 && max_ch < *height) ? max_ch : *height;
        if (work_w < 1)
            work_w = 1;
        if (work_h < 1)
            work_h = 1;

        pl_tex sample_tex = NULL;
        pl_tex work_tex = NULL;
        if (is_tex && work_w == *width && work_h == *height) {
            pl_tex in_tex = placebo_image_get_tex(*image);
            if (in_tex && in_tex->params.sampleable && in_tex->params.w == *width
                && in_tex->params.h == *height && in_tex->params.format == dst_fmt
                && in_tex->params.format->num_components >= 4)
                sample_tex = in_tex;
        }

        if (!sample_tex) {
            struct pl_frame src = {0};
            int mapped_vulkan = 0;
            if (!placebo_map_source(gpu, *image, is_vulkan, &dst_color, &src, &mapped_vulkan)) {
                mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to map GPU source frame\n");
                placebo_tex_recycle(gpu, &dst_tex);
                placebo_render_unlock();
                return 1;
            }
            work_tex = placebo_tex_acquire_work(gpu, work_w, work_h, dst_fmt, PLACEBO_TEX_BLIT_DST);
            if (!work_tex) {
                mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create work texture\n");
                placebo_unmap_source(gpu, &src, mapped_vulkan);
                placebo_tex_recycle(gpu, &dst_tex);
                placebo_render_unlock();
                return 1;
            }
            struct pl_frame pl_work = placebo_rgba_frame(work_tex, &dst_color);
            struct pl_render_params params = placebo_render_params(frame);
            placebo_render_params_preserve_alpha(&params);
            if (!placebo_render(PLACEBO_SITE_RECT, &src, &pl_work, &params)) {
                mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image failed\n");
                placebo_unmap_source(gpu, &src, mapped_vulkan);
                placebo_tex_recycle(gpu, &work_tex);
                placebo_tex_recycle(gpu, &dst_tex);
                placebo_render_unlock();
                return 1;
            }
            placebo_unmap_source(gpu, &src, mapped_vulkan);
            sample_tex = work_tex;
        }

        int nearest = rescale && (!strcmp(rescale, "nearest") || !strcmp(rescale, "neighbor"));
        float sar = (float) (consumer_aspect > 0.0 ? consumer_aspect : 1.0);
        int dispatch_err;
        if (has_blur) {
            float c0x = 0.5f * (dst_crop.x0 + dst_crop.x1);
            float c0y = 0.5f * (dst_crop.y0 + dst_crop.y1);
            float c1x = 0.5f * (dst_crop_end.x0 + dst_crop_end.x1);
            float c1y = 0.5f * (dst_crop_end.y0 + dst_crop_end.y1);
            float s0x = dst_crop.x1 - dst_crop.x0;
            float s0y = dst_crop.y1 - dst_crop.y0;
            float s1x = dst_crop_end.x1 - dst_crop_end.x0;
            float s1y = dst_crop_end.y1 - dst_crop_end.y0;
            double rot0 = rotate * (M_PI / 180.0);
            double rot1 = end_pose.rotate * (M_PI / 180.0);
            float inv = 1.0f / (float) (blur_samples - 1);
            struct rect_blur_params bp = {
                .out_size = {(float) out_w, (float) out_h},
                .center0 = {c0x, c0y},
                .center_step = {(c1x - c0x) * inv, (c1y - c0y) * inv},
                .rect_size0 = {s0x, s0y},
                .rect_size_step = {(s1x - s0x) * inv, (s1y - s0y) * inv},
                .rot0 = (float) rot0,
                .rot_step = (float) ((rot1 - rot0) * (double) inv),
                .sar = sar,
                .num_samples = blur_samples,
            };
            dispatch_err = dispatch_blur(gpu, dispatch, sample_tex, dst_tex, &bp, nearest);
        } else {
            double rad = rotate * (M_PI / 180.0);
            struct rect_rotate_params rp = {
                .out_size = {(float) out_w, (float) out_h},
                .center = {0.5f * (dst_crop.x0 + dst_crop.x1), 0.5f * (dst_crop.y0 + dst_crop.y1)},
                .rect_size = {dst_crop.x1 - dst_crop.x0, dst_crop.y1 - dst_crop.y0},
                .cos_rot = (float) cos(rad),
                .sin_rot = (float) sin(rad),
                .sar = sar,
            };
            dispatch_err = dispatch_rotate(gpu, dispatch, sample_tex, dst_tex, &rp, nearest);
        }
        if (work_tex)
            placebo_tex_recycle(gpu, &work_tex);
        if (dispatch_err) {
            mlt_log_warning(MLT_FILTER_SERVICE(filter),
                            "placebo.rect %s shader failed\n",
                            has_blur ? "motion blur" : "rotate");
            placebo_tex_recycle(gpu, &dst_tex);
            placebo_render_unlock();
            return 1;
        }
    }
    placebo_render_unlock();

    *width = out_w;
    *height = out_h;
    if (!distort)
        mlt_frame_set_aspect_ratio(frame, consumer_aspect);
    mlt_properties_set_int(frame_props, "width", out_w);
    mlt_properties_set_int(frame_props, "height", out_h);
    if (placebo_frame_publish_tex(frame,
                                  dst_tex,
                                  requested,
                                  image,
                                  format,
                                  placebo_frame_color_trc(frame, *image, *format)))
        return 1;
    mlt_properties_set_int(frame_props, "_placebo_rect_handled", 1);
    return 0;
}

static mlt_frame filter_process(mlt_filter filter, mlt_frame frame)
{
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    const char *rect_str = mlt_properties_get(properties, "rect");
    int has_rect = rect_str && *rect_str;
    mlt_position position = mlt_filter_get_position(filter, frame);
    mlt_position length = mlt_filter_get_length2(filter, frame);
    mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE(filter));
    int norm_w = profile ? profile->width : 0;
    int norm_h = profile ? profile->height : 0;
    struct rect_pose current = read_pose(properties, position, length, norm_w, norm_h);
    int has_rotate = !placebo_rect_is_zero_rotation(current.rotate);
    int blur_norm_w = norm_w > 0 ? norm_w : 1000;
    int blur_norm_h = norm_h > 0 ? norm_h : 1000;
    struct rect_pose blur_current = (norm_w > 0 && norm_h > 0)
                                        ? current
                                        : read_pose(properties,
                                                    position,
                                                    length,
                                                    blur_norm_w,
                                                    blur_norm_h);
    int has_blur = read_blur(properties,
                             position,
                             length,
                             blur_norm_w,
                             blur_norm_h,
                             blur_current,
                             NULL,
                             NULL);
    if (!has_rect && !has_rotate && !has_blur)
        return frame;

    mlt_properties frame_props = MLT_FRAME_PROPERTIES(frame);
    int can_publish_rect = profile != NULL || (has_rect && !strchr(rect_str, '%'));
    if (!mlt_properties_get(frame_props, "resize.rect") && can_publish_rect) {
        mlt_properties_set_rect(frame_props, "resize.rect", current.rect);
        mlt_properties_set(frame_props, "resize.fill", mlt_properties_get(properties, "fill"));
        mlt_properties_set(frame_props, "resize.distort", mlt_properties_get(properties, "distort"));
        mlt_properties_set(frame_props, "resize.halign", mlt_properties_get(properties, "halign"));
        mlt_properties_set(frame_props, "resize.valign", mlt_properties_get(properties, "valign"));
        mlt_properties_set_double(frame_props, "resize.rotate", current.rotate);
        mlt_properties_set_int(frame_props, "resize.blur", has_blur);
        mlt_properties_set_data(frame_props, "_placebo_rect_owner", filter, 0, NULL, NULL);
        mlt_properties_set_int(frame_props, "_placebo_rect_handled", 0);
    }

    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, filter_get_image);
    mlt_frame_prepend_convert_image(frame, placebo_convert_image);
    return frame;
}

mlt_filter filter_placebo_rect_init(mlt_profile profile,
                                    mlt_service_type type,
                                    const char *id,
                                    char *arg)
{
    (void) profile;
    (void) type;
    (void) id;

    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return NULL;

    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_properties_set(properties, "rect", arg);
    mlt_properties_set_int(properties, "fill", 1);
    mlt_properties_set_int(properties, "distort", 0);
    mlt_properties_set(properties, "halign", "left");
    mlt_properties_set(properties, "valign", "top");
    mlt_properties_set_double(properties, "rotate", 0.0);
    mlt_properties_set_double(properties, "shutter_angle", 0.0);
    mlt_properties_set_int(properties, "samples", 0);
    filter->process = filter_process;

    /* Publish the GPU context before the loader opens producers so placebo.scale
       can attach and handle single-pass scaling from native resolution. */
    if (placebo_gpu_get())
        placebo_vulkan_publish();

    return filter;
}
