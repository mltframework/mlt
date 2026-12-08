/*
 * filter_placebo_lut3d.c -- GPU 3D/1D .cube LUT filter via libplacebo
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
#include <framework/mlt_image.h>
#include <framework/mlt_log.h>

#include <libplacebo/dispatch.h>
#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>
#include <libplacebo/shaders/lut.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#ifndef S_ISREG
#define S_ISREG(m) (((m) &_S_IFMT) == _S_IFREG)
#endif

/* 128 MiB accommodates large 3D .cube LUTs (e.g. 65^3, 129^3). */
#define MAX_LUT_FILE_BYTES (128L * 1024L * 1024L)

typedef struct
{
    struct pl_custom_lut *lut;
    char *loaded_path;
    time_t loaded_mtime;
    int64_t loaded_size;
} lut3d_private;

static const float k_quad_uv[4][2] = {
    {0.f, 0.f},
    {1.f, 0.f},
    {0.f, 1.f},
    {1.f, 1.f},
};

static const char *k_mix_body = "vec4 orig = texture(orig_tex, uv);                         \n"
                                "vec4 graded = texture(lut_tex, uv);                        \n"
                                "color = vec4(mix(orig.rgb, graded.rgb, intensity), orig.a);\n";

static void lut3d_private_destroy(void *ptr)
{
    lut3d_private *priv = (lut3d_private *) ptr;
    if (!priv)
        return;
    pl_lut_free(&priv->lut);
    free(priv->loaded_path);
    priv->loaded_path = NULL;
    free(priv);
}

static char *read_lut_file(const char *path, size_t *out_len)
{
    FILE *f = mlt_fopen(path, "rb");
    if (!f)
        return NULL;

    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (fseek(f, 0, SEEK_SET) != 0 || len <= 0 || len > MAX_LUT_FILE_BYTES) {
        fclose(f);
        return NULL;
    }

    char *buf = malloc((size_t) len + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if ((long) fread(buf, 1, (size_t) len, f) != len) {
        free(buf);
        fclose(f);
        return NULL;
    }
    buf[len] = '\0';
    fclose(f);

    if (out_len)
        *out_len = (size_t) len;
    return buf;
}

/* Load or hot-reload the .cube LUT file when path, mtime, or size changes.
 * Caller must hold placebo_render_lock(). Returns non-zero when priv->lut is valid. */
static int ensure_lut(mlt_filter filter, lut3d_private *priv, pl_log log)
{
    mlt_properties props = MLT_FILTER_PROPERTIES(filter);
    const char *lut_path = mlt_properties_get(props, "resource");
    if (!lut_path || !*lut_path)
        return 0;

    struct stat st;
    time_t mtime = 0;
    int64_t fsize = -1;
    int is_reg = 0;
    if (mlt_stat(lut_path, &st) == 0) {
        mtime = st.st_mtime;
        fsize = (int64_t) st.st_size;
        is_reg = S_ISREG(st.st_mode);
    }

    int need_reload = 0;
    if (!priv->loaded_path || strcmp(priv->loaded_path, lut_path) != 0)
        need_reload = 1;
    else if (mtime != priv->loaded_mtime || fsize != priv->loaded_size)
        need_reload = 1;

    if (need_reload) {
        pl_lut_free(&priv->lut);
        free(priv->loaded_path);
        priv->loaded_path = strdup(lut_path);
        priv->loaded_mtime = mtime;
        priv->loaded_size = fsize;

        if (!is_reg) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to read LUT file: %s\n", lut_path);
            return 0;
        }

        size_t len = 0;
        char *text = read_lut_file(lut_path, &len);
        if (!text) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to read LUT file: %s\n", lut_path);
            return 0;
        }

        priv->lut = pl_lut_parse_cube(log, text, len);
        free(text);
        if (!priv->lut) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to parse .cube LUT: %s\n", lut_path);
            return 0;
        }

        mlt_log_info(MLT_FILTER_SERVICE(filter),
                     "Loaded LUT: %s (%dx%dx%d)\n",
                     lut_path,
                     priv->lut->size[0],
                     priv->lut->size[1],
                     priv->lut->size[2]);
    }
    return priv->lut != NULL;
}

static enum pl_lut_type lookup_lut_type(const char *name)
{
    if (!name || !*name || !strcmp(name, "native"))
        return PL_LUT_NATIVE;
    if (!strcmp(name, "normalized"))
        return PL_LUT_NORMALIZED;
    if (!strcmp(name, "conversion"))
        return PL_LUT_CONVERSION;
    return PL_LUT_NATIVE;
}

static enum pl_color_transfer default_lut_transfer(mlt_frame frame)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    mlt_colorspace colorspace = mlt_image_colorspace_id(mlt_properties_get(props, "colorspace"));
    if (colorspace == mlt_colorspace_invalid || colorspace == mlt_colorspace_unspecified) {
        colorspace = mlt_image_default_colorspace(mlt_image_yuv422,
                                                  mlt_properties_get_int(props, "height"));
    }
    mlt_color_trc trc = mlt_image_default_trc(colorspace);
    enum pl_color_transfer transfer = placebo_transfer_from_mlt(trc);
    if (transfer == PL_COLOR_TRC_UNKNOWN || transfer == PL_COLOR_TRC_LINEAR)
        return PL_COLOR_TRC_BT_1886;
    return transfer;
}

static int mix_textures(
    pl_gpu gpu, pl_dispatch dispatch, pl_tex orig, pl_tex graded, pl_tex target, float intensity)
{
    pl_fmt uv_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    struct pl_shader_desc descs[2] = {0};
    struct pl_shader_var var = {0};
    struct pl_shader_va uv = {0};
    struct pl_custom_shader custom = {0};
    pl_shader shader;

    if (!uv_fmt || !dispatch)
        return 1;

    const char *names[2] = {"orig_tex", "lut_tex"};
    pl_tex textures[2] = {orig, graded};
    for (int i = 0; i < 2; i++) {
        descs[i].desc.name = names[i];
        descs[i].desc.type = PL_DESC_SAMPLED_TEX;
        descs[i].binding.object = textures[i];
        descs[i].binding.address_mode = PL_TEX_ADDRESS_CLAMP;
        descs[i].binding.sample_mode = PL_TEX_SAMPLE_NEAREST;
    }

    uv.attr.name = "uv";
    uv.attr.fmt = uv_fmt;
    for (int i = 0; i < 4; i++)
        uv.data[i] = k_quad_uv[i];

    var.var = pl_var_float("intensity");
    var.data = &intensity;
    var.dynamic = true;

    custom.body = k_mix_body;
    custom.description = "placebo.lut3d mix";
    custom.input = PL_SHADER_SIG_NONE;
    custom.output = PL_SHADER_SIG_COLOR;
    custom.descriptors = descs;
    custom.num_descriptors = 2;
    custom.variables = &var;
    custom.num_variables = 1;
    custom.vertex_attribs = &uv;
    custom.num_vertex_attribs = 1;

    shader = pl_dispatch_begin(dispatch);
    if (!shader)
        return 1;
    if (!pl_shader_custom(shader, &custom)) {
        pl_dispatch_abort(dispatch, &shader);
        return 1;
    }
    return pl_dispatch_finish(dispatch, pl_dispatch_params(.shader = &shader, .target = target))
               ? 0
               : 1;
}

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    mlt_properties filter_props = MLT_FILTER_PROPERTIES(filter);
    mlt_image_format requested = *format;

    if (requested == mlt_image_none)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    pl_gpu gpu = placebo_gpu_get();
    if (!gpu) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "GPU not available, passing frame through\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    pl_fmt rgba_fmt = pl_find_named_fmt(gpu, "rgba8");
    if (!rgba_fmt) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "GPU does not support rgba8 format\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    lut3d_private *priv = mlt_properties_get_data(filter_props, "_lut3d_priv", NULL);
    if (!priv)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    const char *lut_path = mlt_properties_get(filter_props, "resource");
    if (!lut_path || !*lut_path)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    double intensity = 1.0;
    if (mlt_properties_exists(filter_props, "intensity")) {
        mlt_position position = mlt_filter_get_position(filter, frame);
        mlt_position length = mlt_filter_get_length2(filter, frame);
        intensity = mlt_properties_anim_get_double(filter_props, "intensity", position, length);
    }
    if (!isfinite(intensity))
        intensity = (intensity > 0.0) ? 1.0 : 0.0;
    if (intensity <= 0.0)
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    if (intensity > 1.0)
        intensity = 1.0;

    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, 1);
    if (error || !*image)
        return error;

    int w = *width;
    int h = *height;
    if (w < 1 || h < 1)
        return 0;
    int is_tex = placebo_frame_is_tex(frame, *format);
    int is_vulkan = placebo_frame_is_vulkan(frame, *format);
    if (!is_tex && !is_vulkan) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Expected a placebo texture or Vulkan texture, got %s (%s)\n",
                      mlt_image_format_name(*format),
                      mlt_properties_get(MLT_FRAME_PROPERTIES(frame), MLT_PLACEBO_IMAGE_PRIVATE));
        return 1;
    }
    pl_tex src_tex = is_tex ? placebo_image_get_tex(*image) : NULL;
    if (is_tex && !src_tex)
        return 1;

    struct pl_color_space dst_color = pl_color_space_srgb;
    pl_fmt dst_fmt = rgba_fmt;
    pl_fmt encoded = NULL;
    placebo_output_format(gpu, frame, requested, &dst_color, &encoded);
    if (encoded)
        dst_fmt = encoded;

    enum pl_color_transfer output = placebo_frame_output_transfer(frame);
    if (dst_color.transfer == PL_COLOR_TRC_LINEAR)
        dst_color = placebo_color_space_retarget(&dst_color, PL_COLOR_TRC_LINEAR, output);

    enum pl_lut_type lut_type = lookup_lut_type(mlt_properties_get(filter_props, "lut_type"));

    placebo_render_lock();

    if (!ensure_lut(filter, priv, gpu->log)) {
        placebo_render_unlock();
        return 0;
    }

    pl_tex dst_tex = placebo_acquire_output(gpu, w, h, dst_fmt, requested, PLACEBO_TEX_BLIT_DST);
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
    if (mapped_vulkan && src.color.transfer == PL_COLOR_TRC_LINEAR)
        src.color = placebo_color_space_retarget(&src.color, PL_COLOR_TRC_LINEAR, output);

    /* Stack copy so per-frame color_in/color_out never mutates the cached LUT. */
    struct pl_custom_lut lut = *priv->lut;
    if (lut_type == PL_LUT_NATIVE && src.color.transfer == PL_COLOR_TRC_LINEAR) {
        /* Standard creative/camera .cube LUTs expect non-linear (gamma/log) RGB.
         * Round-trip linear frames through the consumer's transfer curve so the
         * LUT receives and returns encoded values without double-gamma. */
        enum pl_color_transfer lut_trc = output;
        if (lut_trc == PL_COLOR_TRC_UNKNOWN || lut_trc == PL_COLOR_TRC_LINEAR)
            lut_trc = default_lut_transfer(frame);
        lut.color_in = (struct pl_color_space){
            .primaries = src.color.primaries,
            .transfer = lut_trc,
        };
        lut.color_out = lut.color_in;
    }

    struct pl_render_params params = placebo_render_params(frame);
    placebo_render_params_preserve_alpha(&params);
    params.lut = &lut;
    params.lut_type = lut_type;

    int failed = 0;
    if (intensity >= 1.0) {
        struct pl_frame pl_dst = placebo_rgba_frame(dst_tex, &dst_color);
        if (!placebo_render(PLACEBO_SITE_LUT3D, &src, &pl_dst, &params)) {
            mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image with LUT failed\n");
            failed = 1;
        }
        placebo_unmap_source(gpu, &src, mapped_vulkan);
    } else {
        pl_tex lut_tex = placebo_tex_acquire_work(gpu, w, h, dst_fmt, PLACEBO_TEX_BLIT_DST);
        pl_tex orig_tex = NULL;
        int orig_owned = 0;

        if (!lut_tex) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create LUT work texture\n");
            failed = 1;
        }
        if (!failed) {
            struct pl_frame pl_lut_dst = placebo_rgba_frame(lut_tex, &dst_color);
            if (!placebo_render(PLACEBO_SITE_LUT3D, &src, &pl_lut_dst, &params)) {
                mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image with LUT failed\n");
                failed = 1;
            }
        }
        if (!failed) {
            if (is_tex && src_tex->params.sampleable && src_tex->params.w == w
                && src_tex->params.h == h && src_tex->params.format == dst_fmt
                && src_tex->params.format->num_components >= 4) {
                orig_tex = src_tex;
            } else {
                orig_tex = placebo_tex_acquire_work(gpu, w, h, dst_fmt, PLACEBO_TEX_BLIT_DST);
                if (!orig_tex) {
                    mlt_log_error(MLT_FILTER_SERVICE(filter),
                                  "Failed to create original work texture\n");
                    failed = 1;
                } else {
                    orig_owned = 1;
                    struct pl_frame pl_orig_dst = placebo_rgba_frame(orig_tex, &dst_color);
                    struct pl_render_params orig_params = params;
                    orig_params.lut = NULL;
                    orig_params.lut_type = PL_LUT_UNKNOWN;
                    if (!placebo_render(PLACEBO_SITE_LUT3D, &src, &pl_orig_dst, &orig_params)) {
                        mlt_log_warning(MLT_FILTER_SERVICE(filter),
                                        "pl_render_image for original frame failed\n");
                        failed = 1;
                    }
                }
            }
        }

        placebo_unmap_source(gpu, &src, mapped_vulkan);

        if (!failed
            && mix_textures(gpu,
                            placebo_dispatch_get(),
                            orig_tex,
                            lut_tex,
                            dst_tex,
                            (float) intensity)) {
            mlt_log_warning(MLT_FILTER_SERVICE(filter), "LUT intensity blend failed\n");
            failed = 1;
        }

        if (orig_owned)
            placebo_tex_recycle(gpu, &orig_tex);
        if (lut_tex)
            placebo_tex_recycle(gpu, &lut_tex);
    }

    if (failed) {
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }

    placebo_render_unlock();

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

mlt_filter filter_placebo_lut3d_init(mlt_profile profile,
                                     mlt_service_type type,
                                     const char *id,
                                     char *arg)
{
    (void) profile;
    (void) type;
    (void) id;

    mlt_filter filter = mlt_filter_new();
    if (filter) {
        filter->process = filter_process;
        mlt_properties props = MLT_FILTER_PROPERTIES(filter);
        mlt_properties_set(props, "resource", arg ? arg : NULL);
        mlt_properties_set(props, "lut_type", "native");
        mlt_properties_set_double(props, "intensity", 1.0);
        lut3d_private *priv = calloc(1, sizeof(lut3d_private));
        if (!priv) {
            mlt_filter_close(filter);
            return NULL;
        }
        mlt_properties_set_data(props, "_lut3d_priv", priv, 0, lut3d_private_destroy, NULL);
        /* Create the GPU before the loader opens a producer. video_codec_init()
           adopts a device published here; publishing from get_image is too late. */
        if (placebo_gpu_get())
            placebo_vulkan_publish();
    }
    return filter;
}
