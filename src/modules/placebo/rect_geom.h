/*
 * rect_geom.h -- rectangle fit and alignment geometry for libplacebo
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

#ifndef RECT_GEOM_H
#define RECT_GEOM_H

#include <framework/mlt_types.h>

#include <libplacebo/common.h>

/* Parse an MLT alignment string ("left"/"center"/"right", "top"/"middle"/"bottom",
   or "0"/"1"/"2") into a 0.0 / 1.0 / 2.0 factor, matching filter_movit_resize.cpp. */
float placebo_rect_alignment_parse(const char *align);

/* Compute the destination pl_rect2df inside an out_w x out_h output texture for
   a profile-pixel mlt_rect, matching movit.rect / movit.resize semantics.
   When src_is_scaled is non-zero, src_w/src_h are already in out_w x out_h
   preview coordinates (e.g., a composited track frame) rather than unscaled
   native/profile pixels, so fill=0 does not scale them a second time.
   Returns non-zero when the resulting rectangle has positive size and intersects
   the [0, out_w] x [0, out_h] output bounds. */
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
                         int *content_h);

/* Non-zero when degrees is an integer multiple of 360 within epsilon. */
int placebo_rect_is_zero_rotation(double degrees);

/* Non-zero when dst_crop rotated by rotate_deg (clockwise, degrees) around its
   alignment pivot (halign/valign) intersects the [0, out_w] x [0, out_h] output bounds. */
int placebo_rect_rotated_visible(int out_w,
                                 int out_h,
                                 pl_rect2df dst_crop,
                                 double dst_sar,
                                 double rotate_deg,
                                 const char *halign,
                                 const char *valign);

#endif /* RECT_GEOM_H */
