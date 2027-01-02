/*
 * filter_mask_apply.c -- composite atop a cloned frame made by mask_start
 * Copyright (C) 2018-2027 Meltytech, LLC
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

#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_transition.h>

#include <stdio.h>
#include <string.h>

static int dummy_get_image(mlt_frame frame,
                           uint8_t **image,
                           mlt_image_format *format,
                           int *width,
                           int *height,
                           int writable)
{
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    *image = mlt_properties_get_data(properties, "image", NULL);
    *format = mlt_properties_get_int(properties, "format");
    *width = mlt_properties_get_int(properties, "width");
    *height = mlt_properties_get_int(properties, "height");
    return 0;
}

static int get_image(mlt_frame frame,
                     uint8_t **image,
                     mlt_image_format *format,
                     int *width,
                     int *height,
                     int writable)
{
    mlt_transition transition = mlt_frame_pop_service(frame);
    mlt_image_format configured = mlt_frame_pop_service_int(frame);
    mlt_image_format requested = *format;
    int gpu_transition = mlt_image_format_is_gpu(configured);
    mlt_image_format pull_format;
    mlt_image_format out_format;

    if (gpu_transition) {
        pull_format = mlt_image_format_is_gpu(requested) ? requested : configured;
        out_format = (requested != mlt_image_none) ? requested : configured;
    } else if (requested == mlt_image_rgba64) {
        pull_format = mlt_image_rgba64;
        out_format = mlt_image_rgba64;
    } else {
        pull_format = configured;
        out_format = configured;
    }

    *format = pull_format;
    int error = mlt_frame_get_image(frame, image, format, width, height, writable);
    if (!error) {
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        mlt_frame clone = mlt_properties_get_data(properties, "mask frame", NULL);
        if (clone) {
            mlt_frame_push_get_image(frame, dummy_get_image);
            mlt_service_lock(MLT_TRANSITION_SERVICE(transition));
            mlt_transition_process(transition, clone, frame);
            mlt_service_unlock(MLT_TRANSITION_SERVICE(transition));
            error = mlt_frame_get_image(clone, image, &out_format, width, height, writable);
            if (!error) {
                mlt_properties clone_props = MLT_FRAME_PROPERTIES(clone);
                int size = mlt_image_format_is_gpu(out_format)
                               ? 0
                               : mlt_image_format_size(out_format, *width, *height, NULL);
                // qtblend and frei0r.cairoblend return this frame's buffer when
                // the image is fully opaque. Setting that same pointer with a
                // NULL destructor would clear the existing pool release, so
                // leave it. A different buffer belongs to the clone, which
                // keeps it.
                if (*image != mlt_properties_get_data(properties, "image", NULL))
                    mlt_frame_set_image(frame, *image, size, NULL);
                mlt_properties_set_int(properties, "format", out_format);
                mlt_properties_set_int(properties, "width", *width);
                mlt_properties_set_int(properties, "height", *height);
                mlt_properties_set(properties,
                                   "mlt_image_private",
                                   out_format == mlt_image_private
                                       ? mlt_properties_get(clone_props, "mlt_image_private")
                                       : NULL);
                mlt_properties_pass_list(
                    properties,
                    clone_props,
                    "colorspace,full_range,force_full_luma,color_trc,color_primaries");
                if (mlt_properties_get_int(clone_props, "get_image_error"))
                    mlt_properties_set_int(properties, "get_image_error", 1);
                if (mlt_image_format_is_gpu(out_format) || out_format == mlt_image_rgba
                    || out_format == mlt_image_rgba64) {
                    mlt_properties_clear(properties, "alpha");
                } else {
                    int alpha_size = 0;
                    uint8_t *alpha = mlt_frame_get_alpha_size(clone, &alpha_size);
                    if (alpha != mlt_properties_get_data(properties, "alpha", NULL))
                        mlt_frame_set_alpha(frame, alpha, alpha_size, NULL);
                }
                mlt_frame_merge_convert_image(frame, clone);
                // Those transitions skip drawing, so the clone still holds a
                // second full image while this frame is live. Release it now
                // unless it is the returned buffer.
                {
                    uint8_t *clone_image = mlt_properties_get_data(clone_props, "image", NULL);
                    uint8_t *frame_image = mlt_properties_get_data(properties, "image", NULL);
                    if (clone_image && clone_image != *image && clone_image != frame_image)
                        mlt_frame_set_image(clone, NULL, 0, NULL);
                }
                char key[64];
                int n = snprintf(key, sizeof(key), "_mask_applied_%p", (void *) clone);
                if (n > 0 && n < (int) sizeof(key))
                    mlt_properties_rename(properties, "mask frame", key);
                *format = out_format;
            }
        }
    }
    return error;
}

static mlt_frame process(mlt_filter filter, mlt_frame frame)
{
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    mlt_transition transition = mlt_properties_get_data(properties, "instance", NULL);
    char *name = mlt_properties_get(MLT_FILTER_PROPERTIES(filter), "transition");

    if (!name || !strcmp("", name))
        return frame;

    // Create the transition if needed.
    if (!transition || !mlt_properties_get(MLT_FILTER_PROPERTIES(transition), "mlt_service")
        || strcmp(name, mlt_properties_get(MLT_FILTER_PROPERTIES(transition), "mlt_service"))) {
        mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE(filter));

        transition = mlt_factory_transition(profile, name, NULL);
        mlt_properties_set_data(MLT_FILTER_PROPERTIES(filter),
                                "instance",
                                transition,
                                0,
                                (mlt_destructor) mlt_transition_close,
                                NULL);
    }

    if (transition) {
        mlt_properties transition_props = MLT_TRANSITION_PROPERTIES(transition);
        int type = mlt_properties_get_int(transition_props, "_transition_type");
        int hide = mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "hide");

        mlt_properties_set_int(transition_props, "_ignore_frame_mode", 1);
        mlt_properties_pass_list(transition_props, properties, "in out");
        mlt_properties_pass(transition_props, properties, "transition.");

        // Only if video transition on visible track.
        if ((type & 1)
            && (!mlt_frame_is_test_card(frame)
                || mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "fx_cut"))
            && !(hide & 1)) {
            mlt_image_format configured = mlt_image_format_id(
                mlt_properties_get(properties, "mlt_image_format"));
            if (mlt_properties_get_int(transition_props, "_transition_gpu")
                && !mlt_image_format_is_gpu(configured)) {
                configured = mlt_image_private;
            } else if (configured == mlt_image_invalid) {
                configured = mlt_image_rgba;
            }
            mlt_frame_push_service_int(frame, configured);
            mlt_frame_push_service(frame, transition);
            mlt_frame_push_get_image(frame, get_image);
        }
        if (type == 0)
            mlt_properties_debug(transition_props, "unknown transition type", stderr);
    } else {
        mlt_properties_debug(properties, "mask_failed to create transition", stderr);
    }

    return frame;
}

mlt_filter filter_mask_apply_init(mlt_profile profile,
                                  mlt_service_type type,
                                  const char *id,
                                  char *arg)
{
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        mlt_properties transitions = mlt_repository_transitions(mlt_factory_repository());
        int qtblend_exists = mlt_properties_exists(transitions, "qtblend");
        mlt_properties_set(MLT_FILTER_PROPERTIES(filter),
                           "transition",
                           arg              ? arg
                           : qtblend_exists ? "qtblend"
                                            : "frei0r.cairoblend");
        mlt_properties_set(MLT_FILTER_PROPERTIES(filter), "mlt_image_format", "rgba");
        filter->process = process;
    }
    return filter;
}
