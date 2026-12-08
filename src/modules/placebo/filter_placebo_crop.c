/*
 * filter_placebo_crop.c -- GPU cropping via libplacebo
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
#include "render_params.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>

#include <math.h>

static void apply_rotated_crop(struct pl_frame *src, int left, int right, int top, int bottom)
{
    if (src->crop.x0 == 0 && src->crop.y0 == 0 && src->crop.x1 == 0 && src->crop.y1 == 0
        && src->num_planes > 0 && src->planes[0].texture) {
        src->crop.x1 = src->planes[0].texture->params.w;
        src->crop.y1 = src->planes[0].texture->params.h;
    }

    switch (src->rotation % PL_ROTATION_360) {
    case PL_ROTATION_90:
        src->crop.x0 += top;
        src->crop.x1 -= bottom;
        src->crop.y0 += right;
        src->crop.y1 -= left;
        break;
    case PL_ROTATION_180:
        src->crop.x0 += right;
        src->crop.x1 -= left;
        src->crop.y0 += bottom;
        src->crop.y1 -= top;
        break;
    case PL_ROTATION_270:
        src->crop.x0 += bottom;
        src->crop.x1 -= top;
        src->crop.y0 += left;
        src->crop.y1 -= right;
        break;
    default:
        src->crop.x0 += left;
        src->crop.x1 -= right;
        src->crop.y0 += top;
        src->crop.y1 -= bottom;
        break;
    }
}

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE(filter));
    mlt_image_format requested = *format;

    if (requested == mlt_image_none)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    int left = mlt_properties_get_int(properties, "crop.left");
    int right = mlt_properties_get_int(properties, "crop.right");
    int top = mlt_properties_get_int(properties, "crop.top");
    int bottom = mlt_properties_get_int(properties, "crop.bottom");

    if (left < 0)
        left = 0;
    if (right < 0)
        right = 0;
    if (top < 0)
        top = 0;
    if (bottom < 0)
        bottom = 0;

    if (!left && !right && !top && !bottom)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    pl_gpu gpu = placebo_gpu_get();
    pl_fmt rgba_fmt = gpu ? pl_find_named_fmt(gpu, "rgba8") : NULL;
    if (!gpu || !rgba_fmt) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "GPU not available, passing frame through\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    int original_width = mlt_properties_get_int(properties, "crop.original_width");
    int original_height = mlt_properties_get_int(properties, "crop.original_height");
    if (original_width > 0 && original_height > 0) {
        *width = original_width;
        *height = original_height;
    } else if (*width < 1 || *height < 1) {
        *width = mlt_properties_get_int(properties, "meta.media.width");
        *height = mlt_properties_get_int(properties, "meta.media.height");
        if ((*width < 1 || *height < 1) && profile) {
            *width = profile->width;
            *height = profile->height;
        }
    }
    if (*width > 0 && *height > 0) {
        mlt_properties_set_int(properties, "rescale_width", *width);
        mlt_properties_set_int(properties, "rescale_height", *height);
    }

    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, 1);
    if (error || !*image)
        return error;

    /* Scale crop values if upstream delivered a different resolution than
       original_width x original_height (matching filter_crop.c). */
    if ((left || right) && original_width > 0 && *width > 0 && *width != original_width) {
        double factor = (double) *width / (double) original_width;
        left = (int) lrint(left * factor);
        right = (int) lrint(right * factor);
        left += (*width - left - right) & 1;
        if (*width - left - right < 8)
            left = right = 0;
    }
    if ((top || bottom) && original_height > 0 && *height > 0 && *height != original_height) {
        double factor = (double) *height / (double) original_height;
        top = (int) lrint(top * factor);
        bottom = (int) lrint(bottom * factor);
        if (*height - top - bottom < 8)
            top = bottom = 0;
    }

    int owidth = *width - left - right;
    int oheight = *height - top - bottom;
    if (owidth < 1 || oheight < 1 || (owidth == *width && oheight == *height))
        return 0;

    int is_tex = placebo_frame_is_tex(frame, *format);
    int is_vulkan = placebo_frame_is_vulkan(frame, *format);
    if (!is_tex && !is_vulkan) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Expected a placebo texture or Vulkan texture, got %s (%s)\n",
                      mlt_image_format_name(*format),
                      mlt_properties_get(properties, MLT_PLACEBO_IMAGE_PRIVATE));
        return 1;
    }
    if (is_tex && !placebo_image_get_tex(*image))
        return 1;

    if (top % 2)
        mlt_properties_set_int(properties,
                               "top_field_first",
                               !mlt_properties_get_int(properties, "top_field_first"));

    mlt_log_debug(MLT_FILTER_SERVICE(filter),
                  "%dx%d -> %dx%d (l=%d r=%d t=%d b=%d)\n",
                  *width,
                  *height,
                  owidth,
                  oheight,
                  left,
                  right,
                  top,
                  bottom);

    struct pl_color_space dst_color = pl_color_space_srgb;
    pl_fmt dst_fmt = rgba_fmt;
    pl_fmt encoded = NULL;
    placebo_output_format(gpu, frame, requested, &dst_color, &encoded);
    if (encoded)
        dst_fmt = encoded;

    placebo_render_lock();
    pl_tex dst_tex
        = placebo_acquire_output(gpu, owidth, oheight, dst_fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (!dst_tex) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create dest texture\n");
        placebo_render_unlock();
        return 1;
    }

    struct pl_frame src = {0};
    int mapped_vulkan = 0;
    if (!placebo_map_source(gpu, *image, is_vulkan, &dst_color, &src, &mapped_vulkan)) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to map GPU source frame\n");
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }

    apply_rotated_crop(&src, left, right, top, bottom);
    if (src.crop.x1 <= src.crop.x0 || src.crop.y1 <= src.crop.y0) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Invalid crop rectangle\n");
        placebo_unmap_source(gpu, &src, mapped_vulkan);
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }

    struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &dst_color);
    if (src.repr.alpha == PL_ALPHA_NONE)
        pl_dst.repr.alpha = PL_ALPHA_UNKNOWN;

    struct pl_render_params params = placebo_render_params(frame);
    placebo_render_params_preserve_alpha(&params);
    if (!placebo_render(PLACEBO_SITE_CROP, &src, &pl_dst, &params)) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image failed\n");
        placebo_unmap_source(gpu, &src, mapped_vulkan);
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }
    placebo_unmap_source(gpu, &src, mapped_vulkan);
    placebo_render_unlock();

    *width = owidth;
    *height = oheight;
    mlt_properties_set_int(properties, "width", owidth);
    mlt_properties_set_int(properties, "height", oheight);
    if (placebo_frame_publish_tex(frame,
                                  dst_tex,
                                  requested,
                                  image,
                                  format,
                                  placebo_frame_color_trc(frame, *image, *format)))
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

mlt_filter filter_placebo_crop_init(mlt_profile profile,
                                    mlt_service_type type,
                                    const char *id,
                                    char *arg)
{
    (void) profile;
    (void) type;
    (void) id;
    (void) arg;

    mlt_filter filter = mlt_filter_new();
    if (!filter)
        return NULL;
    /* Returning NULL lets the loader fall through to movit.crop or crop:1.
       Do not create or publish the GPU here. Another placebo service has to
       publish first. */
    if (!placebo_context_is_published()) {
        mlt_filter_close(filter);
        return NULL;
    }
    filter->process = filter_process;
    return filter;
}
