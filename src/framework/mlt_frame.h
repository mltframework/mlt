/**
 * \file mlt_frame.h
 * \brief interface for all frame classes
 * \see mlt_frame_s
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

#ifndef MLT_FRAME_H
#define MLT_FRAME_H

#include "mlt_audio.h"
#include "mlt_deque.h"
#include "mlt_export.h"
#include "mlt_image.h"
#include "mlt_properties.h"
#include "mlt_service.h"

/** Callback function to get video data.
 *
 */

typedef int (*mlt_get_image)(mlt_frame self,
                             uint8_t **buffer,
                             mlt_image_format *format,
                             int *width,
                             int *height,
                             int writable);

/** Callback function to get audio data.
 *
 */

typedef int (*mlt_get_audio)(mlt_frame self,
                             void **buffer,
                             mlt_audio_format *format,
                             int *frequency,
                             int *channels,
                             int *samples);

/** Callback function to convert image format.
 *
 * Registered converters are tried in order. Return non-zero to indicate the
 * conversion was not handled so the next registered converter will be tried.
 */
typedef int (*mlt_convert_image)(mlt_frame self,
                                 uint8_t **image,
                                 mlt_image_format *input,
                                 mlt_image_format output);

/** Callback function to deep-clone a GPU or private image onto another frame.
 *
 * Modules register callbacks on \p mlt_global_properties() under
 * "mlt.clone.vulkan" or "mlt.clone.private.<subtype>".
 * Return 0 on success, non-zero on failure.
 */
typedef int (*mlt_clone_image)(mlt_frame dst, mlt_frame src);

/** \brief Frame class
 *
 * The frame is the primary data object that gets passed around to and through services.
 *
 * \extends mlt_properties
 * \properties \em test_image set if the frame holds a "test card" image
 * \properties \em get_image_error set when \p mlt_frame_get_image substituted
 * the test card because a real picture's callback failed, or the frame lost
 * its image callback. A clip with no picture sets \p test_image beforehand
 * and leaves this unset, so its checkerboard still shows and still
 * composites as transparent.
 * \properties \em test_audio set if the frame holds "test card" audio
 * \properties \em _producer holds a reference to the frame's end producer
 * \properties \em _speed the current speed of the producer that generated the frame
 * \properties \em _position the position of the frame
 * \properties \em meta.* holds metadata
 * \properties \em hide set to 1 to hide the video, 2 to mute the audio
 * \properties \em last_track a flag to indicate an end-of-tracks frame
 * \properties \em previous \em frame a reference to the unfiltered preceding frame
 * (no speed factor applied, only available when \em _need_previous_next is set on the producer)
 * \properties \em next \em frame a reference to the unfiltered following frame
 * (no speed factor applied, only available when \em _need_previous_next is set on the producer)
 * \properties \em colorspace the standard for the YUV coefficients
 * \properties \em force_full_luma luma range handling: 1 for full range, 0 for scaling (DEPRECATED)
 * \properties \em color_trc the color transfer characteristic (gamma)
 * \properties \em audio_frequency the sample rate of the audio
 * \properties \em audio_channels the number of audio channels
 * \properties \em audio_samples the number of audio samples
 * \properties \em audio_format the mlt_audio_format for the audio on this frame
 * \properties \em format the mlt_image_format of the image on this frame
 * \properties \em width the horizontal resolution of the image
 * \properties \em height the vertical resolution of the image
 * \properties \em aspect_ratio the sample aspect ratio of the image
 * \properties \em full_range set if the video is full range - only applies to Y'CbCr
 * \properties \em meta.playlist.clip_position mlt_playlist sets this property
 * to the time position of this frame's clip in the playlist
 * \properties \em meta.playlist.clip_length mlt_playlist sets this property to
 * the playlist index of this frame's clip in the playlist
 */

struct mlt_frame_s
{
    struct mlt_properties_s parent; /**< \private A frame extends properties. */

    /** Image format conversion dispatcher (read-only after init).
	 * Always set to mlt_frame_convert_image by mlt_frame_init().
	 * Do not set this field directly; use mlt_frame_prepend_convert_image() instead.
	 * \param self a frame
	 * \param[in,out] image a buffer of image data
	 * \param[in,out] input the image format of supplied image data
	 * \param output the image format to which to convert
	 * \return true if error
	 */
    int (*convert_image)(mlt_frame self,
                         uint8_t **image,
                         mlt_image_format *input,
                         mlt_image_format output);

    /** Convert the audio format (callback function).
	 * \param self a frame
	 * \param[in,out] audio a buffer of audio data
	 * \param[in,out] input the audio format of supplied data
	 * \param output the audio format to which to convert
	 * \return true if error
	 */
    int (*convert_audio)(mlt_frame self,
                         void **audio,
                         mlt_audio_format *input,
                         mlt_audio_format output);

    mlt_deque stack_image;   /**< \private the image processing stack of operations and data */
    mlt_deque stack_audio;   /**< \private the audio processing stack of operations and data */
    mlt_deque stack_service; /**< \private a general purpose data stack */
    int is_processing; /**< \private indicates if a frame is or was processed by the parallel consumer */
};

#define MLT_FRAME_PROPERTIES(frame) (&(frame)->parent)
#define MLT_FRAME_SERVICE_STACK(frame) ((frame)->stack_service)
#define MLT_FRAME_IMAGE_STACK(frame) ((frame)->stack_image)
#define MLT_FRAME_AUDIO_STACK(frame) ((frame)->stack_audio)

MLT_EXPORT mlt_frame mlt_frame_init(mlt_service service);
MLT_EXPORT mlt_properties mlt_frame_properties(mlt_frame self);
MLT_EXPORT int mlt_frame_is_test_card(mlt_frame self);
MLT_EXPORT int mlt_frame_is_test_audio(mlt_frame self);
MLT_EXPORT double mlt_frame_get_aspect_ratio(mlt_frame self);
MLT_EXPORT int mlt_frame_set_aspect_ratio(mlt_frame self, double value);
MLT_EXPORT mlt_position mlt_frame_get_position(mlt_frame self);
MLT_EXPORT mlt_position mlt_frame_original_position(mlt_frame self);
MLT_EXPORT int mlt_frame_set_position(mlt_frame self, mlt_position value);
MLT_EXPORT int mlt_frame_set_image(mlt_frame self, uint8_t *image, int size, mlt_destructor destroy);
MLT_EXPORT int mlt_frame_set_alpha(mlt_frame self, uint8_t *alpha, int size, mlt_destructor destroy);
MLT_EXPORT void mlt_frame_replace_image(
    mlt_frame self, uint8_t *image, mlt_image_format format, int width, int height);
MLT_EXPORT int mlt_frame_get_image(mlt_frame self,
                                   uint8_t **buffer,
                                   mlt_image_format *format,
                                   int *width,
                                   int *height,
                                   int writable);
MLT_EXPORT uint8_t *mlt_frame_get_alpha(mlt_frame self);
MLT_EXPORT uint8_t *mlt_frame_get_alpha_size(mlt_frame self, int *size);
MLT_EXPORT int mlt_frame_get_audio(mlt_frame self,
                                   void **buffer,
                                   mlt_audio_format *format,
                                   int *frequency,
                                   int *channels,
                                   int *samples);
MLT_EXPORT int mlt_frame_set_audio(
    mlt_frame self, void *buffer, mlt_audio_format, int size, mlt_destructor);
MLT_EXPORT unsigned char *mlt_frame_get_waveform(mlt_frame self, int w, int h);
MLT_EXPORT int mlt_frame_push_get_image(mlt_frame self, mlt_get_image get_image);
MLT_EXPORT mlt_get_image mlt_frame_pop_get_image(mlt_frame self);
MLT_EXPORT int mlt_frame_push_frame(mlt_frame self, mlt_frame that);
MLT_EXPORT mlt_frame mlt_frame_pop_frame(mlt_frame self);
MLT_EXPORT int mlt_frame_push_service(mlt_frame self, void *that);
MLT_EXPORT void *mlt_frame_pop_service(mlt_frame self);
MLT_EXPORT int mlt_frame_push_service_int(mlt_frame self, int that);
MLT_EXPORT int mlt_frame_pop_service_int(mlt_frame self);
MLT_EXPORT int mlt_frame_push_audio(mlt_frame self, void *that);
MLT_EXPORT void *mlt_frame_pop_audio(mlt_frame self);
MLT_EXPORT int mlt_frame_prepend_image_from_service(mlt_frame self, mlt_frame source);
MLT_EXPORT int mlt_frame_push_image_with_fx_cut(mlt_frame self, mlt_frame fx);
MLT_EXPORT mlt_deque mlt_frame_service_stack(mlt_frame self);
MLT_EXPORT mlt_producer mlt_frame_get_original_producer(mlt_frame self);
MLT_EXPORT void mlt_frame_close(mlt_frame self);
MLT_EXPORT mlt_properties mlt_frame_unique_properties(mlt_frame self, mlt_service service);
MLT_EXPORT mlt_properties mlt_frame_get_unique_properties(mlt_frame self, mlt_service service);
MLT_EXPORT void mlt_frame_append_convert_image(mlt_frame self, mlt_convert_image convert);
MLT_EXPORT void mlt_frame_prepend_convert_image(mlt_frame self, mlt_convert_image convert);
MLT_EXPORT int mlt_frame_has_convert_image(mlt_frame self);
MLT_EXPORT int mlt_frame_convert_image(mlt_frame self,
                                       uint8_t **image,
                                       mlt_image_format *format,
                                       mlt_image_format output);
MLT_EXPORT int mlt_frame_next_convert_image(mlt_frame self,
                                            uint8_t **image,
                                            mlt_image_format *format,
                                            mlt_image_format output);
MLT_EXPORT void mlt_frame_copy_convert_image(mlt_frame dst, mlt_frame src);
MLT_EXPORT void mlt_frame_merge_convert_image(mlt_frame dst, mlt_frame src);
MLT_EXPORT int mlt_frame_get_resize_alpha(mlt_frame self, int *value);
MLT_EXPORT void mlt_frame_set_resize_alpha(mlt_frame self, int is_set, int value);
MLT_EXPORT mlt_frame mlt_frame_clone(mlt_frame self, int is_deep);
MLT_EXPORT mlt_frame mlt_frame_clone_audio(mlt_frame self, int is_deep);
MLT_EXPORT mlt_frame mlt_frame_clone_image(mlt_frame self, int is_deep);

/* convenience functions */
MLT_EXPORT void mlt_frame_write_ppm(mlt_frame frame);

/** This macro scales RGB into the YUV gamut - y is scaled by 219/255 and uv by 224/255. */
#define RGB2YUV_601_SCALED(r, g, b, y, u, v) \
    y = ((263 * r + 516 * g + 100 * b) >> 10) + 16; \
    u = ((-152 * r - 300 * g + 450 * b) >> 10) + 128; \
    v = ((450 * r - 377 * g - 73 * b) >> 10) + 128;
/** This macro scales RGB into the YUV gamut - uv is scaled by 224/255 (y unused). */
#define RGB2UV_601_SCALED(r, g, b, u, v) \
    u = ((-152 * r - 300 * g + 450 * b) >> 10) + 128; \
    v = ((450 * r - 377 * g - 73 * b) >> 10) + 128;

/** This macro scales YUV up into the full gamut of the RGB color space. */
#define YUV2RGB_601_SCALED(y, u, v, r, g, b) \
    r = ((1192 * (y - 16) + 1634 * (v - 128)) >> 10); \
    g = ((1192 * (y - 16) - 832 * (v - 128) - 401 * (u - 128)) >> 10); \
    b = ((1192 * (y - 16) + 2066 * (u - 128)) >> 10); \
    r = r < 0 ? 0 : r > 255 ? 255 : r; \
    g = g < 0 ? 0 : g > 255 ? 255 : g; \
    b = b < 0 ? 0 : b > 255 ? 255 : b;

#endif
