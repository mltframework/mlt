/*
 * filter_chroma.c -- Maps a chroma key to the alpha channel
 * Copyright (C) 2008-2026 Meltytech, LLC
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

typedef struct
{
    uint8_t *image;
    int total_pairs;
    int u_lo;
    int u_hi;
    int v_lo;
    int v_hi;
    int u2_lo;
    int u2_hi;
    int v2_lo;
    int v2_hi;
    uint8_t boundary_u[64];
    uint8_t boundary_v[64];
} chroma_hold_desc;

static int sliced_proc(int id, int index, int jobs, void *data)
{
    (void) id;
    chroma_hold_desc *d = (chroma_hold_desc *) data;
    int start_pair, pairs = mlt_slices_size_slice(jobs, index, d->total_pairs, &start_pair);
    if (pairs <= 0)
        return 0;

    uint8_t *p = d->image + (size_t) start_pair * 4;
    const int u_lo = d->u_lo;
    const int u_hi = d->u_hi;
    const int v_lo = d->v_lo;
    const int v_hi = d->v_hi;
    const int u2_lo = d->u2_lo;
    const int u2_hi = d->u2_hi;
    const int v2_lo = d->v2_lo;
    const int v2_hi = d->v2_hi;

    int main_pairs = (index + 1 < jobs) ? (pairs - 1) : pairs;
    if (u_hi >= u_lo) {
        const unsigned u_span = (unsigned) (u_hi - u_lo);
        const unsigned v_span = (unsigned) (v_hi - v_lo);
        const unsigned u2_span = (unsigned) (u2_hi - u2_lo);
        const unsigned v2_span = (unsigned) (v2_hi - v2_lo);
        for (int i = 0; i < main_pairs; i++) {
            int pu = p[1];
            int pv = p[3];
            int keep0 = ((unsigned) (pu - u_lo) <= u_span) & ((unsigned) (pv - v_lo) <= v_span);
            pu = keep0 ? pu : 128;
            p[1] = (uint8_t) pu;
            pv = keep0 ? pv : 128;
            p[3] = (uint8_t) pv;
            if (start_pair + i + 1 >= d->total_pairs)
                continue;
            int keep1 = ((unsigned) (pu + p[5] - u2_lo) <= u2_span)
                        & ((unsigned) (pv + p[7] - v2_lo) <= v2_span);
            p[3] = (uint8_t) (keep1 ? pv : 128);
            p += 4;
        }
    } else {
        for (int i = 0; i < main_pairs; i++) {
            p[1] = 128;
            p[3] = 128;
            p += 4;
        }
    }

    if (index + 1 < jobs) {
        int pu = p[1];
        int pv = p[3];
        if (pu < u_lo || pu > u_hi || pv < v_lo || pv > v_hi) {
            pu = 128;
            pv = 128;
            p[1] = 128;
            p[3] = 128;
        }
        int su = pu + d->boundary_u[index + 1];
        int sv = pv + d->boundary_v[index + 1];
        if (su < u2_lo || su > u2_hi || sv < v2_lo || sv > v2_hi) {
            p[3] = 128;
        }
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
    uint8_t r = key_val.r;
    uint8_t g = key_val.g;
    uint8_t b = key_val.b;
    uint8_t u, v;

    RGB2UV_601_SCALED(r, g, b, u, v);

    *format = mlt_image_yuv422;
    if (mlt_frame_get_image(frame, image, format, width, height, writable) == 0) {
        if (*width <= 0 || *height <= 0)
            return 0;
        int total_pairs = (*width * *height) / 2;
        if (total_pairs <= 0)
            return 0;
        int jobs = mlt_slices_count_normal();
        if (jobs > 64)
            jobs = 64;
        if (jobs > total_pairs)
            jobs = total_pairs;
        while (jobs > 1) {
            int last_start = 0;
            if (mlt_slices_size_slice(jobs, jobs - 1, total_pairs, &last_start) > 0)
                break;
            jobs--;
        }
        chroma_hold_desc desc;
        desc.image = *image;
        desc.total_pairs = total_pairs;
        desc.u_lo = (int) u - variance;
        desc.u_hi = (int) u + variance;
        desc.v_lo = (int) v - variance;
        desc.v_hi = (int) v + variance;
        desc.u2_lo = desc.u_lo * 2;
        desc.u2_hi = desc.u_hi * 2 + 1;
        desc.v2_lo = desc.v_lo * 2;
        desc.v2_hi = desc.v_hi * 2 + 1;

        for (int idx = 1; idx < jobs; idx++) {
            int start_pair;
            mlt_slices_size_slice(jobs, idx, total_pairs, &start_pair);
            uint8_t *pair = *image + (size_t) start_pair * 4;
            desc.boundary_u[idx] = pair[1];
            desc.boundary_v[idx] = pair[3];
        }
        mlt_slices_run_normal(jobs, sliced_proc, &desc);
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

mlt_filter filter_chroma_hold_init(mlt_profile profile,
                                   mlt_service_type type,
                                   const char *id,
                                   char *arg)
{
    mlt_filter this = mlt_filter_new();
    if (this != NULL) {
        mlt_properties_set(MLT_FILTER_PROPERTIES(this), "key", arg == NULL ? "#c00000" : arg);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(this), "variance", 0.15);
        this->process = filter_process;
    }
    return this;
}
