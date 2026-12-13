/*
 * filter_chroma.c -- Maps a chroma key to the alpha channel
 * Copyright (C) 2007-2026 Meltytech, LLC
 * Author: Charles Yates <charles.yates@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */

#include <framework/mlt_factory.h>
#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_producer.h>
#include <framework/mlt_slices.h>

#include <stdlib.h>

static inline int in_range(int v, int min, int max)
{
    return (v >= min) & (v <= max);
}

static inline int chroma_matches(int u, int v, int u_min, int u_max, int v_min, int v_max)
{
    return in_range(u, u_min, u_max) & in_range(v, v_min, v_max);
}

static inline void rgb16_to_uv(uint16_t r, uint16_t g, uint16_t b, int *u, int *v)
{
    *u = ((-152 * (int) r - 300 * (int) g + 450 * (int) b) >> 10) + 128 * 257;
    *v = ((450 * (int) r - 377 * (int) g - 73 * (int) b) >> 10) + 128 * 257;
}

static inline uint8_t alpha_value(
    uint8_t a, const uint8_t *p, int u_min, int u_max, int v_min, int v_max, int odd)
{
    if (odd == 0)
        return chroma_matches(p[1], p[3], u_min, u_max, v_min, v_max) ? 0 : a;
    else
        return chroma_matches((p[1] + p[5]) >> 1, (p[3] + p[7]) >> 1, u_min, u_max, v_min, v_max)
                   ? 0
                   : a;
}

typedef struct
{
    uint8_t *image;
    uint8_t *alpha;
    int size;
    int u_min;
    int u_max;
    int v_min;
    int v_max;
    int u_min16;
    int u_max16;
    int v_min16;
    int v_max16;
    int fresh_alpha;
} chroma_slice_desc;

static int sliced_proc(int id, int index, int jobs, void *data)
{
    (void) id;
    chroma_slice_desc *desc = (chroma_slice_desc *) data;
    int slice_start;
    int slice_size = mlt_slices_size_slice(jobs, index, desc->size, &slice_start);
    const uint8_t *p = desc->image + slice_start * 4;
    uint8_t *alpha = desc->alpha + slice_start * 2;

    if (desc->fresh_alpha) {
        while (slice_size--) {
            *alpha++ = alpha_value(255, p, desc->u_min, desc->u_max, desc->v_min, desc->v_max, 0);
            *alpha++ = alpha_value(255, p, desc->u_min, desc->u_max, desc->v_min, desc->v_max, 1);
            p += 4;
        }
    } else {
        while (slice_size--) {
            *alpha = alpha_value(*alpha, p, desc->u_min, desc->u_max, desc->v_min, desc->v_max, 0);
            alpha++;
            *alpha = alpha_value(*alpha, p, desc->u_min, desc->u_max, desc->v_min, desc->v_max, 1);
            alpha++;
            p += 4;
        }
    }

    return 0;
}

static int sliced_rgba_proc(int id, int index, int jobs, void *data)
{
    (void) id;
    chroma_slice_desc *desc = (chroma_slice_desc *) data;
    int slice_start;
    int slice_size = mlt_slices_size_slice(jobs, index, desc->size, &slice_start);
    uint8_t *sample = desc->image + slice_start * 4;

    for (int i = 0; i < slice_size; i++) {
        uint8_t u, v;
        RGB2UV_601_SCALED(sample[0], sample[1], sample[2], u, v);
        if (chroma_matches(u, v, desc->u_min, desc->u_max, desc->v_min, desc->v_max))
            sample[3] = 0;
        sample += 4;
    }

    return 0;
}

static int sliced_rgba64_proc(int id, int index, int jobs, void *data)
{
    (void) id;
    chroma_slice_desc *desc = (chroma_slice_desc *) data;
    int slice_start;
    int slice_size = mlt_slices_size_slice(jobs, index, desc->size, &slice_start);
    uint16_t *sample = (uint16_t *) desc->image + slice_start * 4;

    for (int i = 0; i < slice_size; i++) {
        int u, v;
        rgb16_to_uv(sample[0], sample[1], sample[2], &u, &v);
        if (chroma_matches(u, v, desc->u_min16, desc->u_max16, desc->v_min16, desc->v_max16))
            sample[3] = 0;
        sample += 4;
    }

    return 0;
}

/** Get the images and map the chroma to the alpha of the frame.
*/

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter this = mlt_frame_pop_service(frame);
    mlt_position position = mlt_filter_get_position(this, frame);
    mlt_position length = mlt_filter_get_length2(this, frame);
    int variance = 200
                   * mlt_properties_anim_get_double(MLT_FILTER_PROPERTIES(this),
                                                    "variance",
                                                    position,
                                                    length);
    mlt_color key_val
        = mlt_properties_anim_get_color(MLT_FILTER_PROPERTIES(this), "key", position, length);
    key_val = mlt_color_convert_trc(key_val,
                                    mlt_properties_get(MLT_FRAME_PROPERTIES(frame), "color_trc"));
    uint8_t u, v;

    RGB2UV_601_SCALED(key_val.r, key_val.g, key_val.b, u, v);

    if (*format == mlt_image_rgba || *format == mlt_image_rgba64) {
        writable = 1;
    } else {
        *format = mlt_image_yuv422;
    }
    if (mlt_frame_get_image(frame, image, format, width, height, writable) == 0) {
        chroma_slice_desc desc = {
            .image = *image,
            .u_min = (int) u - variance,
            .u_max = (int) u + variance,
            .v_min = (int) v - variance,
            .v_max = (int) v + variance,
        };
        if (*format == mlt_image_rgba) {
            desc.size = *width * *height;
            mlt_slices_run_normal(0, sliced_rgba_proc, &desc);
        } else if (*format == mlt_image_rgba64) {
            int r = key_val.r * 257;
            int g = key_val.g * 257;
            int b = key_val.b * 257;
            int u16, v16;
            rgb16_to_uv((uint16_t) r, (uint16_t) g, (uint16_t) b, &u16, &v16);
            int variance16 = variance * 257;
            desc.size = *width * *height;
            desc.u_min16 = u16 - variance16;
            desc.u_max16 = u16 + variance16;
            desc.v_min16 = v16 - variance16;
            desc.v_max16 = v16 + variance16;
            mlt_slices_run_normal(0, sliced_rgba64_proc, &desc);
        } else {
            uint8_t *alpha = mlt_frame_get_alpha(frame);
            int fresh_alpha = 0;
            if (!alpha) {
                int alphasize = *width * *height;
                alpha = mlt_pool_alloc(alphasize);
                mlt_frame_set_alpha(frame, alpha, alphasize, mlt_pool_release);
                fresh_alpha = 1;
                if (alphasize & 1)
                    alpha[alphasize - 1] = 255;
            }
            desc.alpha = alpha;
            desc.size = *width * *height / 2;
            desc.fresh_alpha = fresh_alpha;
            mlt_slices_run_normal(0, sliced_proc, &desc);
        }
    }

    return 0;
}

/** Filter processing.
*/

static mlt_frame filter_process(mlt_filter this, mlt_frame frame)
{
    mlt_frame_push_service(frame, this);
    mlt_frame_push_service(frame, filter_get_image);
    return frame;
}

/** Constructor for the filter.
*/

mlt_filter filter_chroma_init(mlt_profile profile, mlt_service_type type, const char *id, char *arg)
{
    mlt_filter this = mlt_filter_new();
    if (this != NULL) {
        mlt_properties_set(MLT_FILTER_PROPERTIES(this), "key", arg == NULL ? "#0000ff" : arg);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(this), "variance", 0.15);
        this->process = filter_process;
    }
    return this;
}
