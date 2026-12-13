/*
 * display_metal.h -- scRGB picture on the shared device for a Metal window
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

#ifndef DISPLAY_METAL_H
#define DISPLAY_METAL_H

#include <framework/mlt_vulkan_metal.h>

#include <libplacebo/gpu.h>

/* NULL when this build has no device-local Metal display picture. */
const mlt_vulkan_display_api *placebo_metal_display_api(void);

/* Drop the reusable picture. The Vulkan device must still be alive. Does not
   take the GPU lock; the caller already serializes with rendering. */
void placebo_metal_display_close(pl_gpu gpu);

#endif /* DISPLAY_METAL_H */
