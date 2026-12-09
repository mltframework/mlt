/*
 * gpu_frame.c -- GPU images on an mlt_frame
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

#include "gpu_frame.h"

#include "color_space.h"
#include "convert.h"
#include "gpu_context.h"
#include "render_cache.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_log.h>
#include <framework/mlt_properties.h>

#include <string.h>

static void placebo_tex_destroy(void *ptr)
{
    pl_tex tex = (pl_tex) ptr;
    if (!tex)
        return;
    pl_gpu gpu = placebo_gpu_peek();
    placebo_render_lock();
    placebo_tex_recycle(gpu, &tex);
    placebo_render_unlock();
}

pl_tex placebo_image_get_tex(const uint8_t *image)
{
    return (pl_tex) image;
}

void placebo_frame_set_requested_tex(mlt_frame frame, int requested)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    int count = mlt_properties_get_int(props, "_placebo_requested");

    if (requested) {
        count++;
    } else if (count > 0) {
        count--;
    }

    mlt_properties_set_int(props, "_placebo_requested", count);
}

enum placebo_request placebo_frame_request(mlt_frame frame, mlt_image_format format)
{
    if (format != mlt_image_private && format != mlt_image_vulkan)
        return PLACEBO_REQUEST_NONE;
    if (mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "_placebo_requested") > 0)
        return PLACEBO_REQUEST_FILTER;
    return format == mlt_image_vulkan ? PLACEBO_REQUEST_EXTERNAL : PLACEBO_REQUEST_NONE;
}

int placebo_request_downloads(mlt_image_format format)
{
    return format != mlt_image_none && !mlt_image_format_is_gpu(format);
}

pl_tex placebo_acquire_output(
    pl_gpu gpu, int w, int h, pl_fmt fmt, mlt_image_format requested, int use)
{
    if (placebo_request_downloads(requested))
        use |= PLACEBO_TEX_HOST_READABLE;
    return placebo_tex_acquire_work(gpu, w, h, fmt, use);
}

int placebo_frame_is_tex(mlt_frame frame, mlt_image_format format)
{
    const char *image_format = mlt_properties_get(MLT_FRAME_PROPERTIES(frame),
                                                  MLT_PLACEBO_IMAGE_PRIVATE);
    return format == mlt_image_private && image_format && !strcmp(image_format, "placebo");
}

int placebo_frame_is_vulkan(mlt_frame frame, mlt_image_format format)
{
    (void) frame;
    return format == mlt_image_vulkan;
}

void placebo_request_gpu_image(mlt_frame frame, mlt_image_format *format)
{
    (void) frame;
    if (!format || *format == mlt_image_vulkan)
        return;
    if (placebo_vulkan_has_decode_queue())
        *format = mlt_image_vulkan;
    else
        *format = mlt_image_private;
}

int placebo_frame_get_gpu_image(mlt_frame frame,
                                uint8_t **image,
                                mlt_image_format *format,
                                int *width,
                                int *height,
                                int writable)
{
    placebo_frame_set_requested_tex(frame, 1);
    placebo_request_gpu_image(frame, format);
    int error = mlt_frame_get_image(frame, image, format, width, height, writable);
    placebo_frame_set_requested_tex(frame, 0);
    if (!error && !*image) {
        mlt_log_error(NULL, "[placebo] GPU image request returned no image\n");
        return 1;
    }
    return error;
}

int placebo_frame_set_tex(mlt_frame frame, pl_tex tex)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    mlt_properties_set_int(props, "format", mlt_image_private);
    mlt_properties_set(props, MLT_PLACEBO_IMAGE_PRIVATE, "placebo");
    mlt_properties_clear(props, "alpha");
    return mlt_frame_set_image(frame, (uint8_t *) tex, 0, placebo_tex_destroy);
}

static int clone_tex_image(mlt_frame dst, mlt_frame src, pl_gpu gpu, const uint8_t *data)
{
    pl_tex src_tex = placebo_image_get_tex(data);
    if (!src_tex || !src_tex->params.format || src_tex->params.w < 1 || src_tex->params.h < 1)
        return 1;

    int w = src_tex->params.w;
    int h = src_tex->params.h;
    pl_fmt fmt = src_tex->params.format;

    placebo_render_lock();
    pl_tex dst_tex = placebo_tex_acquire_work(gpu, w, h, fmt, PLACEBO_TEX_BLIT_DST);
    if (!dst_tex) {
        placebo_render_unlock();
        mlt_log_error(NULL, "[placebo] Failed to acquire texture for frame clone\n");
        return 1;
    }

    int error = 0;
    if (src_tex->params.blit_src && dst_tex->params.blit_dst) {
        pl_tex_blit(gpu,
                    pl_tex_blit_params(.src = src_tex,
                                       .dst = dst_tex,
                                       .src_rc = {0, 0, 0, w, h, 1},
                                       .dst_rc = {0, 0, 0, w, h, 1},
                                       .sample_mode = PL_TEX_SAMPLE_NEAREST, ));
    } else {
        mlt_color_trc trc = placebo_frame_color_trc(src, data, mlt_image_private);
        enum pl_color_transfer transfer = placebo_transfer_from_mlt(trc);
        struct pl_color_space color = transfer != PL_COLOR_TRC_UNKNOWN
                                          ? placebo_color_space_for_trc(src, transfer)
                                          : pl_color_space_srgb;
        struct pl_frame pl_src = placebo_rgba_frame(src_tex, &color);
        struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &color);
        error = placebo_render_fast(PLACEBO_SITE_CONVERT, &pl_src, &pl_dst);
    }
    if (error)
        placebo_tex_recycle(gpu, &dst_tex);
    placebo_render_unlock();
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to copy texture for frame clone\n");
        return 1;
    }

    mlt_properties dst_props = MLT_FRAME_PROPERTIES(dst);
    mlt_properties_set_int(dst_props, "width", w);
    mlt_properties_set_int(dst_props, "height", h);
    if (placebo_frame_set_tex(dst, dst_tex)) {
        placebo_render_lock();
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }
    mlt_frame_prepend_convert_image(dst, placebo_convert_image);
    return 0;
}

static int clone_vulkan_image(mlt_frame dst, mlt_frame src, pl_gpu gpu, const uint8_t *data)
{
    const mlt_vulkan_image *vulkan = (const mlt_vulkan_image *) data;
    if (!vulkan || vulkan->width < 1 || vulkan->height < 1)
        return 1;

    int vis_w = vulkan->width - vulkan->crop_left - vulkan->crop_right;
    int vis_h = vulkan->height - vulkan->crop_top - vulkan->crop_bottom;
    if (vis_w < 1)
        vis_w = vulkan->width;
    if (vis_h < 1)
        vis_h = vulkan->height;
    int swap = (vulkan->rotation == 90 || vulkan->rotation == 270);
    int dst_w = swap ? vis_h : vis_w;
    int dst_h = swap ? vis_w : vis_h;
    mlt_color_trc trc = placebo_frame_color_trc(src, data, mlt_image_vulkan);

    pl_fmt dst_fmt = NULL;
    if (vulkan->module_data) {
        pl_tex owned = (pl_tex) vulkan->module_data;
        dst_fmt = owned->params.format;
    }
    if (!dst_fmt) {
        if (trc == mlt_color_trc_linear)
            dst_fmt = placebo_linear_format(gpu);
        if (!dst_fmt && vulkan->bit_depth > 8)
            dst_fmt = placebo_rgba16_format(gpu);
        if (!dst_fmt)
            dst_fmt = placebo_rgba8_format(gpu);
    }
    if (!dst_fmt)
        return 1;

    struct pl_frame mapped = {0};
    placebo_render_lock();
    if (!placebo_map_vulkan_image(gpu, data, &mapped)) {
        placebo_render_unlock();
        mlt_log_error(NULL, "[placebo] Failed to map Vulkan image for frame clone\n");
        return 1;
    }
    pl_tex dst_tex = placebo_tex_acquire_work(gpu, dst_w, dst_h, dst_fmt, PLACEBO_TEX_BLIT_DST);
    if (!dst_tex) {
        placebo_unmap_vulkan_image(gpu, &mapped);
        placebo_render_unlock();
        mlt_log_error(NULL, "[placebo] Failed to acquire texture for Vulkan frame clone\n");
        return 1;
    }
    struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &mapped.color);
    int error = placebo_render_fast(PLACEBO_SITE_CONVERT, &mapped, &pl_dst);
    placebo_unmap_vulkan_image(gpu, &mapped);
    if (error)
        placebo_tex_recycle(gpu, &dst_tex);
    placebo_render_unlock();
    if (error) {
        mlt_log_error(NULL, "[placebo] Failed to render Vulkan image for frame clone\n");
        return 1;
    }

    mlt_properties dst_props = MLT_FRAME_PROPERTIES(dst);
    mlt_properties_set_int(dst_props, "width", dst_w);
    mlt_properties_set_int(dst_props, "height", dst_h);
    mlt_properties_set_int(dst_props, "full_range", 1);
    mlt_properties_clear(dst_props, "alpha");

    uint8_t *out_image = NULL;
    mlt_image_format out_format = mlt_image_vulkan;
    if (placebo_frame_publish_tex(dst, dst_tex, mlt_image_vulkan, &out_image, &out_format, trc))
        return 1;
    mlt_frame_prepend_convert_image(dst, placebo_convert_image);
    return 0;
}

int placebo_clone_image(mlt_frame dst, mlt_frame src)
{
    if (!dst || !src)
        return 1;

    mlt_properties src_props = MLT_FRAME_PROPERTIES(src);
    mlt_properties dst_props = MLT_FRAME_PROPERTIES(dst);
    const uint8_t *data = mlt_properties_get_data(src_props, "image", NULL);
    mlt_image_format format = mlt_properties_get_int(src_props, "format");

    /* Clear transient pull state inherited from src. */
    mlt_properties_set_int(dst_props, "_placebo_requested", 0);
    mlt_properties_clear(dst_props, "_placebo_upload_source");

    if (!data)
        return 1;

    pl_gpu gpu = placebo_gpu_get();
    if (!gpu)
        return 1;

    if (placebo_frame_is_tex(src, format))
        return clone_tex_image(dst, src, gpu, data);
    if (placebo_frame_is_vulkan(src, format))
        return clone_vulkan_image(dst, src, gpu, data);

    return 1;
}
