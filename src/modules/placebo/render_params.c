/*
 * render_params.c -- libplacebo render parameters shared by the filters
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

#include "render_params.h"

#include <libplacebo/config.h>
#include <libplacebo/filters.h>
#include <libplacebo/tone_mapping.h>

#include <string.h>

struct pl_render_params placebo_render_params(mlt_frame frame)
{
    struct pl_render_params params = pl_render_default_params;
    const char *rescale = mlt_properties_get(MLT_FRAME_PROPERTIES(frame), "consumer.rescale");

    if (!rescale || !strcmp(rescale, "bilinear") || !strcmp(rescale, "fast_bilinear")) {
        params.upscaler = &pl_filter_bilinear;
        params.downscaler = &pl_filter_bilinear;
    } else if (!strcmp(rescale, "nearest") || !strcmp(rescale, "neighbor")) {
        params.upscaler = &pl_filter_nearest;
        params.downscaler = &pl_filter_nearest;
    }
    return params;
}

void placebo_render_params_skip_background(struct pl_render_params *params)
{
#if PL_API_VER >= 346
    params->background = PL_CLEAR_SKIP;
#else
    params->skip_target_clearing = true;
#endif
}

void placebo_render_params_preserve_alpha(struct pl_render_params *params)
{
    placebo_render_params_skip_background(params);
#if PL_API_VER >= 346
    params->border = PL_CLEAR_SKIP;
#endif
    params->background_transparency = 1.f;
}

const struct pl_tone_map_function *placebo_tone_map_function(const char *name)
{
    if (!name || !*name || !strcmp(name, "auto"))
        return &pl_tone_map_auto;
    if (!strcmp(name, "clip"))
        return &pl_tone_map_clip;
    if (!strcmp(name, "mobius"))
        return &pl_tone_map_mobius;
    if (!strcmp(name, "reinhard"))
        return &pl_tone_map_reinhard;
    if (!strcmp(name, "hable"))
        return &pl_tone_map_hable;
    if (!strcmp(name, "bt.2390") || !strcmp(name, "bt2390"))
        return &pl_tone_map_bt2390;
    if (!strcmp(name, "spline"))
        return &pl_tone_map_spline;
    if (!strcmp(name, "bt.2446a") || !strcmp(name, "bt2446a"))
        return &pl_tone_map_bt2446a;
    if (!strcmp(name, "linear"))
        return &pl_tone_map_linear;
#if PL_API_VER >= 297
    if (!strcmp(name, "linearlight") || !strcmp(name, "linear_light"))
        return &pl_tone_map_linear_light;
#endif
    return &pl_tone_map_auto;
}

const struct pl_tone_map_function *placebo_inverse_tone_map_function(const char *name)
{
    if (!name || !*name || !strcmp(name, "spline") || !strcmp(name, "auto"))
        return &pl_tone_map_spline;
    if (!strcmp(name, "bt.2446a") || !strcmp(name, "bt2446a"))
        return &pl_tone_map_bt2446a;
    if (!strcmp(name, "linear"))
        return &pl_tone_map_linear;
#if PL_API_VER >= 297
    if (!strcmp(name, "linearlight") || !strcmp(name, "linear_light"))
        return &pl_tone_map_linear_light;
#else
    if (!strcmp(name, "linearlight") || !strcmp(name, "linear_light"))
        return &pl_tone_map_linear;
#endif
    return &pl_tone_map_spline;
}

void placebo_apply_color_map(struct pl_render_params *params,
                             struct pl_color_map_params *color_map,
                             const char *tonemapping,
                             int peak_detect)
{
    *color_map = pl_color_map_default_params;
    color_map->tone_mapping_function = placebo_tone_map_function(tonemapping);
    params->color_map_params = color_map;
    params->peak_detect_params = peak_detect ? &pl_peak_detect_default_params : NULL;
}
