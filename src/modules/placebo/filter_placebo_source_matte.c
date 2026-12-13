/*
 * filter_placebo_source_matte.c -- GPU alpha matte from an external MLT producer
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

#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_producer.h>
#include <framework/mlt_profile.h>

#include <libplacebo/dispatch.h>
#include <libplacebo/gpu.h>
#include <libplacebo/shaders/custom.h>

#include <limits.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum source_matte_op {
    SMATTE_OP_OVERWRITE = 0,
    SMATTE_OP_MAXIMUM = 1,
    SMATTE_OP_MINIMUM = 2,
    SMATTE_OP_ADD = 3,
    SMATTE_OP_SUBTRACT = 4,
};

struct source_matte_cache
{
    pthread_mutex_t mutex;
    char *resource;
    mlt_producer producer;
};

struct source_matte_frame
{
    mlt_filter filter;
    mlt_frame mask;
    float mix_val;
    float softness;
    int use_luminance;
    int use_mix;
    int invert;
    int invert_mask;
    int op;
};

static const char *k_smatte_header = "float smatte_smoothstep(float e1, float e2, float x) {\n"
                                     "    if (x < e1)\n"
                                     "        return 0.0;\n"
                                     "    if (x >= e2)\n"
                                     "        return 1.0;\n"
                                     "    float v = (x - e1) / (e2 - e1);\n"
                                     "    return v * v * (3.0 - 2.0 * v);\n"
                                     "}\n";

static const char *k_smatte_body
    = "vec4 src = texture(src_tex, uv);\n"
      "vec4 mtex = texture(mask_tex, uv);\n"
      "float a = use_luminance != 0 ? dot(mtex.rgb, vec3(0.2126, 0.7152, 0.0722)) : mtex.a;\n"
      "a = clamp(a, 0.0, 1.0);\n"
      "if (invert_mask != 0)\n"
      "    a = 1.0 - a;\n"
      "float out_a;\n"
      "if (use_mix != 0) {\n"
      "    float eff_soft = use_luminance != 0 ? softness * max(1.0 - mix_val, 0.0) : softness;\n"
      "    float m = smatte_smoothstep(a, a + eff_soft, mix_val);\n"
      "    if (use_luminance == 0)\n"
      "        m = 1.0 - m;\n"
      "    out_a = src.a * m;\n"
      "} else {\n"
      "    out_a = a;\n"
      "    if (op == 1)\n"
      "        out_a = max(src.a, a);\n"
      "    else if (op == 2)\n"
      "        out_a = min(src.a, a);\n"
      "    else if (op == 3)\n"
      "        out_a = min(src.a + a, 1.0);\n"
      "    else if (op == 4)\n"
      "        out_a = max(src.a - a, 0.0);\n"
      "}\n"
      "if (invert != 0)\n"
      "    out_a = 1.0 - out_a;\n"
      "color = vec4(src.rgb, clamp(out_a, 0.0, 1.0));\n";

static int parse_operation(const char *s)
{
    if (!s || !*s)
        return SMATTE_OP_OVERWRITE;
    if (!strcmp(s, "maximum"))
        return SMATTE_OP_MAXIMUM;
    if (!strcmp(s, "minimum"))
        return SMATTE_OP_MINIMUM;
    if (!strcmp(s, "add"))
        return SMATTE_OP_ADD;
    if (!strcmp(s, "subtract"))
        return SMATTE_OP_SUBTRACT;
    return SMATTE_OP_OVERWRITE;
}

static void close_cache(void *data)
{
    struct source_matte_cache *cache = data;
    if (!cache)
        return;
    if (cache->producer)
        mlt_producer_close(cache->producer);
    free(cache->resource);
    pthread_mutex_destroy(&cache->mutex);
    free(cache);
}

static void close_frame_state(void *data)
{
    struct source_matte_frame *state = data;
    if (!state)
        return;
    if (state->mask)
        mlt_frame_close(state->mask);
    if (state->filter)
        mlt_filter_close(state->filter);
    free(state);
}

static const char *resolve_luma_path(mlt_profile profile,
                                     const char *resource,
                                     char *buf,
                                     size_t buf_size)
{
    const char *pct = strchr(resource, '%');
    if (!pct || !profile)
        return resource;

    const char *mlt_data = mlt_environment("MLT_DATA");
    const char *lumas_dir = mlt_profile_lumas_dir(profile);
    if (!mlt_data || !lumas_dir)
        return resource;

    int n = snprintf(buf, buf_size, "%s/lumas/%s/%s", mlt_data, lumas_dir, pct + 1);
    if (n < 0 || (size_t) n >= buf_size)
        return resource;

    FILE *test = mlt_fopen(buf, "r");
    if (!test && (size_t) n + 4 < buf_size) {
        strcat(buf, ".png");
        test = mlt_fopen(buf, "r");
    }
    if (test) {
        fclose(test);
        return buf;
    }
    return resource;
}

static int get_mask_frame(mlt_filter filter, mlt_frame frame, mlt_frame *mask)
{
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_service service = MLT_FILTER_SERVICE(filter);
    struct source_matte_cache *cache = mlt_properties_get_data(properties, "_smatte_cache", NULL);
    const char *resource;

    *mask = NULL;
    if (!cache)
        return 1;

    pthread_mutex_lock(&cache->mutex);
    resource = mlt_properties_get(properties, "resource");
    if (!resource || !*resource) {
        if (cache->producer)
            mlt_producer_close(cache->producer);
        cache->producer = NULL;
        free(cache->resource);
        cache->resource = NULL;
        pthread_mutex_unlock(&cache->mutex);
        return 0;
    }

    int refresh = mlt_properties_get_int(properties, "producer.refresh");
    if (!cache->resource || strcmp(resource, cache->resource) || (!cache->producer && refresh)) {
        mlt_profile profile = mlt_service_profile(service);
        char temp[PATH_MAX];
        const char *resolved = resolve_luma_path(profile, resource, temp, sizeof(temp));
        char *copy = strdup(resource);
        if (!copy) {
            mlt_log_error(service, "Failed to copy matte resource\n");
            pthread_mutex_unlock(&cache->mutex);
            return 1;
        }
        mlt_producer producer = mlt_factory_producer(profile, NULL, resolved);
        if (cache->producer)
            mlt_producer_close(cache->producer);
        free(cache->resource);
        cache->resource = copy;
        cache->producer = producer;
        if (producer) {
            mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", "loop");
        } else {
            mlt_log_warning(service, "Cannot load matte resource '%s'\n", resource);
        }
    }

    if (cache->producer) {
        mlt_properties producer_props = MLT_PRODUCER_PROPERTIES(cache->producer);
        mlt_position position = mlt_filter_get_position(filter, frame);
        mlt_properties_pass(producer_props, properties, "producer.");
        mlt_properties_clear(properties, "producer.refresh");
        if (mlt_producer_seek(cache->producer, position)
            || mlt_service_get_frame(MLT_PRODUCER_SERVICE(cache->producer), mask, 0) || !*mask) {
            mlt_log_warning(service, "Cannot obtain matte frame for '%s'\n", resource);
            if (*mask)
                mlt_frame_close(*mask);
            *mask = NULL;
        } else {
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*mask), "distort", 1);
            mlt_properties_copy(MLT_FRAME_PROPERTIES(*mask),
                                MLT_FRAME_PROPERTIES(frame),
                                "consumer.");
        }
    }

    pthread_mutex_unlock(&cache->mutex);
    return 0;
}

static int dispatch_source_matte(pl_gpu gpu,
                                 pl_dispatch dispatch,
                                 pl_tex src,
                                 pl_tex mask,
                                 pl_tex target,
                                 const struct source_matte_frame *state)
{
    pl_fmt uv_fmt = pl_find_vertex_fmt(gpu, PL_FMT_FLOAT, 2);
    struct pl_shader_desc descs[2] = {0};
    struct pl_shader_var vars[7] = {0};
    struct pl_shader_va uv = {0};
    struct pl_custom_shader custom = {0};
    pl_shader shader;

    if (!uv_fmt || !dispatch)
        return 1;

    descs[0].desc.name = "src_tex";
    descs[0].desc.type = PL_DESC_SAMPLED_TEX;
    descs[0].binding.object = src;
    descs[0].binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    descs[0].binding.sample_mode = PL_TEX_SAMPLE_NEAREST;

    descs[1].desc.name = "mask_tex";
    descs[1].desc.type = PL_DESC_SAMPLED_TEX;
    descs[1].binding.object = mask;
    descs[1].binding.address_mode = PL_TEX_ADDRESS_CLAMP;
    descs[1].binding.sample_mode = PL_TEX_SAMPLE_LINEAR;

    uv.attr.name = "uv";
    uv.attr.fmt = uv_fmt;
    for (int i = 0; i < 4; i++)
        uv.data[i] = placebo_transition_uv[i];

    vars[0].var = pl_var_float("mix_val");
    vars[0].data = (void *) &state->mix_val;
    vars[0].dynamic = true;
    vars[1].var = pl_var_float("softness");
    vars[1].data = (void *) &state->softness;
    vars[1].dynamic = true;
    vars[2].var = pl_var_int("use_luminance");
    vars[2].data = (void *) &state->use_luminance;
    vars[2].dynamic = true;
    vars[3].var = pl_var_int("use_mix");
    vars[3].data = (void *) &state->use_mix;
    vars[3].dynamic = true;
    vars[4].var = pl_var_int("invert");
    vars[4].data = (void *) &state->invert;
    vars[4].dynamic = true;
    vars[5].var = pl_var_int("invert_mask");
    vars[5].data = (void *) &state->invert_mask;
    vars[5].dynamic = true;
    vars[6].var = pl_var_int("op");
    vars[6].data = (void *) &state->op;
    vars[6].dynamic = true;

    custom.header = k_smatte_header;
    custom.body = k_smatte_body;
    custom.description = "placebo.source_matte";
    custom.input = PL_SHADER_SIG_NONE;
    custom.output = PL_SHADER_SIG_COLOR;
    custom.descriptors = descs;
    custom.num_descriptors = 2;
    custom.variables = vars;
    custom.num_variables = 7;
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
    struct source_matte_frame *state = mlt_frame_pop_service(frame);
    mlt_service service = MLT_FILTER_SERVICE(state->filter);
    pl_gpu gpu = placebo_gpu_get();
    pl_dispatch dispatch = placebo_dispatch_get();
    mlt_image_format requested = *format;
    mlt_image_format src_format = requested;
    mlt_image_format mask_format = requested;
    uint8_t *src_image = NULL;
    uint8_t *mask_image = NULL;
    int out_w = *width;
    int out_h = *height;
    int mask_w;
    int mask_h;
    int src_owned = 0;
    int mask_owned = 0;
    pl_tex src_tex = NULL;
    pl_tex mask_tex = NULL;
    pl_tex work = NULL;
    pl_tex result = NULL;
    struct pl_color_space output_color = pl_color_space_srgb;
    struct pl_color_space working_color;
    struct pl_color_space mask_color;
    pl_fmt output_fmt = NULL;
    pl_fmt working_fmt;
    mlt_color_trc trc;

    if (!gpu || !dispatch) {
        mlt_log_error(service, "GPU not available for placebo.source_matte\n");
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

    mask_w = out_w;
    mask_h = out_h;
    if (placebo_frame_get_gpu_image(state->mask, &mask_image, &mask_format, &mask_w, &mask_h, 0)) {
        mlt_log_error(service, "Failed to obtain matte image\n");
        return 1;
    }

    placebo_output_format(gpu, frame, requested, &output_color, &output_fmt);
    working_fmt = placebo_linear_format(gpu);
    if (!output_fmt || !working_fmt
        || (requested == mlt_image_rgba64 && !placebo_rgba16_format(gpu))) {
        mlt_log_error(service, "GPU does not support the required RGBA formats\n");
        return 1;
    }
    working_color = output_color;
    working_color.transfer = PL_COLOR_TRC_LINEAR;
    mask_color = output_color;
    mask_color.transfer = state->use_luminance ? PL_COLOR_TRC_SRGB : PL_COLOR_TRC_LINEAR;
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
                                     &src_owned)
        || placebo_transition_normalize(gpu,
                                        state->mask,
                                        mask_image,
                                        mask_format,
                                        requested,
                                        out_w,
                                        out_h,
                                        &mask_color,
                                        working_fmt,
                                        &mask_tex,
                                        &mask_owned)) {
        mlt_log_error(service, "Failed to normalize source_matte inputs\n");
        goto fail_locked;
    }

    work = placebo_acquire_output(gpu, out_w, out_h, working_fmt, requested, PLACEBO_TEX_STORABLE);
    if (!work || dispatch_source_matte(gpu, dispatch, src_tex, mask_tex, work, state)) {
        mlt_log_error(service, "placebo.source_matte shader failed\n");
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
    if (mask_owned)
        placebo_tex_recycle(gpu, &mask_tex);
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
    if (mask_owned)
        placebo_tex_recycle(gpu, &mask_tex);
    if (work)
        placebo_tex_recycle(gpu, &work);
    if (result)
        placebo_tex_recycle(gpu, &result);
    placebo_render_unlock();
    return 1;
}

static mlt_frame process(mlt_filter filter, mlt_frame frame)
{
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_service service = MLT_FILTER_SERVICE(filter);
    mlt_frame mask = NULL;

    if (get_mask_frame(filter, frame, &mask) || !mask)
        return frame;

    struct source_matte_frame *state = calloc(1, sizeof(*state));
    if (!state) {
        mlt_log_error(service, "Failed to allocate source_matte frame state\n");
        mlt_frame_close(mask);
        return frame;
    }

    mlt_position position = mlt_filter_get_position(filter, frame);
    mlt_position length = mlt_filter_get_length2(filter, frame);
    double mix = mlt_properties_anim_get_double(properties, "mix", position, length) / 100.0;
    double softness = mlt_properties_anim_get_double(properties, "softness", position, length);
    if (softness < 0.0)
        softness = 0.0;
    else if (softness > 1.0)
        softness = 1.0;

    state->filter = filter;
    mlt_properties_inc_ref(properties);
    state->mask = mask;
    state->mix_val = (float) mix;
    state->softness = (float) softness;
    state->use_luminance = mlt_properties_get_int(properties, "use_luminance") != 0;
    state->use_mix = mlt_properties_get_int(properties, "use_mix") != 0;
    state->invert = mlt_properties_get_int(properties, "invert") != 0;
    state->invert_mask = mlt_properties_get_int(properties, "invert_mask") != 0;
    state->op = parse_operation(mlt_properties_get(properties, "operation"));

    char name[64];
    int n = snprintf(name, sizeof(name), "_placebo_source_matte.%p", (void *) state);
    if (n < 0 || n >= (int) sizeof(name)
        || mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame),
                                   name,
                                   state,
                                   0,
                                   close_frame_state,
                                   NULL)) {
        mlt_log_error(service, "Failed to retain source_matte frame state\n");
        close_frame_state(state);
        return frame;
    }

    mlt_frame_prepend_convert_image(frame, placebo_convert_image);
    mlt_frame_prepend_convert_image(mask, placebo_convert_image);
    if (mlt_frame_push_service(frame, state))
        return frame;
    if (mlt_frame_push_get_image(frame, get_image)) {
        mlt_frame_pop_service(frame);
        return frame;
    }
    return frame;
}

mlt_filter filter_placebo_source_matte_init(mlt_profile profile,
                                            mlt_service_type type,
                                            const char *id,
                                            char *arg)
{
    mlt_filter filter = mlt_filter_new();
    struct source_matte_cache *cache;
    int error;

    (void) profile;
    (void) type;
    (void) id;
    if (!filter)
        return NULL;

    cache = calloc(1, sizeof(*cache));
    if (!cache) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to allocate source_matte cache\n");
        mlt_filter_close(filter);
        return NULL;
    }
    error = pthread_mutex_init(&cache->mutex, NULL);
    if (error) {
        mlt_log_error(MLT_FILTER_SERVICE(filter),
                      "Failed to initialize source_matte mutex: %s\n",
                      strerror(error));
        free(cache);
        mlt_filter_close(filter);
        return NULL;
    }

    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    if (mlt_properties_set_data(properties, "_smatte_cache", cache, 0, close_cache, NULL)) {
        mlt_log_error(MLT_FILTER_SERVICE(filter), "Failed to retain source_matte cache\n");
        close_cache(cache);
        mlt_filter_close(filter);
        return NULL;
    }

    mlt_properties_set(properties, "resource", arg);
    mlt_properties_set_double(properties, "mix", 50.0);
    mlt_properties_set_double(properties, "softness", 0.1);
    mlt_properties_set_int(properties, "use_luminance", 0);
    mlt_properties_set_int(properties, "use_mix", 1);
    mlt_properties_set_int(properties, "invert", 0);
    mlt_properties_set_int(properties, "invert_mask", 0);
    mlt_properties_set(properties, "operation", "overwrite");

    filter->process = process;
    if (placebo_gpu_get())
        placebo_vulkan_publish();
    return filter;
}
