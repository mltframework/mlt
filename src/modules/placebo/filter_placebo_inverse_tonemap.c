/*
 * filter_placebo_inverse_tonemap.c -- libplacebo SDR-to-HDR inverse tone mapping filter
 * Copyright (C) 2026-2027 Meltytech, LLC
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
#include "render_params.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_image.h>
#include <framework/mlt_log.h>

#include <libplacebo/colorspace.h>
#include <libplacebo/config.h>
#include <libplacebo/renderer.h>
#include <libplacebo/tone_mapping.h>

static float clampf(float value, float min_val, float max_val)
{
    if (value < min_val)
        return min_val;
    if (value > max_val)
        return max_val;
    return value;
}

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);

    pl_gpu gpu = placebo_gpu_get();
    if (!gpu) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "GPU not available, passing frame through\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    pl_fmt rgba_fmt = placebo_rgba8_format(gpu);
    if (!rgba_fmt) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "GPU does not support rgba8 format\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    mlt_image_format requested = *format;
    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, 1);
    if (error || !*image)
        return error;

    int w = *width;
    int h = *height;
    int is_tex = placebo_frame_is_tex(frame, *format);
    int is_vulkan = placebo_frame_is_vulkan(frame, *format);
    if (!is_tex && !is_vulkan) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Expected a placebo texture or Vulkan texture, got %s\n",
                      mlt_image_format_name(*format));
        return 1;
    }
    if (is_tex && !placebo_image_get_tex(*image))
        return 1;

    mlt_properties filter_props = MLT_FILTER_PROPERTIES(filter);
    mlt_properties frame_props = MLT_FRAME_PROPERTIES(frame);
    mlt_properties_lock(filter_props);
    const struct pl_tone_map_function *tm_func = placebo_inverse_tone_map_function(
        mlt_properties_get(filter_props, "tonemapping"));
    mlt_properties_unlock(filter_props);
    float target_peak = clampf((float) mlt_properties_get_double(filter_props, "target_peak"),
                               PL_COLOR_SDR_WHITE,
                               10000.0f);
    float contrast = clampf((float) mlt_properties_get_double(filter_props, "contrast"), 0.0f, 1.5f);
    int gamut_expansion = mlt_properties_get_int(filter_props, "gamut_expansion");

    struct pl_color_space src_color = pl_color_space_srgb;
    pl_fmt encoded = NULL;
    placebo_output_format(gpu, frame, requested, &src_color, &encoded);

    /* Output floating-point linear light so expanded HDR highlights (> 1.0)
       are preserved regardless of whether an upstream color_transform
       linearized the frame. When a CPU download is requested with no
       consumer.color_trc (or when half-float is unavailable), encode directly
       into an HDR transfer in an integer texture so download_rgba() does not
       clip highlights or reject 8-bit YUV intermediates. */
    struct pl_color_space dst_color = src_color;
    enum pl_color_transfer output_trc = placebo_frame_output_transfer(frame);
    int direct_without_trc = placebo_request_downloads(requested)
                             && (output_trc == PL_COLOR_TRC_UNKNOWN
                                 || output_trc == PL_COLOR_TRC_LINEAR);
    pl_fmt dst_fmt = direct_without_trc ? NULL : placebo_linear_format(gpu);
    mlt_color_trc out_trc = mlt_color_trc_linear;
    if (dst_fmt) {
        dst_color.transfer = PL_COLOR_TRC_LINEAR;
    } else {
        int want_16bit = !placebo_request_downloads(requested) || requested == mlt_image_rgba64
                         || requested == mlt_image_yuv422p16 || requested == mlt_image_yuv420p10
                         || requested == mlt_image_yuv444p10;
        dst_fmt = want_16bit ? placebo_rgba16_format(gpu) : rgba_fmt;
        if (!dst_fmt)
            dst_fmt = rgba_fmt;
        if (pl_color_transfer_is_hdr(output_trc)) {
            mlt_properties_lock(frame_props);
            out_trc = mlt_image_color_trc_id(mlt_properties_get(frame_props, "consumer.color_trc"));
            mlt_properties_unlock(frame_props);
            dst_color.transfer = output_trc;
        } else {
            out_trc = mlt_color_trc_smpte2084;
            dst_color.transfer = PL_COLOR_TRC_PQ;
        }
    }

    placebo_render_lock();
    pl_tex dst_tex = placebo_acquire_output(gpu, w, h, dst_fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (!dst_tex) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create dest texture\n");
        placebo_render_unlock();
        return 1;
    }

    struct pl_frame src = {0};
    int mapped_vulkan = 0;
    if (!placebo_map_source(gpu, *image, is_vulkan, &src_color, &src, &mapped_vulkan)) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to map GPU source frame\n");
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }

    /* Treat the incoming signal as SDR reference luminance so libplacebo
       expands luma from SDR white (203 nits) up to target_peak nits. */
    src.color.hdr.max_luma = PL_COLOR_SDR_WHITE;
    src.color.hdr.min_luma = PL_COLOR_SDR_WHITE / PL_COLOR_SDR_CONTRAST;

    dst_color.primaries = gamut_expansion ? PL_COLOR_PRIM_BT_2020 : src.color.primaries;
    dst_color.hdr.max_luma = target_peak;
    dst_color.hdr.min_luma = 0.0001f;

    struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &dst_color);
    struct pl_render_params params = placebo_render_params(frame);
    struct pl_color_map_params color_map = pl_color_map_default_params;
    color_map.inverse_tone_mapping = true;
    color_map.tone_mapping_function = tm_func;
#if PL_API_VER >= 311
    color_map.tone_constants.spline_contrast = contrast;
#else
    if (tm_func == &pl_tone_map_spline)
        color_map.tone_mapping_param = contrast;
#endif
#if PL_API_VER >= 300
    color_map.gamut_expansion = gamut_expansion != 0;
#endif
    params.color_map_params = &color_map;
    params.peak_detect_params = NULL;
    placebo_render_params_preserve_alpha(&params);

    int ok = placebo_render(PLACEBO_SITE_INVERSE_TONEMAP, &src, &pl_dst, &params);
    placebo_unmap_source(gpu, &src, mapped_vulkan);
    if (!ok) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image failed\n");
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }
    placebo_render_unlock();

    if (gamut_expansion)
        mlt_properties_set_int(frame_props, "color_primaries", mlt_color_pri_bt2020);

    if (placebo_frame_publish_tex(frame, dst_tex, requested, image, format, out_trc))
        return 1;

    return 0;
}

static mlt_frame filter_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, filter_get_image);
    mlt_frame_prepend_convert_image(frame, placebo_convert_image);
    return frame;
}

mlt_filter filter_placebo_inverse_tonemap_init(mlt_profile profile,
                                               mlt_service_type type,
                                               const char *id,
                                               char *arg)
{
    (void) profile;
    (void) type;
    (void) id;
    (void) arg;

    mlt_filter filter = mlt_filter_new();
    if (filter) {
        filter->process = filter_process;
        if (placebo_gpu_get())
            placebo_vulkan_publish();
        mlt_properties props = MLT_FILTER_PROPERTIES(filter);
        mlt_properties_set(props, "tonemapping", "spline");
        mlt_properties_set_double(props, "target_peak", 1000.0);
        mlt_properties_set_double(props, "contrast", 0.5);
        mlt_properties_set_int(props, "gamut_expansion", 0);
    }
    return filter;
}
