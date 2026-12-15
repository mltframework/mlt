/*
 * rect_geom.c -- rectangle fit and alignment geometry for libplacebo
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

#include "rect_geom.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>

float placebo_rect_alignment_parse(const char *align)
{
    int ret = 0;

    if (align == NULL)
        ;
    else if (isdigit((unsigned char) align[0]))
        ret = atoi(align);
    else if (align[0] == 'c' || align[0] == 'm')
        ret = 1;
    else if (align[0] == 'r' || align[0] == 'b')
        ret = 2;

    return (float) ret;
}

int placebo_rect_compute(int out_w,
                         int out_h,
                         int src_w,
                         int src_h,
                         int src_is_scaled,
                         double src_sar,
                         double dst_sar,
                         int norm_w,
                         int norm_h,
                         mlt_rect rect,
                         int fill,
                         int distort,
                         const char *halign,
                         const char *valign,
                         pl_rect2df *dst_crop,
                         int *content_w,
                         int *content_h)
{
    double scale_x = norm_w > 0 ? (double) out_w / (double) norm_w : 1.0;
    double scale_y = norm_h > 0 ? (double) out_h / (double) norm_h : 1.0;

    rect.x *= scale_x;
    rect.w *= scale_x;
    rect.y *= scale_y;
    rect.h *= scale_y;

    double target_w = rect.w;
    double target_h = rect.h;
    if (!fill) {
        if (src_w > 0) {
            double max_w = src_is_scaled ? (double) src_w : (double) src_w * scale_x;
            if (target_w > max_w)
                target_w = max_w;
        }
        if (src_h > 0) {
            double max_h = src_is_scaled ? (double) src_h : (double) src_h * scale_y;
            if (target_h > max_h)
                target_h = max_h;
        }
    }

    double cw = target_w;
    double ch = target_h;
    if (!distort && src_w > 0 && src_h > 0 && cw > 0.0 && ch > 0.0 && norm_w > 0 && norm_h > 0
        && src_sar > 0.0 && dst_sar > 0.0) {
        double input_ar = src_sar * (double) src_w / (double) src_h;
        double output_ar = dst_sar * cw / ch;
        if (input_ar > 0.0 && output_ar > 0.0) {
            double scaled_w = (input_ar * (double) norm_w) / output_ar;
            double scaled_h = (double) norm_h;
            if (scaled_w > (double) norm_w) {
                scaled_w = (double) norm_w;
                scaled_h = (output_ar * (double) norm_h) / input_ar;
            }
            cw = scaled_w * cw / (double) norm_w;
            ch = scaled_h * ch / (double) norm_h;
        }
    }

    if (cw < 0.0)
        cw = 0.0;
    if (ch < 0.0)
        ch = 0.0;

    double dst_x = rect.x + (rect.w - cw) * (double) placebo_rect_alignment_parse(halign) * 0.5;
    double dst_y = rect.y + (rect.h - ch) * (double) placebo_rect_alignment_parse(valign) * 0.5;

    dst_crop->x0 = (float) dst_x;
    dst_crop->y0 = (float) dst_y;
    dst_crop->x1 = (float) (dst_x + cw);
    dst_crop->y1 = (float) (dst_y + ch);

    if (content_w)
        *content_w = cw > 0.0 ? (int) lrint(cw) : 0;
    if (content_h)
        *content_h = ch > 0.0 ? (int) lrint(ch) : 0;

    return cw > 0.0 && ch > 0.0 && dst_crop->x1 > 0.f && dst_crop->x0 < (float) out_w
           && dst_crop->y1 > 0.f && dst_crop->y0 < (float) out_h;
}

int placebo_rect_is_zero_rotation(double degrees)
{
    double r = fmod(degrees, 360.0);
    if (r < 0.0)
        r += 360.0;
    return r < 1e-4 || r > 360.0 - 1e-4;
}

int placebo_rect_rotated_visible(int out_w,
                                 int out_h,
                                 pl_rect2df dst_crop,
                                 double dst_sar,
                                 double rotate_deg,
                                 const char *halign,
                                 const char *valign)
{
    double w = (double) dst_crop.x1 - (double) dst_crop.x0;
    double h = (double) dst_crop.y1 - (double) dst_crop.y0;
    double hx = 0.5 * w;
    double hy = 0.5 * h;
    if (hx <= 0.0 || hy <= 0.0 || out_w < 1 || out_h < 1)
        return 0;

    double ax = (double) placebo_rect_alignment_parse(halign) * 0.5;
    double ay = (double) placebo_rect_alignment_parse(valign) * 0.5;
    double px = (double) dst_crop.x0 + ax * w;
    double py = (double) dst_crop.y0 + ay * h;
    double off_x = (0.5 - ax) * w;
    double off_y = (0.5 - ay) * h;

    double sar = dst_sar > 0.0 ? dst_sar : 1.0;
    double rad = rotate_deg * (M_PI / 180.0);
    double cos_r = cos(rad);
    double sin_r = sin(rad);
    double rot_cx = px + (off_x * sar * cos_r - off_y * sin_r) / sar;
    double rot_cy = py + (off_x * sar * sin_r + off_y * cos_r);

    double c = fabs(cos_r);
    double s = fabs(sin_r);
    double rot_hx = (c * hx * sar + s * hy) / sar;
    double rot_hy = s * hx * sar + c * hy;

    return rot_cx + rot_hx > 0.0 && rot_cx - rot_hx < (double) out_w && rot_cy + rot_hy > 0.0
           && rot_cy - rot_hy < (double) out_h;
}
