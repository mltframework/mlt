/**
 * \file mlt_consumer.c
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

#include "mlt_consumer.h"
#include "mlt_animation.h"
#include "mlt_chain.h"
#include "mlt_factory.h"
#include "mlt_frame.h"
#include "mlt_link.h"
#include "mlt_log.h"
#include "mlt_producer.h"
#include "mlt_profile.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _MSC_VER
#include <gettimeofday.h>
#else
#include <sys/time.h>
#endif

/** Define this if you want an automatic deinterlace (if necessary) when the
 * consumer's producer is not running at normal speed.
 */
#undef DEINTERLACE_ON_NOT_NORMAL_SPEED

/** This is not the ideal place for this, but it is needed by VDPAU as well.
 */
MLT_EXPORT pthread_mutex_t mlt_sdl_mutex = PTHREAD_MUTEX_INITIALIZER;

/** Determine whether the "ante" and "post" consumer properties are permitted
 * to be executed via system().
 *
 * SECURITY: The "ante" and "post" properties can run arbitrary shell
 * commands. These properties can be set merely by loading an MLT XML
 * document (e.g. a <consumer> element's attributes), which means that
 * opening an untrusted .mlt file could otherwise result in arbitrary
 * command execution with no explicit action by the user beyond rendering
 * or previewing the file. To prevent this, execution of these commands is
 * disabled by default. An application that intentionally relies on this
 * feature (e.g. its own trusted, locally authored profiles/scripts) can
 * opt in by setting the environment variable MLT_CONSUMER_ANTE_POST_ALLOWED
 * to "1" (or any non-empty value other than "0").
 *
 * \return 1 if execution of ante/post commands is permitted, 0 otherwise
 */

static int ante_post_commands_allowed()
{
    const char *e = getenv("MLT_CONSUMER_ANTE_POST_ALLOWED");
    return e && e[0] && strcmp(e, "0") != 0;
}

/** mlt_frame_s::is_processing can not be made atomic, so protect it with a mutex.
 */
MLT_EXPORT pthread_mutex_t mlt_frame_processing_mutex = PTHREAD_MUTEX_INITIALIZER;

enum {
    playback_dirty = 1 << 0,
    playback_seek = 1 << 1,
    playback_length = 1 << 2,
};

enum {
    playback_wakeup_started = 1 << 0,
    playback_wakeup_pending = 1 << 1,
    playback_wakeup_stop = 1 << 2,
};

/** \brief private members of mlt_consumer */

typedef struct
{
    int real_time;
    atomic_int ahead;
    int preroll;
    mlt_image_format image_format;
    mlt_audio_format audio_format;
    mlt_deque queue;
    void *ahead_thread;
    pthread_mutex_t queue_mutex;
    pthread_cond_t queue_cond;
    pthread_mutex_t put_mutex;
    pthread_cond_t put_cond;
    mlt_frame put;
    int put_active;
    mlt_event event_listener;
    mlt_position position;
    pthread_mutex_t position_mutex;
    atomic_int is_purge;
    int aud_counter;
    double fps;
    int channels;
    int frequency;
    atomic_int speed;
    /* additional fields added for the parallel work queue */
    mlt_deque worker_threads;
    pthread_mutex_t done_mutex;
    pthread_cond_t done_cond;
    int consecutive_dropped;
    int consecutive_rendered;
    int process_head;
    atomic_int started;
    pthread_t *threads; /**< used to deallocate all threads */
    /* paused read-ahead prefill state (protected by queue_mutex) */
    int paused_prefill_requested;
    int paused_prefill_active;
    int paused_prefill_handoff;
    atomic_int paused_prefill_ready;
    pthread_mutex_t prefill_ready_mutex;
    mlt_position paused_prefill_start;
    mlt_position paused_prefill_next;
    mlt_chain playback_chain;
    mlt_link playback_link;
    mlt_producer playback_source;
    double playback_source_duration;
    double playback_speed;
    atomic_int playback_pending;
    pthread_mutex_t playback_wakeup_mutex;
    pthread_mutex_t playback_queue_start_mutex;
    pthread_cond_t playback_wakeup_cond;
    pthread_t playback_wakeup_thread;
    int playback_wakeup_state;
} consumer_private;

extern void mlt_producer_set_prefill_position(mlt_producer self, mlt_position position);
extern void mlt_producer_clear_prefill_position(void);

static void mlt_consumer_property_changed(mlt_properties owner, mlt_consumer self, mlt_event_data);
static void apply_profile_properties(mlt_consumer self,
                                     mlt_profile profile,
                                     mlt_properties properties);
static void on_consumer_frame_show(mlt_properties owner, mlt_consumer self, mlt_event_data);
static void on_consumer_paused_prefill(mlt_properties owner, mlt_consumer self, mlt_event_data);
static void on_playback_property_changed(mlt_properties owner,
                                         mlt_consumer self,
                                         mlt_event_data event_data);
static void mlt_thread_create(mlt_consumer self, mlt_thread_function_t function);
static void mlt_thread_join(mlt_consumer self);
static void consumer_read_ahead_start(mlt_consumer self);
static int set_playback_speed(mlt_consumer self, int seek, mlt_position seek_position, int force);
static int apply_playback_settings(mlt_consumer self);

/** Initialize a consumer service.
 *
 * \public \memberof mlt_consumer_s
 * \param self the consumer to initialize
 * \param child a pointer to the object for the subclass
 * \param profile the \p mlt_profile_s to use (optional but recommended,
 * uses the environment variable MLT if self is NULL)
 * \return true if there was an error
 */

int mlt_consumer_init(mlt_consumer self, void *child, mlt_profile profile)
{
    int error = 0;
    memset(self, 0, sizeof(struct mlt_consumer_s));
    self->child = child;
    consumer_private *priv = self->local = calloc(1, sizeof(consumer_private));

    error = mlt_service_init(&self->parent, self);
    if (error == 0) {
        // Get the properties from the service
        mlt_properties properties = MLT_SERVICE_PROPERTIES(&self->parent);

        // Apply profile to properties
        if (profile == NULL) {
            // Normally the application creates the profile and controls its lifetime
            // This is the fallback exception handling
            profile = mlt_profile_init(NULL);
            mlt_properties self_props = MLT_CONSUMER_PROPERTIES(self);
            mlt_properties_set_data(self_props,
                                    "_profile",
                                    profile,
                                    0,
                                    (mlt_destructor) mlt_profile_close,
                                    NULL);
        }
        apply_profile_properties(self, profile, properties);
        mlt_properties_set(properties, "mlt_type", "consumer");

        // Default rescaler for all consumers
        mlt_properties_set(properties, "rescale", "bilinear");

        // Default read ahead buffer size
        mlt_properties_set_int(properties, "buffer", 25);
        mlt_properties_set_int(properties, "drop_max", 5);

        // Default audio frequency and channels
        mlt_properties_set_int(properties, "frequency", 48000);
        mlt_properties_set_int(properties, "channels", 2);

        // Default of all consumers is real time
        mlt_properties_set_int(properties, "real_time", 1);
        mlt_properties_set_int(properties, "_paused_prefill_ready", 0);

        // Default to environment test card
        mlt_properties_set(properties, "test_card", mlt_environment("MLT_TEST_CARD"));

        priv->image_format = mlt_image_yuv422;
        priv->audio_format = mlt_audio_f32le;

        mlt_events_register(properties, "consumer-frame-show");
        mlt_events_register(properties, "consumer-frame-render");
        mlt_events_register(properties, "consumer-thread-started");
        mlt_events_register(properties, "consumer-thread-stopped");
        mlt_events_register(properties, "consumer-stopping");
        mlt_events_register(properties, "consumer-stopped");
        mlt_events_register(properties, "consumer-thread-create");
        mlt_events_register(properties, "consumer-thread-join");
        mlt_events_register(properties, "consumer-paused-prefill");
        mlt_events_listen(properties,
                          self,
                          "consumer-frame-show",
                          (mlt_listener) on_consumer_frame_show);
        mlt_events_listen(properties,
                          self,
                          "consumer-paused-prefill",
                          (mlt_listener) on_consumer_paused_prefill);

        // Register a property-changed listener to handle the profile property -
        // subsequent properties can override the profile
        priv->event_listener = mlt_events_listen(properties,
                                                 self,
                                                 "property-changed",
                                                 (mlt_listener) mlt_consumer_property_changed);
        mlt_events_listen(properties,
                          self,
                          "property-changed",
                          (mlt_listener) on_playback_property_changed);

        // Create the push mutex and condition
        pthread_mutex_init(&priv->put_mutex, NULL);
        pthread_cond_init(&priv->put_cond, NULL);

        pthread_mutex_init(&priv->position_mutex, NULL);
        pthread_mutex_init(&priv->prefill_ready_mutex, NULL);
        pthread_mutex_init(&priv->playback_wakeup_mutex, NULL);
        pthread_mutex_init(&priv->playback_queue_start_mutex, NULL);
        pthread_cond_init(&priv->playback_wakeup_cond, NULL);
    }
    return error;
}

/** Convert the profile into properties on the consumer.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 * \param profile a profile
 * \param properties a properties list (typically, the consumer's)
 */

static void apply_profile_properties(mlt_consumer self,
                                     mlt_profile profile,
                                     mlt_properties properties)
{
    consumer_private *priv = self->local;
    mlt_event_block(priv->event_listener);
    mlt_properties_set_double(properties, "fps", mlt_profile_fps(profile));
    mlt_properties_set_int(properties, "frame_rate_num", profile->frame_rate_num);
    mlt_properties_set_int(properties, "frame_rate_den", profile->frame_rate_den);
    mlt_properties_set_int(properties, "width", profile->width);
    mlt_properties_set_int(properties, "height", profile->height);
    mlt_properties_set_int(properties, "progressive", profile->progressive);
    mlt_properties_set_double(properties, "aspect_ratio", mlt_profile_sar(profile));
    mlt_properties_set_int(properties, "sample_aspect_num", profile->sample_aspect_num);
    mlt_properties_set_int(properties, "sample_aspect_den", profile->sample_aspect_den);
    mlt_properties_set_double(properties, "display_ratio", mlt_profile_dar(profile));
    mlt_properties_set_int(properties, "display_aspect_num", profile->display_aspect_num);
    mlt_properties_set_int(properties, "display_aspect_den", profile->display_aspect_den);
    mlt_properties_set_int(properties, "colorspace", profile->colorspace);
    mlt_event_unblock(priv->event_listener);
}

/** The property-changed event listener
 *
 * \private \memberof mlt_consumer_s
 * \param owner the events object
 * \param self the consumer
 * \param event_data the event data containing the name of the property that changed
 */

static void mlt_consumer_property_changed(mlt_properties owner,
                                          mlt_consumer self,
                                          mlt_event_data event_data)
{
    const char *name = mlt_event_data_to_string(event_data);
    if (name && !strcmp(name, "mlt_profile")) {
        // Get the properties
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

        // Get the current profile
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));

        // Load the new profile
        mlt_profile new_profile = mlt_profile_init(mlt_properties_get(properties, name));

        if (new_profile) {
            // Copy the profile
            if (profile != NULL) {
                free(profile->description);
                memcpy(profile, new_profile, sizeof(struct mlt_profile_s));
                profile->description = strdup(new_profile->description);
            } else {
                profile = new_profile;
            }

            // Apply to properties
            apply_profile_properties(self, profile, properties);
            mlt_profile_close(new_profile);
        }
    } else if (!strcmp(name, "frame_rate_num")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->frame_rate_num = mlt_properties_get_int(properties, "frame_rate_num");
            mlt_properties_set_double(properties, "fps", mlt_profile_fps(profile));
        }
    } else if (!strcmp(name, "frame_rate_den")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->frame_rate_den = mlt_properties_get_int(properties, "frame_rate_den");
            mlt_properties_set_double(properties, "fps", mlt_profile_fps(profile));
        }
    } else if (!strcmp(name, "width")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile)
            profile->width = mlt_properties_get_int(properties, "width");
    } else if (!strcmp(name, "height")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile)
            profile->height = mlt_properties_get_int(properties, "height");
    } else if (!strcmp(name, "progressive")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile)
            profile->progressive = mlt_properties_get_int(properties, "progressive");
    } else if (!strcmp(name, "sample_aspect_num")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->sample_aspect_num = mlt_properties_get_int(properties, "sample_aspect_num");
            mlt_properties_set_double(properties, "aspect_ratio", mlt_profile_sar(profile));
        }
    } else if (!strcmp(name, "sample_aspect_den")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->sample_aspect_den = mlt_properties_get_int(properties, "sample_aspect_den");
            mlt_properties_set_double(properties, "aspect_ratio", mlt_profile_sar(profile));
        }
    } else if (!strcmp(name, "display_aspect_num")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->display_aspect_num = mlt_properties_get_int(properties, "display_aspect_num");
            mlt_properties_set_double(properties, "display_ratio", mlt_profile_dar(profile));
        }
    } else if (!strcmp(name, "display_aspect_den")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile) {
            profile->display_aspect_den = mlt_properties_get_int(properties, "display_aspect_den");
            mlt_properties_set_double(properties, "display_ratio", mlt_profile_dar(profile));
        }
    } else if (!strcmp(name, "colorspace")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));
        if (profile)
            profile->colorspace = mlt_properties_get_int(properties, "colorspace");
    } else if (!strcmp(name, "mlt_color_trc")) {
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
        mlt_properties_clear(properties, "_ct_filter");
    }
}

/** A listener on the consumer-frame-show event
 *
 * Saves the position of the frame shown.
 *
 * \private \memberof mlt_consumer_s
 * \param owner the events object
 * \param consumer the consumer on which this event occurred
 * \param event_data the event data containing the frame that was shown
 */

static void on_consumer_frame_show(mlt_properties owner,
                                   mlt_consumer consumer,
                                   mlt_event_data event_data)
{
    mlt_frame frame = mlt_event_data_to_frame(event_data);
    if (frame) {
        consumer_private *priv = consumer->local;
        pthread_mutex_lock(&priv->position_mutex);
        priv->position = mlt_frame_get_position(frame);
        pthread_mutex_unlock(&priv->position_mutex);
        if (priv->playback_link) {
            mlt_properties frame_properties
                = mlt_frame_get_unique_properties(frame, MLT_LINK_SERVICE(priv->playback_link));
            if (frame_properties && mlt_properties_exists(frame_properties, "source_time")) {
                double fps = mlt_profile_fps(mlt_service_profile(MLT_CONSUMER_SERVICE(consumer)));
                mlt_position position = floor(
                    mlt_properties_get_double(frame_properties, "source_time") * fps + 1e-7);
                mlt_properties_set_position(MLT_FRAME_PROPERTIES(frame),
                                            "playback_position",
                                            MAX(0, position));
                mlt_properties_set_position(MLT_CONSUMER_PROPERTIES(consumer),
                                            "playback_current_position",
                                            MAX(0, position));
            }
        }
    }
}

static void on_playback_property_changed(mlt_properties owner,
                                         mlt_consumer self,
                                         mlt_event_data event_data)
{
    const char *name = mlt_event_data_to_string(event_data);
    if (name
        && (!strcmp(name, "playback_speed") || !strcmp(name, "playback_pitch")
            || !strcmp(name, "playback_seek_position"))) {
        consumer_private *priv = self->local;
        int flags = playback_dirty;
        if (!strcmp(name, "playback_seek_position"))
            flags |= playback_seek;
        atomic_fetch_or(&priv->playback_pending, flags);
        pthread_mutex_lock(&priv->playback_wakeup_mutex);
        if (priv->playback_wakeup_state & playback_wakeup_started) {
            priv->playback_wakeup_state |= playback_wakeup_pending;
            pthread_cond_signal(&priv->playback_wakeup_cond);
        }
        pthread_mutex_unlock(&priv->playback_wakeup_mutex);
    }
}

static void on_playback_source_property_changed(mlt_properties owner,
                                                mlt_consumer self,
                                                mlt_event_data event_data)
{
    const char *name = mlt_event_data_to_string(event_data);
    if (name && !strcmp(name, "length")) {
        consumer_private *priv = self->local;
        atomic_fetch_or(&priv->playback_pending, playback_dirty | playback_length);
        pthread_mutex_lock(&priv->playback_wakeup_mutex);
        if (priv->playback_wakeup_state & playback_wakeup_started) {
            priv->playback_wakeup_state |= playback_wakeup_pending;
            pthread_cond_signal(&priv->playback_wakeup_cond);
        }
        pthread_mutex_unlock(&priv->playback_wakeup_mutex);
    }
}

static void *playback_wakeup_thread(void *arg)
{
    mlt_consumer self = arg;
    consumer_private *priv = self->local;
    // Frame-show listeners can request seeks while a consumer holds its refresh lock.
    pthread_mutex_lock(&priv->playback_wakeup_mutex);
    while (!(priv->playback_wakeup_state & playback_wakeup_stop)) {
        while (!(priv->playback_wakeup_state & (playback_wakeup_stop | playback_wakeup_pending)))
            pthread_cond_wait(&priv->playback_wakeup_cond, &priv->playback_wakeup_mutex);
        if (priv->playback_wakeup_state & playback_wakeup_stop)
            break;
        priv->playback_wakeup_state &= ~playback_wakeup_pending;
        pthread_mutex_unlock(&priv->playback_wakeup_mutex);
        mlt_consumer_purge(self);
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "refresh", 1);
        pthread_mutex_lock(&priv->playback_wakeup_mutex);
    }
    pthread_mutex_unlock(&priv->playback_wakeup_mutex);
    return NULL;
}

static int start_playback_wakeup(mlt_consumer self)
{
    consumer_private *priv = self->local;
    int result = 0;
    pthread_mutex_lock(&priv->playback_wakeup_mutex);
    if (!(priv->playback_wakeup_state & playback_wakeup_started)) {
        priv->playback_wakeup_state = atomic_load(&priv->playback_pending) & playback_dirty
                                          ? playback_wakeup_pending
                                          : 0;
        result = pthread_create(&priv->playback_wakeup_thread, NULL, playback_wakeup_thread, self);
        if (!result)
            priv->playback_wakeup_state |= playback_wakeup_started;
    }
    pthread_mutex_unlock(&priv->playback_wakeup_mutex);
    if (result)
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Cannot create playback wakeup thread.\n");
    return result;
}

static void stop_playback_wakeup(mlt_consumer self)
{
    consumer_private *priv = self->local;
    pthread_mutex_lock(&priv->playback_wakeup_mutex);
    int started = priv->playback_wakeup_state & playback_wakeup_started;
    priv->playback_wakeup_state &= ~playback_wakeup_started;
    priv->playback_wakeup_state |= playback_wakeup_stop;
    pthread_cond_signal(&priv->playback_wakeup_cond);
    pthread_mutex_unlock(&priv->playback_wakeup_mutex);
    if (started)
        pthread_join(priv->playback_wakeup_thread, NULL);
}

/** Create a new consumer.
 *
 * \public \memberof mlt_consumer_s
 * \param profile a profile (optional, but recommended)
 * \return a new consumer
 */

mlt_consumer mlt_consumer_new(mlt_profile profile)
{
    // Create the memory for the structure
    mlt_consumer self = malloc(sizeof(struct mlt_consumer_s));

    // Initialise it
    if (self != NULL && mlt_consumer_init(self, NULL, profile) == 0) {
        // Return it
        return self;
    } else {
        free(self);
        return NULL;
    }
}

/** Get the parent service object.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return the parent service class
 * \see MLT_CONSUMER_SERVICE
 */

mlt_service mlt_consumer_service(mlt_consumer self)
{
    return self != NULL ? &self->parent : NULL;
}

/** Get the consumer properties.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return the consumer's properties list
 * \see MLT_CONSUMER_PROPERTIES
 */

mlt_properties mlt_consumer_properties(mlt_consumer self)
{
    return self != NULL ? MLT_SERVICE_PROPERTIES(&self->parent) : NULL;
}

static void close_playback(mlt_consumer self)
{
    consumer_private *priv = self->local;
    if (!priv->playback_chain)
        return;

    stop_playback_wakeup(self);
    mlt_properties properties = MLT_PRODUCER_PROPERTIES(priv->playback_source);
    mlt_events_disconnect(properties, priv->playback_chain);
    mlt_events_disconnect(properties, self);
    mlt_service_disconnect_producer(MLT_CONSUMER_SERVICE(self), 0);
    mlt_chain_close(priv->playback_chain);
    mlt_producer_close(priv->playback_source);
    priv->playback_source = NULL;
    priv->playback_chain = NULL;
    priv->playback_link = NULL;
    atomic_fetch_and(&priv->playback_pending, ~(playback_seek | playback_length));
}

/** Connect the consumer to the producer.
 *
 * When playback control is enabled, stop the consumer and pass NULL to
 * disconnect playback before connecting another producer.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \param producer a producer, or NULL to disconnect playback
 * \return > 0 warning, == 0 success, < 0 serious error,
 *         1 = this service does not accept input,
 *         2 = the producer is invalid,
 *         3 = the producer is already registered with this consumer
 */

int mlt_consumer_connect(mlt_consumer self, mlt_service producer)
{
    if (!self)
        return -1;
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    if (priv->playback_chain) {
        if (producer == MLT_CHAIN_SERVICE(priv->playback_chain)
            || producer == MLT_PRODUCER_SERVICE(priv->playback_source))
            return 3;
        if (producer) {
            mlt_log_error(MLT_CONSUMER_SERVICE(self),
                          "Disconnect playback before connecting another producer.\n");
            return -1;
        }
        close_playback(self);
        return 0;
    }
    if (!producer || !mlt_properties_get_int(properties, "playback_control"))
        return mlt_service_connect_producer(&self->parent, producer, 0);

    mlt_service_type type = mlt_service_identify(producer);
    if (type != mlt_service_producer_type && type != mlt_service_chain_type
        && type != mlt_service_tractor_type && type != mlt_service_playlist_type
        && type != mlt_service_multitrack_type) {
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Playback speed requires a producer.\n");
        return -1;
    }
    mlt_producer source = MLT_PRODUCER(producer);
    int ignore_points = mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(source), "ignore_points");
    double source_fps = mlt_producer_get_fps(source);
    double project_fps = mlt_profile_fps(mlt_service_profile(MLT_CONSUMER_SERVICE(self)));
    if (!isfinite(source_fps) || source_fps <= 0.0 || !isfinite(project_fps) || project_fps <= 0.0) {
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Playback requires valid frame rates.\n");
        return -1;
    }
    mlt_chain chain = mlt_chain_init(mlt_service_profile(MLT_CONSUMER_SERVICE(self)));
    if (!chain) {
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Cannot create playback chain.\n");
        return -1;
    }
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source), "static_profile", 1);
    mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source), "preserve_points", 1);
    if (!mlt_properties_exists(properties, "playback_speed"))
        mlt_properties_set_double(properties, "playback_speed", 1.0);
    mlt_properties_inc_ref(MLT_PRODUCER_PROPERTIES(source));
    mlt_chain_set_source(chain, source);
    priv->playback_source = source;
    priv->playback_chain = chain;
    priv->playback_source_duration = (double) (ignore_points ? mlt_producer_get_length(source)
                                                             : mlt_producer_get_playtime(source))
                                     * project_fps / source_fps;
    int result = set_playback_speed(self, 0, 0, 0);
    if (!result) {
        pthread_mutex_lock(&priv->position_mutex);
        priv->position = 0;
        pthread_mutex_unlock(&priv->position_mutex);
        mlt_properties_set_position(properties, "playback_current_position", 0);
    }
    if (!result)
        result = mlt_service_connect_producer(&self->parent, MLT_CHAIN_SERVICE(chain), 0);
    if (!result && ignore_points)
        mlt_events_listen(MLT_PRODUCER_PROPERTIES(source),
                          self,
                          "property-changed",
                          (mlt_listener) on_playback_source_property_changed);
    if (!result && !mlt_consumer_is_stopped(self)) {
        result = start_playback_wakeup(self);
        if (result)
            mlt_service_disconnect_producer(&self->parent, 0);
    }
    if (result) {
        mlt_events_disconnect(MLT_PRODUCER_PROPERTIES(source), chain);
        mlt_events_disconnect(MLT_PRODUCER_PROPERTIES(source), self);
        mlt_producer_close(source);
        priv->playback_source = NULL;
        priv->playback_chain = NULL;
        priv->playback_link = NULL;
        mlt_chain_close(chain);
    }
    return result;
}

/** Set the audio format to use in the render thread.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void set_audio_format(mlt_consumer self)
{
    // Get the audio format to use for rendering threads.
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    const char *format = mlt_properties_get(properties, "mlt_audio_format");
    if (format)
        mlt_audio_format_id(format, &priv->audio_format);
}

/** Set the image format to use in render threads.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void set_image_format(mlt_consumer self)
{
    // Get the image format to use for rendering threads.
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    const char *format = mlt_properties_get(properties, "mlt_image_format");
    if (format) {
        priv->image_format = mlt_image_format_id(format);
        if (mlt_image_invalid == priv->image_format)
            priv->image_format = mlt_image_yuv422;
        // mlt_image_movit is for internal use only.
        // Remapping it glsl_texture prevents breaking existing apps
        // using the legacy "glsl" name.
        else if (mlt_image_movit == priv->image_format)
            priv->image_format = mlt_image_opengl_texture;
    }
}

/** Start the consumer.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return true if there was an error
 */

int mlt_consumer_start(mlt_consumer self)
{
    if (!self) {
        return 1;
    }

    int error = 0;

    if (!mlt_consumer_is_stopped(self))
        return error;

    consumer_private *priv = self->local;
    mlt_profile profile = mlt_service_profile(MLT_CONSUMER_SERVICE(self));

    if (!mlt_profile_is_valid(profile)) {
        return 1;
    }

    // Stop listening to the property-changed event
    mlt_event_block(priv->event_listener);

    // Get the properties
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

    // Determine if there's a test card producer
    char *test_card = mlt_properties_get(properties, "test_card");

    // Just to make sure nothing is hanging around...
    pthread_mutex_lock(&priv->put_mutex);
    priv->put = NULL;
    priv->put_active = 1;
    pthread_mutex_unlock(&priv->put_mutex);

    // Deal with it now.
    if (test_card != NULL) {
        if (mlt_properties_get_data(properties, "test_card_producer", NULL) == NULL) {
            // Create a test card producer
            mlt_producer producer = mlt_factory_producer(profile, NULL, test_card);

            // Do we have a producer
            if (producer != NULL) {
                // Test card should loop I guess...
                mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", "loop");
                //mlt_producer_set_speed( producer, 0 );
                //mlt_producer_set_in_and_out( producer, 0, 0 );

                // Set the test card on the consumer
                mlt_properties_set_data(properties,
                                        "test_card_producer",
                                        producer,
                                        0,
                                        (mlt_destructor) mlt_producer_close,
                                        NULL);
            }
        }
    } else {
        // Allow the hash table to speed things up
        mlt_properties_set_data(properties, "test_card_producer", NULL, 0, NULL, NULL);
    }

    // The profile could have changed between a stop and a restart.
    apply_profile_properties(self, profile, properties);
    if (apply_playback_settings(self)) {
        mlt_event_unblock(priv->event_listener);
        return 1;
    }

    // Set the frame duration in microseconds for the frame-dropping heuristic
    int frame_rate_num = mlt_properties_get_int(properties, "frame_rate_num");
    int frame_rate_den = mlt_properties_get_int(properties, "frame_rate_den");
    int frame_duration = 0;

    if (frame_rate_num && frame_rate_den) {
        frame_duration = 1000000.0 / frame_rate_num * frame_rate_den;
    }

    mlt_properties_set_int(properties, "frame_duration", frame_duration);
    mlt_properties_set_int(properties, "drop_count", 0);

    // Check and run an ante command
    if (mlt_properties_exists(properties, "ante")) {
        if (!ante_post_commands_allowed()) {
            mlt_log_warning(
                MLT_CONSUMER_SERVICE(self),
                "Ignoring \"ante\" command because execution of ante/post commands is "
                "disabled by default for security reasons. Set the environment variable "
                "MLT_CONSUMER_ANTE_POST_ALLOWED=1 to allow it.\n");
        } else if (system(mlt_properties_get(properties, "ante")) == -1) {
            mlt_log_error(MLT_CONSUMER_SERVICE(self), "ante: system() failed!\n");
        }
    }

    // Set the real_time preference
    priv->real_time = mlt_properties_get_int(properties, "real_time");

    // For worker threads implementation, buffer must be at least # threads
    if (abs(priv->real_time) > 1
        && mlt_properties_get_int(properties, "buffer") <= abs(priv->real_time))
        mlt_properties_set_int(properties, "_buffer", abs(priv->real_time) + 1);

    // Store the parameters for audio processing.
    priv->aud_counter = 0;
    priv->fps = mlt_properties_get_double(properties, "fps");
    priv->channels = mlt_properties_get_int(properties, "channels");
    priv->frequency = mlt_properties_get_int(properties, "frequency");
    priv->preroll = 1;
    priv->is_purge = 0;
    priv->paused_prefill_requested = 0;
    priv->paused_prefill_active = 0;
    priv->paused_prefill_handoff = 0;
    priv->paused_prefill_ready = 0;
    priv->paused_prefill_start = 0;
    priv->paused_prefill_next = 0;
    mlt_properties_set_int(properties, "_paused_prefill_ready", 0);

#ifdef _WIN32
    if (priv->real_time == 1 || priv->real_time == -1)
        consumer_read_ahead_start(self);
#endif

    // Start the service
    if (self->start != NULL)
        error = self->start(self);

    if (!error && priv->playback_chain) {
        error = start_playback_wakeup(self);
        if (error)
            mlt_consumer_stop(self);
    }

    return error;
}

/** An alternative method to feed frames into the consumer.
 *
 * Only valid if the consumer itself is not connected.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \param frame a frame
 * \return true (ignore self for now)
 */

int mlt_consumer_put_frame(mlt_consumer self, mlt_frame frame)
{
    int error = 1;

    // Get the service associated to the consumer
    mlt_service service = MLT_CONSUMER_SERVICE(self);

    if (mlt_service_producer(service) == NULL) {
        struct timeval now;
        struct timespec tm;
        consumer_private *priv = self->local;

        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "put_pending", 1);
        pthread_mutex_lock(&priv->put_mutex);
        while (priv->put_active && priv->put != NULL) {
            gettimeofday(&now, NULL);
            tm.tv_sec = now.tv_sec + 1;
            tm.tv_nsec = now.tv_usec * 1000;
            pthread_cond_timedwait(&priv->put_cond, &priv->put_mutex, &tm);
        }
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "put_pending", 0);
        if (priv->put_active && priv->put == NULL)
            priv->put = frame;
        else
            mlt_frame_close(frame);
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);
    } else {
        mlt_frame_close(frame);
    }

    return error;
}

static int set_playback_speed(mlt_consumer self, int seek, mlt_position seek_position, int force)
{
    consumer_private *priv = self->local;
    if (!priv->playback_chain)
        return 0;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    if (!mlt_properties_exists(properties, "playback_speed"))
        return 0;
    mlt_producer producer = MLT_CHAIN_PRODUCER(priv->playback_chain);
    mlt_service_lock(MLT_PRODUCER_SERVICE(producer));
    // Validate the requested speed and pitch method before changing the chain.
    double speed = mlt_properties_get_double(properties, "playback_speed");
    mlt_properties settings = mlt_properties_new();
    if (!settings) {
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Cannot read playback settings.\n");
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        return -1;
    }
    // Thread safe copy properties to avoid race conditions.
    mlt_properties_pass_property(settings, properties, "playback_pitch");
    const char *pitch = mlt_properties_get(settings, "playback_pitch");
    if (!isfinite(speed)
        || (pitch && strcmp(pitch, "off") && strcmp(pitch, "auto") && strcmp(pitch, "rubberband")
            && strcmp(pitch, "wsola"))) {
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Invalid playback speed or pitch method.\n");
        mlt_properties_close(settings);
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        return -1;
    }

    // Initialize the time map and calculate the output duration.
    if (!priv->playback_link) {
        mlt_position position = 0;
        double source_frame = 0;
        double effective_speed = speed == 0.0 ? 1.0 : speed;
        double remaining = effective_speed > 0.0 ? priv->playback_source_duration / effective_speed
                                                 : source_frame / -effective_speed;
        if (priv->playback_source_duration <= 0 || !isfinite(remaining) || remaining < 0
            || position < 0 || remaining >= INT32_MAX - position) {
            mlt_log_error(MLT_CONSUMER_SERVICE(self),
                          "Playback speed produces an invalid duration.\n");
            mlt_properties_close(settings);
            mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
            return -1;
        }
        int64_t frames = (int64_t) remaining;
        // Avoid an extra frame from rounding at an integer boundary.
        if (effective_speed < 0.0 || frames < nextafter(remaining, -INFINITY))
            frames++;
        mlt_position end = position + frames;
        mlt_link link = mlt_factory_link("timeremap", NULL);
        double fps = mlt_producer_get_fps(producer);
        if (!link || fps <= 0.0
            || mlt_properties_anim_set_double(MLT_LINK_PROPERTIES(link),
                                              "time_map",
                                              source_frame / fps,
                                              position,
                                              0,
                                              mlt_keyframe_linear)
            || mlt_properties_anim_set_double(MLT_LINK_PROPERTIES(link),
                                              "time_map",
                                              (source_frame + frames * effective_speed) / fps,
                                              end,
                                              0,
                                              mlt_keyframe_linear)
            || mlt_chain_attach(priv->playback_chain, link)) {
            mlt_log_error(MLT_CONSUMER_SERVICE(self), "Cannot create playback timeremap.\n");
            mlt_link_close(link);
            mlt_properties_close(settings);
            mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
            return -1;
        }
        priv->playback_link = link;
        mlt_link_close(link);
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", end);
        mlt_producer_set_in_and_out(producer, 0, end - 1);
        mlt_producer_seek(producer, position);
        mlt_producer_set_speed(producer, speed == 0.0 ? 0.0 : 1.0);
        priv->playback_speed = speed;
    }
    mlt_properties link_properties = MLT_LINK_PROPERTIES(priv->playback_link);
    mlt_properties_set_int(link_properties, "pitch", pitch && strcmp(pitch, "off"));
    mlt_properties_set(link_properties,
                       "pitch_method",
                       pitch && strcmp(pitch, "off") && strcmp(pitch, "auto") ? pitch : NULL);
    mlt_properties_close(settings);
    if (speed == priv->playback_speed && !seek && !force) {
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        return 0;
    }
    if (speed == 0.0 && !seek && !force) {
        mlt_producer_seek(producer, mlt_consumer_position(self) - mlt_producer_get_in(producer));
        mlt_producer_set_speed(producer, 0.0);
        priv->playback_speed = speed;
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        return 0;
    }

    // Anchor the map at the last displayed frame and its current or requested source position.
    mlt_position in = mlt_producer_get_in(producer);
    mlt_position position = mlt_consumer_position(self);
    if (position < in)
        position = in;
    if (position > mlt_producer_get_out(producer))
        position = mlt_producer_get_out(producer);
    double fps = mlt_producer_get_fps(producer);
    double source_frame
        = seek ? (double) seek_position
               : mlt_properties_anim_get_double(link_properties, "time_map", position, 0) * fps;
    if (source_frame < 0)
        source_frame = 0;
    double last_source_frame = ceil(nextafter(priv->playback_source_duration, -INFINITY)) - 1;
    if (source_frame > last_source_frame)
        source_frame = last_source_frame;
    double effective_speed = speed == 0.0 ? 1.0 : speed;
    double remaining = effective_speed > 0.0
                           ? (priv->playback_source_duration - source_frame) / effective_speed
                           : source_frame / -effective_speed;
    if (!isfinite(remaining) || remaining >= INT32_MAX - position) {
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Playback speed produces an invalid duration.\n");
        mlt_properties_set_double(properties, "playback_speed", priv->playback_speed);
        return -1;
    }
    int64_t frames = (int64_t) remaining;
    if (effective_speed < 0.0 || frames < nextafter(remaining, -INFINITY))
        frames++;
    mlt_position end = position + frames;
    // Replace future keyframes with the new speed and remaining duration.
    mlt_animation animation = mlt_properties_get_animation(link_properties, "time_map");
    struct mlt_animation_item_s item = {0};
    while (animation && !mlt_animation_next_key(animation, &item, position + 1))
        mlt_animation_remove(animation, item.frame);
    int error = mlt_properties_anim_set_double(link_properties,
                                               "time_map",
                                               source_frame / fps,
                                               position,
                                               0,
                                               mlt_keyframe_linear);
    if (!error)
        error = mlt_properties_anim_set_double(link_properties,
                                               "time_map",
                                               (source_frame + frames * effective_speed) / fps,
                                               end,
                                               0,
                                               mlt_keyframe_linear);
    if (error) {
        mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
        mlt_log_error(MLT_CONSUMER_SERVICE(self), "Cannot update playback time map.\n");
        mlt_properties_set_double(properties, "playback_speed", priv->playback_speed);
        return -1;
    }
    mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", end);
    mlt_position out = end - 1;
    mlt_producer_set_in_and_out(producer, in, out);
    mlt_producer_seek(producer, position - in);
    // The chain runs at normal speed; the time map controls the source rate.
    mlt_producer_set_speed(producer, speed == 0.0 ? 0.0 : 1.0);
    priv->playback_speed = speed;
    mlt_service_unlock(MLT_PRODUCER_SERVICE(producer));
    return 0;
}

static int apply_playback_settings(mlt_consumer self)
{
    consumer_private *priv = self->local;
    if (!(atomic_load(&priv->playback_pending) & playback_dirty))
        return 0;

    mlt_service service = MLT_CONSUMER_SERVICE(self);
    mlt_service_lock(service);
    int result = 0;
    if (priv->playback_chain) {
        int flags = atomic_exchange(&priv->playback_pending, 0);
        if (flags & playback_dirty) {
            int force = flags & playback_length;
            if (force) {
                double source_fps = mlt_producer_get_fps(priv->playback_source);
                double project_fps = mlt_profile_fps(mlt_service_profile(service));
                mlt_position length = mlt_producer_get_length(priv->playback_source);
                if (!isfinite(source_fps) || source_fps <= 0 || !isfinite(project_fps)
                    || project_fps <= 0 || length <= 0) {
                    mlt_log_error(
                        service,
                        "Full-source playback requires a positive length and frame rates.\n");
                    result = -1;
                } else {
                    priv->playback_source_duration = (double) length * project_fps / source_fps;
                }
            }
            int seek = flags & playback_seek;
            mlt_position position = seek
                                        ? mlt_properties_get_position(MLT_CONSUMER_PROPERTIES(self),
                                                                      "playback_seek_position")
                                        : 0;
            if (!result)
                result = set_playback_speed(self, seek, position, force);
        }
    } else {
        atomic_fetch_and(&priv->playback_pending, ~playback_dirty);
    }
    mlt_service_unlock(service);
    return result;
}

/** Protected method for consumer to get frames from connected service
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return a frame
 */

mlt_frame mlt_consumer_get_frame(mlt_consumer self)
{
    // Frame to return
    mlt_frame frame = NULL;

    // Get the service associated to the consumer
    mlt_service service = MLT_CONSUMER_SERVICE(self);

    // Get the consumer properties
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

    if (apply_playback_settings(self))
        return NULL;

    // Get the frame
    if (mlt_service_producer(service) == NULL && mlt_properties_get_int(properties, "put_mode")) {
        struct timeval now;
        struct timespec tm;
        consumer_private *priv = self->local;

        pthread_mutex_lock(&priv->put_mutex);
        while (priv->put_active && priv->put == NULL) {
            gettimeofday(&now, NULL);
            tm.tv_sec = now.tv_sec + 1;
            tm.tv_nsec = now.tv_usec * 1000;
            pthread_cond_timedwait(&priv->put_cond, &priv->put_mutex, &tm);
        }
        frame = priv->put;
        priv->put = NULL;
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);
        if (frame != NULL)
            mlt_service_apply_filters(service, frame, 0);
    } else if (mlt_service_producer(service) != NULL) {
        mlt_service_get_frame(service, &frame, 0);
    } else {
        frame = mlt_frame_init(service);
    }

    if (frame != NULL) {
        // Get the frame properties
        mlt_properties frame_properties = MLT_FRAME_PROPERTIES(frame);

        // Get the test card producer
        mlt_producer test_card = mlt_properties_get_data(properties, "test_card_producer", NULL);

        // Attach the test frame producer to it.
        if (test_card != NULL)
            mlt_properties_set_data(frame_properties, "test_card_producer", test_card, 0, NULL, NULL);

        // Pass along the interpolation and deinterlace options
        // TODO: get rid of consumer_deinterlace and use profile.progressive
        mlt_properties_set(frame_properties,
                           "consumer.rescale",
                           mlt_properties_get(properties, "rescale"));
        mlt_properties_set_int(frame_properties,
                               "consumer.progressive",
                               mlt_properties_get_int(properties, "progressive")
                                   | mlt_properties_get_int(properties, "deinterlace"));
        mlt_properties_set(frame_properties,
                           "consumer.deinterlacer",
                           mlt_properties_get(properties, "deinterlacer")
                               ? mlt_properties_get(properties, "deinterlacer")
                               : mlt_properties_get(properties, "deinterlace_method"));
        mlt_properties_set_int(frame_properties,
                               "consumer.top_field_first",
                               mlt_properties_get_int(properties, "top_field_first"));
        mlt_properties_set(frame_properties,
                           "consumer.color_trc",
                           mlt_properties_get(properties, "color_trc"));
        mlt_properties_set(frame_properties,
                           "consumer.mlt_color_trc",
                           mlt_properties_get(properties, "mlt_color_trc"));
        mlt_properties_set(frame_properties,
                           "consumer.tonemapping",
                           mlt_properties_get(properties, "tonemapping"));
        mlt_properties_set(frame_properties,
                           "consumer.channel_layout",
                           mlt_properties_get(properties, "channel_layout"));
        mlt_properties_set(frame_properties,
                           "consumer.color_range",
                           mlt_properties_get(properties, "color_range"));
        mlt_properties_set(frame_properties,
                           "consumer.scale",
                           mlt_properties_get(properties, "scale"));
        mlt_properties_set_int(frame_properties,
                               "consumer.scrub_keyframe",
                               mlt_properties_get_int(properties, "scrub_keyframe"));

        /* color_trc_off is for a consumer that applies the output transfer
           itself, such as a display that samples the linear image. color_trc
           still describes the output, which filters use while processing. */
        if (mlt_properties_get(properties, "mlt_color_trc")
            && !mlt_properties_get_int(properties, "color_trc_off")) {
            // Add a normalize filter to convert the mlt_color_trc to color_trc
            mlt_filter ct_filter = (mlt_filter) mlt_properties_get_data(properties,
                                                                        "_ct_filter",
                                                                        NULL);
            if (!ct_filter) {
                mlt_profile profile = mlt_service_profile(service);
                ct_filter = mlt_factory_filter(profile, "color_transform", NULL);
                if (ct_filter) {
                    mlt_properties cs_properties = MLT_FILTER_PROPERTIES(ct_filter);
                    const char *color_trc_str = mlt_properties_get(properties, "color_trc");
                    mlt_color_trc trc = mlt_image_color_trc_id(color_trc_str);
                    if (trc == mlt_color_trc_none)
                        trc = mlt_image_default_trc(profile->colorspace);
                    mlt_properties_set_int(cs_properties, "force_trc", trc);
                    mlt_properties_set_data(properties,
                                            "_ct_filter",
                                            ct_filter,
                                            0,
                                            (mlt_destructor) mlt_filter_close,
                                            NULL);
                }
            }
            if (ct_filter) {
                mlt_filter_process(ct_filter, frame);
            }
        }
    }

    // Return the frame
    return frame;
}

/** Compute the time difference between now and a time value.
 *
 * \private \memberof mlt_consumer_s
 * \param time1 a time value to be compared against now
 * \return the difference in microseconds
 */

static inline long time_difference(struct timeval *time1)
{
    struct timeval time2;
    time2.tv_sec = time1->tv_sec;
    time2.tv_usec = time1->tv_usec;
    gettimeofday(time1, NULL);
    return time1->tv_sec * 1000000 + time1->tv_usec - time2.tv_sec * 1000000 - time2.tv_usec;
}

/** The thread procedure for asynchronously pulling frames through the service
 * network connected to a consumer.
 *
 * \private \memberof mlt_consumer_s
 * \param arg a consumer
 */

/* "_speed" is a double. Read as an integer, speeds between -1 and 1 (0.5) looked
 * like a pause; keep 0 only for a real pause. */
static int frame_speed_class(mlt_frame frame)
{
    double speed = mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "_speed");
    if (speed == 0.0)
        return 0;
    int result = (int) speed;
    return result != 0 ? result : (speed > 0.0 ? 1 : -1);
}

/* Whether the frame follows the previous one during playback at that speed. At a
 * speed other than 1 the position moves by floor(speed) or ceil(speed) frames (it may repeat when
 * slower than 1), which is not a seek. */
static int position_continues(double speed, mlt_position pos, mlt_position last_pos)
{
    if (speed == 1.0 || speed == 0.0)
        return pos == last_pos + 1;
    double step = pos - last_pos;
    return step >= floor(speed) && step <= ceil(speed);
}

static int paused_prefill_can_fetch(mlt_producer producer, mlt_position pos)
{
    if (!producer || pos < 0)
        return 0;
    mlt_position playtime = mlt_producer_get_playtime(producer);
    if (playtime <= 0)
        return 0;
    mlt_properties props = MLT_PRODUCER_PROPERTIES(producer);
    int use_points = 1 - mlt_properties_get_int(props, "ignore_points");
    const char *eof = mlt_properties_get(props, "eof");
    if (use_points && (!eof || strcmp(eof, "continue")) && pos >= playtime)
        return 0;
    return 1;
}

static int paused_prefill_target(mlt_consumer self, int buffer)
{
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    int target = mlt_properties_get_int(properties, "paused_prefill");
    if (target <= 0 || buffer <= 0)
        return 0;
    return MIN(target, buffer);
}

static void sync_paused_prefill_ready(mlt_consumer self)
{
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    pthread_mutex_lock(&priv->prefill_ready_mutex);
    int ready = priv->paused_prefill_ready;
    if (mlt_properties_get_int(properties, "_paused_prefill_ready") != ready)
        mlt_properties_set_int(properties, "_paused_prefill_ready", ready);
    pthread_mutex_unlock(&priv->prefill_ready_mutex);
}

static mlt_frame paused_prefill_get_frame(mlt_consumer self, mlt_producer producer, mlt_position pos)
{
    mlt_producer_set_prefill_position(producer, pos);
    mlt_frame frame = mlt_consumer_get_frame(self);
    mlt_producer_clear_prefill_position();
    if (frame) {
        mlt_properties frame_props = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set_double(frame_props, "_speed", 1.0);
        mlt_properties_set_int(frame_props, "consumer.scrub_keyframe", 0);
        mlt_properties_set_data(frame_props, "consumer", self, 0, NULL, NULL);
    }
    return frame;
}

static int paused_prefill_commit_seek(mlt_consumer self,
                                      mlt_producer producer,
                                      mlt_position expected_start,
                                      mlt_position next_pos)
{
    consumer_private *priv = self->local;
    mlt_service prod_service = MLT_PRODUCER_SERVICE(producer);
    int committed = 0;

    mlt_service_lock(prod_service);
    pthread_mutex_lock(&priv->queue_mutex);
    if (priv->ahead && !priv->is_purge && mlt_producer_get_speed(producer) == 1.0
        && mlt_producer_position(producer) == expected_start) {
        mlt_producer_seek(producer, next_pos);
        committed = 1;
    }
    pthread_mutex_unlock(&priv->queue_mutex);
    mlt_service_unlock(prod_service);
    return committed;
}

static void *consumer_read_ahead_thread(void *arg)
{
    // The argument is the consumer
    mlt_consumer self = arg;
    consumer_private *priv = self->local;

    // Get the properties of the consumer
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

    // Get the width and height
    int width = mlt_properties_get_int(properties, "width");
    int height = mlt_properties_get_int(properties, "height");

    // See if video is turned off
    int video_off = mlt_properties_get_int(properties, "video_off");
    int preview_off = mlt_properties_get_int(properties, "preview_off");
    int preview_format = mlt_properties_get_int(properties, "preview_format");

    // Audio processing variables
    int samples = 0;
    void *audio = NULL;

    // See if audio is turned off
    int audio_off = mlt_properties_get_int(properties, "audio_off");

    // General frame variable
    mlt_frame frame = NULL;
    uint8_t *image = NULL;

    // Time structures
    struct timeval ante;

    // Average time for get_frame and get_image
    int count = 0;
    int skipped = 0;
    int64_t time_process = 0;
    int skip_next = 0;
    mlt_position pos = 0;
    mlt_position start_pos = 0;
    mlt_position last_pos = 0;
    double frame_speed = 1.0;
    int frame_duration = mlt_properties_get_int(properties, "frame_duration");
    int drop_max = mlt_properties_get_int(properties, "drop_max");

    if (preview_off && preview_format != 0)
        priv->image_format = preview_format;

    set_audio_format(self);
    set_image_format(self);

    mlt_events_fire(properties, "consumer-thread-started", mlt_event_data_none());

    // Get the first frame
    frame = mlt_consumer_get_frame(self);
    if (frame && priv->speed != frame_speed_class(frame)) {
        priv->speed = frame_speed_class(frame);
        // get_frame might want to recalculate the minimum queue size if the speed has changed.
        pthread_cond_broadcast(&priv->queue_cond);
    }

    if (frame) {
        // Get the audio of the first frame
        if (!audio_off) {
            samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                        priv->frequency,
                                                        priv->aud_counter++);
            mlt_frame_get_audio(frame,
                                &audio,
                                &priv->audio_format,
                                &priv->frequency,
                                &priv->channels,
                                &samples);
        }

        // Get the image of the first frame
        if (!video_off) {
            mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                            "consumer-frame-render",
                            mlt_event_data_from_frame(frame));
            mlt_frame_get_image(frame, &image, &priv->image_format, &width, &height, 0);
        }

        // A failed fetch must not become the displayed or encoded picture.
        if (!mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "get_image_error"))
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "rendered", 1);
        last_pos = start_pos = pos = mlt_frame_get_position(frame);
    }

    // Get the starting time (can ignore the times above)
    gettimeofday(&ante, NULL);

    // Continue to read ahead
    while (priv->ahead) {
        // Get the maximum size of the buffer
        int buffer = (priv->speed == 0) ? 1
                                        : MAX(mlt_properties_get_int(properties, "buffer"), 0) + 1;

        // Put the current frame into the queue
        pthread_mutex_lock(&priv->queue_mutex);
        if (priv->speed != 0)
            priv->paused_prefill_requested = 0;
        while (priv->ahead && frame && mlt_deque_count(priv->queue) >= buffer
               && !priv->paused_prefill_requested)
            pthread_cond_wait(&priv->queue_cond, &priv->queue_mutex);

        if (priv->ahead && priv->paused_prefill_requested && priv->speed == 0) {
            priv->paused_prefill_requested = 0;
            if (frame) {
                mlt_frame_close(frame);
                frame = NULL;
            }
            while (mlt_deque_count(priv->queue))
                mlt_frame_close(mlt_deque_pop_back(priv->queue));
            priv->is_purge = 0;
            priv->paused_prefill_active = 1;
            priv->paused_prefill_handoff = 0;
            priv->paused_prefill_next = priv->paused_prefill_start;
            pthread_mutex_unlock(&priv->queue_mutex);

            mlt_service prod_service = mlt_service_producer(MLT_CONSUMER_SERVICE(self));
            mlt_producer producer = prod_service ? MLT_PRODUCER(prod_service) : NULL;
            int max_buffer = MAX(mlt_properties_get_int(properties, "buffer"), 0);
            int target = paused_prefill_target(self, max_buffer);
            if (target <= 0) {
                pthread_mutex_lock(&priv->queue_mutex);
                priv->paused_prefill_active = 0;
                priv->paused_prefill_ready = 0;
                pthread_mutex_unlock(&priv->queue_mutex);
                sync_paused_prefill_ready(self);
            }

            while (priv->ahead && producer && target > 0) {
                pthread_mutex_lock(&priv->queue_mutex);
                while (priv->ahead && priv->paused_prefill_active && !priv->is_purge
                       && (mlt_deque_count(priv->queue) >= target
                           || !paused_prefill_can_fetch(producer, priv->paused_prefill_next))) {
                    pthread_cond_wait(&priv->queue_cond, &priv->queue_mutex);
                }
                if (!priv->ahead || !priv->paused_prefill_active || priv->is_purge) {
                    pthread_mutex_unlock(&priv->queue_mutex);
                    break;
                }
                mlt_position fetch_pos = priv->paused_prefill_next;
                pthread_mutex_unlock(&priv->queue_mutex);

                mlt_frame pframe = paused_prefill_get_frame(self, producer, fetch_pos);
                if (!pframe)
                    break;

                if (!audio_off) {
                    samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                                priv->frequency,
                                                                priv->aud_counter++);
                    mlt_frame_get_audio(pframe,
                                        &audio,
                                        &priv->audio_format,
                                        &priv->frequency,
                                        &priv->channels,
                                        &samples);
                }
                if (!video_off) {
                    width = mlt_properties_get_int(properties, "width");
                    height = mlt_properties_get_int(properties, "height");
                    mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                                    "consumer-frame-render",
                                    mlt_event_data_from_frame(pframe));
                    mlt_frame_get_image(pframe, &image, &priv->image_format, &width, &height, 0);
                }
                if (!mlt_properties_get_int(MLT_FRAME_PROPERTIES(pframe), "get_image_error"))
                    mlt_properties_set_int(MLT_FRAME_PROPERTIES(pframe), "rendered", 1);

                pthread_mutex_lock(&priv->queue_mutex);
                if (!priv->ahead || priv->is_purge
                    || (!priv->paused_prefill_active && !priv->paused_prefill_handoff)) {
                    mlt_frame_close(pframe);
                    if (priv->is_purge)
                        priv->is_purge = 0;
                    pthread_mutex_unlock(&priv->queue_mutex);
                    break;
                }
                mlt_deque_push_back(priv->queue, pframe);
                priv->paused_prefill_next = fetch_pos + 1;
                int mark_ready = priv->paused_prefill_active && !priv->paused_prefill_ready;
                if (mark_ready)
                    priv->paused_prefill_ready = 1;
                pthread_cond_broadcast(&priv->queue_cond);
                int done_handoff = priv->paused_prefill_handoff;
                pthread_mutex_unlock(&priv->queue_mutex);
                if (mark_ready)
                    sync_paused_prefill_ready(self);
                if (done_handoff)
                    break;
            }

            pthread_mutex_lock(&priv->queue_mutex);
            int handoff = priv->paused_prefill_handoff && !priv->is_purge;
            priv->paused_prefill_handoff = 0;
            mlt_position next_pos = priv->paused_prefill_next;
            mlt_position pstart = priv->paused_prefill_start;
            int sync_ready = 0;
            if (!handoff && (priv->paused_prefill_active || priv->paused_prefill_ready)) {
                priv->paused_prefill_active = 0;
                priv->paused_prefill_ready = 0;
                sync_ready = 1;
            }
            int retry_prefill = !handoff && priv->paused_prefill_requested && priv->speed == 0;
            if (!handoff && priv->is_purge)
                priv->is_purge = 0;
            pthread_mutex_unlock(&priv->queue_mutex);
            if (sync_ready)
                sync_paused_prefill_ready(self);

            if (handoff && producer && priv->ahead) {
                if (paused_prefill_commit_seek(self, producer, pstart, next_pos)) {
                    priv->speed = 1;
                    start_pos = pstart;
                    last_pos = next_pos - 1;
                    skip_next = 0;
                    time_process = 0;
                    count = 0;
                    gettimeofday(&ante, NULL);
                } else {
                    pthread_mutex_lock(&priv->queue_mutex);
                    while (mlt_deque_count(priv->queue))
                        mlt_frame_close(mlt_deque_pop_back(priv->queue));
                    priv->is_purge = 0;
                    pthread_mutex_unlock(&priv->queue_mutex);
                }
            } else if (retry_prefill && priv->ahead) {
                continue;
            }
        } else {
            if (frame) {
                if (priv->is_purge) {
                    mlt_frame_close(frame);
                    priv->is_purge = 0;
                } else {
                    mlt_deque_push_back(priv->queue, frame);
                }
                frame = NULL;
            } else if (priv->is_purge) {
                priv->is_purge = 0;
            }
            pthread_cond_broadcast(&priv->queue_cond);
            pthread_mutex_unlock(&priv->queue_mutex);
        }

        if (!priv->ahead)
            break;

        mlt_log_timings_begin();
        // Get the next frame
        frame = mlt_consumer_get_frame(self);
        mlt_log_timings_end(NULL, "mlt_consumer_get_frame");

        // If there's no frame, we're probably stopped...
        if (frame == NULL)
            continue;
        pos = mlt_frame_get_position(frame);
        priv->speed = frame_speed_class(frame);
        frame_speed = mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "_speed");

        // WebVfx uses this to setup a consumer-stopping event handler.
        mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame), "consumer", self, 0, NULL, NULL);

        // Increment the counter used for averaging processing cost
        count++;

        // Always process audio
        if (!audio_off) {
            samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                        priv->frequency,
                                                        priv->aud_counter++);
            mlt_frame_get_audio(frame,
                                &audio,
                                &priv->audio_format,
                                &priv->frequency,
                                &priv->channels,
                                &samples);
        }

        // All non-normal playback frames should be shown
        if (priv->speed != 1) {
#ifdef DEINTERLACE_ON_NOT_NORMAL_SPEED
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "consumer.progressive", 1);
#endif
            // Indicate seeking or trick-play
            start_pos = pos;
        }

        // If skip flag not set or frame-dropping disabled
        if (!skip_next || priv->real_time == -1) {
            if (!video_off) {
                // Reset width/height - could have been changed by previous mlt_frame_get_image
                width = mlt_properties_get_int(properties, "width");
                height = mlt_properties_get_int(properties, "height");

                // Get the image
                mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                                "consumer-frame-render",
                                mlt_event_data_from_frame(frame));
                mlt_log_timings_begin();
                mlt_frame_get_image(frame, &image, &priv->image_format, &width, &height, 0);
                mlt_log_timings_end(NULL, "mlt_frame_get_image");
            }

            // A failed fetch stays unrendered so the previous picture is kept.
            if (!mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "get_image_error"))
                mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "rendered", 1);

            // Reset consecutively-skipped counter
            skipped = 0;
        } else // Skip image processing
        {
            // Increment the number of consecutively-skipped frames
            skipped++;

            // If too many (1 sec) consecutively-skipped frames
            if (skipped > drop_max) {
                // Reset cost tracker
                time_process = 0;
                count = 1;
                mlt_log_verbose(self, "too many frames dropped - forcing next frame\n");
            }
        }

        // Get the time to process this frame
        int64_t time_current = time_difference(&ante);

        // If the current time is not suddenly some large amount
        if (time_current < time_process / count * 20 || !time_process || count < 5) {
            // Accumulate the cost for processing this frame
            time_process += time_current;
        } else {
            mlt_log_debug(self,
                          "current %" PRId64 " threshold %" PRId64 " count %d\n",
                          time_current,
                          (int64_t) (time_process / count * 20),
                          count);
            // Ignore the cost of this frame's time
            count--;
        }

        // Determine if we started, resumed, or seeked
        if (!position_continues(frame_speed, pos, last_pos)) {
            start_pos = pos;
            if (priv->speed) {
                priv->preroll = 1;
            }
        }
        last_pos = pos;

        // Do not skip the first 20% of buffer at start, resume, or seek
        if (pos - start_pos <= buffer / 5 + 1) {
            // Reset cost tracker
            time_process = 0;
            count = 1;
        }

        // Reset skip flag
        skip_next = 0;

        // Only consider skipping if the buffer level is low (or really small)
        if (mlt_deque_count(priv->queue) <= buffer / 5 + 1 && count > 1) {
            // Skip next frame if average cost exceeds frame duration.
            if (time_process / count > frame_duration)
                skip_next = 1;
            if (skip_next)
                mlt_log_debug(self,
                              "avg usec %" PRId64 " (%" PRId64 "/%d) duration %d\n",
                              time_process / count,
                              time_process,
                              count,
                              frame_duration);
        }
    }

    // Remove the last frame
    mlt_frame_close(frame);

    // Wipe the queue
    pthread_mutex_lock(&priv->queue_mutex);
    while (mlt_deque_count(priv->queue))
        mlt_frame_close(mlt_deque_pop_back(priv->queue));

    // Close the queue
    mlt_deque_close(priv->queue);
    priv->queue = NULL;
    pthread_mutex_unlock(&priv->queue_mutex);

    mlt_events_fire(MLT_CONSUMER_PROPERTIES(self), "consumer-thread-stopped", mlt_event_data_none());

    return NULL;
}

/** Locate the first unprocessed frame in the queue.
 *
 * When playing with realtime behavior, we do not use the true head, but
 * rather an adjusted process_head. The process_head is adjusted based on
 * the rate of frame-dropping or recovery from frame-dropping. The idea is
 * that as the level of frame-dropping increases to move the process_head
 * closer to the tail because the frames are not completing processing prior
 * to their playout! Then, as frames are not dropped the process_head moves
 * back closer to the head of the queue so that worker threads can work 
 * ahead of the playout point (queue head).
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 * \return an index into the queue
 */

static inline int first_unprocessed_frame(mlt_consumer self)
{
    consumer_private *priv = self->local;
    // Speed 0 keeps a single frame at the head. process_head walks toward the
    // tail while realtime playback is dropping frames, and then skips the
    // paused frame so a seek is never rendered.
    int index = (priv->real_time <= 0 || priv->speed == 0) ? 0 : priv->process_head;
    pthread_mutex_lock(&mlt_frame_processing_mutex);
    while (index < mlt_deque_count(priv->queue)
           && MLT_FRAME(mlt_deque_peek(priv->queue, index))->is_processing)
        index++;
    pthread_mutex_unlock(&mlt_frame_processing_mutex);
    return index;
}

/** The worker thread procedure for parallel processing frames.
 *
 * \private \memberof mlt_consumer_s
 * \param arg a consumer
 */

static void *consumer_worker_thread(void *arg)
{
    // The argument is the consumer
    mlt_consumer self = arg;
    consumer_private *priv = self->local;

    // Get the properties of the consumer
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

    // Get the width and height
    int width = mlt_properties_get_int(properties, "width");
    int height = mlt_properties_get_int(properties, "height");
    mlt_image_format format = priv->image_format;

    // See if video is turned off
    int video_off = mlt_properties_get_int(properties, "video_off");
    int preview_off = mlt_properties_get_int(properties, "preview_off");
    int preview_format = mlt_properties_get_int(properties, "preview_format");

    // General frame variable
    mlt_frame frame = NULL;
    uint8_t *image = NULL;

    if (preview_off && preview_format != 0)
        format = preview_format;

    mlt_events_fire(properties, "consumer-thread-started", mlt_event_data_none());

    // Continue to read ahead
    while (priv->ahead) {
        // Get the next unprocessed frame from the work queue
        pthread_mutex_lock(&priv->queue_mutex);
        int index = first_unprocessed_frame(self);
        while (priv->ahead && index >= mlt_deque_count(priv->queue)) {
            mlt_log_debug(MLT_CONSUMER_SERVICE(self),
                          "waiting in worker index = %d queue count = %d\n",
                          index,
                          mlt_deque_count(priv->queue));
            pthread_cond_wait(&priv->queue_cond, &priv->queue_mutex);
            index = first_unprocessed_frame(self);
        }

        // Mark the frame for processing
        frame = mlt_deque_peek(priv->queue, index);
        if (frame) {
            mlt_log_debug(MLT_CONSUMER_SERVICE(self),
                          "worker processing index = %d frame " MLT_POSITION_FMT
                          " queue count = %d\n",
                          index,
                          mlt_frame_get_position(frame),
                          mlt_deque_count(priv->queue));
            pthread_mutex_lock(&mlt_frame_processing_mutex);
            frame->is_processing = 1;
            pthread_mutex_unlock(&mlt_frame_processing_mutex);
            mlt_properties_inc_ref(MLT_FRAME_PROPERTIES(frame));
        }
        pthread_mutex_unlock(&priv->queue_mutex);

        // If there's no frame, we're probably stopped...
        if (frame == NULL)
            continue;

        // WebVfx uses this to setup a consumer-stopping event handler.
        mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame), "consumer", self, 0, NULL, NULL);

#ifdef DEINTERLACE_ON_NOT_NORMAL_SPEED
        // All non normal playback frames should be shown
        if (frame_speed_class(frame) != 1)
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "consumer.progressive", 1);
#endif

        // Get the image
        if (!video_off) {
            // Fetch width/height again
            width = mlt_properties_get_int(properties, "width");
            height = mlt_properties_get_int(properties, "height");
            mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                            "consumer-frame-render",
                            mlt_event_data_from_frame(frame));
            mlt_frame_get_image(frame, &image, &format, &width, &height, 0);
        }
        // rendered means safe to show. A failed fetch still wakes waiters
        // through get_image_error, or the queue stalls.
        if (video_off || !mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "get_image_error"))
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "rendered", 1);
        mlt_frame_close(frame);

        // Tell a waiting thread (non-realtime main consumer thread) that we are done.
        pthread_mutex_lock(&priv->done_mutex);
        pthread_cond_broadcast(&priv->done_cond);
        pthread_mutex_unlock(&priv->done_mutex);
    }

    return NULL;
}

/** Start the read/render thread.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void consumer_read_ahead_start(mlt_consumer self)
{
    consumer_private *priv = self->local;

    pthread_mutex_lock(&priv->playback_queue_start_mutex);
    if (priv->started) {
        pthread_mutex_unlock(&priv->playback_queue_start_mutex);
        return;
    }

    // We're running now
    priv->ahead = 1;

    // Create the frame queue
    priv->queue = mlt_deque_init();

    // Create the queue mutex
    pthread_mutex_init(&priv->queue_mutex, NULL);

    // Create the condition
    pthread_cond_init(&priv->queue_cond, NULL);

    pthread_mutex_unlock(&priv->playback_queue_start_mutex);
    // Create the read ahead
    mlt_thread_create(self, (mlt_thread_function_t) consumer_read_ahead_thread);
    pthread_mutex_lock(&priv->playback_queue_start_mutex);
    priv->started = 1;
    pthread_mutex_unlock(&priv->playback_queue_start_mutex);
}

/** Start the worker threads.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void consumer_work_start(mlt_consumer self)
{
    consumer_private *priv = self->local;
    int n = abs(priv->real_time);
    pthread_t *thread;

    pthread_mutex_lock(&priv->playback_queue_start_mutex);
    if (priv->started) {
        pthread_mutex_unlock(&priv->playback_queue_start_mutex);
        return;
    }

    thread = calloc(1, sizeof(pthread_t) * n);

    // We're running now
    priv->ahead = 1;
    priv->threads = thread;

    // These keep track of the acceleration of frame dropping or recovery.
    priv->consecutive_dropped = 0;
    priv->consecutive_rendered = 0;

    // This is the position in the queue from which to look for a frame to process.
    // If we always start from the head, then we may likely not complete processing
    // before the frame is played out.
    priv->process_head = 0;
    priv->is_purge = 0;

    // Create the queues
    priv->queue = mlt_deque_init();
    priv->worker_threads = mlt_deque_init();

    // Create the mutexes
    pthread_mutex_init(&priv->queue_mutex, NULL);
    pthread_mutex_init(&priv->done_mutex, NULL);

    // Create the conditions
    pthread_cond_init(&priv->queue_cond, NULL);
    pthread_cond_init(&priv->done_cond, NULL);

    pthread_mutex_unlock(&priv->playback_queue_start_mutex);
    // Create the read ahead
    if (mlt_properties_get(MLT_CONSUMER_PROPERTIES(self), "priority")) {
        struct sched_param priority;
        pthread_attr_t thread_attributes;

        priority.sched_priority = mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(self), "priority");
        pthread_attr_init(&thread_attributes);
        pthread_attr_setschedpolicy(&thread_attributes, SCHED_OTHER);
        pthread_attr_setschedparam(&thread_attributes, &priority);
#if !defined(__ANDROID__) || (defined(__ANDROID__) && __ANDROID_API__ >= 28)
        pthread_attr_setinheritsched(&thread_attributes, PTHREAD_EXPLICIT_SCHED);
#endif
        pthread_attr_setscope(&thread_attributes, PTHREAD_SCOPE_SYSTEM);

        while (n--) {
            if (pthread_create(thread, &thread_attributes, consumer_worker_thread, self) < 0) {
                if (pthread_create(thread, NULL, consumer_worker_thread, self) == 0)
                    mlt_deque_push_back(priv->worker_threads, thread);
            } else {
                mlt_deque_push_back(priv->worker_threads, thread);
            }
            thread++;
        }
        pthread_attr_destroy(&thread_attributes);
    }

    else {
        while (n--) {
            if (pthread_create(thread, NULL, consumer_worker_thread, self) == 0)
                mlt_deque_push_back(priv->worker_threads, thread);
            thread++;
        }
    }
    pthread_mutex_lock(&priv->playback_queue_start_mutex);
    priv->started = 1;
    pthread_mutex_unlock(&priv->playback_queue_start_mutex);
}

/** Stop the read/render thread.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void consumer_read_ahead_stop(mlt_consumer self)
{
    consumer_private *priv = self->local;

    // Make sure we're running
    int expected = 1;
    if (atomic_compare_exchange_strong(&priv->started, &expected, 0)) {
        // Inform thread to stop
        priv->ahead = 0;
        mlt_events_fire(MLT_CONSUMER_PROPERTIES(self), "consumer-stopping", mlt_event_data_none());

        // Broadcast to the condition in case it's waiting
        pthread_mutex_lock(&priv->queue_mutex);
        pthread_cond_broadcast(&priv->queue_cond);
        pthread_mutex_unlock(&priv->queue_mutex);

        // Broadcast to the put condition in case it's waiting
        pthread_mutex_lock(&priv->put_mutex);
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);

        // Join the thread
        mlt_thread_join(self);

        // Destroy the frame queue mutex
        pthread_mutex_destroy(&priv->queue_mutex);

        // Destroy the condition
        pthread_cond_destroy(&priv->queue_cond);

        priv->paused_prefill_requested = 0;
        priv->paused_prefill_active = 0;
        priv->paused_prefill_handoff = 0;
        priv->paused_prefill_ready = 0;
        sync_paused_prefill_ready(self);
    }
}

/** Stop the worker threads.
 *
 * \private \memberof mlt_consumer_s
 * \param self a consumer
 */

static void consumer_work_stop(mlt_consumer self)
{
    consumer_private *priv = self->local;

    // Make sure we're running
    int expected = 1;
    if (atomic_compare_exchange_strong(&priv->started, &expected, 0)) {
        // Inform thread to stop
        priv->ahead = 0;
        mlt_events_fire(MLT_CONSUMER_PROPERTIES(self), "consumer-stopping", mlt_event_data_none());

        // Broadcast to the queue condition in case it's waiting
        pthread_mutex_lock(&priv->queue_mutex);
        pthread_cond_broadcast(&priv->queue_cond);
        pthread_mutex_unlock(&priv->queue_mutex);

        // Broadcast to the put condition in case it's waiting
        pthread_mutex_lock(&priv->put_mutex);
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);

        // Broadcast to the done condition in case it's waiting
        pthread_mutex_lock(&priv->done_mutex);
        pthread_cond_broadcast(&priv->done_cond);
        pthread_mutex_unlock(&priv->done_mutex);

        // Join the threads
        pthread_t *thread;
        while ((thread = mlt_deque_pop_back(priv->worker_threads)))
            pthread_join(*thread, NULL);

        // Deallocate the array of threads
        free(priv->threads);

        // Destroy the mutexes
        pthread_mutex_destroy(&priv->queue_mutex);
        pthread_mutex_destroy(&priv->done_mutex);

        // Destroy the conditions
        pthread_cond_destroy(&priv->queue_cond);
        pthread_cond_destroy(&priv->done_cond);

        // Wipe the queues
        while (mlt_deque_count(priv->queue))
            mlt_frame_close(mlt_deque_pop_back(priv->queue));

        // Close the queues
        mlt_deque_close(priv->queue);
        mlt_deque_close(priv->worker_threads);

        priv->paused_prefill_requested = 0;
        priv->paused_prefill_active = 0;
        priv->paused_prefill_handoff = 0;
        priv->paused_prefill_ready = 0;
        sync_paused_prefill_ready(self);

        mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                        "consumer-thread-stopped",
                        mlt_event_data_none());
    }
}

/** Flush the read/render thread's buffer.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 */

void mlt_consumer_purge(mlt_consumer self)
{
    if (self) {
        consumer_private *priv = self->local;

        pthread_mutex_lock(&priv->put_mutex);
        if (priv->put) {
            mlt_frame_close(priv->put);
            priv->put = NULL;
        }
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);

        if (self->purge)
            self->purge(self);

        pthread_mutex_lock(&priv->playback_queue_start_mutex);
        int queue_started = priv->started && priv->real_time;
        if (queue_started)
            pthread_mutex_lock(&priv->queue_mutex);

        while (priv->started && mlt_deque_count(priv->queue))
            mlt_frame_close(mlt_deque_pop_back(priv->queue));

        if (queue_started) {
            priv->is_purge = 1;
            priv->process_head = 0;
            priv->paused_prefill_requested = 0;
            priv->paused_prefill_active = 0;
            priv->paused_prefill_handoff = 0;
            priv->paused_prefill_ready = 0;
            priv->preroll = 1;
            pthread_cond_broadcast(&priv->queue_cond);
            pthread_mutex_unlock(&priv->queue_mutex);
        }
        pthread_mutex_unlock(&priv->playback_queue_start_mutex);
        if (queue_started) {
            sync_paused_prefill_ready(self);
            if (abs(priv->real_time) > 1) {
                pthread_mutex_lock(&priv->done_mutex);
                pthread_cond_broadcast(&priv->done_cond);
                pthread_mutex_unlock(&priv->done_mutex);
            }
        }

        pthread_mutex_lock(&priv->put_mutex);
        if (priv->put) {
            mlt_frame_close(priv->put);
            priv->put = NULL;
        }
        pthread_cond_broadcast(&priv->put_cond);
        pthread_mutex_unlock(&priv->put_mutex);
    }
}

/** Push a frame to the parallel work queue and record its speed.
 *
 * A paused frame is the only frame in the queue. Reset process_head so a
 * worker does not keep looking past it, and wake every worker: they may be
 * blocked from before the speed changed.
 */

static void worker_queue_frame(consumer_private *priv, mlt_frame frame)
{
    int speed = frame_speed_class(frame);

    pthread_mutex_lock(&priv->queue_mutex);
    if (priv->is_purge) {
        mlt_frame_close(frame);
        pthread_mutex_unlock(&priv->queue_mutex);
        return;
    }
    mlt_deque_push_back(priv->queue, frame);
    priv->speed = speed;
    if (speed == 0) {
        priv->process_head = 0;
        pthread_cond_broadcast(&priv->queue_cond);
    } else {
        pthread_cond_signal(&priv->queue_cond);
    }
    pthread_mutex_unlock(&priv->queue_mutex);
}

/** True once the worker has finished this frame, including a failed fetch.
 *
 * \p rendered stays clear on failure so the card is not shown. Waiters must
 * still wake, or a failed picture stalls the queue.
 */

static int frame_fetch_finished(mlt_frame frame)
{
    mlt_properties properties;

    if (!frame)
        return 0;
    properties = MLT_FRAME_PROPERTIES(frame);
    return mlt_properties_get_int(properties, "rendered")
           || mlt_properties_get_int(properties, "get_image_error");
}

/** Wait until the frame at the head of the work queue has been finished.
 *
 * \p done_mutex is held across the check so a worker cannot mark the frame
 * finished and broadcast between the check and the wait. \p queue_mutex is
 * not held while waiting.
 */

static void worker_wait_for_rendered(consumer_private *priv)
{
    while (priv->ahead && !priv->is_purge) {
        pthread_mutex_lock(&priv->done_mutex);
        pthread_mutex_lock(&priv->queue_mutex);
        mlt_frame front = mlt_deque_count(priv->queue)
                              ? MLT_FRAME(mlt_deque_peek_front(priv->queue))
                              : NULL;
        int finished = frame_fetch_finished(front);
        pthread_mutex_unlock(&priv->queue_mutex);
        if (!front || finished) {
            pthread_mutex_unlock(&priv->done_mutex);
            break;
        }
        pthread_cond_wait(&priv->done_cond, &priv->done_mutex);
        pthread_mutex_unlock(&priv->done_mutex);
    }
}

/** Render a frame the workers did not finish.
 *
 * Render here when no worker owns the image callback. When one does, wait
 * until that fetch finishes. A failed fetch leaves \p rendered clear.
 */

static int render_unprocessed_frame(mlt_consumer self, mlt_frame frame)
{
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    mlt_properties frame_properties = MLT_FRAME_PROPERTIES(frame);

    pthread_mutex_lock(&mlt_frame_processing_mutex);
    int processing = frame->is_processing;
    pthread_mutex_unlock(&mlt_frame_processing_mutex);

    if (processing) {
        while (priv->ahead && !priv->is_purge && !frame_fetch_finished(frame)) {
            pthread_mutex_lock(&priv->done_mutex);
            if (priv->ahead && !priv->is_purge && !frame_fetch_finished(frame))
                pthread_cond_wait(&priv->done_cond, &priv->done_mutex);
            pthread_mutex_unlock(&priv->done_mutex);
        }
    } else {
        int width = mlt_properties_get_int(properties, "width");
        int height = mlt_properties_get_int(properties, "height");
        mlt_image_format format = priv->image_format;
        uint8_t *image = NULL;
        int preview_off = mlt_properties_get_int(properties, "preview_off");
        int preview_format = mlt_properties_get_int(properties, "preview_format");

        if (preview_off && preview_format != 0)
            format = preview_format;
        mlt_events_fire(properties, "consumer-frame-render", mlt_event_data_from_frame(frame));
        mlt_frame_get_image(frame, &image, &format, &width, &height, 0);
        if (!mlt_properties_get_int(frame_properties, "get_image_error"))
            mlt_properties_set_int(frame_properties, "rendered", 1);
    }
    if (mlt_properties_get_int(frame_properties, "get_image_error"))
        mlt_properties_set_int(frame_properties, "rendered", 0);
    return mlt_properties_get_int(frame_properties, "rendered");
}

/** True while the prefill wait still has a queued frame a worker can start.
 *
 * A worker is idle once every queued frame is processing, and an empty queue
 * (after a purge) has nothing to wait for.
 *
 * Lock order: the caller holds \p done_mutex, and this takes \p queue_mutex
 * inside it, as worker_wait_for_rendered() does. Nothing may take done_mutex
 * while holding queue_mutex. The worker threads release queue_mutex before they
 * lock done_mutex to broadcast.
 */

static int worker_prefill_pending(mlt_consumer self, int prefill)
{
    consumer_private *priv = self->local;

    pthread_mutex_lock(&priv->queue_mutex);
    int index = first_unprocessed_frame(self);
    int count = mlt_deque_count(priv->queue);
    pthread_mutex_unlock(&priv->queue_mutex);
    return index < prefill && index < count;
}

/** True while any of the first \p prefill queued frames has not finished rendering.
 *
 * Lock order: same as worker_prefill_pending() (caller holds \p done_mutex).
 */

static int worker_prefill_rendered_pending(mlt_consumer self, int prefill)
{
    consumer_private *priv = self->local;

    pthread_mutex_lock(&priv->queue_mutex);
    int count = mlt_deque_count(priv->queue);
    int limit = MIN(prefill, count);
    int pending = 0;
    for (int i = 0; i < limit; i++) {
        mlt_frame frame = MLT_FRAME(mlt_deque_peek(priv->queue, i));
        if (!frame_fetch_finished(frame)) {
            pending = 1;
            break;
        }
    }
    pthread_mutex_unlock(&priv->queue_mutex);
    return pending;
}

static void on_consumer_paused_prefill(mlt_properties owner,
                                       mlt_consumer self,
                                       mlt_event_data event_data)
{
    (void) owner;
    (void) event_data;
    if (!self)
        return;

    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    if (!priv->started || !priv->ahead || priv->speed != 0)
        return;

    mlt_service prod_service = mlt_service_producer(MLT_CONSUMER_SERVICE(self));
    if (!prod_service)
        return;

    mlt_producer producer = MLT_PRODUCER(prod_service);
    if (mlt_producer_get_speed(producer) != 0.0)
        return;

    mlt_position start_pos = mlt_producer_position(producer);
    if (!paused_prefill_can_fetch(producer, start_pos + 1))
        return;

    if (abs(priv->real_time) == 1) {
        int max_buffer = MAX(mlt_properties_get_int(properties, "buffer"), 0);
        if (paused_prefill_target(self, max_buffer) <= 0)
            return;

        pthread_mutex_lock(&priv->queue_mutex);
        int sync_ready = 0;
        if (priv->ahead && priv->speed == 0
            && (!priv->paused_prefill_active || priv->paused_prefill_start != start_pos)) {
            if (priv->paused_prefill_active) {
                while (mlt_deque_count(priv->queue))
                    mlt_frame_close(mlt_deque_pop_back(priv->queue));
                priv->paused_prefill_active = 0;
                priv->paused_prefill_ready = 0;
                sync_ready = 1;
            }
            priv->paused_prefill_requested = 1;
            priv->paused_prefill_start = start_pos;
            priv->paused_prefill_next = start_pos;
            pthread_cond_broadcast(&priv->queue_cond);
        }
        pthread_mutex_unlock(&priv->queue_mutex);
        if (sync_ready)
            sync_paused_prefill_ready(self);
    } else if (abs(priv->real_time) > 1) {
        int threads = abs(priv->real_time);
        int buffer = mlt_properties_get_int(properties, "_buffer");
        buffer = buffer > 0 ? buffer : mlt_properties_get_int(properties, "buffer");
        int headroom = (priv->real_time < 0) ? threads : (2 + threads * threads);
        buffer = MAX(buffer, headroom);
        int target = paused_prefill_target(self, buffer);
        if (target <= 0)
            return;

        int audio_off = mlt_properties_get_int(properties, "audio_off");
        int samples = 0;
        void *audio = NULL;
        mlt_position fetch_pos = start_pos;

        pthread_mutex_lock(&priv->queue_mutex);
        if (!priv->ahead || priv->speed != 0
            || (priv->paused_prefill_active && priv->paused_prefill_start == start_pos)) {
            pthread_mutex_unlock(&priv->queue_mutex);
            return;
        }
        while (mlt_deque_count(priv->queue))
            mlt_frame_close(mlt_deque_pop_back(priv->queue));
        int clear_ready = priv->paused_prefill_ready;
        priv->is_purge = 0;
        priv->process_head = 0;
        priv->paused_prefill_active = 1;
        priv->paused_prefill_ready = 0;
        priv->paused_prefill_start = start_pos;
        priv->paused_prefill_next = start_pos;
        pthread_mutex_unlock(&priv->queue_mutex);
        if (clear_ready)
            sync_paused_prefill_ready(self);

        int queued = 0;
        while (priv->ahead && queued < target && paused_prefill_can_fetch(producer, fetch_pos)) {
            if (priv->is_purge || mlt_producer_get_speed(producer) != 0.0
                || mlt_properties_get_int(properties, "refresh") > 0)
                break;

            mlt_frame frame = paused_prefill_get_frame(self, producer, fetch_pos);
            if (!frame)
                break;

            if (!audio_off) {
                samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                            priv->frequency,
                                                            priv->aud_counter++);
                mlt_frame_get_audio(frame,
                                    &audio,
                                    &priv->audio_format,
                                    &priv->frequency,
                                    &priv->channels,
                                    &samples);
            }

            pthread_mutex_lock(&priv->queue_mutex);
            if (!priv->ahead || priv->is_purge || !priv->paused_prefill_active) {
                mlt_frame_close(frame);
                pthread_mutex_unlock(&priv->queue_mutex);
                break;
            }
            mlt_deque_push_back(priv->queue, frame);
            priv->paused_prefill_next = ++fetch_pos;
            queued++;
            pthread_cond_signal(&priv->queue_cond);
            pthread_mutex_unlock(&priv->queue_mutex);
        }

        pthread_mutex_lock(&priv->queue_mutex);
        int sync_ready = 0;
        if (priv->paused_prefill_active && queued > 0 && !priv->is_purge && priv->ahead) {
            priv->paused_prefill_ready = 1;
            sync_ready = 1;
            pthread_cond_broadcast(&priv->queue_cond);
        } else if (priv->paused_prefill_active && queued == 0) {
            priv->paused_prefill_active = 0;
            priv->paused_prefill_ready = 0;
            sync_ready = 1;
        }
        pthread_mutex_unlock(&priv->queue_mutex);
        if (sync_ready)
            sync_paused_prefill_ready(self);
    }
}

/** Use multiple worker threads and a work queue.
 */

static mlt_frame worker_get_frame(mlt_consumer self, mlt_properties properties)
{
    // Frame to return
    mlt_frame frame = NULL;
    consumer_private *priv = self->local;
    int threads = abs(priv->real_time);
    int audio_off = mlt_properties_get_int(properties, "audio_off");
    int samples = 0;
    void *audio = NULL;
    int buffer = mlt_properties_get_int(properties, "_buffer");
    buffer = buffer > 0 ? buffer : mlt_properties_get_int(properties, "buffer");
    // This is a heuristic to determine a suitable minimum buffer size for the number of threads.
    int headroom = (priv->real_time < 0) ? threads : (2 + threads * threads);
    buffer = MAX(buffer, headroom);
    int prefill = mlt_properties_get_int(properties, "prefill");
    prefill = prefill > 0 && prefill < buffer ? prefill : buffer;

    // Start worker threads if not already started.
    if (!priv->ahead) {
        set_audio_format(self);
        set_image_format(self);
        consumer_work_start(self);

        // Fill the work queue.
        int i = buffer;
        while (priv->ahead && !priv->is_purge && i--) {
            frame = mlt_consumer_get_frame(self);
            if (frame) {
                // Process the audio
                if (!audio_off) {
                    samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                                priv->frequency,
                                                                priv->aud_counter++);
                    mlt_frame_get_audio(frame,
                                        &audio,
                                        &priv->audio_format,
                                        &priv->frequency,
                                        &priv->channels,
                                        &samples);
                }
                worker_queue_frame(priv, frame);
                buffer = (priv->speed == 0) ? 1 : buffer;
            }
        }

        // Wait for prefill. A purge, or a frame that is already past the
        // prefill count, leaves fewer unprocessed frames than prefill asks for.
        // Nothing queues more while this waits, so only wait while a worker
        // still has a queued frame to start or finish. The check holds
        // done_mutex so a worker cannot broadcast between check and wait.
        while (priv->ahead && !priv->is_purge) {
            pthread_mutex_lock(&priv->done_mutex);
            if (!priv->ahead || priv->is_purge || !worker_prefill_pending(self, prefill)) {
                pthread_mutex_unlock(&priv->done_mutex);
                break;
            }
            pthread_cond_wait(&priv->done_cond, &priv->done_mutex);
            pthread_mutex_unlock(&priv->done_mutex);
        }
        // Leave process_head at 0 when the prefill ended on a paused frame or purge.
        pthread_mutex_lock(&priv->queue_mutex);
        if (priv->speed != 0 && !priv->is_purge) {
            priv->process_head = threads;
            priv->preroll = 0;
        } else {
            priv->preroll = 1;
        }
        pthread_mutex_unlock(&priv->queue_mutex);
    } else {
        // Consume a purge raised between worker_get_frame() calls before
        // fetching replacement frames, and check if we are resuming from paused prefill.
        pthread_mutex_lock(&priv->queue_mutex);
        priv->is_purge = 0;
        if (priv->paused_prefill_active) {
            mlt_service prod_service = mlt_service_producer(MLT_CONSUMER_SERVICE(self));
            mlt_producer producer = prod_service ? MLT_PRODUCER(prod_service) : NULL;
            mlt_position pstart = priv->paused_prefill_start;
            mlt_position next_pos = priv->paused_prefill_next;
            int hit = producer && mlt_producer_get_speed(producer) == 1.0
                      && mlt_producer_position(producer) == pstart
                      && mlt_deque_count(priv->queue) > 0;
            priv->paused_prefill_active = 0;
            priv->paused_prefill_ready = 0;
            if (hit) {
                priv->speed = 1;
                priv->preroll = 1;
                priv->process_head = 0;
                pthread_mutex_unlock(&priv->queue_mutex);
                if (!paused_prefill_commit_seek(self, producer, pstart, next_pos)) {
                    pthread_mutex_lock(&priv->queue_mutex);
                    while (mlt_deque_count(priv->queue))
                        mlt_frame_close(mlt_deque_pop_back(priv->queue));
                    priv->preroll = 1;
                    priv->process_head = 0;
                    pthread_mutex_unlock(&priv->queue_mutex);
                }
                sync_paused_prefill_ready(self);
            } else {
                while (mlt_deque_count(priv->queue))
                    mlt_frame_close(mlt_deque_pop_back(priv->queue));
                priv->preroll = 1;
                priv->process_head = 0;
                pthread_mutex_unlock(&priv->queue_mutex);
                sync_paused_prefill_ready(self);
            }
        } else {
            pthread_mutex_unlock(&priv->queue_mutex);
        }
    }

    //	mlt_log_verbose( MLT_CONSUMER_SERVICE(self), "size %d done count %d work count %d process_head %d\n",
    //		threads, first_unprocessed_frame( self ), mlt_deque_count( priv->queue ), priv->process_head );

    // A stop during prefill leaves the filled frames on the queue. Returning
    // one aliases that pointer; consumer_work_stop closes it too.
    if (!priv->ahead)
        return NULL;

    while (priv->ahead && !priv->is_purge && mlt_deque_count(priv->queue) < buffer) {
        frame = mlt_consumer_get_frame(self);
        if (frame) {
            // Process the audio
            if (!audio_off) {
                samples = mlt_audio_calculate_frame_samples(priv->fps,
                                                            priv->frequency,
                                                            priv->aud_counter++);
                mlt_frame_get_audio(frame,
                                    &audio,
                                    &priv->audio_format,
                                    &priv->frequency,
                                    &priv->channels,
                                    &samples);
            }
            worker_queue_frame(priv, frame);
            buffer = (priv->speed == 0) ? 1 : buffer;
        }
    }

    if (!priv->ahead)
        return NULL;

    // Wait for prefill when resuming playback after a pause or purge.
    if (priv->preroll && priv->speed != 0) {
        int preroll_count = (priv->real_time > 1) ? MIN(MAX(prefill, threads + 1), buffer)
                                                  : prefill;
        pthread_mutex_lock(&priv->queue_mutex);
        if (priv->process_head != 0) {
            priv->process_head = 0;
            pthread_cond_broadcast(&priv->queue_cond);
        }
        pthread_mutex_unlock(&priv->queue_mutex);
        while (priv->ahead && !priv->is_purge) {
            pthread_mutex_lock(&priv->done_mutex);
            if (!priv->ahead || priv->is_purge
                || !worker_prefill_rendered_pending(self, preroll_count)) {
                pthread_mutex_unlock(&priv->done_mutex);
                break;
            }
            pthread_cond_wait(&priv->done_cond, &priv->done_mutex);
            pthread_mutex_unlock(&priv->done_mutex);
        }
        pthread_mutex_lock(&priv->queue_mutex);
        if (!priv->is_purge) {
            priv->process_head = threads;
            priv->preroll = 0;
        }
        pthread_mutex_unlock(&priv->queue_mutex);
    } else if (priv->speed == 0) {
        priv->preroll = 1;
    }

    if (!priv->ahead)
        return NULL;

    // real_time < 0 plays only rendered frames. Realtime mode (real_time > 1)
    // drops late frames instead, but a paused frame must be rendered too.
    // Otherwise the consumer drops it and a seek while stopped never appears.
    if (priv->ahead && !priv->is_purge && (priv->real_time < 0 || priv->speed == 0))
        worker_wait_for_rendered(priv);

    // Get the frame from the queue.
    pthread_mutex_lock(&priv->queue_mutex);
    frame = mlt_deque_pop_front(priv->queue);
    if (!frame)
        priv->is_purge = 0;
    pthread_mutex_unlock(&priv->queue_mutex);
    if (!frame)
        return frame;

    // Adapt the worker process head to the runtime conditions.
    if (priv->real_time > 0) {
        if (mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "rendered")) {
            priv->consecutive_dropped = 0;
            if (priv->process_head > threads && priv->consecutive_rendered >= priv->process_head)
                priv->process_head--;
            else
                priv->consecutive_rendered++;
        } else if (priv->speed != 0) {
            priv->consecutive_rendered = 0;
            if (priv->process_head < buffer - threads && priv->consecutive_dropped > threads)
                priv->process_head++;
            else
                priv->consecutive_dropped++;
        }
        //		mlt_log_verbose( MLT_CONSUMER_SERVICE(self), "dropped %d rendered %d process_head %d\n",
        //			priv->consecutive_dropped, priv->consecutive_rendered, priv->process_head );

        // Check for too many consecutively dropped frames
        if (priv->consecutive_dropped > mlt_properties_get_int(properties, "drop_max")) {
            int orig_buffer = mlt_properties_get_int(properties, "buffer");
            int prefill = mlt_properties_get_int(properties, "prefill");
            mlt_log_verbose(self, "too many frames dropped - ");

            // If using a default low-latency buffer level (SDL) and below the limit
            if ((orig_buffer == 1 || prefill == 1) && buffer < (threads + 1) * 10) {
                // Auto-scale the buffer to compensate
                mlt_log_verbose(self, "increasing buffer to %d\n", buffer + threads);
                mlt_properties_set_int(properties, "_buffer", buffer + threads);
                priv->consecutive_dropped = priv->fps / 2;
            } else {
                // Fetch here, or wait if a worker already owns the callback.
                mlt_log_verbose(self, "forcing next frame\n");
                render_unprocessed_frame(self, frame);
                priv->consecutive_dropped = 0;
            }
        }
        if (!mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "rendered")) {
            int dropped = mlt_properties_get_int(properties, "drop_count");
            mlt_properties_set_int(properties, "drop_count", ++dropped);
            mlt_log_verbose(MLT_CONSUMER_SERVICE(self), "dropped video frame %d\n", dropped);
        }
    }
    pthread_mutex_lock(&priv->queue_mutex);
    int purged = priv->is_purge;
    if (purged)
        priv->is_purge = 0;
    pthread_mutex_unlock(&priv->queue_mutex);
    if (purged) {
        mlt_frame_close(frame);
        return NULL;
    }
    // Keep the frame so its audio stays with the timeline. rendered is
    // clear when the picture fetch failed, so display skips the card.
    return frame;
}

/** Get the next frame from the producer connected to a consumer.
 *
 * Typically, one uses this instead of \p mlt_consumer_get_frame to make
 * the asynchronous/real-time behavior configurable at runtime.
 * You should close the frame returned from this when you are done with it.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return a frame
 */

mlt_frame mlt_consumer_rt_frame(mlt_consumer self)
{
    // Frame to return
    mlt_frame frame = NULL;

    // Get the properties
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    consumer_private *priv = self->local;

    // Check if the user has requested real time or not
    if (priv->real_time > 1 || priv->real_time < -1) {
        // see above
        return worker_get_frame(self, properties);
    } else if (priv->real_time == 1 || priv->real_time == -1) {
        int size = 1;
        int buffer = mlt_properties_get_int(properties, "buffer");
        int prefill = mlt_properties_get_int(properties, "prefill");
        int preroll_size = prefill > 0 && prefill < buffer ? prefill : buffer;

        if (priv->preroll) {
#ifndef _WIN32
            consumer_read_ahead_start(self);
#endif
            if (buffer > 1 && priv->speed)
                size = preroll_size;
            priv->preroll = 0;
        }

        // Get frame from queue
        int clear_prefill_ready = 0;
        pthread_mutex_lock(&priv->queue_mutex);
        if (priv->paused_prefill_active) {
            mlt_service prod_service = mlt_service_producer(MLT_CONSUMER_SERVICE(self));
            mlt_producer producer = prod_service ? MLT_PRODUCER(prod_service) : NULL;
            clear_prefill_ready = 1;
            priv->paused_prefill_ready = 0;
            if (producer && mlt_producer_get_speed(producer) == 1.0
                && mlt_producer_position(producer) == priv->paused_prefill_start
                && mlt_deque_count(priv->queue) > 0) {
                priv->paused_prefill_active = 0;
                priv->paused_prefill_requested = 0;
                priv->paused_prefill_handoff = 1;
                priv->speed = 1;
                priv->preroll = 0;
                size = 1;
                pthread_cond_broadcast(&priv->queue_cond);
            } else {
                priv->paused_prefill_active = 0;
                priv->paused_prefill_requested = 0;
                priv->paused_prefill_handoff = 0;
                while (mlt_deque_count(priv->queue))
                    mlt_frame_close(mlt_deque_pop_back(priv->queue));
                priv->is_purge = 1;
                priv->preroll = 1;
                if (buffer > 1 && producer && mlt_producer_get_speed(producer) != 0.0) {
                    size = preroll_size;
                    priv->preroll = 0;
                }
                pthread_cond_broadcast(&priv->queue_cond);
            }
        } else if (priv->paused_prefill_requested) {
            priv->paused_prefill_requested = 0;
        }
        mlt_log_timings_begin();
        while (priv->ahead && mlt_deque_count(priv->queue) < size) {
            pthread_cond_wait(&priv->queue_cond, &priv->queue_mutex);
            if (priv->speed == 0) {
                size = 1;
            } else if (priv->preroll) {
                if (buffer > 1 && priv->speed)
                    size = preroll_size;
                priv->preroll = 0;
            }
        }
        frame = mlt_deque_pop_front(priv->queue);
        mlt_log_timings_end(NULL, "wait_for_frame_queue");
        pthread_cond_broadcast(&priv->queue_cond);
        pthread_mutex_unlock(&priv->queue_mutex);
        if (clear_prefill_ready)
            sync_paused_prefill_ready(self);
        if (priv->real_time == 1 && frame
            && !mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "rendered")) {
            int dropped = mlt_properties_get_int(properties, "drop_count");
            mlt_properties_set_int(properties, "drop_count", ++dropped);
            mlt_log_verbose(MLT_CONSUMER_SERVICE(self), "dropped video frame %d\n", dropped);
        }
    } else // real_time == 0
    {
        if (!priv->ahead) {
            priv->ahead = 1;
            mlt_events_fire(properties, "consumer-thread-started", mlt_event_data_none());
        }
        // Get the frame in non real time
        frame = mlt_consumer_get_frame(self);

        // This isn't true, but from the consumers perspective it is
        if (frame != NULL) {
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "rendered", 1);

            // WebVfx uses this to setup a consumer-stopping event handler.
            mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame), "consumer", self, 0, NULL, NULL);
        }
    }

    return frame;
}

/** Callback for the implementation to indicate a stopped condition.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 */

void mlt_consumer_stopped(mlt_consumer self)
{
    mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "running", 0);
    mlt_events_fire(MLT_CONSUMER_PROPERTIES(self), "consumer-stopped", mlt_event_data_none());
    mlt_event_unblock(((consumer_private *) self->local)->event_listener);
}

/** Stop the consumer.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return true if there was an error
 */

int mlt_consumer_stop(mlt_consumer self)
{
    if (!self) {
        return 1;
    }

    // Get the properties
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);
    consumer_private *priv = self->local;

    stop_playback_wakeup(self);

    // Just in case...
    mlt_log(MLT_CONSUMER_SERVICE(self), MLT_LOG_DEBUG, "stopping put waiting\n");
    pthread_mutex_lock(&priv->put_mutex);
    priv->put_active = 0;
    pthread_cond_broadcast(&priv->put_cond);
    pthread_mutex_unlock(&priv->put_mutex);

    // Stop the consumer
    mlt_log(MLT_CONSUMER_SERVICE(self), MLT_LOG_DEBUG, "stopping consumer\n");

    // Cancel the read ahead threads
    if (priv->started) {
        // Unblock the consumer calling mlt_consumer_rt_frame
        pthread_mutex_lock(&priv->queue_mutex);
        pthread_cond_broadcast(&priv->queue_cond);
        pthread_mutex_unlock(&priv->queue_mutex);
    }

    // Invoke the child callback
    if (self->stop != NULL)
        self->stop(self);

    // Check if the user has requested real time or not and stop if necessary
    mlt_log(MLT_CONSUMER_SERVICE(self), MLT_LOG_DEBUG, "stopping read_ahead\n");
    if (abs(priv->real_time) == 1)
        consumer_read_ahead_stop(self);
    else if (abs(priv->real_time) > 1)
        consumer_work_stop(self);

    // Kill the test card
    mlt_properties_set_data(properties, "test_card_producer", NULL, 0, NULL, NULL);

    // Check and run a post command
    if (mlt_properties_exists(properties, "post")) {
        if (!ante_post_commands_allowed()) {
            mlt_log_warning(
                MLT_CONSUMER_SERVICE(self),
                "Ignoring \"post\" command because execution of ante/post commands is "
                "disabled by default for security reasons. Set the environment variable "
                "MLT_CONSUMER_ANTE_POST_ALLOWED=1 to allow it.\n");
        } else if (system(mlt_properties_get(properties, "post")) == -1) {
            mlt_log_error(MLT_CONSUMER_SERVICE(self), "post: system() failed!\n");
        }
    }

    mlt_log(MLT_CONSUMER_SERVICE(self), MLT_LOG_DEBUG, "stopped\n");

    return 0;
}

/** Determine if the consumer is stopped.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 * \return true if the consumer is stopped
 */

int mlt_consumer_is_stopped(mlt_consumer self)
{
    // Check if the consumer is stopped
    if (self && self->is_stopped)
        return self->is_stopped(self);

    return 0;
}

/** Close and destroy the consumer.
 *
 * \public \memberof mlt_consumer_s
 * \param self a consumer
 */

void mlt_consumer_close(mlt_consumer self)
{
    if (self != NULL && mlt_properties_dec_ref(MLT_CONSUMER_PROPERTIES(self)) <= 0) {
        // Get the childs close function
        void (*consumer_close)() = self->close;

        if (consumer_close) {
            // Just in case...
            //mlt_consumer_stop( self );

            self->close = NULL;
            consumer_close(self);
        } else {
            consumer_private *priv = self->local;

            // Make sure it only gets called once
            self->parent.close = NULL;
            close_playback(self);

            // Destroy the push mutex and condition
            pthread_mutex_destroy(&priv->put_mutex);
            pthread_cond_destroy(&priv->put_cond);

            pthread_mutex_destroy(&priv->position_mutex);
            pthread_mutex_destroy(&priv->prefill_ready_mutex);
            pthread_mutex_destroy(&priv->playback_wakeup_mutex);
            pthread_mutex_destroy(&priv->playback_queue_start_mutex);
            pthread_cond_destroy(&priv->playback_wakeup_cond);

            mlt_service_close(&self->parent);
            free(priv);
        }
    }
}

/** Get the position of the last frame shown.
 *
 * \public \memberof mlt_consumer_s
 * \param consumer a consumer
 * \return the position
 */

mlt_position mlt_consumer_position(mlt_consumer consumer)
{
    consumer_private *priv = consumer->local;
    pthread_mutex_lock(&priv->position_mutex);
    mlt_position result = priv->position;
    pthread_mutex_unlock(&priv->position_mutex);
    return result;
}

static void mlt_thread_create(mlt_consumer self, mlt_thread_function_t function)
{
    consumer_private *priv = self->local;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(self);

    if (mlt_properties_get(MLT_CONSUMER_PROPERTIES(self), "priority")) {
        struct sched_param priority;
        priority.sched_priority = mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(self), "priority");
        mlt_event_data_thread data = {.thread = &priv->ahead_thread,
                                      .priority = &priority.sched_priority,
                                      .function = function,
                                      .data = self};
        if (mlt_events_fire(properties, "consumer-thread-create", mlt_event_data_from_object(&data))
            < 1) {
            pthread_attr_t thread_attributes;
            pthread_attr_init(&thread_attributes);
            pthread_attr_setschedpolicy(&thread_attributes, SCHED_OTHER);
            pthread_attr_setschedparam(&thread_attributes, &priority);
#if !defined(__ANDROID__) \
    || (defined(__ANDROID__) \
        && __ANDROID_API__ \
               >= 28) // pthread_attr_setinheritsched is not available until API level 28
            pthread_attr_setinheritsched(&thread_attributes, PTHREAD_EXPLICIT_SCHED);
#endif
            pthread_attr_setscope(&thread_attributes, PTHREAD_SCOPE_SYSTEM);
            priv->ahead_thread = malloc(sizeof(pthread_t));
            pthread_t *handle = priv->ahead_thread;
            if (pthread_create((pthread_t *) &(*handle), &thread_attributes, function, self) < 0)
                pthread_create((pthread_t *) &(*handle), NULL, function, self);
            pthread_attr_destroy(&thread_attributes);
        }
    } else {
        int priority = -1;
        mlt_event_data_thread data = {.thread = &priv->ahead_thread,
                                      .priority = &priority,
                                      .function = function,
                                      .data = self};
        if (mlt_events_fire(properties, "consumer-thread-create", mlt_event_data_from_object(&data))
            < 1) {
            priv->ahead_thread = malloc(sizeof(pthread_t));
            pthread_t *handle = priv->ahead_thread;
            pthread_create((pthread_t *) &(*handle), NULL, function, self);
        }
    }
}

static void mlt_thread_join(mlt_consumer self)
{
    consumer_private *priv = self->local;
    mlt_event_data_thread data
        = {.thread = &priv->ahead_thread, .priority = NULL, .function = NULL, .data = self};
    if (mlt_events_fire(MLT_CONSUMER_PROPERTIES(self),
                        "consumer-thread-join",
                        mlt_event_data_from_object(&data))
        < 1) {
        pthread_t *handle = priv->ahead_thread;
        pthread_join(*handle, NULL);
        free(priv->ahead_thread);
    }
    priv->ahead_thread = NULL;
}
