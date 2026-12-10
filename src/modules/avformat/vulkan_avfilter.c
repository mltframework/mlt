/*
 * vulkan_avfilter.c -- Vulkan libavfilter graphs and encoder conversion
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

#include "vulkan_image.h"

#include "common.h"

#if HAVE_FFMPEG_VULKAN_QF
#include "vulkan_video.h"
#include <libavfilter/avfilter.h>
#include <libavfilter/buffersink.h>
#include <libavfilter/buffersrc.h>
#include <libavutil/opt.h>
#include <libavutil/pixdesc.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct avformat_vulkan_avfilter_s
{
    AVFilterGraph *graph;
    AVFilterContext *src;
    AVFilterContext *filter;
    AVFilterContext *sink;
    AVBufferRef *device;
    AVBufferRef *in_frames;
    int width;
    int height;
    int coded_w;
    int coded_h;
    enum AVPixelFormat sw;
    int full;
    int colorspace;
    int color_trc;
    int color_primaries;
    int sar_num;
    int sar_den;
    int tb_num;
    int tb_den;
    int fps_num;
    int fps_den;
    int chroma;
    int logged;
};

struct avformat_vulkan_encoder_s
{
    avformat_vulkan_avfilter *graph;
    int dst_w;
    int dst_h;
    enum AVPixelFormat dst_sw;
    int dst_full;
    int dst_colorspace;
    int logged;
};

typedef struct
{
    int dst_w;
    int dst_h;
    enum AVPixelFormat dst_sw;
    int dst_full;
    int colorspace;
    int color_trc;
    int color_primaries;
} encoder_filter_params;

avformat_vulkan_avfilter *avformat_vulkan_avfilter_new(void)
{
    return calloc(1, sizeof(avformat_vulkan_avfilter));
}

void avformat_vulkan_avfilter_close(avformat_vulkan_avfilter *self)
{
    if (!self)
        return;
    avfilter_graph_free(&self->graph);
    av_buffer_unref(&self->in_frames);
    av_buffer_unref(&self->device);
    free(self);
}

AVFilterGraph *avformat_vulkan_avfilter_graph(avformat_vulkan_avfilter *self)
{
    return self ? self->graph : NULL;
}

AVFilterContext *avformat_vulkan_avfilter_ctx(avformat_vulkan_avfilter *self)
{
    return self ? self->filter : NULL;
}

static int configure_graph(avformat_vulkan_avfilter *self,
                           AVBufferRef *device,
                           const AVFilter *filter,
                           const mlt_vulkan_image *image,
                           int colorspace,
                           int sar_num,
                           int sar_den,
                           int tb_num,
                           int tb_den,
                           int fps_num,
                           int fps_den,
                           int threads,
                           avformat_vulkan_avfilter_init_fn init_filter,
                           void *opaque)
{
    AVFilterGraph *graph = NULL;
    AVFilterContext *src = NULL;
    AVFilterContext *user = NULL;
    AVFilterContext *sink = NULL;
    AVBufferSrcParameters *par = NULL;
    AVBufferRef *in_frames = NULL;
    enum AVPixelFormat pix_fmts[] = {AV_PIX_FMT_VULKAN, AV_PIX_FMT_NONE};
    int coded_w = 0;
    int coded_h = 0;
    int full;
    int err;

    full = image->full_range || image->rgb;
    avformat_vulkan_coded_size(image, &coded_w, &coded_h);

    if (device) {
        AVBufferRef *ref = av_buffer_ref(device);
        if (!ref)
            return AVERROR(ENOMEM);
        av_buffer_unref(&self->device);
        self->device = ref;
    } else if (!self->device) {
        self->device = avformat_vulkan_adopt_placebo(0, 0);
        if (!self->device)
            return AVERROR(ENODEV);
    }

    err = avformat_vulkan_alloc_input_frames(self->device, image, coded_w, coded_h, &in_frames);
    if (err < 0) {
        mlt_log_error(NULL, "Vulkan avfilter input frames init failed: %d\n", err);
        return err;
    }

    graph = avfilter_graph_alloc();
    if (!graph) {
        av_buffer_unref(&in_frames);
        return AVERROR(ENOMEM);
    }
    if (threads >= 0)
        av_opt_set_int(graph, "threads", threads, 0);

    /* parameters_set must run before init. A hardware pix_fmt in the
       create-filter args is rejected while hw_frames_ctx is still null. */
    src = avfilter_graph_alloc_filter(graph, avfilter_get_by_name("buffer"), "in");
    if (!src) {
        err = AVERROR_FILTER_NOT_FOUND;
        goto fail;
    }
    par = av_buffersrc_parameters_alloc();
    if (!par) {
        err = AVERROR(ENOMEM);
        goto fail;
    }
    par->format = AV_PIX_FMT_VULKAN;
    par->width = image->width;
    par->height = image->height;
    par->time_base = (AVRational){tb_num, tb_den};
    par->frame_rate = (AVRational){fps_num, fps_den};
    par->sample_aspect_ratio = (AVRational){sar_num, sar_den};
    par->hw_frames_ctx = in_frames;
    par->color_space = (enum AVColorSpace) colorspace;
    par->color_range = full ? AVCOL_RANGE_JPEG : AVCOL_RANGE_MPEG;
#if LIBAVFILTER_VERSION_INT >= ((12 << 16) + (4 << 8) + 102)
    par->chroma_location = (enum AVChromaLocation) image->chroma_location;
#endif
    err = av_buffersrc_parameters_set(src, par);
    av_free(par);
    par = NULL;
    if (err < 0) {
        mlt_log_error(NULL, "Vulkan avfilter buffer parameters failed: %d\n", err);
        goto fail;
    }
    err = avfilter_init_dict(src, NULL);
    if (err < 0) {
        mlt_log_error(NULL, "Vulkan avfilter buffer source failed: %d\n", err);
        goto fail;
    }

    user = avfilter_graph_alloc_filter(graph, filter, filter->name);
    if (!user) {
        err = AVERROR_FILTER_NOT_FOUND;
        goto fail;
    }
    user->hw_device_ctx = av_buffer_ref(self->device);
    if (!user->hw_device_ctx) {
        err = AVERROR(ENOMEM);
        goto fail;
    }
    user->extra_hw_frames = 4;
    if (!init_filter) {
        err = AVERROR(EINVAL);
        goto fail;
    }
    err = init_filter(user, opaque);
    if (err < 0) {
        mlt_log_error(NULL, "Vulkan avfilter %s init failed: %d\n", filter->name, err);
        goto fail;
    }
    if (user->nb_inputs != 1 || user->nb_outputs != 1) {
        mlt_log_error(NULL,
                      "Vulkan avfilter %s requires 1 input and 1 output (got %u in, %u out)\n",
                      filter->name,
                      user->nb_inputs,
                      user->nb_outputs);
        err = AVERROR(EINVAL);
        goto fail;
    }

    sink = avfilter_graph_alloc_filter(graph, avfilter_get_by_name("buffersink"), "out");
    if (!sink) {
        err = AVERROR_FILTER_NOT_FOUND;
        goto fail;
    }
#if LIBAVFILTER_VERSION_INT >= ((10 << 16) + (6 << 8) + 100)
    err = av_opt_set_array(sink,
                           "pixel_formats",
                           AV_OPT_SEARCH_CHILDREN,
                           0,
                           1,
                           AV_OPT_TYPE_PIXEL_FMT,
                           pix_fmts);
#else
    err = av_opt_set_int_list(sink, "pix_fmts", pix_fmts, AV_PIX_FMT_NONE, AV_OPT_SEARCH_CHILDREN);
#endif
    if (err < 0)
        goto fail;
    err = avfilter_init_dict(sink, NULL);
    if (err < 0)
        goto fail;

    err = avfilter_link(src, 0, user, 0);
    if (err < 0)
        goto fail;
    err = avfilter_link(user, 0, sink, 0);
    if (err < 0)
        goto fail;
    err = avfilter_graph_config(graph, NULL);
    if (err < 0) {
        mlt_log_error(NULL, "Vulkan avfilter graph failed: %d\n", err);
        goto fail;
    }

    avfilter_graph_free(&self->graph);
    av_buffer_unref(&self->in_frames);
    self->graph = graph;
    self->src = src;
    self->filter = user;
    self->sink = sink;
    self->in_frames = in_frames;
    self->width = image->width;
    self->height = image->height;
    self->coded_w = coded_w;
    self->coded_h = coded_h;
    self->sw = avformat_vulkan_sw_format(image);
    self->full = full;
    self->colorspace = colorspace;
    self->color_trc = image->color_trc;
    self->color_primaries = image->color_primaries;
    self->sar_num = sar_num;
    self->sar_den = sar_den;
    self->tb_num = tb_num;
    self->tb_den = tb_den;
    self->fps_num = fps_num;
    self->fps_den = fps_den;
    self->chroma = image->chroma_location;
    if (!self->logged) {
        self->logged = 1;
        mlt_log_info(NULL, "Vulkan avfilter %s %dx%d\n", filter->name, image->width, image->height);
    }
    return 0;

fail:
    avfilter_graph_free(&graph);
    av_buffer_unref(&in_frames);
    return err;
}

int avformat_vulkan_avfilter_configure(avformat_vulkan_avfilter *self,
                                       AVBufferRef *device,
                                       const AVFilter *filter,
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
                                       void *opaque)
{
    enum AVPixelFormat sw;
    int coded_w = 0;
    int coded_h = 0;
    int full;

    if (!self || !filter || !image || image->nb_planes < 1 || !image->planes[0].image)
        return AVERROR(EINVAL);
    sw = avformat_vulkan_sw_format(image);
    if (sw == AV_PIX_FMT_NONE) {
        mlt_log_error(NULL,
                      "Vulkan image VkFormat %d has no software format\n",
                      image->planes[0].format);
        return AVERROR(EINVAL);
    }
    full = image->full_range || image->rgb;
    if (colorspace < 0)
        colorspace = avformat_vulkan_colorspace_matrix(image,
                                                       mlt_to_av_colorspace(image->colorspace,
                                                                            image->height));
    avformat_vulkan_coded_size(image, &coded_w, &coded_h);
    if (sar_den == 0) {
        sar_num = 1;
        sar_den = 1;
    }
    if (tb_den == 0) {
        tb_num = 1;
        tb_den = 1;
    }
    if (fps_den == 0) {
        fps_num = 0;
        fps_den = 1;
    }
    if (!force && self->graph && self->width == image->width && self->height == image->height
        && self->coded_w == coded_w && self->coded_h == coded_h && self->sw == sw
        && self->full == full && self->colorspace == colorspace
        && self->color_trc == image->color_trc && self->color_primaries == image->color_primaries
        && self->sar_num == sar_num && self->sar_den == sar_den && self->tb_num == tb_num
        && self->tb_den == tb_den && self->fps_num == fps_num && self->fps_den == fps_den
        && self->chroma == image->chroma_location)
        return 0;
    return configure_graph(self,
                           device,
                           filter,
                           image,
                           colorspace,
                           sar_num,
                           sar_den,
                           tb_num,
                           tb_den,
                           fps_num,
                           fps_den,
                           threads,
                           init_filter,
                           opaque);
}

int avformat_vulkan_avfilter_frame(avformat_vulkan_avfilter *self,
                                   mlt_vulkan_image *image,
                                   int64_t pts,
                                   int sar_num,
                                   int sar_den,
                                   int interlaced,
                                   int top_field_first,
                                   AVFrame **out)
{
    AVFrame *in = NULL;
    AVFrame *filtered = NULL;
    vulkan_wrap_owner *owner = NULL;
    int err;

    if (out)
        *out = NULL;
    if (!self || !self->graph || !self->src || !self->sink || !image || !out)
        return AVERROR(EINVAL);
    if (sar_den == 0) {
        sar_num = 1;
        sar_den = 1;
    }

    err = avformat_vulkan_wrap_image(image,
                                     self->in_frames,
                                     self->colorspace,
                                     self->full,
                                     &in,
                                     &owner);
    if (err < 0)
        return err;
    if (pts != AV_NOPTS_VALUE)
        in->pts = pts;
    in->sample_aspect_ratio = (AVRational){sar_num, sar_den};
#if LIBAVUTIL_VERSION_INT >= ((58 << 16) + (7 << 8) + 100)
    if (interlaced)
        in->flags |= AV_FRAME_FLAG_INTERLACED;
    else
        in->flags &= ~AV_FRAME_FLAG_INTERLACED;
    if (top_field_first)
        in->flags |= AV_FRAME_FLAG_TOP_FIELD_FIRST;
    else
        in->flags &= ~AV_FRAME_FLAG_TOP_FIELD_FIRST;
#else
    in->interlaced_frame = interlaced;
    in->top_field_first = top_field_first;
#endif
    err = av_buffersrc_add_frame_flags(self->src, in, AV_BUFFERSRC_FLAG_KEEP_REF);
    if (err >= 0) {
        filtered = av_frame_alloc();
        if (!filtered)
            err = AVERROR(ENOMEM);
        else
            err = av_buffersink_get_frame(self->sink, filtered);
    }
    avformat_vulkan_release_input_frame(in, owner, image);
    if (err < 0) {
        mlt_log_error(NULL,
                      "Vulkan avfilter %s failed: %d\n",
                      self->filter ? self->filter->name : "filter",
                      err);
        av_frame_free(&filtered);
        return err;
    }
    *out = filtered;
    return 0;
}

typedef struct
{
    const avformat_vulkan_avfilter_call *call;
    double scale;
} user_filter_init_ctx;

static int init_user_filter_trampoline(AVFilterContext *ctx, void *opaque)
{
    user_filter_init_ctx *u = opaque;
    return u->call->init_filter(ctx, u->scale, u->call->opaque);
}

int avformat_vulkan_avfilter_run(const avformat_vulkan_avfilter_call *call,
                                 mlt_frame frame,
                                 uint8_t **image,
                                 mlt_image_format *format,
                                 int *width,
                                 int *height)
{
    mlt_profile profile = mlt_service_profile(call->service);
    mlt_properties frame_properties = MLT_FRAME_PROPERTIES(frame);
    AVRational sar = (AVRational){profile->sample_aspect_num, profile->sample_aspect_den};
    AVRational timebase = (AVRational){profile->frame_rate_den, profile->frame_rate_num};
    AVRational framerate = (AVRational){profile->frame_rate_num, profile->frame_rate_den};
    mlt_vulkan_image *vulkan;
    AVFrame *filtered = NULL;
    user_filter_init_ctx init_ctx;
    int interlaced;
    int top_field_first;
    int threads = -1;
    int ret;

    *format = mlt_image_vulkan;
    mlt_frame_get_image(frame, image, format, width, height, 0);
    if (*format != mlt_image_vulkan || !image || !*image) {
        mlt_log_error(call->service,
                      "Vulkan filter %s requires an mlt_image_vulkan frame\n",
                      call->avfilter->name);
        return 0;
    }

    mlt_service_lock(call->service);
    vulkan = (mlt_vulkan_image *) *image;
    init_ctx.call = call;
    init_ctx.scale = mlt_profile_scale_width(profile, *width);
    if (call->avfilter->flags & AVFILTER_FLAG_SLICE_THREADS) {
        threads = FFMAX(0,
                        mlt_properties_get_int(MLT_SERVICE_PROPERTIES(call->service), "av.threads"));
    }
    if (!*call->graph)
        *call->graph = avformat_vulkan_avfilter_new();
    ret = avformat_vulkan_avfilter_configure(*call->graph,
                                             NULL,
                                             call->avfilter,
                                             vulkan,
                                             -1,
                                             sar.num,
                                             sar.den,
                                             timebase.num,
                                             timebase.den,
                                             framerate.num,
                                             framerate.den,
                                             threads,
                                             *call->reset,
                                             init_user_filter_trampoline,
                                             &init_ctx);
    if (ret < 0) {
        *call->avfilter_graph = NULL;
        *call->avfilter_ctx = NULL;
        mlt_log_error(call->service, "Cannot configure Vulkan filter graph: %s\n", av_err2str(ret));
        mlt_service_unlock(call->service);
        return 0;
    }
    *call->reset = 0;
    *call->avfilter_graph = avformat_vulkan_avfilter_graph(*call->graph);
    *call->avfilter_ctx = avformat_vulkan_avfilter_ctx(*call->graph);
    if (call->send_commands)
        call->send_commands(init_ctx.scale, call->opaque);

    interlaced = !mlt_properties_get_int(frame_properties, "progressive");
    top_field_first = mlt_properties_get_int(frame_properties, "top_field_first");
    ret = avformat_vulkan_avfilter_frame(*call->graph,
                                         vulkan,
                                         call->pts,
                                         sar.num,
                                         sar.den,
                                         interlaced,
                                         top_field_first,
                                         &filtered);
    if (ret < 0 || !filtered) {
        mlt_log_error(call->service,
                      "Vulkan filter %s failed: %s\n",
                      call->avfilter->name,
                      av_err2str(ret));
        av_frame_free(&filtered);
        mlt_service_unlock(call->service);
        return 0;
    }

    int rotation = vulkan->rotation;
    if (avformat_install_vulkan_frame(call->service, filtered, frame, image, format)) {
        mlt_log_error(call->service, "Cannot install Vulkan filter output\n");
    } else {
        ((mlt_vulkan_image *) *image)->rotation = rotation;
        if (rotation == 90 || rotation == 270) {
            *width = filtered->height;
            *height = filtered->width;
        } else {
            *width = filtered->width;
            *height = filtered->height;
        }
    }
    av_frame_free(&filtered);
    mlt_service_unlock(call->service);
    return 0;
}

/* scale_vulkan only converts RGB to YUV in its compute shader when both
   dimensions change. A same-size change goes through swscale, which cannot
   run this hardware conversion. libplacebo samples the Vulkan image and
   writes the encoder format on the same device. */
static int init_encoder_libplacebo(AVFilterContext *ctx, void *opaque)
{
    const encoder_filter_params *p = opaque;
    char args[512];
    const char *dst_name = av_get_pix_fmt_name(p->dst_sw);
    const char *matrix_name = av_color_space_name(p->colorspace);
    int trc = mlt_to_av_color_trc(p->color_trc);
    int pri = mlt_to_av_color_primaries(p->color_primaries);
    const char *trc_name;
    const char *pri_name;

    if (!matrix_name || !strcmp(matrix_name, "unknown") || !strcmp(matrix_name, "unspecified"))
        matrix_name = "bt709";
    if (trc == AVCOL_TRC_UNSPECIFIED)
        trc = AVCOL_TRC_BT709;
    trc_name = av_color_transfer_name(trc);
    if (!trc_name || !strcmp(trc_name, "unknown") || !strcmp(trc_name, "unspecified"))
        trc_name = "bt709";
    if (pri == AVCOL_PRI_UNSPECIFIED)
        pri = AVCOL_PRI_BT709;
    pri_name = av_color_primaries_name(pri);
    if (!pri_name || !strcmp(pri_name, "unknown") || !strcmp(pri_name, "unspecified"))
        pri_name = "bt709";
    snprintf(args,
             sizeof(args),
             "w=%d:h=%d:format=%s:colorspace=%s:color_trc=%s:color_primaries=%s:range=%s",
             p->dst_w,
             p->dst_h,
             dst_name ? dst_name : "nv12",
             matrix_name,
             trc_name,
             pri_name,
             p->dst_full ? "pc" : "tv");
    return avfilter_init_str(ctx, args);
}

avformat_vulkan_encoder *avformat_vulkan_encoder_new(void)
{
    avformat_vulkan_encoder *enc = calloc(1, sizeof(*enc));
    if (!enc)
        return NULL;
    enc->graph = avformat_vulkan_avfilter_new();
    if (!enc->graph) {
        free(enc);
        return NULL;
    }
    return enc;
}

void avformat_vulkan_encoder_close(avformat_vulkan_encoder *enc)
{
    if (!enc)
        return;
    avformat_vulkan_avfilter_close(enc->graph);
    free(enc);
}

int avformat_vulkan_encoder_frame(avformat_vulkan_encoder *enc,
                                  AVBufferRef *device,
                                  int dst_w,
                                  int dst_h,
                                  int dst_sw_fmt,
                                  int dst_full_range,
                                  int dst_colorspace,
                                  mlt_vulkan_image *image,
                                  AVFrame **out)
{
    const AVFilter *libplacebo;
    enum AVPixelFormat dst_sw = (enum AVPixelFormat) dst_sw_fmt;
    int colorspace;
    int force;
    int err;
    encoder_filter_params params;

    if (out)
        *out = NULL;
    if (!enc || !enc->graph || !device || !image || !out || image->nb_planes < 1
        || !image->planes[0].image)
        return AVERROR(EINVAL);
    if (image->rotation) {
        mlt_log_error(NULL,
                      "Vulkan encoder cannot encode unapplied rotation (%d degrees)\n",
                      image->rotation);
        return AVERROR(ENOTSUP);
    }

    libplacebo = avfilter_get_by_name("libplacebo");
    if (!libplacebo) {
        mlt_log_error(NULL, "libplacebo filter is not available\n");
        return AVERROR_FILTER_NOT_FOUND;
    }

    colorspace = avformat_vulkan_colorspace_matrix(image, dst_colorspace);
    force = enc->dst_w != dst_w || enc->dst_h != dst_h || enc->dst_sw != dst_sw
            || enc->dst_full != dst_full_range || enc->dst_colorspace != colorspace;
    params = (encoder_filter_params){
        .dst_w = dst_w,
        .dst_h = dst_h,
        .dst_sw = dst_sw,
        .dst_full = dst_full_range,
        .colorspace = colorspace,
        .color_trc = image->color_trc,
        .color_primaries = image->color_primaries,
    };

    err = avformat_vulkan_avfilter_configure(enc->graph,
                                             device,
                                             libplacebo,
                                             image,
                                             colorspace,
                                             1,
                                             1,
                                             1,
                                             1,
                                             0,
                                             1,
                                             -1,
                                             force,
                                             init_encoder_libplacebo,
                                             &params);
    if (err < 0)
        return err;
    enc->dst_w = dst_w;
    enc->dst_h = dst_h;
    enc->dst_sw = dst_sw;
    enc->dst_full = dst_full_range;
    enc->dst_colorspace = colorspace;

    err = avformat_vulkan_avfilter_frame(enc->graph, image, AV_NOPTS_VALUE, 1, 1, 0, 0, out);
    if (err < 0)
        return err;
    if (!enc->logged) {
        enc->logged = 1;
        mlt_log_info(NULL,
                     "encoding Vulkan image %dx%d as %s\n",
                     image->width,
                     image->height,
                     av_get_pix_fmt_name(dst_sw));
    }
    return 0;
}

#else /* !HAVE_FFMPEG_VULKAN_QF */

avformat_vulkan_encoder *avformat_vulkan_encoder_new(void)
{
    return NULL;
}

void avformat_vulkan_encoder_close(avformat_vulkan_encoder *enc)
{
    (void) enc;
}

int avformat_vulkan_encoder_frame(avformat_vulkan_encoder *enc,
                                  struct AVBufferRef *device,
                                  int dst_w,
                                  int dst_h,
                                  int dst_sw_fmt,
                                  int dst_full_range,
                                  int dst_colorspace,
                                  mlt_vulkan_image *image,
                                  struct AVFrame **out)
{
    (void) enc;
    (void) device;
    (void) dst_w;
    (void) dst_h;
    (void) dst_sw_fmt;
    (void) dst_full_range;
    (void) dst_colorspace;
    (void) image;
    if (out)
        *out = NULL;
    return -1;
}

avformat_vulkan_avfilter *avformat_vulkan_avfilter_new(void)
{
    return NULL;
}

void avformat_vulkan_avfilter_close(avformat_vulkan_avfilter *self)
{
    (void) self;
}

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
                                       void *opaque)
{
    (void) self;
    (void) device;
    (void) filter;
    (void) image;
    (void) colorspace;
    (void) sar_num;
    (void) sar_den;
    (void) tb_num;
    (void) tb_den;
    (void) fps_num;
    (void) fps_den;
    (void) threads;
    (void) force;
    (void) init_filter;
    (void) opaque;
    return -1;
}

struct AVFilterGraph *avformat_vulkan_avfilter_graph(avformat_vulkan_avfilter *self)
{
    (void) self;
    return NULL;
}

struct AVFilterContext *avformat_vulkan_avfilter_ctx(avformat_vulkan_avfilter *self)
{
    (void) self;
    return NULL;
}

int avformat_vulkan_avfilter_frame(avformat_vulkan_avfilter *self,
                                   mlt_vulkan_image *image,
                                   int64_t pts,
                                   int sar_num,
                                   int sar_den,
                                   int interlaced,
                                   int top_field_first,
                                   struct AVFrame **out)
{
    (void) self;
    (void) image;
    (void) pts;
    (void) sar_num;
    (void) sar_den;
    (void) interlaced;
    (void) top_field_first;
    if (out)
        *out = NULL;
    return -1;
}

int avformat_vulkan_avfilter_run(const avformat_vulkan_avfilter_call *call,
                                 mlt_frame frame,
                                 uint8_t **image,
                                 mlt_image_format *format,
                                 int *width,
                                 int *height)
{
    (void) call;
    (void) frame;
    (void) image;
    (void) format;
    (void) width;
    (void) height;
    return 0;
}
#endif

int avformat_avfilter_is_vulkan(const char *name)
{
#if !HAVE_FFMPEG_VULKAN_QF
    (void) name;
    return 0;
#else
    size_t len;

    if (!name)
        return 0;
    len = strlen(name);
    return len > 7 && strcmp(name + len - 7, "_vulkan") == 0;
#endif
}
