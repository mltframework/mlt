/*
 * filter_placebo_shader.c -- custom .hook shader loader via libplacebo
 * Copyright (C) 2025-2026 D-Ogi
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

#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>

#include <libplacebo/gpu.h>
#include <libplacebo/renderer.h>
#include <libplacebo/shaders/custom.h>

#include "mltplacebo_export.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
/* MSVC marks stat() as deprecated; _stat is the replacement */
#include <sys/stat.h>
#define stat_func _stat
#define stat_struct _stat
#else
#include <sys/stat.h>
#define stat_func stat
#define stat_struct stat
#endif

/* ---- Base64 decoder (RFC 4648) ---- */
static const unsigned char b64_table[256] = {
    ['A'] = 0,  ['B'] = 1,  ['C'] = 2,  ['D'] = 3,  ['E'] = 4,  ['F'] = 5,  ['G'] = 6,  ['H'] = 7,
    ['I'] = 8,  ['J'] = 9,  ['K'] = 10, ['L'] = 11, ['M'] = 12, ['N'] = 13, ['O'] = 14, ['P'] = 15,
    ['Q'] = 16, ['R'] = 17, ['S'] = 18, ['T'] = 19, ['U'] = 20, ['V'] = 21, ['W'] = 22, ['X'] = 23,
    ['Y'] = 24, ['Z'] = 25, ['a'] = 26, ['b'] = 27, ['c'] = 28, ['d'] = 29, ['e'] = 30, ['f'] = 31,
    ['g'] = 32, ['h'] = 33, ['i'] = 34, ['j'] = 35, ['k'] = 36, ['l'] = 37, ['m'] = 38, ['n'] = 39,
    ['o'] = 40, ['p'] = 41, ['q'] = 42, ['r'] = 43, ['s'] = 44, ['t'] = 45, ['u'] = 46, ['v'] = 47,
    ['w'] = 48, ['x'] = 49, ['y'] = 50, ['z'] = 51, ['0'] = 52, ['1'] = 53, ['2'] = 54, ['3'] = 55,
    ['4'] = 56, ['5'] = 57, ['6'] = 58, ['7'] = 59, ['8'] = 60, ['9'] = 61, ['+'] = 62, ['/'] = 63,
};

/* Decode base64 in-place. Returns decoded length, or -1 on error. */
static long b64_decode(const char *src, size_t src_len, char *dst)
{
    size_t i = 0;
    long out = 0;
    while (i < src_len) {
        /* skip whitespace / padding */
        if (src[i] == '=' || src[i] == '\n' || src[i] == '\r' || src[i] == ' ') {
            i++;
            continue;
        }
        if (i + 1 >= src_len)
            break;
        unsigned int a = b64_table[(unsigned char) src[i]];
        unsigned int b = b64_table[(unsigned char) src[i + 1]];
        unsigned int c = (i + 2 < src_len && src[i + 2] != '=')
                             ? b64_table[(unsigned char) src[i + 2]]
                             : 0;
        unsigned int d = (i + 3 < src_len && src[i + 3] != '=')
                             ? b64_table[(unsigned char) src[i + 3]]
                             : 0;
        dst[out++] = (char) ((a << 2) | (b >> 4));
        if (i + 2 < src_len && src[i + 2] != '=')
            dst[out++] = (char) (((b & 0xF) << 4) | (c >> 2));
        if (i + 3 < src_len && src[i + 3] != '=')
            dst[out++] = (char) (((c & 0x3) << 6) | d);
        i += 4;
    }
    dst[out] = '\0';
    return out;
}

/* Private data stored on the filter */
typedef struct
{
    const struct pl_hook *hooks[1]; /* parsed shader hook (single) */
    int num_hooks;
    char *loaded_path;   /* path that was loaded */
    time_t loaded_mtime; /* mtime when last loaded */
    char *loaded_text;   /* inline text that was loaded */
} shader_private;

/* Destructor registered via mlt_properties_set_data; handles both normal
 * filter teardown and early destruction if the filter is removed mid-session. */
static void shader_private_destroy(void *ptr)
{
    shader_private *priv = (shader_private *) ptr;
    if (!priv)
        return;
    if (priv->hooks[0])
        pl_mpv_user_shader_destroy(&priv->hooks[0]);
    priv->num_hooks = 0;
    free(priv->loaded_path);
    priv->loaded_path = NULL;
    free(priv->loaded_text);
    priv->loaded_text = NULL;
    free(priv);
}

/* Read entire file into malloc'd string; caller must free. */
static char *read_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return NULL;

    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (len <= 0 || len > 10 * 1024 * 1024) { /* sanity limit for shader files */
        fclose(f);
        return NULL;
    }

    char *buf = malloc(len + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if ((long) fread(buf, 1, len, f) != len) {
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

static time_t file_mtime(const char *path)
{
    struct stat_struct st;
    if (stat_func(path, &st) == 0)
        return st.st_mtime;
    return 0;
}

/* ---------- Shader parameter override ----------
 *
 * libplacebo's pl_hook exposes tunable DYNAMIC parameters (declared via
 * //!PARAM + //!TYPE DYNAMIC in the shader source).  After parsing, each
 * parameter lives in hook->parameters[] with a mutable data pointer
 * (par->data->f / .i / .u) that can be written before every render call.
 *
 * The NLE (Kdenlive) stores user values as MLT animated properties with
 * the prefix "param." — e.g. "param.color_r".  Animated
 * properties use MLT's keyframe string format ("0=200;50=100"), so we
 * must resolve them at the current frame position via the anim_get API.
 * Using plain atof() would parse only the frame number before '=' and
 * return the wrong value.
 *
 * Parameters that the user has not touched are absent from MLT properties.
 * A float listed in resolution_scale.yml is then the hook's initial value.
 * Listed floats are assigned (never multiplied in place) as that value times
 * the frame width over the profile width times the file's extra factor.
 * A missing map entry reads back as 0 and is left unscaled, matching avfilter.
 * Integer parameters are written only when the MLT property is set.
 */

/* value is the MLT property, or the hook initial when the property is absent.
 * *scaled is set when resolution_scale.yml lists name with a non-zero factor.
 * The product includes a profile scale of 1 so a later full-width frame
 * replaces the value a smaller frame stored in par->data. The render path
 * calls this; tests call it only when no GPU parsed the hook. */
MLTPLACEBO_EXPORT float mltplacebo_shader_scaled_float(
    mlt_filter filter, const char *name, double value, int width, int *scaled)
{
    int did_scale = 0;
    if (filter && name) {
        mlt_properties scale_map = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),
                                                           "_resolution_scale",
                                                           NULL);
        double scale2 = mlt_properties_get_double(scale_map, name);
        if (scale2 != 0.0) {
            double resolution_scale
                = mlt_profile_scale_width(mlt_service_profile(MLT_FILTER_SERVICE(filter)), width);
            value *= resolution_scale * scale2;
            did_scale = 1;
        }
    }
    if (scaled)
        *scaled = did_scale;
    return (float) value;
}

/* Radius (or any float) stored on the parsed hook after apply_shader_params. */
MLTPLACEBO_EXPORT int mltplacebo_shader_param_float(mlt_filter filter, const char *name, float *out)
{
    if (!filter || !name || !out)
        return 1;
    shader_private *priv = mlt_properties_get_data(MLT_FILTER_PROPERTIES(filter),
                                                   "_shader_priv",
                                                   NULL);
    if (!priv || priv->num_hooks < 1 || !priv->hooks[0])
        return 1;

    const struct pl_hook *hook = priv->hooks[0];
    for (int j = 0; j < hook->num_parameters; j++) {
        const struct pl_hook_par *par = &hook->parameters[j];
        if (par->name && par->data && par->type == PL_VAR_FLOAT && !strcmp(par->name, name)) {
            *out = par->data->f;
            return 0;
        }
    }
    return 1;
}

static void apply_shader_params(
    mlt_filter filter, mlt_frame frame, mlt_properties props, const struct pl_hook *hook, int width)
{
    if (!hook || hook->num_parameters <= 0)
        return;

    mlt_position position = mlt_filter_get_position(filter, frame);
    mlt_position length = mlt_filter_get_length2(filter, frame);

    for (int j = 0; j < hook->num_parameters; j++) {
        const struct pl_hook_par *par = &hook->parameters[j];
        if (!par->name || !par->data)
            continue;

        /* par->data is mutable even though the hook is const. libplacebo
         * documents it as "may be updated at any time by the user". */
        char key[128];
        int kn = snprintf(key, sizeof(key), "param.%s", par->name);
        if (kn < 0 || kn >= (int) sizeof(key))
            continue;
        int isset = mlt_properties_get(props, key) != NULL;

        if (par->type == PL_VAR_FLOAT) {
            double x = isset ? mlt_properties_anim_get_double(props, key, position, length)
                             : (double) par->initial.f;
            int did_scale = 0;
            float stored = mltplacebo_shader_scaled_float(filter, par->name, x, width, &did_scale);
            /* Listed names are stored every frame. par->data otherwise keeps
             * the previous frame, so a full-width frame would stay at the
             * half-width radius. Unlisted and absent keeps the parsed initial. */
            if (isset || did_scale)
                par->data->f = stored;
        } else if (isset && par->type == PL_VAR_SINT) {
            par->data->i = mlt_properties_anim_get_int(props, key, position, length);
        } else if (isset && par->type == PL_VAR_UINT) {
            par->data->u = (unsigned) mlt_properties_anim_get_int(props, key, position, length);
        }
    }
}

/* Load/reload shader if needed. Returns 1 if hooks are available. */
static int ensure_shader(mlt_filter filter, shader_private *priv, pl_gpu gpu)
{
    mlt_properties props = MLT_FILTER_PROPERTIES(filter);
    const char *shader_path = mlt_properties_get(props, "resource");
    const char *shader_text = mlt_properties_get(props, "shader_text");

    /* Check if we need to reload from file */
    if (shader_path && *shader_path) {
        time_t mtime = file_mtime(shader_path);
        int need_reload = 0;

        if (!priv->loaded_path || strcmp(priv->loaded_path, shader_path) != 0)
            need_reload = 1;
        else if (mtime != priv->loaded_mtime)
            need_reload = 1;

        if (need_reload) {
            /* Free old shader */
            if (priv->hooks[0])
                pl_mpv_user_shader_destroy(&priv->hooks[0]);
            priv->num_hooks = 0;
            free(priv->loaded_path);
            priv->loaded_path = NULL;

            /* Read and parse */
            size_t len = 0;
            char *text = read_file(shader_path, &len);
            if (!text) {
                mlt_log_error(MLT_FILTER_SERVICE(filter),
                              "Failed to read shader file: %s\n",
                              shader_path);
                return 0;
            }

            priv->hooks[0] = pl_mpv_user_shader_parse(gpu, text, len);
            free(text);

            if (!priv->hooks[0]) {
                mlt_log_error(MLT_FILTER_SERVICE(filter),
                              "Failed to parse shader: %s\n",
                              shader_path);
                return 0;
            }

            priv->num_hooks = 1;
            priv->loaded_path = strdup(shader_path);
            priv->loaded_mtime = mtime;
            mlt_log_info(MLT_FILTER_SERVICE(filter), "Loaded shader: %s\n", shader_path);
        }
        return priv->num_hooks > 0;
    }

    /* Check inline shader_text */
    if (shader_text && *shader_text) {
        if (!priv->loaded_text || strcmp(priv->loaded_text, shader_text) != 0) {
            /* Free old shader */
            if (priv->hooks[0])
                pl_mpv_user_shader_destroy(&priv->hooks[0]);
            priv->num_hooks = 0;
            free(priv->loaded_text);
            priv->loaded_text = NULL;

            /* Decode base64-encoded shader_text (prefix "base64:") */
            const char *parse_text = shader_text;
            size_t parse_len = strlen(shader_text);
            char *decoded = NULL;
            if (strncmp(shader_text, "base64:", 7) == 0) {
                const char *b64 = shader_text + 7;
                size_t b64_len = strlen(b64);
                decoded = malloc(b64_len + 1); /* decoded is always <= input */
                if (decoded) {
                    long dec_len = b64_decode(b64, b64_len, decoded);
                    if (dec_len > 0) {
                        parse_text = decoded;
                        parse_len = (size_t) dec_len;
                    }
                }
            }

            priv->hooks[0] = pl_mpv_user_shader_parse(gpu, parse_text, parse_len);
            if (!priv->hooks[0]) {
                mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to parse inline shader_text\n");
                free(decoded);
                return 0;
            }

            priv->num_hooks = 1;
            priv->loaded_text = strdup(shader_text);
            mlt_log_info(MLT_FILTER_SERVICE(filter),
                         "Loaded inline shader (%" PRIu64 " bytes%s)\n",
                         (uint64_t) parse_len,
                         decoded ? ", base64-decoded" : "");
            free(decoded);
        }
        return priv->num_hooks > 0;
    }

    return 0; /* no shader configured */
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

    pl_gpu gpu = placebo_gpu_get();
    if (!gpu) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "GPU not available, passing frame through\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    /* Not all GPU backends guarantee rgba8 support (e.g. some OpenGL ES) */
    pl_fmt rgba_fmt = pl_find_named_fmt(gpu, "rgba8");
    if (!rgba_fmt) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "GPU does not support rgba8 format\n");
        return mlt_frame_get_image(frame, image, format, width, height, writable);
    }

    /* Private data allocated during init; just read it here (safe). */
    shader_private *priv = mlt_properties_get_data(filter_props, "_shader_priv", NULL);
    if (!priv)
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    /* Fast path: skip the GPU pipeline entirely when no shader is configured.
     * Property reads are safe here; we only mutate priv under placebo_render_lock. */
    const char *shader_path = mlt_properties_get(filter_props, "resource");
    const char *shader_text = mlt_properties_get(filter_props, "shader_text");
    if ((!shader_path || !*shader_path) && (!shader_text || !*shader_text))
        return mlt_frame_get_image(frame, image, format, width, height, writable);

    /* Fetch the upstream image before acquiring the render lock so the
     * potentially-expensive upstream pipeline runs concurrently with other
     * frames that are already inside the lock. requested is the caller's
     * format; rgba64 is rendered to rgba16 instead of rgba8. */
    mlt_image_format requested = *format;
    int error = placebo_frame_get_gpu_image(frame, image, format, width, height, 1);
    if (error || !*image)
        return error;

    mlt_log_debug(NULL, "[placebo.shader] Got image from upstream: format=%d\n", *format);

    int w = *width;
    int h = *height;
    int is_tex = placebo_frame_is_tex(frame, *format);
    int is_vulkan = placebo_frame_is_vulkan(frame, *format);
    if (!is_tex && !is_vulkan) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Expected a placebo texture or Vulkan texture, got %s (%s)\n",
                      mlt_image_format_name(*format),
                      mlt_properties_get(MLT_FRAME_PROPERTIES(frame), MLT_PLACEBO_IMAGE_PRIVATE));
        return 1;
    }
    if (is_tex && !placebo_image_get_tex(*image))
        return 1;

    /* A linear texture stays linear so the shader runs in linear light.
       Any other known transfer is kept, so linearize() matches the samples.
       rgba64 is rgba16; a private linear frame stays half-float. */
    struct pl_color_space dst_color = pl_color_space_srgb;
    pl_fmt dst_fmt = rgba_fmt;
    pl_fmt encoded = NULL;
    placebo_output_format(gpu, frame, requested, &dst_color, &encoded);
    if (encoded)
        dst_fmt = encoded;

    /* Hold the render lock for the entire shader-reload + render sequence.
     * Without this, concurrent worker threads can race on priv->hooks:
     * one thread destroys and replaces hooks[0] while another thread is
     * still using it in pl_render_image (use-after-free / double-destroy). */
    placebo_render_lock();

    /* Reload shader if path/text/mtime changed; returns 0 if unavailable.
       The upstream image, including a Vulkan texture, stays on the frame. */
    if (!ensure_shader(filter, priv, gpu)) {
        placebo_render_unlock();
        return 0;
    }

    /* sampleable is needed so a subsequent placebo filter can bind this
     * texture as its source without re-uploading from RAM. */
    pl_tex dst_tex = placebo_acquire_output(gpu, w, h, dst_fmt, requested, PLACEBO_TEX_BLIT_DST);
    if (!dst_tex) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to create dest texture\n");
        placebo_render_unlock();
        return 1;
    }

    /* A Vulkan texture stays mapped only for this render. Unmap before
       publish replaces the image. The mapped frame keeps its YUV color;
       a placebo texture is rgba. */
    struct pl_frame mapped = {0};
    struct pl_frame pl_src = {0};
    const struct pl_frame *src = &pl_src;
    int mapped_vulkan = 0;
    if (is_vulkan) {
        if (!placebo_map_vulkan_image(gpu, *image, &mapped)) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to map Vulkan frame\n");
            placebo_tex_recycle(gpu, &dst_tex);
            placebo_render_unlock();
            return 1;
        }
        src = &mapped;
        mapped_vulkan = 1;
    } else {
        pl_src = (struct pl_frame){
            .num_planes = 1,
            .planes = {{
                .texture = placebo_image_get_tex(*image),
                .components = 4,
                .component_mapping = {0, 1, 2, 3},
            }},
            .repr = pl_color_repr_rgb,
            .color = dst_color,
        };
    }

    struct pl_frame pl_dst = {
        .num_planes = 1,
        .planes = {{
            .texture = dst_tex,
            .components = 4,
            .component_mapping = {0, 1, 2, 3},
        }},
        .repr = pl_color_repr_rgb,
        .color = dst_color,
    };

    /* Override DYNAMIC shader parameters with values from MLT properties.
     * Must happen after textures are set up but before pl_render_image,
     * because the render call reads par->data to build the shader. */
    if (priv->num_hooks > 0 && priv->hooks[0]) {
        apply_shader_params(filter, frame, filter_props, priv->hooks[0], w);
    }

    /* Render with shader hooks. HOOK MAIN runs after YUV to RGB. */
    struct pl_render_params params = placebo_render_params(frame);
    params.hooks = priv->hooks;
    params.num_hooks = priv->num_hooks;

    if (!placebo_render(PLACEBO_SITE_SHADER, src, &pl_dst, &params)) {
        mlt_log_warning(MLT_FILTER_SERVICE(filter), "pl_render_image with shader hook failed\n");
        if (mapped_vulkan)
            placebo_unmap_vulkan_image(gpu, &mapped);
        placebo_tex_recycle(gpu, &dst_tex);
        placebo_render_unlock();
        return 1;
    }
    if (mapped_vulkan)
        placebo_unmap_vulkan_image(gpu, &mapped);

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

mlt_filter filter_placebo_shader_init(mlt_profile profile,
                                      mlt_service_type type,
                                      const char *id,
                                      char *arg)
{
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        filter->process = filter_process;
        mlt_properties props = MLT_FILTER_PROPERTIES(filter);
        mlt_properties_set(props, "resource", arg ? arg : NULL);
        if (id) {
            const char *key = id;
            mlt_properties scale_map = mlt_properties_get_data(mlt_global_properties(),
                                                               "placebo.resolution_scale",
                                                               NULL);
            if (!strncmp(key, "placebo.", 8))
                key += 8;
            if (scale_map)
                scale_map = mlt_properties_get_data(scale_map, key, NULL);
            if (scale_map)
                mlt_properties_set_data(props, "_resolution_scale", scale_map, 0, NULL, NULL);
        }
        shader_private *priv = calloc(1, sizeof(shader_private));
        if (!priv) {
            mlt_filter_close(filter);
            return NULL;
        }
        mlt_properties_set_data(props, "_shader_priv", priv, 0, shader_private_destroy, NULL);
        /* Create the GPU before the loader opens a producer. video_codec_init()
           adopts a device published here; publishing from get_image is too late. */
        if (placebo_gpu_get())
            placebo_vulkan_publish();
    }
    return filter;
}
