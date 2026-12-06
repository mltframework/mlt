/*
 * vulkan_image.h -- mlt_image_vulkan from a decoded FFmpeg Vulkan frame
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

#ifndef AVFORMAT_VULKAN_IMAGE_H
#define AVFORMAT_VULKAN_IMAGE_H

#include <framework/mlt.h>

#include <libavutil/pixfmt.h>

struct AVFrame;
struct AVBufferRef;
struct AVFilter;
struct AVFilterContext;
struct AVFilterGraph;

/* Fill an mlt_image_vulkan from video_frame and install it on frame.
   Returns 0 when the frame holds the texture. The timeline value is pulled
   under FFmpeg's frame lock and pushed on unlock. The destructor does not
   write the semaphore back. The caller sets the output width and height.
   rotation is the clockwise rotation in degrees (0, 90, 180, or 270). */
int avformat_export_vulkan_frame(mlt_producer producer,
                                 struct AVFrame *video_frame,
                                 mlt_frame frame,
                                 uint8_t **buffer,
                                 mlt_image_format *format,
                                 int rotation);

/* Borrow the VkDevice published as "placebo.vulkan". The returned context
   does not destroy that device. need_decode requires a video decode queue;
   need_encode requires a video encode queue. Returns NULL when the device
   is missing or unsuitable. */
struct AVBufferRef *avformat_vulkan_adopt_placebo(int need_decode, int need_encode);

/* GPU conversion of an mlt_vulkan_image into an encoder Vulkan frame.
   The filter graph is rebuilt when the size, format, color, or chroma siting changes. */
typedef struct avformat_vulkan_encoder_s avformat_vulkan_encoder;

avformat_vulkan_encoder *avformat_vulkan_encoder_new(void);
void avformat_vulkan_encoder_close(avformat_vulkan_encoder *enc);

/* dst_sw_fmt is an AVPixelFormat. dst_colorspace is an AVColorSpace used as
   the RGB to YUV matrix. On success *out holds a new AVFrame. */
int avformat_vulkan_encoder_frame(avformat_vulkan_encoder *enc,
                                  struct AVBufferRef *device,
                                  int dst_w,
                                  int dst_h,
                                  int dst_sw_fmt,
                                  int dst_full_range,
                                  int dst_colorspace,
                                  mlt_vulkan_image *image,
                                  struct AVFrame **out);

/* Non-zero when name is a libavfilter that runs on Vulkan images. */
int avformat_avfilter_is_vulkan(const char *name);

/* Install a Vulkan AVFrame as the frame's mlt_image_vulkan. The AVFrame is
   cloned; the caller still owns video_frame. Returns 0 on success. */
int avformat_install_vulkan_frame(mlt_service service,
                                  struct AVFrame *video_frame,
                                  mlt_frame frame,
                                  uint8_t **buffer,
                                  mlt_image_format *format);

/* One Vulkan libavfilter between a hardware buffer source and sink.
   The graph is rebuilt when the image description changes or force is set.
   init_filter sets options and initializes the filter. */
typedef struct avformat_vulkan_avfilter_s avformat_vulkan_avfilter;

typedef int (*avformat_vulkan_avfilter_init_fn)(struct AVFilterContext *ctx, void *opaque);

avformat_vulkan_avfilter *avformat_vulkan_avfilter_new(void);
void avformat_vulkan_avfilter_close(avformat_vulkan_avfilter *self);

int avformat_vulkan_avfilter_configure(avformat_vulkan_avfilter *self,
                                       struct AVBufferRef *device,
                                       const struct AVFilter *filter,
                                       mlt_vulkan_image *image,
                                       int colorspace,
                                       int sar_num,
                                       int sar_den,
                                       int tb_num,
                                       int tb_den,
                                       int fps_num,
                                       int fps_den,
                                       int threads,
                                       int force,
                                       avformat_vulkan_avfilter_init_fn init_filter,
                                       void *opaque);

struct AVFilterGraph *avformat_vulkan_avfilter_graph(avformat_vulkan_avfilter *self);
struct AVFilterContext *avformat_vulkan_avfilter_ctx(avformat_vulkan_avfilter *self);

/* On success *out is a new AVFrame still in AV_PIX_FMT_VULKAN. */
int avformat_vulkan_avfilter_frame(avformat_vulkan_avfilter *self,
                                   mlt_vulkan_image *image,
                                   int64_t pts,
                                   int sar_num,
                                   int sar_den,
                                   int interlaced,
                                   int top_field_first,
                                   struct AVFrame **out);

/* Shared execution path for filter_avfilter and link_avfilter on Vulkan frames. */
typedef struct
{
    mlt_service service;
    const struct AVFilter *avfilter;
    avformat_vulkan_avfilter **graph;
    struct AVFilterGraph **avfilter_graph;
    struct AVFilterContext **avfilter_ctx;
    int *reset;
    int64_t pts;
    int (*init_filter)(struct AVFilterContext *ctx, double scale, void *opaque);
    void (*send_commands)(double scale, void *opaque);
    void *opaque;
} avformat_vulkan_avfilter_call;

int avformat_vulkan_avfilter_run(const avformat_vulkan_avfilter_call *call,
                                 mlt_frame frame,
                                 uint8_t **image,
                                 mlt_image_format *format,
                                 int *width,
                                 int *height);

/* Internal helpers shared between vulkan_image.c and vulkan_avfilter.c. */
typedef struct vulkan_wrap_owner_s vulkan_wrap_owner;

enum AVPixelFormat avformat_vulkan_sw_format(const mlt_vulkan_image *image);
void avformat_vulkan_coded_size(const mlt_vulkan_image *image, int *coded_w, int *coded_h);
int avformat_vulkan_colorspace_matrix(const mlt_vulkan_image *image, int dst_colorspace);
int avformat_vulkan_alloc_input_frames(struct AVBufferRef *device,
                                       const mlt_vulkan_image *image,
                                       int coded_w,
                                       int coded_h,
                                       struct AVBufferRef **out);
int avformat_vulkan_wrap_image(mlt_vulkan_image *image,
                               struct AVBufferRef *in_frames,
                               int colorspace,
                               int src_full,
                               struct AVFrame **frame_out,
                               vulkan_wrap_owner **owner_out);
void avformat_vulkan_release_input_frame(struct AVFrame *in,
                                         vulkan_wrap_owner *owner,
                                         mlt_vulkan_image *image);

#endif
