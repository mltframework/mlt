/*
 * rotoscoping.c -- keyframable vector based rotoscoping
 * Copyright (C) 2011 Till Theato <root@ttill.de>
 * Copyright (C) 2021-2026 Meltytech, LLC
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software Foundation,
 * Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
 */

#include <framework/mlt_filter.h>
#include <framework/mlt_frame.h>
#include <framework/mlt_profile.h>
#include <framework/mlt_slices.h>
#include <stdint.h>

#include "cJSON.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SQR(x) (x) * (x)

/** x, y tuple with double precision */
typedef struct PointF
{
    double x;
    double y;
} PointF;

typedef struct BPointF
{
    struct PointF h1;
    struct PointF p;
    struct PointF h2;
} BPointF;

enum MODES { MODE_RGB, MODE_ALPHA, MODE_LUMA };
const char *MODESTR[3] = {"rgb", "alpha", "luma"};

enum ALPHAOPERATIONS { ALPHA_CLEAR, ALPHA_MAX, ALPHA_MIN, ALPHA_ADD, ALPHA_SUB };
const char *ALPHAOPERATIONSTR[5] = {"clear", "max", "min", "add", "sub"};

/** Returns the index of \param string in \param stringList.
 * Useful for assigning string parameters to enums. */
static int stringValue(const char *string, const char **stringList, int max)
{
    int i;
    for (i = 0; i < max; i++)
        if (strcmp(stringList[i], string) == 0)
            return i;
    return 0;
}

/** Sets "spline_is_dirty" to 1 if property "spline" was changed.
 * We then know when to parse the json stored in "spline" */
static void rotoPropertyChanged(mlt_service owner, mlt_filter this, mlt_event_data event_data)
{
    const char *name = mlt_event_data_to_string(event_data);
    if (name && !strcmp(name, "spline"))
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(this), "_spline_is_dirty", 1);
}

/** Linear interp */
static inline void lerp(const PointF *a, const PointF *b, PointF *result, double t)
{
    result->x = a->x + (b->x - a->x) * t;
    result->y = a->y + (b->y - a->y) * t;
}

/** Linear interp. with t = 0.5
 * Speed gain? */
static inline void lerpHalf(const PointF *a, const PointF *b, PointF *result)
{
    result->x = (a->x + b->x) * .5;
    result->y = (a->y + b->y) * .5;
}

/** Turns a json array with two children into a point (x, y tuple). */
static void jsonGetPoint(cJSON *json, PointF *point)
{
    if (cJSON_GetArraySize(json) == 2) {
        point->x = json->child->valuedouble;
        point->y = json->child->next->valuedouble;
    }
}

/**
 * Turns the array of json elements into an array of Bézier points.
 * \param array cJSON array. values have to be Bézier points: handle 1, point , handl2
 *              ( [ [ [h1x, h1y], [px, py], [h2x, h2y] ], ... ] )
 * \param points pointer to array of points. Will be allocated and filled with the points in \param array
 * \return number of points
 */
static int json2BCurves(cJSON *array, BPointF **points)
{
    int count = cJSON_GetArraySize(array);
    cJSON *child = array->child;
    *points = mlt_pool_alloc(count * sizeof(BPointF));

    int i = 0;
    do {
        if (child && cJSON_GetArraySize(child) == 3) {
            jsonGetPoint(child->child, &(*points)[i].h1);
            jsonGetPoint(child->child->next, &(*points)[i].p);
            jsonGetPoint(child->child->next->next, &(*points)[i].h2);
            i++;
        }
    } while (child && (child = child->next));

    if (i < count)
        *points = mlt_pool_realloc(*points, i * sizeof(BPointF));

    return i;
}

#define ROTO_BLUR_INV_SHIFT 40
#define ROTO_BLUR_V_TILE_W 256

typedef struct
{
    const uint8_t *src;
    uint8_t *dst;
    int width;
    int height;
    int radius;
} roto_blur_desc;

static int blur_h_slice(int id, int index, int jobs, void *data)
{
    (void) id;
    roto_blur_desc *d = (roto_blur_desc *) data;
    int y_start, slice_h = mlt_slices_size_slice(jobs, index, d->height, &y_start);
    const int y_end = y_start + slice_h;
    const int width = d->width;
    const int radius = d->radius;
    const int amountInit = radius * 2 + 1;
    const int size = MIN(radius + 1, width);
    const int mid_start = radius + 1;
    const int mid_end = width - radius;
    const uint64_t inv_init = ((1ULL << ROTO_BLUR_INV_SHIFT) + (uint64_t) amountInit - 1)
                              / (uint64_t) amountInit;

    if (mid_start < mid_end) {
        for (int y = y_start; y < y_end; ++y) {
            const uint8_t *s = d->src + (size_t) y * width;
            uint8_t *o = d->dst + (size_t) y * width;
            int total = 0;
            for (int kx = 0; kx < size; ++kx)
                total += s[kx];
            o[0] = (uint8_t) (total / (radius + 1));
            for (int x = 1; x < mid_start; ++x) {
                total += s[x + radius];
                o[x] = (uint8_t) (total / (amountInit - (radius - x)));
            }
            for (int x = mid_start; x < mid_end; ++x) {
                total += s[x + radius] - s[x - radius - 1];
                o[x] = (uint8_t) (((uint64_t) total * inv_init) >> ROTO_BLUR_INV_SHIFT);
            }
            for (int x = mid_end; x < width; ++x) {
                total -= s[x - radius - 1];
                o[x] = (uint8_t) (total / (amountInit - (radius - width + x)));
            }
        }
    } else {
        for (int y = y_start; y < y_end; ++y) {
            const uint8_t *s = d->src + (size_t) y * width;
            uint8_t *o = d->dst + (size_t) y * width;
            int total = 0;
            for (int kx = 0; kx < size; ++kx)
                total += s[kx];
            o[0] = (uint8_t) (total / (radius + 1));
            for (int x = 1; x < width; ++x) {
                int amount = amountInit;
                if (x - radius - 1 >= 0)
                    total -= s[x - radius - 1];
                else
                    amount -= radius - x;
                if (x + radius < width)
                    total += s[x + radius];
                else
                    amount -= radius - width + x;
                o[x] = (uint8_t) (total / amount);
            }
        }
    }
    return 0;
}

static int blur_v_slice(int id, int index, int jobs, void *data)
{
    (void) id;
    roto_blur_desc *d = (roto_blur_desc *) data;
    int x_start, slice_w = mlt_slices_size_slice(jobs, index, d->width, &x_start);
    const int x_end = x_start + slice_w;
    const int width = d->width;
    const int height = d->height;
    const int radius = d->radius;
    const int amountInit = radius * 2 + 1;
    const int size = MIN(radius + 1, height);
    const int mid_start = radius + 1;
    const int mid_end = height - radius;
    const uint64_t inv_init = ((1ULL << ROTO_BLUR_INV_SHIFT) + (uint64_t) amountInit - 1)
                              / (uint64_t) amountInit;
    int32_t acc[ROTO_BLUR_V_TILE_W];

    if (mid_start < mid_end) {
        for (int tx = x_start; tx < x_end; tx += ROTO_BLUR_V_TILE_W) {
            const int tw = (tx + ROTO_BLUR_V_TILE_W <= x_end) ? ROTO_BLUR_V_TILE_W : (x_end - tx);
            const uint8_t *s_base = d->src + tx;
            uint8_t *o_base = d->dst + tx;

            for (int k = 0; k < tw; ++k)
                acc[k] = 0;
            for (int ky = 0; ky < size; ++ky) {
                const uint8_t *row = s_base + (size_t) ky * width;
                for (int k = 0; k < tw; ++k)
                    acc[k] += row[k];
            }
            const int div0 = radius + 1;
            const uint64_t inv0 = ((1ULL << ROTO_BLUR_INV_SHIFT) + (uint64_t) div0 - 1)
                                  / (uint64_t) div0;
            for (int k = 0; k < tw; ++k)
                o_base[k] = (uint8_t) (((uint64_t) acc[k] * inv0) >> ROTO_BLUR_INV_SHIFT);

            for (int y = 1; y < mid_start; ++y) {
                const uint8_t *row_add = s_base + (size_t) (y + radius) * width;
                uint8_t *o = o_base + (size_t) y * width;
                const int amt = amountInit - (radius - y);
                const uint64_t inv = ((1ULL << ROTO_BLUR_INV_SHIFT) + (uint64_t) amt - 1)
                                     / (uint64_t) amt;
                for (int k = 0; k < tw; ++k) {
                    int v = acc[k] + row_add[k];
                    acc[k] = v;
                    o[k] = (uint8_t) (((uint64_t) v * inv) >> ROTO_BLUR_INV_SHIFT);
                }
            }
            for (int y = mid_start; y < mid_end; ++y) {
                const uint8_t *row_add = s_base + (size_t) (y + radius) * width;
                const uint8_t *row_sub = s_base + (size_t) (y - radius - 1) * width;
                uint8_t *o = o_base + (size_t) y * width;
                for (int k = 0; k < tw; ++k) {
                    int v = acc[k] + row_add[k] - row_sub[k];
                    acc[k] = v;
                    o[k] = (uint8_t) (((uint64_t) v * inv_init) >> ROTO_BLUR_INV_SHIFT);
                }
            }
            for (int y = mid_end; y < height; ++y) {
                const uint8_t *row_sub = s_base + (size_t) (y - radius - 1) * width;
                uint8_t *o = o_base + (size_t) y * width;
                const int amt = amountInit - (radius - height + y);
                const uint64_t inv = ((1ULL << ROTO_BLUR_INV_SHIFT) + (uint64_t) amt - 1)
                                     / (uint64_t) amt;
                for (int k = 0; k < tw; ++k) {
                    int v = acc[k] - row_sub[k];
                    acc[k] = v;
                    o[k] = (uint8_t) (((uint64_t) v * inv) >> ROTO_BLUR_INV_SHIFT);
                }
            }
        }
    } else {
        for (int x = x_start; x < x_end; ++x) {
            int total = 0;
            for (int ky = 0; ky < size; ++ky)
                total += d->src[x + ky * width];
            d->dst[x] = (uint8_t) (total / (radius + 1));
            for (int y = 1; y < height; ++y) {
                int amount = amountInit;
                if (y - radius - 1 >= 0)
                    total -= d->src[(y - radius - 1) * width + x];
                else
                    amount -= radius - y;
                if (y + radius < height)
                    total += d->src[(y + radius) * width + x];
                else
                    amount -= radius - height + y;
                d->dst[y * width + x] = (uint8_t) (total / amount);
            }
        }
    }
    return 0;
}

/**
 * Blurs the \param map using a simple "average" blur.
 * \param map Will be blurred; 1bpp
 * \param width x dimension of channel stored in \param map
 * \param height y dimension of channel stored in \param map
 * \param radius blur radius
 * \param passes blur passes
 */
static void blur(uint8_t *map, int width, int height, int radius, int passes)
{
    uint8_t *tmp = mlt_pool_alloc(width * height);
    roto_blur_desc desc = {0, 0, width, height, radius};

    for (int i = 0; i < passes; ++i) {
        desc.src = map;
        desc.dst = tmp;
        mlt_slices_run_normal(0, blur_h_slice, &desc);
        desc.src = tmp;
        desc.dst = map;
        mlt_slices_run_normal(0, blur_v_slice, &desc);
    }

    mlt_pool_release(tmp);
}

/**
 * Determines which points are located in the polygon and sets their value in \param map to \param value
 * \param vertices points defining the polygon
 * \param count number of vertices
 * \param with x range
 * \param height y range
 * \param value value identifying points in the polygon
 * \param map array of integers of the dimension width * height.
 *            The map entries belonging to the points in the polygon will be set to \param set * 255 the others to !set * 255.
 */
static int cmp_int(const void *a, const void *b)
{
    int ia = *(const int *) a;
    int ib = *(const int *) b;
    return (ia > ib) - (ia < ib);
}

static void fillMap(PointF *vertices, int count, int width, int height, int invert, uint8_t *map)
{
    int nodes, nodeX[1024], pixelY, i, j, value;

    value = !invert * 255;
    memset(map, invert * 255, width * height);

    if (count <= 0)
        return;

    double minYf = vertices[0].y, maxYf = vertices[0].y;
    for (i = 1; i < count; i++) {
        if (vertices[i].y < minYf)
            minYf = vertices[i].y;
        if (vertices[i].y > maxYf)
            maxYf = vertices[i].y;
    }
    int yStart = MAX(0, (int) floor(minYf));
    int yEnd = MIN(height, (int) ceil(maxYf) + 1);

    // Loop through the active rows of the image
    for (pixelY = yStart; pixelY < yEnd; pixelY++) {
        double py = (double) pixelY;
        nodes = 0;
        for (i = 0, j = count - 1; i < count; j = i++) {
            double yi = vertices[i].y;
            double yj = vertices[j].y;
            if ((yi > py) != (yj > py)) {
                nodeX[nodes++] = (int) (vertices[i].x
                                        + (py - yi) / (yj - yi) * (vertices[j].x - vertices[i].x));
            }
        }
        if (nodes <= 32) {
            for (i = 1; i < nodes; i++) {
                int key = nodeX[i];
                int k = i;
                while (k > 0 && nodeX[k - 1] > key) {
                    nodeX[k] = nodeX[k - 1];
                    k--;
                }
                nodeX[k] = key;
            }
        } else {
            qsort(nodeX, nodes, sizeof(int), cmp_int);
        }

        // Set map values for points between the node pairs to 1
        uint8_t *row = map + (size_t) width * pixelY;
        for (i = 0; i < nodes; i += 2) {
            if (nodeX[i] >= width)
                break;

            if (nodeX[i + 1] > 0) {
                int x0 = MAX(0, nodeX[i]);
                int x1 = MIN(nodeX[i + 1], width);
                memset(row + x0, value, x1 - x0);
            }
        }
    }
}

/** Determines the point in the middle of the Bézier curve (t = 0.5) defined by \param p1 and \param p2
 * using De Casteljau's algorithm.
 */
static void deCasteljau(BPointF *p1, BPointF *p2, BPointF *mid)
{
    struct PointF ab, bc, cd;

    lerpHalf(&(p1->p), &(p1->h2), &ab);
    lerpHalf(&(p1->h2), &(p2->h1), &bc);
    lerpHalf(&(p2->h1), &(p2->p), &cd);
    lerpHalf(&ab, &bc, &(mid->h1)); // mid->h1 = abbc
    lerpHalf(&bc, &cd, &(mid->h2)); // mid->h2 = bccd
    lerpHalf(&(mid->h1), &(mid->h2), &(mid->p));

    p1->h2 = ab;
    p2->h1 = cd;
}

/**
 * Calculates points for the cubic Bézier curve defined by \param p1 and \param p2.
 * Points are calculated until the squared distanced between neighbour points is smaller than 2.
 * \param points Pointer to list of points. Will be allocated and filled with calculated points.
 * \param count Number of calculated points in \param points
 * \param size Allocated size of \param points (in elements not in bytes)
 */
static void curvePoints(BPointF p1, BPointF p2, PointF **points, int *count, int *size)
{
    double errorSqr = SQR(p1.p.x - p2.p.x) + SQR(p1.p.y - p2.p.y);

    if (*count + 1 >= *size) {
        *size += (int) sqrt(errorSqr / 2) + 1;
        *points = mlt_pool_realloc(*points, *size * sizeof(struct PointF));
    }

    (*points)[(*count)++] = p1.p;

    if (errorSqr <= 2)
        return;

    BPointF mid;
    deCasteljau(&p1, &p2, &mid);

    curvePoints(p1, mid, points, count, size);

    curvePoints(mid, p2, points, count, size);

    (*points)[*(count)++] = p2.p;
}

/** Do it :-).
*/
typedef struct
{
    uint8_t *image;
    const uint8_t *map;
    int width;
    int height;
    int op;
} roto_alpha_desc;

static int apply_rgba_alpha_slice(int id, int index, int jobs, void *data)
{
    (void) id;
    roto_alpha_desc *d = (roto_alpha_desc *) data;
    int y_start, slice_h = mlt_slices_size_slice(jobs, index, d->height, &y_start);
    int n = slice_h * d->width;
    const uint8_t *m = d->map + (size_t) y_start * d->width;
    uint8_t *p = d->image + (size_t) y_start * d->width * 4;
    switch (d->op) {
    case ALPHA_CLEAR:
        for (int i = 0; i < n; i++)
            p[i * 4 + 3] = m[i];
        break;
    case ALPHA_MAX:
        for (int i = 0; i < n; i++)
            p[i * 4 + 3] = MAX(p[i * 4 + 3], m[i]);
        break;
    case ALPHA_MIN:
        for (int i = 0; i < n; i++)
            p[i * 4 + 3] = MIN(p[i * 4 + 3], m[i]);
        break;
    case ALPHA_ADD:
        for (int i = 0; i < n; i++)
            p[i * 4 + 3] = (uint8_t) MIN(p[i * 4 + 3] + m[i], 255);
        break;
    case ALPHA_SUB:
        for (int i = 0; i < n; i++)
            p[i * 4 + 3] = (uint8_t) MAX(p[i * 4 + 3] - m[i], 0);
        break;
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
    mlt_properties unique = mlt_frame_pop_service(frame);

    int mode = mlt_properties_get_int(unique, "mode");

    // Rotoscoping points are based on the profile size / aspect ratio, so check the requested image matches profile
    mlt_profile profile = mlt_service_profile(MLT_FILTER_SERVICE((mlt_filter) unique));
    int normalized_width = profile->width;
    int normalized_height = profile->height;

    // Special case - aspect_ratio = 0
    if (mlt_frame_get_aspect_ratio(frame) == 0) {
        double output_ar = mlt_profile_sar(profile);
        mlt_frame_set_aspect_ratio(frame, output_ar);
    }

    double b_ar = mlt_frame_get_aspect_ratio(frame);
    int scalex = *width;
    int scaley = *height;
    int offsetx = 0;
    int offsety = 0;
    // Compare aspect ratio
    if (*height > 0 && 100 * *width / *height != 100 * normalized_width / normalized_height) {
        // Source has a different aspect ratio, apply scaling
        double xfactor = normalized_width / *width;
        double yfactor = normalized_height / *height;
        if (xfactor < yfactor) {
            // Image will be stretched horizontally
            scalex = *width / b_ar;
            scaley = *width * normalized_height / normalized_width / b_ar;
        } else {
            // Image will be stretched vertically
            scaley = *height / b_ar;
            scalex = *height * normalized_width / normalized_height / b_ar;
        }
        offsetx = (scalex - *width) / 2;
        offsety = (scaley - *height) / 2;
    }
    // Get the image
    if (mode == MODE_RGB)
        *format = mlt_image_rgb;
    int error = mlt_frame_get_image(frame, image, format, width, height, writable);

    // Only process if we have no error and a valid colour space
    if (!error) {
        BPointF *bpoints;
        struct PointF *points;
        int bcount, length, count, size, i, j;
        bpoints = mlt_properties_get_data(unique, "points", &length);
        bcount = length / sizeof(BPointF);

        for (i = 0; i < bcount; i++) {
            // map to image dimensions
            bpoints[i].h1.x *= scalex;
            bpoints[i].p.x *= scalex;
            bpoints[i].h2.x *= scalex;
            bpoints[i].h1.x -= offsetx;
            bpoints[i].p.x -= offsetx;
            bpoints[i].h2.x -= offsetx;
            bpoints[i].h1.y *= scaley;
            bpoints[i].p.y *= scaley;
            bpoints[i].h2.y *= scaley;
            bpoints[i].h1.y -= offsety;
            bpoints[i].p.y -= offsety;
            bpoints[i].h2.y -= offsety;
        }

        count = 0;
        size = 1;
        points = mlt_pool_alloc(size * sizeof(struct PointF));
        for (i = 0; i < bcount; i++) {
            j = (i + 1) % bcount;
            curvePoints(bpoints[i], bpoints[j], &points, &count, &size);
        }

        if (count) {
            length = *width * *height;
            uint8_t *map = mlt_pool_alloc(length);
            int invert = mlt_properties_get_int(unique, "invert");
            fillMap(points, count, *width, *height, invert, map);

            int feather = mlt_properties_get_int(unique, "feather");
            if (feather && mode != MODE_RGB) {
                // Adapt feathering to consumer scaling
                double scale_width = mlt_profile_scale_width(profile, *width);
                feather = MAX(1, (int) (feather * scale_width));
                blur(map, *width, *height, feather, mlt_properties_get_int(unique, "feather_passes"));
            }

            int bpp = (*format == mlt_image_rgba)     ? 4
                      : (*format == mlt_image_rgb)    ? 3
                      : (*format == mlt_image_yuv422) ? 2
                                                      : 1;
            size = (*format == mlt_image_yuv420p) ? (length * 3 / 2) : (length * bpp);
            uint8_t *p = *image;
            uint8_t *q = *image + size;

            i = 0;
            uint8_t *alpha;

            switch (mode) {
            case MODE_RGB:
                // *format == mlt_image_rgb
                while (p != q) {
                    if (!map[i++])
                        p[0] = p[1] = p[2] = 0;
                    p += 3;
                }
                break;
            case MODE_LUMA:
                switch (*format) {
                case mlt_image_rgb:
                case mlt_image_rgba:
                    while (p != q) {
                        p[0] = p[1] = p[2] = map[i++];
                        p += bpp;
                    }
                    break;
                case mlt_image_yuv422:
                    while (p != q) {
                        p[0] = map[i++];
                        p[1] = 128;
                        p += 2;
                    }
                    break;
                case mlt_image_yuv420p:
                    memcpy(p, map, length);
                    memset(p + length, 128, length / 2);
                    break;
                default:
                    break;
                }
                break;
            case MODE_ALPHA:
                switch (*format) {
                case mlt_image_rgba: {
                    roto_alpha_desc ad = {*image,
                                          map,
                                          *width,
                                          *height,
                                          mlt_properties_get_int(unique, "alpha_operation")};
                    mlt_slices_run_normal(0, apply_rgba_alpha_slice, &ad);
                    break;
                }
                default:
                    alpha = mlt_frame_get_alpha(frame);
                    if (!alpha) {
                        alpha = mlt_pool_alloc(length);
                        memset(alpha, 255, length);
                        mlt_frame_set_alpha(frame, alpha, length, mlt_pool_release);
                    }
                    switch (mlt_properties_get_int(unique, "alpha_operation")) {
                    case ALPHA_CLEAR:
                        memcpy(alpha, map, length);
                        break;
                    case ALPHA_MAX:
                        for (; i < length; i++, alpha++)
                            *alpha = MAX(map[i], *alpha);
                        break;
                    case ALPHA_MIN:
                        for (; i < length; i++, alpha++)
                            *alpha = MIN(map[i], *alpha);
                        break;
                    case ALPHA_ADD:
                        for (; i < length; i++, alpha++)
                            *alpha = MIN(*alpha + map[i], 255);
                        break;
                    case ALPHA_SUB:
                        for (; i < length; i++, alpha++)
                            *alpha = MAX(*alpha - map[i], 0);
                        break;
                    }
                    break;
                }
                break;
            }

            mlt_pool_release(map);
        }

        mlt_pool_release(points);
    }

    return error;
}

/** Filter processing.
*/
static mlt_frame filter_process(mlt_filter filter, mlt_frame frame)
{
    mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
    int splineIsDirty = mlt_properties_get_int(properties, "_spline_is_dirty");
    char *modeStr = mlt_properties_get(properties, "mode");
    cJSON *root = mlt_properties_get_data(properties, "_spline_parsed", NULL);

    if (splineIsDirty || root == NULL) {
        // we need to (re-)parse
        char *spline = mlt_properties_get(properties, "spline");
        root = cJSON_Parse(spline);
        mlt_properties_set_data(properties,
                                "_spline_parsed",
                                root,
                                0,
                                (mlt_destructor) cJSON_Delete,
                                NULL);
        mlt_properties_set_int(properties, "_spline_is_dirty", 0);
    }

    if (root == NULL)
        return frame;

    BPointF *points;
    int count, i;

    if (root->type == cJSON_Array) {
        /*
         * constant
         */
        count = json2BCurves(root, &points);
    } else if (root->type == cJSON_Object) {
        /*
         * keyframes
         */

        mlt_position time, pos1, pos2;
        time = mlt_frame_get_position(frame);

        cJSON *keyframe = root->child;
        cJSON *keyframeOld = keyframe;

        if (!keyframe)
            return frame;

        while (atoi(keyframe->string) < time && keyframe->next) {
            keyframeOld = keyframe;
            keyframe = keyframe->next;
        }

        pos1 = atoi(keyframeOld->string);
        pos2 = atoi(keyframe->string);

        if (pos1 >= pos2 || time >= pos2) {
            // keyframes in wrong order or before first / after last keyframe
            count = json2BCurves(keyframe, &points);
        } else {
            /*
             * pos1 < time < pos2
             */

            BPointF *p1, *p2;
            int c1 = json2BCurves(keyframeOld, &p1);
            int c2 = json2BCurves(keyframe, &p2);

            // range 0-1
            double position = (time - pos1) / (double) (pos2 - pos1);

            count = MIN(c1, c2); // additional points are ignored
            points = mlt_pool_alloc(count * sizeof(BPointF));
            for (i = 0; i < count; i++) {
                lerp(&(p1[i].h1), &(p2[i].h1), &(points[i].h1), position);
                lerp(&(p1[i].p), &(p2[i].p), &(points[i].p), position);
                lerp(&(p1[i].h2), &(p2[i].h2), &(points[i].h2), position);
            }

            mlt_pool_release(p1);
            mlt_pool_release(p2);
        }
    } else {
        return frame;
    }

    mlt_properties unique = mlt_frame_unique_properties(frame, MLT_FILTER_SERVICE(filter));
    mlt_properties_set_data(unique,
                            "points",
                            points,
                            count * sizeof(BPointF),
                            (mlt_destructor) mlt_pool_release,
                            NULL);
    mlt_properties_set_int(unique, "mode", stringValue(modeStr, MODESTR, 3));
    mlt_properties_set_int(unique,
                           "alpha_operation",
                           stringValue(mlt_properties_get(properties, "alpha_operation"),
                                       ALPHAOPERATIONSTR,
                                       5));
    mlt_properties_set_int(unique, "invert", mlt_properties_get_int(properties, "invert"));
    mlt_properties_set_int(unique, "feather", mlt_properties_get_int(properties, "feather"));
    mlt_properties_set_int(unique,
                           "feather_passes",
                           mlt_properties_get_int(properties, "feather_passes"));
    mlt_frame_push_service(frame, unique);
    mlt_frame_push_get_image(frame, filter_get_image);

    return frame;
}

/** Constructor for the filter.
*/
mlt_filter filter_rotoscoping_init(mlt_profile profile,
                                   mlt_service_type type,
                                   const char *id,
                                   char *arg)
{
    mlt_filter filter = mlt_filter_new();
    if (filter) {
        filter->process = filter_process;
        mlt_properties properties = MLT_FILTER_PROPERTIES(filter);
        mlt_properties_set(properties, "mode", "alpha");
        mlt_properties_set(properties, "alpha_operation", "clear");
        mlt_properties_set_int(properties, "invert", 0);
        mlt_properties_set_int(properties, "feather", 0);
        mlt_properties_set_int(properties, "feather_passes", 1);
        if (arg)
            mlt_properties_set(properties, "spline", arg);

        mlt_events_listen(properties,
                          filter,
                          "property-changed",
                          (mlt_listener) rotoPropertyChanged);
    }
    return filter;
}
