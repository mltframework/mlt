/**
 * \file mlt_transition.c
 * \brief abstraction for all transition services
 * \see mlt_transition_s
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

#include "mlt_transition.h"
#include "mlt_frame.h"
#include "mlt_log.h"
#include "mlt_producer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Forward references */

static int transition_get_frame(mlt_service self, mlt_frame_ptr frame, int index);

/** Initialize a new transition.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param child the object of a subclass
 * \return true on error
 */

int mlt_transition_init(mlt_transition self, void *child)
{
    mlt_service service = &self->parent;
    memset(self, 0, sizeof(struct mlt_transition_s));
    self->child = child;
    if (mlt_service_init(service, self) == 0) {
        mlt_properties properties = MLT_TRANSITION_PROPERTIES(self);

        service->get_frame = transition_get_frame;
        service->close = (mlt_destructor) mlt_transition_close;
        service->close_object = self;
        pthread_mutex_init(&self->mutex, NULL);

        mlt_properties_set(properties, "mlt_type", "transition");
        mlt_properties_set_position(properties, "in", 0);
        mlt_properties_set_position(properties, "out", 0);
        mlt_properties_set_int(properties, "a_track", 0);
        mlt_properties_set_int(properties, "b_track", 1);

        return 0;
    }
    return 1;
}

/** Create and initialize a new transition.
 *
 * \public \memberof mlt_transition_s
 * \return a new transition
 */

mlt_transition mlt_transition_new()
{
    mlt_transition self = calloc(1, sizeof(struct mlt_transition_s));
    if (self != NULL)
        mlt_transition_init(self, NULL);
    return self;
}

/** Get the service class interface.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the service class
 * \see MLT_TRANSITION_SERVICE
 */

mlt_service mlt_transition_service(mlt_transition self)
{
    return self != NULL ? &self->parent : NULL;
}

/** Get the properties interface.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the transition's properties
 * \see MLT_TRANSITION_PROPERTIES
 */

mlt_properties mlt_transition_properties(mlt_transition self)
{
    return MLT_TRANSITION_PROPERTIES(self);
}

/** Connect a transition with a producer's a and b tracks.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param producer a producer
 * \param a_track the track index of the first input
 * \param b_track the track index of the second input
 * \return true on error
 */

int mlt_transition_connect(mlt_transition self, mlt_service producer, int a_track, int b_track)
{
    int ret = mlt_service_connect_producer(&self->parent, producer, a_track);
    if (ret == 0) {
        mlt_properties properties = MLT_TRANSITION_PROPERTIES(self);
        self->producer = producer;
        mlt_properties_set_int(properties, "a_track", a_track);
        mlt_properties_set_int(properties, "b_track", b_track);
    }
    return ret;
}

/** Set the starting and ending time for when the transition is active.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param in the starting time
 * \param out the ending time
 */

void mlt_transition_set_in_and_out(mlt_transition self, mlt_position in, mlt_position out)
{
    mlt_properties properties = MLT_TRANSITION_PROPERTIES(self);
    mlt_properties_set_position(properties, "in", in);
    mlt_properties_set_position(properties, "out", out);
}

/** Change the track indices of a transition.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param a_track the track index of the first input
 * \param b_track the track index of the second input
 */

void mlt_transition_set_tracks(mlt_transition self, int a_track, int b_track)
{
    mlt_properties_set_int(MLT_TRANSITION_PROPERTIES(self), "a_track", a_track);
    mlt_properties_set_int(MLT_TRANSITION_PROPERTIES(self), "b_track", b_track);
    pthread_mutex_lock(&self->mutex);
    free(self->frames);
    self->frames = NULL;
    pthread_mutex_unlock(&self->mutex);
}

/** Get the index of the a track.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the 0-based index of the track of the first producer
 */

int mlt_transition_get_a_track(mlt_transition self)
{
    return mlt_properties_get_int(MLT_TRANSITION_PROPERTIES(self), "a_track");
}

/** Get the index of the b track.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the 0-based index of the track of the second producer
 */

int mlt_transition_get_b_track(mlt_transition self)
{
    return mlt_properties_get_int(MLT_TRANSITION_PROPERTIES(self), "b_track");
}

/** Get the in point.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the starting time
 */

mlt_position mlt_transition_get_in(mlt_transition self)
{
    return mlt_properties_get_position(MLT_TRANSITION_PROPERTIES(self), "in");
}

/** Get the out point.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the ending time
 */

mlt_position mlt_transition_get_out(mlt_transition self)
{
    return mlt_properties_get_position(MLT_TRANSITION_PROPERTIES(self), "out");
}

/** Get the duration.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \return the duration or zero if unlimited
 */

mlt_position mlt_transition_get_length(mlt_transition self)
{
    mlt_properties properties = MLT_SERVICE_PROPERTIES(&self->parent);
    mlt_position in = mlt_properties_get_position(properties, "in");
    mlt_position out = mlt_properties_get_position(properties, "out");
    return (out > 0) ? (out - in + 1) : 0;
}

/** Get the position within the transition.
 *
 * The position is relative to the in point.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param frame a frame
 * \return the position
 */

mlt_position mlt_transition_get_position(mlt_transition self, mlt_frame frame)
{
    mlt_position in = mlt_transition_get_in(self);
    mlt_position position = mlt_frame_get_position(frame);
    return position - in;
}

/** Get the percent complete.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param frame a frame
 * \return the progress in the range 0.0 to 1.0
 */

double mlt_transition_get_progress(mlt_transition self, mlt_frame frame)
{
    double progress = 0;
    mlt_position in = mlt_transition_get_in(self);
    mlt_position out = mlt_transition_get_out(self);

    if (out == 0) {
        // If always active, use the frame's producer
        mlt_producer producer = mlt_frame_get_original_producer(frame);
        if (producer) {
            in = mlt_producer_get_in(producer);
            out = mlt_producer_get_out(producer);
        }
    }
    if (out != 0) {
        if (in == out) {
            // Special case for one frame transition
            progress = 0.5;
        } else {
            mlt_position position = mlt_frame_get_position(frame);
            progress = (double) (position - in) / (double) (out - in + 1);
        }
    }
    return progress;
}

/** Get the second field incremental progress.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param frame a frame
 * \return the progress increment in the range 0.0 to 1.0
 */

double mlt_transition_get_progress_delta(mlt_transition self, mlt_frame frame)
{
    double progress = 0;
    mlt_position in = mlt_transition_get_in(self);
    mlt_position out = mlt_transition_get_out(self);

    if (out == 0) {
        // If always active, use the frame's producer
        mlt_producer producer = mlt_frame_get_original_producer(frame);
        if (producer) {
            in = mlt_producer_get_in(producer);
            out = mlt_producer_get_out(producer);
        }
    }
    if (out != 0) {
        mlt_position position = mlt_frame_get_position(frame);
        double length = out - in + 1;
        double x = (double) (position - in) / length;
        double y = (double) (position + 1 - in) / length;
        progress = (y - x) / 2.0;
    }
    return progress;
}

/** Process the frame.
 *
 * If we have no process method (unlikely), we simply return the a_frame unmolested.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 * \param a_frame a frame from the first producer
 * \param b_frame a frame from the second producer
 * \return a frame
 */

mlt_frame mlt_transition_process(mlt_transition self, mlt_frame a_frame, mlt_frame b_frame)
{
    if (self->process == NULL)
        return a_frame;
    else
        return self->process(self, a_frame, b_frame);
}

static int get_image_a(mlt_frame a_frame,
                       uint8_t **image,
                       mlt_image_format *format,
                       int *width,
                       int *height,
                       int writable)
{
    mlt_transition self = mlt_frame_pop_service(a_frame);
    mlt_properties a_props = MLT_FRAME_PROPERTIES(a_frame);

    // All transitions get scaling
    const char *rescale = mlt_properties_get(a_props, "consumer.rescale");
    if (!rescale || !strcmp(rescale, "none"))
        mlt_properties_set(a_props, "consumer.rescale", "nearest");

    // Ensure sane aspect ratio
    if (mlt_frame_get_aspect_ratio(a_frame) == 0.0)
        mlt_frame_set_aspect_ratio(a_frame,
                                   mlt_profile_sar(
                                       mlt_service_profile(MLT_TRANSITION_SERVICE(self))));

    return mlt_frame_get_image(a_frame, image, format, width, height, writable);
}

static int get_image_b(mlt_frame b_frame,
                       uint8_t **image,
                       mlt_image_format *format,
                       int *width,
                       int *height,
                       int writable)
{
    mlt_transition self = mlt_frame_pop_service(b_frame);
    mlt_frame a_frame = mlt_frame_pop_frame(b_frame);
    mlt_properties a_props = MLT_FRAME_PROPERTIES(a_frame);
    mlt_properties b_props = MLT_FRAME_PROPERTIES(b_frame);

    // Set scaling from A frame if not already provided.
    if (!mlt_properties_get(b_props, "consumer.rescale")) {
        const char *rescale = mlt_properties_get(a_props, "consumer.rescale");
        if (!rescale || !strcmp(rescale, "none"))
            rescale = "nearest";
        mlt_properties_set(b_props, "consumer.rescale", rescale);
    }

    // Ensure sane aspect ratio
    if (mlt_frame_get_aspect_ratio(b_frame) == 0.0)
        mlt_frame_set_aspect_ratio(b_frame,
                                   mlt_profile_sar(
                                       mlt_service_profile(MLT_TRANSITION_SERVICE(self))));

    mlt_properties_copy(b_props, a_props, "consumer.");

    return mlt_frame_get_image(b_frame, image, format, width, height, writable);
}

static int frame_is_fx_cut(mlt_frame frame, int type)
{
    return type == 1 && mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "fx_cut");
}

static int frame_is_fx_cut_dummy(mlt_frame frame, int type)
{
    mlt_properties props = MLT_FRAME_PROPERTIES(frame);
    if (!mlt_properties_get_int(props, "fx_cut"))
        return 0;
    return type == 1 || !mlt_properties_get_int(props, "_fx_cut_has_audio");
}

static int frame_is_visible_picture(mlt_frame frame, int type, int (*invalid)(mlt_frame))
{
    return frame && MLT_FRAME_PROPERTIES(frame)->local && !invalid(frame)
           && !frame_is_fx_cut(frame, type)
           && !(mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "hide") & type);
}

/** Route \p picture through \p fx and hide the dummy. No-op if already hidden. */
static void wrap_fx_cut(mlt_frame picture, mlt_frame fx)
{
    int fx_hide = mlt_properties_get_int(MLT_FRAME_PROPERTIES(fx), "hide");
    if (fx_hide & 1)
        return;
    mlt_frame_push_image_with_fx_cut(picture, fx);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(fx), "hide", fx_hide | 1);
}

/** Wrap each fx_cut onto the accumulated visible result below it.
 *
 * Walk physical indices through B so reverse_order does not matter. A visible
 * video between A and a later cut becomes the wrap target (and stacks the
 * previous picture underneath) so the cut filters all lower-index tracks, not
 * only hunted A. B itself is not accumulated — it is the overlay. Hide on the
 * dummy prevents a second wrap from an outer transition.
 */
static void apply_fx_cuts(
    mlt_transition self, int a_frame, int b_frame, int type, int (*invalid)(mlt_frame))
{
    mlt_frame picture = self->frames[a_frame];
    if (!frame_is_visible_picture(picture, type, invalid))
        return;
    for (int i = a_frame + 1; i <= b_frame; i++) {
        mlt_frame f = self->frames[i];
        if (!f || !MLT_FRAME_PROPERTIES(f)->local)
            continue;
        if (frame_is_fx_cut(f, type))
            wrap_fx_cut(picture, f);
        else if (i < b_frame && frame_is_visible_picture(f, type, invalid)) {
            mlt_frame_prepend_image_from_service(f, picture);
            picture = f;
        }
    }
}

static void process_transition_pair(mlt_transition self,
                                    mlt_frame_ptr frame,
                                    mlt_frame a_frame_ptr,
                                    mlt_frame b_frame_ptr,
                                    int type,
                                    int active)
{
    if (!a_frame_ptr || !MLT_FRAME_PROPERTIES(a_frame_ptr)->local || !b_frame_ptr
        || !MLT_FRAME_PROPERTIES(b_frame_ptr)->local)
        return;

    int a_hide = mlt_properties_get_int(MLT_FRAME_PROPERTIES(a_frame_ptr), "hide");
    int b_hide = mlt_properties_get_int(MLT_FRAME_PROPERTIES(b_frame_ptr), "hide");

    if (frame_is_fx_cut(a_frame_ptr, type) || frame_is_fx_cut(b_frame_ptr, type))
        return;

    if (!active || (a_hide & type) || (b_hide & type))
        return;

    // Add hooks for pre-processing frames
    mlt_frame_push_service(a_frame_ptr, self);
    mlt_frame_push_get_image(a_frame_ptr, get_image_a);
    mlt_frame_push_frame(b_frame_ptr, a_frame_ptr);
    mlt_frame_push_service(b_frame_ptr, self);
    mlt_frame_push_get_image(b_frame_ptr, get_image_b);

    // Process the transition
    *frame = mlt_transition_process(self, a_frame_ptr, b_frame_ptr);

    // We need to ensure that the tractor doesn't consider this frame for output
    if (*frame == a_frame_ptr)
        b_hide |= type;
    else
        a_hide |= type;

    mlt_properties_set_int(MLT_FRAME_PROPERTIES(a_frame_ptr), "hide", a_hide);
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(b_frame_ptr), "hide", b_hide);
}

/** Get a frame from a transition.

	The logic is complex here. A transition is typically applied to frames on the a and
	b tracks specified in the connect method above and only if both contain valid info
	for the transition type (this is either audio or image).

	However, the fixed a_track may not always contain data of the correct type, eg:
<pre>
	+---------+                               +-------+
	|c1       |                               |c5     | <-- A(0,1) <-- B(0,2) <-- get frame
	+---------+                     +---------+-+-----+        |          |
	                                |c4         |       <------+          |
	         +----------+-----------+-+---------+                         |
	         |c2        |c3           |                 <-----------------+
	         +----------+-------------+
</pre>
	During the overlap of c1 and c2, there is nothing for the A transition to do, so this
	results in a no operation, but B is triggered. During the overlap of c2 and c3, again,
	the A transition is inactive and because the B transition is pointing at track 0,
	it too would be inactive. This isn't an ideal situation - it's better if the B
	transition simply treats the frames from c3 as though they're the a track.

	For this to work, we cache all frames coming from all tracks between the a and b
	tracks.  Before we process, we determine that the b frame contains something of the
	right type and then we determine which frame to use as the a frame (selecting a
	matching frame from a_track to b_track - 1). If both frames contain data of the
	correct type, we process the transition.

	This method is invoked for each track and we return the cached frames as needed.
	We clear the cache only when the requested frame is flagged as a 'last_track' frame.

 * \private \memberof mlt_transition_s
 * \param service a service
 * \param[out] frame a frame by reference
 * \param index 0-based track index
 * \return true on error
 */

static int transition_get_frame(mlt_service service, mlt_frame_ptr frame, int index)
{
    int error = 0;
    mlt_transition self = service->child;

    mlt_properties properties = MLT_TRANSITION_PROPERTIES(self);

    int accepts_blanks = mlt_properties_get_int(properties, "accepts_blanks");
    int a_track = mlt_properties_get_int(properties, "a_track");
    int b_track = mlt_properties_get_int(properties, "b_track");
    mlt_position in = mlt_properties_get_position(properties, "in");
    mlt_position out = mlt_properties_get_position(properties, "out");
    int always_active = mlt_properties_get_int(properties, "always_active");
    int type = mlt_properties_get_int(properties, "_transition_type");
    int reverse_order = 0;

    // Ensure that we have the correct order
    if (a_track > b_track) {
        reverse_order = 1;
        a_track = b_track;
        b_track = mlt_properties_get_int(properties, "a_track");
    }
    a_track = a_track < 0 ? 0 : a_track;
    b_track = b_track < 0 ? 0 : b_track;

    // Only act on this operation once per multitrack iteration from the tractor
    pthread_mutex_lock(&self->mutex);
    if (!self->held) {
        int active = 0;
        int i = 0;
        int a_frame = a_track;
        int b_frame = b_track;
        mlt_position position;
        int (*invalid)(mlt_frame) = type == 1 ? mlt_frame_is_test_card : mlt_frame_is_test_audio;

        // Initialise temporary store. The track properties may change on another
        // thread without mlt_transition_set_tracks(), so always ensure the cache
        // is large enough for the tracks read above.
        if (self->frames == NULL
            || mlt_properties_get_int(properties, "_frames_size") < b_track + 1) {
            free(self->frames);
            self->frames = calloc(b_track + 1, sizeof(mlt_frame));
            mlt_properties_set_int(properties, "_frames_size", self->frames ? b_track + 1 : 0);
        }
        if (self->frames == NULL) {
            pthread_mutex_unlock(&self->mutex);
            return mlt_service_get_frame(self->producer, frame, index);
        }

        // Get all frames between a and b
        for (i = a_track; i <= b_track; i++)
            mlt_service_get_frame(self->producer, &self->frames[i], i);

        // Remember the range cached for this iteration
        mlt_properties_set_int(properties, "_frames_a", a_track);
        mlt_properties_set_int(properties, "_frames_b", b_track);

        // We're holding these frames until the last_track frame property is received
        self->held = 1;

        // When we need to locate the a_frame
        switch (type) {
        case 1:
        case 2:
            // Some transitions (esp. audio) may accept blank frames
            active = accepts_blanks;

            // If we're not active then...
            if (!active) {
                // Hunt for the a_frame, skipping invalid, fx_cut, and hidden frames
                while (a_frame <= b_frame) {
                    mlt_properties a_props = MLT_FRAME_PROPERTIES(self->frames[a_frame]);
                    if (!invalid(self->frames[a_frame])
                        && !frame_is_fx_cut_dummy(self->frames[a_frame], type)
                        && !(mlt_properties_get_int(a_props, "hide") & type))
                        break;
                    a_frame++;
                }

                // Determine if we're active now
                // fx_cut is not composited; apply_fx_cuts wraps it
                active = a_frame != b_frame && !invalid(self->frames[b_frame])
                         && !frame_is_fx_cut_dummy(self->frames[b_frame], type);
            }
            break;

        default:
            mlt_log(service, MLT_LOG_ERROR, "invalid transition type\n");
            break;
        }

        // Now handle the non-always active case
        if (active && !always_active && a_frame <= b_track) {
            // For non-always-active transitions, we need the current position of the a frame
            position = mlt_frame_get_position(self->frames[a_frame]);

            // If a is in range, we're active
            active = position >= in && (out == 0 || position <= out);
        }

        // Finally, process the a and b frames
        if (!mlt_properties_get_int(MLT_TRANSITION_PROPERTIES(self), "disable")
            && a_frame <= b_track) {
            apply_fx_cuts(self, a_frame, b_frame, type, invalid);
            int frame_nb = (!reverse_order && a_frame <= b_track) ? a_frame : b_frame;
            mlt_frame a_frame_ptr = self->frames[frame_nb];
            frame_nb = (!reverse_order || a_frame > b_track) ? b_frame : a_frame;
            mlt_frame b_frame_ptr = self->frames[frame_nb];
            process_transition_pair(self, frame, a_frame_ptr, b_frame_ptr, type, active);
        }
    }

    // Obtain the frame from the cache or the producer we're attached to.
    // Use the range that was actually cached since the track properties may
    // have changed during this iteration.
    if (self->frames && index >= mlt_properties_get_int(properties, "_frames_a")
        && index <= mlt_properties_get_int(properties, "_frames_b")
        && index < mlt_properties_get_int(properties, "_frames_size") && self->frames[index])
        *frame = self->frames[index];
    else
        error = mlt_service_get_frame(self->producer, frame, index);

    // Determine if that was the last track
    if (!error && *frame) {
        self->held = !mlt_properties_get_int(MLT_FRAME_PROPERTIES(*frame), "last_track");
    }

    pthread_mutex_unlock(&self->mutex);
    return error;
}

/** Close and destroy the transition.
 *
 * \public \memberof mlt_transition_s
 * \param self a transition
 */

void mlt_transition_close(mlt_transition self)
{
    if (self != NULL && mlt_properties_dec_ref(MLT_TRANSITION_PROPERTIES(self)) <= 0) {
        self->parent.close = NULL;
        if (self->close != NULL) {
            self->close(self);
        } else {
            mlt_service_close(&self->parent);
            free(self->frames);
            pthread_mutex_destroy(&self->mutex);
            free(self);
        }
    }
}
