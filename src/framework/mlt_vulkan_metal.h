/**
 * \file mlt_vulkan_metal.h
 * \brief show an mlt_image_vulkan in a Metal window
 *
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

#ifndef MLT_VULKAN_METAL_H
#define MLT_VULKAN_METAL_H

#include "mlt_image.h"
#include "mlt_vulkan_export.h"

/** Apple display render. Published as "metal_display" on the "placebo.vulkan"
 * property. Other platforms do not publish it.
 *
 * render reads image and fills *display with a reusable scRGB half-float
 * picture on the same Vulkan device. The picture is TRANSFER_SRC or GENERAL,
 * with crop and rotation already applied. The caller does not free it. The
 * next call reuses it, so callers must serialize render() with any subsequent
 * read of *display (such as image_to_pixbuf()). Returns 0 on success.
 */
typedef struct mlt_vulkan_display_api_s
{
    int size;
    int (*render)(mlt_vulkan_image *image,
                  const mlt_vulkan_export_params *params,
                  mlt_vulkan_image **display);
} mlt_vulkan_display_api;

/** Apple copy onto a CVPixelBuffer. Published on mlt_global_properties() as
 * "avformat.vulkan_metal". Other platforms do not publish it.
 *
 * image_to_pixbuf retains *pixbuf. The caller releases that CVPixelBufferRef.
 * Returns 0 on success.
 */
typedef struct mlt_vulkan_metal_api_s
{
    int size;
    int (*image_to_pixbuf)(mlt_vulkan_image *image, void **pixbuf);
} mlt_vulkan_metal_api;

#endif /* MLT_VULKAN_METAL_H */
