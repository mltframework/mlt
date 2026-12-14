/*
 * filter_vignette.c -- vignette filter
 * Copyright (c) 2007 Marco Gittler <g.marco@freenet.de>
 * Copyright (c) 2009-2026 Meltytech, LLC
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

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_log.h>
#include <framework/mlt_profile.h>
#include <framework/mlt_slices.h>

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

typedef struct
{
    uint8_t *image;
    int width;
    int height;
    int cx, cy;
    int inner_dx;
    int outer_dx;
    const double *delta_lut;
    uint8_t outer_y_lut[256];
    uint8_t outer_c_lut[256];
} slice_desc;

static void get_span(int center, int width, int radius, int dy2, int *left, int *right)
{
    int64_t radius2 = (int64_t) radius * radius;
    if (radius == 0 || dy2 >= radius2) {
        *left = *right = CLAMP(center, 0, width);
    } else {
        // Squared distances are integral; keep the cutoff strict.
        int half_width = sqrt((double) (radius2 - 1 - dy2));
        *left = CLAMP(center - half_width, 0, width);
        *right = CLAMP(center + half_width + 1, 0, width);
    }
}

static void apply_outer_span(const slice_desc *d, uint8_t *row, int start, int end)
{
    for (int x = start; x < end; x++) {
        row[x * 2] = d->outer_y_lut[row[x * 2]];
        row[x * 2 + 1] = d->outer_c_lut[row[x * 2 + 1]];
    }
}

static void apply_ring_span(const slice_desc *d, uint8_t *row, int dy2, int start, int end)
{
    uint8_t *p = row + start * 2;
    for (int x = start; x < end; x++, p += 2) {
        int dx = sqrt(dy2 + pow(x - d->cx, 2.0));
        double delta = d->delta_lut[dx - d->inner_dx];
        p[0] = p[0] * delta;
        p[1] = (p[1] - 127.0) * delta + 127.0;
    }
}

static int slice_proc(int id, int index, int jobs, void *data)
{
    (void) id;
    const slice_desc *d = data;
    int slice_line_start;
    int slice_height = mlt_slices_size_slice(jobs, index, d->height, &slice_line_start);
    int w2 = d->cx, h2 = d->cy;
    for (int y = slice_line_start; y < slice_line_start + slice_height; y++) {
        uint8_t *row = d->image + (size_t) y * d->width * 2;
        int dy2 = pow(y - h2, 2.0);
        int left, right;
        get_span(w2, d->width, d->outer_dx, dy2, &left, &right);
        int inner_left, inner_right;
        get_span(w2, d->width, d->inner_dx, dy2, &inner_left, &inner_right);
        inner_left = CLAMP(inner_left, left, right);
        inner_right = CLAMP(inner_right, inner_left, right);
        apply_outer_span(d, row, 0, left);
        apply_ring_span(d, row, dy2, left, inner_left);
        apply_ring_span(d, row, dy2, inner_right, right);
        apply_outer_span(d, row, right, d->width);
    }
    return 0;
}

static int filter_get_image(mlt_frame frame,
                            uint8_t **image,
                            mlt_image_format *format,
                            int *width,
                            int *height,
                            int writable)
{
    mlt_filter filter = mlt_frame_pop_service(frame);
    *format = mlt_image_yuv422;
    int error = mlt_frame_get_image(frame, image, format, width, height, 1);

    if (error == 0 && *image) {
        mlt_properties filter_props = MLT_FILTER_PROPERTIES(filter);
        mlt_position pos = mlt_filter_get_position(filter, frame);
        mlt_position len = mlt_filter_get_length2(filter, frame);
        mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE(filter));
        double scale = mlt_profile_scale_width(profile, *width);
        double smooth = mlt_properties_anim_get_double(filter_props, "smooth", pos, len) * 100.0
                        * scale;
        double radius = mlt_properties_anim_get_double(filter_props, "radius", pos, len) * *width;
        double opacity = mlt_properties_anim_get_double(filter_props, "opacity", pos, len);
        int mode = mlt_properties_get_int(filter_props, "mode");
        slice_desc desc
            = {.image = *image,
               .width = *width,
               .height = *height,
               .cx = mlt_properties_anim_get_double(filter_props, "x", pos, len) * *width,
               .cy = mlt_properties_anim_get_double(filter_props, "y", pos, len) * *height};
        double max_x = MAX(fabs(desc.cx), fabs(*width - 1.0 - desc.cx));
        double max_y = MAX(fabs(desc.cy), fabs(*height - 1.0 - desc.cy));
        double max_distance = ceil(hypot(max_x, max_y)) + 1.0;
        // Preserve integer-distance cutoffs while limiting the table to this image.
        desc.inner_dx = CLAMP(ceil(radius - smooth), 0, max_distance);
        desc.outer_dx = CLAMP(ceil(radius + smooth), desc.inner_dx, max_distance);
        int lut_length = desc.outer_dx - desc.inner_dx;
        double *delta_lut = lut_length ? mlt_pool_alloc(lut_length * sizeof(double)) : NULL;
        if (lut_length && !delta_lut) {
            mlt_log_error(MLT_FILTER_SERVICE(filter), "Unable to allocate vignette gain table\n");
            return 1;
        }
        for (int i = 0; i < lut_length; i++) {
            int dx = desc.inner_dx + i;
            double delta = (radius + smooth - dx) / (2.0 * smooth);
            if (mode == 1)
                delta = pow(cos((1.0 - delta) * M_PI / 2.0), 3.0);
            delta_lut[i] = MAX(opacity, delta);
        }
        desc.delta_lut = delta_lut;
        double outer_delta = MAX(opacity, 0.0);
        for (int i = 0; i < 256; i++) {
            desc.outer_y_lut[i] = i * outer_delta;
            desc.outer_c_lut[i] = (i - 127.0) * outer_delta + 127.0;
        }
        mlt_slices_run_normal(0, slice_proc, &desc);
        mlt_pool_release(delta_lut);
    }

    return error;
}

static mlt_frame filter_process(mlt_filter filter, mlt_frame frame)
{
    mlt_frame_push_service(frame, filter);
    mlt_frame_push_get_image(frame, filter_get_image);
    return frame;
}

mlt_filter filter_vignette_init(mlt_profile profile,
                                mlt_service_type type,
                                const char *id,
                                char *arg)
{
    mlt_filter filter = mlt_filter_new();

    if (filter != NULL) {
        filter->process = filter_process;
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "smooth", 0.8);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "radius", 0.5);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "x", 0.5);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "y", 0.5);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "opacity", 0.0);
        mlt_properties_set_double(MLT_FILTER_PROPERTIES(filter), "mode", 0);
    }
    return filter;
}
