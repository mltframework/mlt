/**
 * \file mlt_consumer.h
 * \brief abstraction for all consumer services
 * \see mlt_consumer_s
 *
 * Copyright (C) 2003-2026 Meltytech, LLC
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

#ifndef MLT_CONSUMER_H
#define MLT_CONSUMER_H

#include "mlt_events.h"
#include "mlt_export.h"
#include "mlt_service.h"
#include <pthread.h>

/** \brief Consumer abstract service class
 *
 * A consumer is a service that pulls audio and video from the connected
 * producers, filters, and transitions. Typically a consumer is used to
 * output audio and/or video to a device, file, or socket.
 *
 * \note Call init, start, stop, and close for a consumer on the same thread, without
 * overlapping calls. Listeners invoked during these operations must not call
 * start, stop, or close on the same consumer.
 *
 * \extends mlt_service_s
 * \properties \em rescale the scaling algorithm to pass on to all scaling
 * filters, defaults to "bilinear"
 * \properties \em buffer the number of frames to use in the asynchronous
 * render thread, defaults to 25
 * \properties \em prefill the number of frames to render before commencing
 * output when real_time <> 0, defaults to the size of buffer
 * \properties \em paused_prefill the number of forward frames to prefill in
 * the background while paused at rest (0 disables, clamped to buffer), defaults to 0
 * \properties \em paused_prefill_delay delay in milliseconds after pausing or
 * scrubbing before paused prefill begins, defaults to 500
 * \properties \em scrub_keyframe set non-zero while scrubbing paused video to
 * allow producers (such as avformat) to decode only the nearest preceding
 * keyframe instead of rolling forward through the GOP, defaults to 0
 * \properties \em drop_max the maximum number of consecutively dropped frames, defaults to 5
 * \properties \em frequency the audio sample rate to use in Hertz, defaults to 48000
 * \properties \em channels the number of audio channels to use, defaults to 2
 * \properties \em channel_layout the layout of the audio channels, defaults to auto.
 * other options include: mono, stereo, 5.1, 7.1, etc.
 * \properties \em real_time the asynchronous behavior: 1 (default) for asynchronous
 * with frame dropping, -1 for asynchronous without frame dropping, 0 to disable (synchronous)
 * \properties \em test_card the name of a resource to use as the test card, defaults to
 * environment variable MLT_TEST_CARD. If undefined, the hard-coded default test card is
 * white silence. A test card is what appears when nothing is produced.
 * \event \em consumer-frame-show Subclass implementations fire this immediately after showing a frame
 *   or when a frame should be shown (if audio-only consumer). The event data is a frame.
 * \event \em consumer-frame-render The base class fires this immediately before rendering a frame;
 *   the event data is a frame.
 * \event \em consumer-thread-create Override the implementation of creating and
 *   starting a thread by listening and responding to this (real_time 1 or -1 only).
 *   The event data is a pointer to mlt_event_data_thread.
 * \event \em consumer-thread-join Override the implementation of waiting and
 *   joining a terminated thread  by listening and responding to this (real_time 1 or -1 only).
 *   The event data is a pointer to mlt_event_data_thread.
 * \event \em consumer-thread-started The base class fires when beginning execution of a rendering thread.
 * \event \em consumer-thread-stopped The base class fires when a rendering thread has ended.
 * \event \em consumer-stopping This is fired when stop was requested, but before render threads are joined.
 * \event \em consumer-stopped This is fired when the subclass implementation calls mlt_consumer_stopped().
 * \properties \em fps video frames per second as floating point (read only)
 * \properties \em frame_rate_num the numerator of the video frame rate, overrides \p mlt_profile_s
 * \properties \em frame_rate_den the denominator of the video frame rate, overrides \p mlt_profile_s
 * \properties \em width the horizontal video resolution, overrides \p mlt_profile_s
 * \properties \em height the vertical video resolution, overrides \p mlt_profile_s
 * \properties \em progressive a flag that indicates if the video is interlaced
 * or progressive, overrides \p mlt_profile_s
 * \properties \em aspect_ratio the video sample (pixel) aspect ratio as floating point (read only)
 * \properties \em sample_aspect_num the numerator of the sample aspect ratio, overrides \p mlt_profile_s
 * \properties \em sample_aspect_den the denominator of the sample aspect ratio, overrides \p mlt_profile_s
 * \properties \em display_ratio the video frame aspect ratio as floating point (read only)
 * \properties \em display_aspect_num the numerator of the video frame aspect ratio, overrides \p mlt_profile_s
 * \properties \em display_aspect_den the denominator of the video frame aspect ratio, overrides \p mlt_profile_s
 * \properties \em priority the OS scheduling priority for the render threads when real_time is not 0.
 * \properties \em top_field_first when not progressive, whether interlace field order is top-field-first, defaults to 0.
 *   Set this to -1 if the consumer does not care about the field order.
 * \properties \em mlt_image_format the image format to request in rendering threads, defaults to yuv422
 * \properties \em mlt_audio_format the audio format to request in rendering threads, defaults to f32le
 * \properties \em audio_off set non-zero to disable audio processing
 * \properties \em video_off set non-zero to disable video processing
 * \properties \em playback_control enable consumer playback controls; default 0.
 * Set before connecting the producer; changing it while connected has no effect.
 * Stop the consumer and use mlt_consumer_connect(consumer, NULL) to disconnect
 * playback before reconnecting. Do not use the generic service connection or
 * disconnection functions while playback is connected.
 * \properties \em playback_speed playback rate when playback_control is enabled;
 * defaults to 1.0 and may be changed during playback (negative reverses, zero pauses).
 * Purge buffered frames after changing it. Changes are anchored to the last
 * consumer-frame-show position.
 * \properties \em playback_pitch pitch compensation method: off, auto, rubberband, or wsola;
 * auto tries rubberband, then wsola; explicit methods do not fall back.
 * May be changed during playback, defaults to off.
 * \properties \em playback_current_position read-only source position of the last frame
 * shown. Each shown frame also has a playback_position property containing its
 * source position, in frames relative to the source in point, or to the start
 * of the source if ignore_points is enabled.
 * \properties \em playback_seek_position write a source position to seek; each write
 * requests a seek, including repeated writes of the same value.
 * \properties \em drop_count the number of video frames not rendered since starting consumer
 * \properties \em color_range the color range as tv/mpeg (limited) or pc/jpeg (full); default is unset, which implies tv/mpeg
 * \properties \em color_trc the color transfer characteristic (gamma), default is unset, use mlt_color_trc string values
 * \properties \em mlt_color_trc the color transfer to use for internal processing, default is unset; use mlt_color_trc string values but only "linear" is implemented
 * \properties \em color_trc_off set to 1 when the consumer itself converts mlt_color_trc to color_trc, default is 0
 * \properties \em tonemapping the HDR-to-SDR tone mapping curve name to pass to color transform and GPU download services (e.g., "auto", "spline", "bt.2390", "bt.2446a", "hable", "mobius", "reinhard", "clip"), default is unset ("auto")
 * \properties \em deinterlacer the deinterlace algorithm to pass to deinterlace filters, defaults to "yadif"
 * \properties \em ante the shell command to run before rendering (DEPRECATED)
 * \properties \em post the shell command to run after rendering (DEPRECATED)
 * \envvar \em MLT_CONSUMER_ANTE_POST_ALLOWED If set to "1" (or any non-empty value other than "0"),
 *   allows the deprecated consumer properties \p ante and \p post to run shell commands.
 */

struct mlt_consumer_s
{
    /** A consumer is a service. */
    struct mlt_service_s parent;

    /** Start the consumer to pull frames (virtual function).
	 *
	 * \param mlt_consumer a consumer
	 * \return true if there was an error
	 */
    int (*start)(mlt_consumer);

    /** Stop the consumer (virtual function).
	 *
	 * \param mlt_consumer a consumer
	 * \return true if there was an error
	 */
    int (*stop)(mlt_consumer);

    /** Get whether the consumer is running or stopped (virtual function).
	 *
	 * \param mlt_consumer a consumer
	 * \return true if the consumer is stopped
	 */
    int (*is_stopped)(mlt_consumer);

    /** Purge the consumer of buffered data (virtual function).
	 *
	 * \param mlt_consumer a consumer
	 */
    void (*purge)(mlt_consumer);

    /** The destructor virtual function
	 *
	 * \param mlt_consumer a consumer
	 */
    void (*close)(mlt_consumer);

    void *local; /**< \private instance object */
    void *child; /**< \private the object of a subclass */
};

#define MLT_CONSUMER_SERVICE(consumer) (&(consumer)->parent)
#define MLT_CONSUMER_PROPERTIES(consumer) MLT_SERVICE_PROPERTIES(MLT_CONSUMER_SERVICE(consumer))

MLT_EXPORT int mlt_consumer_init(mlt_consumer self, void *child, mlt_profile profile);
MLT_EXPORT mlt_consumer mlt_consumer_new(mlt_profile profile);
MLT_EXPORT mlt_service mlt_consumer_service(mlt_consumer self);
MLT_EXPORT mlt_properties mlt_consumer_properties(mlt_consumer self);
MLT_EXPORT int mlt_consumer_connect(mlt_consumer self, mlt_service producer);
MLT_EXPORT int mlt_consumer_start(mlt_consumer self);
MLT_EXPORT void mlt_consumer_purge(mlt_consumer self);
MLT_EXPORT int mlt_consumer_put_frame(mlt_consumer self, mlt_frame frame);
MLT_EXPORT mlt_frame mlt_consumer_get_frame(mlt_consumer self);
MLT_EXPORT mlt_frame mlt_consumer_rt_frame(mlt_consumer self);
MLT_EXPORT int mlt_consumer_stop(mlt_consumer self);
MLT_EXPORT int mlt_consumer_is_stopped(mlt_consumer self);
MLT_EXPORT void mlt_consumer_stopped(mlt_consumer self);
MLT_EXPORT void mlt_consumer_close(mlt_consumer);
MLT_EXPORT mlt_position mlt_consumer_position(mlt_consumer);

#endif
