/*
 * videotoolbox_vulkan.h -- CVPixelBuffer frames on the shared Vulkan device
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

#ifndef AVFORMAT_VIDEOTOOLBOX_VULKAN_H
#define AVFORMAT_VIDEOTOOLBOX_VULKAN_H

#include <framework/mlt_vulkan_metal.h>

struct AVFrame;
struct AVBufferRef;

/* Owns the adopted placebo device, its Metal texture cache, and the
   AVHWFramesContext objects used to describe imported pictures. */
typedef struct avformat_vt_vulkan avformat_vt_vulkan;

#if defined(__APPLE__)

avformat_vt_vulkan *avformat_vt_vulkan_new(void);
void avformat_vt_vulkan_close(avformat_vt_vulkan *cache);

/* Non-zero when the device enabled VK_EXT_metal_objects. */
int avformat_vulkan_has_metal_objects(struct AVBufferRef *device);

/* Import a VideoToolbox picture as AV_PIX_FMT_VULKAN on the shared device.
   On success *vulkan_out is a new frame. The source frame is not modified.
   Returns 0 or a negative AVERROR. */
int avformat_vt_frame_to_vulkan(avformat_vt_vulkan *cache,
                                struct AVFrame *vt_frame,
                                struct AVFrame **vulkan_out);

/* Copy a Vulkan frame into a new AV_PIX_FMT_VIDEOTOOLBOX frame.
   full_range selects the CV pixel format when the frame range is unspecified.
   A GPU copy is used when the planes match; otherwise the frame is downloaded.
   On success *vt_out is a new frame. Returns 0 or a negative AVERROR. */
int avformat_vulkan_frame_to_vt(struct AVBufferRef *device,
                                struct AVFrame *vulkan,
                                int full_range,
                                struct AVFrame **vt_out);

/* Wrap image on the shared device and copy it with avformat_vulkan_frame_to_vt.
   *pixbuf is a retained CVPixelBufferRef. NULL when this build cannot copy. */
const mlt_vulkan_metal_api *avformat_vulkan_metal_api(void);

/* Release cached resources bound to the shared Vulkan device before that
   VkDevice is destroyed. */
void avformat_vt_vulkan_device_cleanup(void);

#endif

#endif
