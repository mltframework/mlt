/*
 * convert.c -- libplacebo image format converter
 * Copyright (C) 2026 D-Ogi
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

#include "convert.h"

#include "color_space.h"
#include "gpu_context.h"
#include "gpu_frame.h"
#include "render_cache.h"
#include "render_params.h"
#include "tex_pool.h"
#include "vulkan_frame.h"

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_pool.h>

#include <libplacebo/config.h>
#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <stdio.h>
#include <string.h>

void placebo_image_source_release(placebo_image_source *source)
{
    if (source->frame)
        mlt_properties_clear(MLT_FRAME_PROPERTIES(source->frame), source->property);
    *source = (placebo_image_source){0};
}

int placebo_frame_get_gpu_image_source(mlt_frame frame,
                                       uint8_t **image,
                                       mlt_image_format *format,
                                       int *width,
                                       int *height,
                                       int writable,
                                       placebo_image_source *source)
{
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    void *outer = mlt_properties_get_data(properties, "_placebo_upload_source", NULL);
    *source = (placebo_image_source){0};
    if (mlt_properties_set_data(properties, "_placebo_upload_source", source, 0, NULL, NULL)) {
        mlt_log_error(NULL, "[placebo] Failed to capture upload source\n");
        return 1;
    }
    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, writable);
    mlt_properties_set_data(properties, "_placebo_upload_source", outer, 0, NULL, NULL);
    return error;
}

static const char *tex_name(pl_tex tex)
{
    pl_fmt fmt = tex ? tex->params.format : NULL;
    return fmt && fmt->name ? fmt->name : "unknown";
}

/* Debug on every frame. The first rgba64 conversion in each direction is
   info, so -verbose shows it once. */
static void log_conversion(mlt_image_format from,
                           const char *from_layout,
                           mlt_image_format to,
                           const char *to_layout)
{
    int level = MLT_LOG_DEBUG;
    if (from == mlt_image_rgba64 || to == mlt_image_rgba64) {
        static int logged_to_rgba64;
        static int logged_from_rgba64;
        int *slot = to == mlt_image_rgba64 ? &logged_to_rgba64 : &logged_from_rgba64;
        if (!*slot) {
            *slot = 1;
            level = MLT_LOG_INFO;
        }
    }
    mlt_log(NULL,
            level,
            "[placebo] Converting from format %s (%s) to %s (%s)\n",
            mlt_image_format_name(from),
            from_layout ? from_layout : "cpu",
            mlt_image_format_name(to),
            to_layout ? to_layout : "cpu");
}

static int output_is_rgb8(mlt_image_format format)
{
    return format == mlt_image_rgb || format == mlt_image_rgba;
}

static int output_is_rgb(mlt_image_format format)
{
    return format == mlt_image_rgb || format == mlt_image_rgba || format == mlt_image_rgba64;
}

static int frame_wants_linear_internal(mlt_frame frame)
{
    const char *name = mlt_properties_get(MLT_FRAME_PROPERTIES(frame), "consumer.mlt_color_trc");
    return name && mlt_image_color_trc_id(name) == mlt_color_trc_linear;
}

/* Preserve unset transfer and primaries derived from the YUV colorspace before
   CPU YUV-to-RGB conversion rewrites colorspace to rgb. Explicit metadata set
   by the producer or an upstream CPU filter is kept. */
static void preserve_cpu_color_metadata(mlt_frame frame, mlt_image_format format, int height)
{
    if (output_is_rgb(format))
        return;
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    mlt_colorspace cs = mlt_image_colorspace_id(mlt_properties_get(props, "colorspace"));
    if (cs == mlt_colorspace_invalid || cs == mlt_colorspace_unspecified)
        cs = mlt_image_default_colorspace(format, height);

    mlt_color_trc trc = mlt_image_color_trc_id(mlt_properties_get(props, "color_trc"));
    if (trc == mlt_color_trc_none || trc == mlt_color_trc_unspecified
        || trc == mlt_color_trc_invalid)
        mlt_properties_set_int(props, "color_trc", mlt_image_default_trc(cs));

    mlt_color_primaries pri = mlt_image_color_pri_id(mlt_properties_get(props, "color_primaries"));
    if (pri == mlt_color_pri_none || pri == mlt_color_pri_invalid)
        mlt_properties_set_int(props, "color_primaries", mlt_image_default_primaries(cs, height));
}

static int upload_tex(mlt_frame frame,
                      uint8_t **image,
                      mlt_image_format *format,
                      mlt_image_format published,
                      int width,
                      int height,
                      pl_gpu gpu,
                      pl_fmt rgba_fmt)
{
    if (!*image || !rgba_fmt)
        return 1;

    size_t stride = (size_t) width * rgba_fmt->texel_size;
    pl_tex tex = NULL;
    mlt_image_format src_format = *format;

    placebo_render_lock();
    tex = placebo_tex_acquire(gpu,
                              pl_tex_params(.w = width,
                                            .h = height,
                                            .format = rgba_fmt,
                                            .sampleable = true,
                                            .renderable = true,
                                            .blit_src = !!(rgba_fmt->caps & PL_FMT_CAP_BLITTABLE),
                                            .host_writable = true, ));
    if (!tex) {
        placebo_render_unlock();
        return 1;
    }
    if (!pl_tex_upload(gpu,
                       pl_tex_transfer_params(.tex = tex, .row_pitch = stride, .ptr = *image, ))) {
        placebo_tex_recycle(gpu, &tex);
        placebo_render_unlock();
        return 1;
    }
    placebo_render_unlock();

    log_conversion(src_format, "cpu", published, rgba_fmt->name);
    /* published is mlt_image_vulkan for a caller that imports the VkImage: it
       cannot use a placebo texture. Keep the texture for the placebo filters. */
    if (published == mlt_image_vulkan)
        return placebo_frame_publish_tex(frame,
                                         tex,
                                         published,
                                         image,
                                         format,
                                         placebo_frame_color_trc(frame, *image, src_format));
    *format = mlt_image_private;
    *image = (uint8_t *) tex;
    if (placebo_frame_set_tex(frame, tex)) {
        placebo_render_lock();
        placebo_tex_recycle(gpu, &tex);
        placebo_render_unlock();
        *image = NULL;
        return 1;
    }
    return 0;
}

/* Copy into dst_fmt into a texture that can be downloaded. When encode_linear
   is set, encode linear textures to consumer.color_trc; otherwise keep the
   transfer unchanged so intermediate CPU RGB filters receive linear pixels.
   An rgba64 download is rgba16 unorm. An 8-bit RGB download is rgba8. The
   same format is a plain copy, which a pooled texture needs because it is not
   host readable. */
static int render_to_format(mlt_frame frame,
                            pl_gpu gpu,
                            pl_tex src,
                            pl_fmt dst_fmt,
                            int width,
                            int height,
                            int encode_linear,
                            pl_tex *out,
                            mlt_color_trc *encoded_trc)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    const char *trc_name = mlt_properties_get(props, "color_trc");
    mlt_color_trc trc = trc_name ? mlt_image_color_trc_id(trc_name) : mlt_color_trc_none;
    enum pl_color_transfer transfer = placebo_transfer_from_mlt(trc);
    pl_fmt src_fmt = src ? src->params.format : NULL;
    if (encoded_trc)
        *encoded_trc = mlt_color_trc_none;
    if (!dst_fmt || !src)
        return 1;
    /* Unorm bit-depth changes have no curve to apply. A float texture with
       no transfer is linear light, and guessing sRGB would encode it. */
    if (transfer == PL_COLOR_TRC_UNKNOWN && !placebo_tex_is(src, dst_fmt)) {
        if (!src_fmt || src_fmt->type != PL_FMT_UNORM)
            return 1;
        transfer = PL_COLOR_TRC_SRGB;
    }

    struct pl_color_space src_color = placebo_color_space_for_trc(frame, transfer);
    struct pl_color_space dst_color = src_color;
    struct pl_render_params params = placebo_render_params(frame);
    struct pl_color_map_params color_map;
    if (encode_linear && transfer == PL_COLOR_TRC_LINEAR) {
        enum pl_color_transfer output_transfer = placebo_frame_output_transfer(frame);
        if (output_transfer != PL_COLOR_TRC_UNKNOWN && output_transfer != PL_COLOR_TRC_LINEAR) {
            const char *consumer_trc = mlt_properties_get(props, "consumer.color_trc");
            dst_color = placebo_color_space_retarget(&src_color, output_transfer, output_transfer);
            placebo_apply_color_map(&params,
                                    &color_map,
                                    mlt_properties_get(props, "consumer.tonemapping"),
                                    0);
            if (encoded_trc && consumer_trc)
                *encoded_trc = mlt_image_color_trc_id(consumer_trc);
        }
    }
    placebo_render_lock();
    pl_tex dst = placebo_tex_acquire_work(gpu,
                                          width,
                                          height,
                                          dst_fmt,
                                          PLACEBO_TEX_HOST_READABLE | PLACEBO_TEX_BLIT_DST);
    if (!dst) {
        placebo_render_unlock();
        return 1;
    }
    struct pl_frame pl_src = placebo_rgba_frame(src, &src_color);
    struct pl_frame pl_dst = placebo_rgba_frame(dst, &dst_color);
    placebo_render_params_preserve_alpha(&params);
    int ok = placebo_render(PLACEBO_SITE_CONVERT, &pl_src, &pl_dst, &params);
    if (!ok)
        placebo_tex_recycle(gpu, &dst);
    placebo_render_unlock();
    if (!ok)
        return 1;
    *out = dst;
    return 0;
}

static inline int placebo_is_high_depth_yuv(mlt_image_format format)
{
    return format == mlt_image_yuv422p16 || format == mlt_image_yuv420p10
           || format == mlt_image_yuv444p10;
}

static int download_rgba(mlt_frame frame,
                         uint8_t **image,
                         mlt_image_format *format,
                         mlt_image_format output_format,
                         int width,
                         int height,
                         pl_gpu gpu)
{
    pl_tex tex = placebo_image_get_tex(*image);
    pl_tex converted = NULL;
    mlt_image_format produced = mlt_image_rgba;
    mlt_color_trc encoded_trc = mlt_color_trc_none;
    const char *src_layout;
    if (!tex)
        return 1;
    src_layout = tex_name(tex);

    /* Half-float cannot be read as integer RGB. High-bit-depth YUV uses
       rgba64 as an intermediate so the CPU converter keeps its precision.
       A pooled texture is not host readable, so even one that is already in
       the right format is copied into one that is. */
    enum pl_color_transfer output_transfer = placebo_frame_output_transfer(frame);
    const int encode_linear = placebo_frame_is_linear(frame)
                              && output_transfer != PL_COLOR_TRC_UNKNOWN
                              && output_transfer != PL_COLOR_TRC_LINEAR
                              && !(output_is_rgb(output_format)
                                   && frame_wants_linear_internal(frame));
    if (output_format == mlt_image_rgba64 || placebo_is_high_depth_yuv(output_format)) {
        pl_fmt rgba16 = placebo_rgba16_format(gpu);
        produced = mlt_image_rgba64;
        if (!rgba16
            || ((encode_linear || !placebo_tex_is(tex, rgba16) || !tex->params.host_readable)
                && render_to_format(frame,
                                    gpu,
                                    tex,
                                    rgba16,
                                    width,
                                    height,
                                    encode_linear,
                                    &converted,
                                    &encoded_trc))) {
            mlt_log_error(NULL,
                          "[placebo] Refusing to download %s as rgba16 for %s\n",
                          src_layout,
                          mlt_image_format_name(output_format));
            return 1;
        }
        if (converted)
            tex = converted;
    } else {
        pl_fmt rgba8 = placebo_rgba8_format(gpu);
        const int convert = !placebo_tex_is(tex, rgba8);
        if (encode_linear || convert || !tex->params.host_readable) {
            if ((!encode_linear && convert && !output_is_rgb8(output_format)) || !rgba8
                || render_to_format(
                    frame, gpu, tex, rgba8, width, height, encode_linear, &converted, &encoded_trc)) {
                mlt_log_error(NULL,
                              "[placebo] Refusing to download %s as rgba8 for %s\n",
                              src_layout,
                              mlt_image_format_name(output_format));
                return 1;
            }
            tex = converted;
        }
    }

    log_conversion(*format, src_layout, output_format, tex_name(tex));

    int size = mlt_image_format_size(produced, width, height, NULL);
    uint8_t *output = mlt_pool_alloc(size);
    if (!output) {
        if (converted) {
            placebo_render_lock();
            placebo_tex_recycle(gpu, &converted);
            placebo_render_unlock();
        }
        return 1;
    }

    placebo_render_lock();
    int ok = pl_tex_download(gpu,
                             pl_tex_transfer_params(.tex = tex,
                                                    .row_pitch = (size_t) width
                                                                 * tex->params.format->texel_size,
                                                    .ptr = output, ));
    if (converted)
        placebo_tex_recycle(gpu, &converted);
    placebo_render_unlock();
    if (!ok) {
        mlt_pool_release(output);
        return 1;
    }

    *image = output;
    *format = produced;
    mlt_properties_set(MLT_FRAME_PROPERTIES(frame), "mlt_image_format", NULL);
    if (encoded_trc != mlt_color_trc_none && encoded_trc != mlt_color_trc_invalid)
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "color_trc", encoded_trc);
    if (mlt_frame_set_image(frame, output, size, mlt_pool_release)) {
        mlt_pool_release(output);
        *image = NULL;
        return 1;
    }
    /* Return nonzero when another converter must produce the final format. */
    if (output_format != produced)
        return 1;
    return 0;
}

/* The displayed frame is already a Vulkan texture. Scopes and the player ask
   for a CPU format afterwards, on a thread that does not own the image.
   Render into a host-readable texture (encoding to consumer.color_trc when
   the preview left the picture linear) and hand the pixels to the next
   converter. The VkImage stays with the frame that owns it. */
static int download_vulkan(mlt_frame frame,
                           uint8_t **image,
                           mlt_image_format *format,
                           mlt_image_format output_format)
{
    pl_gpu gpu = placebo_gpu_get();
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    int width = mlt_properties_get_int(properties, "width");
    int height = mlt_properties_get_int(properties, "height");
    int high = output_format == mlt_image_rgba64 || placebo_is_high_depth_yuv(output_format);
    pl_fmt dst_fmt = high ? placebo_rgba16_format(gpu) : placebo_rgba8_format(gpu);
    mlt_image_format produced = high ? mlt_image_rgba64 : mlt_image_rgba;
    mlt_color_trc src_trc;
    const char *consumer_trc;
    enum pl_color_transfer dst_transfer;
    enum pl_color_transfer output_transfer;
    mlt_color_trc stored_trc;
    struct pl_frame mapped;
    struct pl_frame pl_dst;
    struct pl_color_space dst_color;
    struct pl_render_params params;
    pl_tex dst = NULL;
    uint8_t *output = NULL;
    int size;
    int ok;

    if (!gpu || !dst_fmt || !image || !*image || width < 1 || height < 1)
        return 1;

    src_trc = placebo_frame_color_trc(frame, *image, *format);
    consumer_trc = mlt_properties_get(properties, "consumer.color_trc");
    stored_trc = consumer_trc ? mlt_image_color_trc_id(consumer_trc) : src_trc;
    if (stored_trc == mlt_color_trc_none || stored_trc == mlt_color_trc_invalid)
        stored_trc = src_trc;
    dst_transfer = placebo_transfer_from_mlt(stored_trc);
    output_transfer = placebo_frame_output_transfer(frame);
    if (dst_transfer == PL_COLOR_TRC_UNKNOWN)
        dst_transfer = placebo_transfer_from_mlt(src_trc);
    if (output_transfer == PL_COLOR_TRC_UNKNOWN)
        output_transfer = dst_transfer;

    memset(&mapped, 0, sizeof(mapped));
    placebo_render_lock();
    if (!placebo_map_vulkan_image(gpu, *image, &mapped)) {
        placebo_render_unlock();
        mlt_log_error(NULL, "[placebo] Failed to map Vulkan image for a CPU read\n");
        return 1;
    }
    dst = placebo_tex_acquire_work(gpu,
                                   width,
                                   height,
                                   dst_fmt,
                                   PLACEBO_TEX_HOST_READABLE | PLACEBO_TEX_BLIT_DST);
    if (!dst) {
        placebo_unmap_vulkan_image(gpu, &mapped);
        placebo_render_unlock();
        return 1;
    }

    dst_color = placebo_color_space_retarget(&mapped.color, dst_transfer, output_transfer);
    pl_dst = placebo_rgba_frame(dst, &dst_color);
    params = placebo_render_params(frame);
    struct pl_color_map_params color_map;
    placebo_apply_color_map(&params,
                            &color_map,
                            mlt_properties_get(properties, "consumer.tonemapping"),
                            0);
    placebo_render_params_preserve_alpha(&params);
    ok = placebo_render(PLACEBO_SITE_CONVERT, &mapped, &pl_dst, &params);
    placebo_unmap_vulkan_image(gpu, &mapped);
    if (!ok) {
        placebo_tex_recycle(gpu, &dst);
        placebo_render_unlock();
        mlt_log_error(NULL, "[placebo] Failed to render Vulkan image for a CPU read\n");
        return 1;
    }

    size = mlt_image_format_size(produced, width, height, NULL);
    output = mlt_pool_alloc(size);
    if (!output) {
        placebo_tex_recycle(gpu, &dst);
        placebo_render_unlock();
        return 1;
    }
    ok = pl_tex_download(gpu,
                         pl_tex_transfer_params(.tex = dst,
                                                .row_pitch = (size_t) width
                                                             * dst->params.format->texel_size,
                                                .ptr = output, ));
    placebo_tex_recycle(gpu, &dst);
    placebo_render_unlock();
    if (!ok) {
        mlt_pool_release(output);
        mlt_log_error(NULL, "[placebo] Failed to download Vulkan image\n");
        return 1;
    }

    *image = output;
    *format = produced;
    mlt_properties_set_int(properties, "color_trc", stored_trc);
    mlt_properties_set_int(properties, "full_range", 1);
    if (mlt_frame_set_image(frame, output, size, mlt_pool_release)) {
        mlt_pool_release(output);
        *image = NULL;
        return 1;
    }
    log_conversion(mlt_image_vulkan, "vulkan", produced, high ? "rgba16" : "rgba8");
    return 0;
}

int placebo_convert_image(mlt_frame frame,
                          uint8_t **image,
                          mlt_image_format *format,
                          mlt_image_format output_format)
{
    // Succeed quickly if there is nothing for any converter to do
    if (*format == output_format && *format != mlt_image_private)
        return 0;

    // Fail fast if not converting to or from a GPU image.
    if (*format != mlt_image_private && *format != mlt_image_vulkan
        && output_format != mlt_image_private && output_format != mlt_image_vulkan)
        return 1;

    /* A Vulkan texture is not a pixel buffer and not a pl_tex. Pass it
       through when the caller still wants a GPU image (the next placebo
       filter maps it). A CPU format is downloaded so it cannot be read as
       the texture struct. */
    if (placebo_frame_is_vulkan(frame, *format)) {
        if (output_format == mlt_image_private || output_format == mlt_image_vulkan)
            return 0;
        if (download_vulkan(frame, image, format, output_format))
            return 1;
        if (*format == output_format)
            return 0;
        return 1;
    }

    /* Keep an existing texture when the caller asked for a private image.
       mlt_frame_get_image always converts to the requested format, and that
       request stays mlt_image_private after a placebo filter has cleared
       _placebo_requested. Downloading here would read a linear half-float
       texture as rgba8 before the consumer has encoded it. Upload still
       requires _placebo_requested, so a CPU image is not pulled onto the GPU
       just because some other module asked for private. */
    if ((output_format == mlt_image_private || output_format == mlt_image_vulkan)
        && placebo_frame_is_tex(frame, *format))
        return 0;

    pl_gpu gpu = placebo_gpu_get();
    pl_fmt rgba8 = placebo_rgba8_format(gpu);
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    int width = mlt_properties_get_int(props, "width");
    int height = mlt_properties_get_int(props, "height");

    if (!gpu || !rgba8 || !image || width < 1 || height < 1)
        return 1;

    const enum placebo_request request = placebo_frame_request(frame, output_format);
    if (request != PLACEBO_REQUEST_NONE) {
        placebo_image_source *source = mlt_properties_get_data(props,
                                                               "_placebo_upload_source",
                                                               NULL);
        if (source && !source->image) {
            *source = (placebo_image_source){.image = *image, .format = *format};
            // Keep the allocation alive so a later reference cannot reuse its address.
            if (mlt_properties_get_data(props, "image", NULL) == *image) {
                snprintf(source->property,
                         sizeof(source->property),
                         "_placebo_upload_source_%d",
                         mlt_properties_count(props));
                if (mlt_properties_rename(props, "image", source->property)) {
                    mlt_log_error(NULL, "[placebo] Failed to retain upload source\n");
                    return 1;
                }
                source->frame = frame;
            }
        }
        preserve_cpu_color_metadata(frame, *format, height);
        pl_fmt upload_fmt = rgba8;
        if (placebo_is_high_depth_yuv(*format)) {
            pl_fmt rgba16 = placebo_rgba16_format(gpu);
            if (!rgba16 || mlt_frame_next_convert_image(frame, image, format, mlt_image_rgba64)) {
                mlt_log_error(NULL, "[placebo] Failed to upload high-bit-depth YUV as rgba16\n");
                return 1;
            }
            upload_fmt = rgba16;
        } else if (*format == mlt_image_rgba64) {
            pl_fmt rgba16 = placebo_rgba16_format(gpu);
            if (rgba16)
                upload_fmt = rgba16;
            else if (mlt_frame_next_convert_image(frame, image, format, mlt_image_rgba))
                return 1;
        } else if (*format != mlt_image_rgba) {
            if (mlt_frame_next_convert_image(frame, image, format, mlt_image_rgba))
                return 1;
        }
        return upload_tex(frame,
                          image,
                          format,
                          request == PLACEBO_REQUEST_EXTERNAL ? mlt_image_vulkan : mlt_image_private,
                          width,
                          height,
                          gpu,
                          upload_fmt);
    }

    if (placebo_frame_is_tex(frame, *format))
        return download_rgba(frame, image, format, output_format, width, height, gpu);

    return 1;
}
