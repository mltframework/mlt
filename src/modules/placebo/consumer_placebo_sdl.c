/*
 * consumer_placebo_sdl.c -- Vulkan preview through an SDL window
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

#include "sdl_display.h"

#include <framework/mlt.h>

#include <SDL.h>

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _MSC_VER
#include <gettimeofday.h>
#else
#include <sys/time.h>
#endif

#define SDL_AUDIO_BUFFER_MIN_BYTES (2048 * 5 * (int) sizeof(float) * 2)

typedef struct consumer_sdl_s *consumer_sdl;

struct consumer_sdl_s
{
    struct mlt_consumer_s parent;
    mlt_properties properties;
    mlt_deque queue;
    pthread_t thread;
    int joined;
    atomic_int running;
    uint8_t *audio_buffer;
    int audio_buffer_size;
    int audio_avail;
    int audio_counter;
    pthread_mutex_t audio_mutex;
    pthread_cond_t audio_cond;
    pthread_mutex_t video_mutex;
    pthread_cond_t video_cond;
    int width;
    int height;
    int out_channels;
    int is_purge;
    SDL_AudioDeviceID audio_dev;
    placebo_sdl_display display;
};

static int consumer_start(mlt_consumer parent);
static int consumer_stop(mlt_consumer parent);
static int consumer_is_stopped(mlt_consumer parent);
static void consumer_purge(mlt_consumer parent);
static void consumer_close(mlt_consumer parent);
static void *consumer_thread(void *arg);

static SDL_AudioDeviceID open_audio(const SDL_AudioSpec *desired, SDL_AudioSpec *obtained)
{
    SDL_AudioDeviceID dev
        = SDL_OpenAudioDevice(NULL, 0, desired, obtained, SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
    int i;

    if (dev != 0)
        return dev;

    mlt_log_info(NULL, "Failed to open audio device: %s\n", SDL_GetError());
    for (i = 0; i < SDL_GetNumAudioDrivers(); i++) {
        const char *driver = SDL_GetAudioDriver(i);
        if (!strcmp(driver, "disk") || !strcmp(driver, "dummy"))
            continue;
        if (SDL_AudioInit(driver) != 0)
            continue;
        dev = SDL_OpenAudioDevice(NULL, 0, desired, obtained, SDL_AUDIO_ALLOW_CHANNELS_CHANGE);
        if (dev != 0)
            return dev;
    }

    if (desired->channels > 2) {
        SDL_AudioSpec stereo = *desired;
        stereo.channels = 2;
        SDL_AudioInit(NULL);
        return open_audio(&stereo, obtained);
    }
    return 0;
}

static int ensure_buffer_capacity(uint8_t **buffer, int *capacity, int minimum)
{
    uint8_t *resized;

    if (!buffer || !capacity || minimum <= 0)
        return 1;
    if (*capacity >= minimum)
        return 0;
    resized = realloc(*buffer, minimum);
    if (!resized)
        return 1;
    *buffer = resized;
    *capacity = minimum;
    return 0;
}

static void sdl_fill_audio(void *udata, uint8_t *stream, int len)
{
    consumer_sdl self = udata;
    double volume = mlt_properties_get_double(self->properties, "volume");

    memset(stream, 0, len);
    pthread_mutex_lock(&self->audio_mutex);
    while (self->running && len > self->audio_avail)
        pthread_cond_wait(&self->audio_cond, &self->audio_mutex);

    if (self->audio_avail >= len) {
        if (volume != 1.0)
            SDL_MixAudioFormat(stream,
                               self->audio_buffer,
                               AUDIO_F32SYS,
                               len,
                               (int) ((float) SDL_MIX_MAXVOLUME * volume));
        else
            memcpy(stream, self->audio_buffer, len);
        self->audio_avail -= len;
        memmove(self->audio_buffer, self->audio_buffer + len, self->audio_avail);
    } else if (self->audio_avail > 0) {
        SDL_MixAudioFormat(stream,
                           self->audio_buffer,
                           AUDIO_F32SYS,
                           self->audio_avail,
                           (int) ((float) SDL_MIX_MAXVOLUME * volume));
        self->audio_avail = 0;
    }
    pthread_cond_broadcast(&self->audio_cond);
    pthread_mutex_unlock(&self->audio_mutex);
}

static int consumer_play_audio(consumer_sdl self, mlt_frame frame, int init_audio, int *duration)
{
    mlt_properties properties = self->properties;
    mlt_audio_format afmt = mlt_audio_f32le;
    int channels = mlt_properties_get_int(properties, "channels");
    int frequency = mlt_properties_get_int(properties, "frequency");
    int scrub = mlt_properties_get_int(properties, "scrub_audio");
    int samples = mlt_audio_calculate_frame_samples(mlt_properties_get_double(properties, "fps"),
                                                    frequency,
                                                    self->audio_counter++);
    float *pcm;

    mlt_frame_get_audio(frame, (void **) &pcm, &afmt, &frequency, &channels, &samples);
    *duration = ((samples * 1000) / frequency);
    pcm += mlt_properties_get_int(properties, "audio_offset");

    if (mlt_properties_get_int(properties, "audio_off"))
        return 1;

    if (init_audio == 1) {
        SDL_AudioSpec request;
        SDL_AudioSpec got;
        int audio_buffer = mlt_properties_get_int(properties, "audio_buffer");
        int audio_queue_size;

        memset(&request, 0, sizeof(request));
        request.freq = frequency;
        request.format = AUDIO_F32SYS;
        request.channels = channels;
        request.samples = audio_buffer > 0 ? audio_buffer : 2048;
        request.callback = sdl_fill_audio;
        request.userdata = self;
        self->audio_dev = open_audio(&request, &got);
        if (self->audio_dev == 0) {
            mlt_log_error(MLT_CONSUMER_SERVICE(&self->parent), "SDL failed to open audio\n");
            return 2;
        }
        audio_queue_size = got.size > SDL_AUDIO_BUFFER_MIN_BYTES ? got.size
                                                                 : SDL_AUDIO_BUFFER_MIN_BYTES;
        if (ensure_buffer_capacity(&self->audio_buffer, &self->audio_buffer_size, audio_queue_size)) {
            SDL_CloseAudioDevice(self->audio_dev);
            self->audio_dev = 0;
            return 2;
        }
        self->out_channels = got.channels;
        SDL_PauseAudioDevice(self->audio_dev, 0);
        init_audio = 0;
    }

    if (init_audio == 0 && pcm) {
        mlt_properties frame_properties = MLT_FRAME_PROPERTIES(frame);
        int samples_copied = 0;
        int dst_stride = self->out_channels * (int) sizeof(*pcm);

        pthread_mutex_lock(&self->audio_mutex);
        while (self->running && samples_copied < samples) {
            int sample_space = (self->audio_buffer_size - self->audio_avail) / dst_stride;
            while (self->running && sample_space == 0) {
                struct timeval now;
                struct timespec tm;

                gettimeofday(&now, NULL);
                tm.tv_sec = now.tv_sec + 1;
                tm.tv_nsec = now.tv_usec * 1000;
                pthread_cond_timedwait(&self->audio_cond, &self->audio_mutex, &tm);
                sample_space = (self->audio_buffer_size - self->audio_avail) / dst_stride;
                if (sample_space == 0 && self->running) {
                    mlt_log_warning(MLT_CONSUMER_SERVICE(&self->parent), "audio timed out\n");
                    pthread_mutex_unlock(&self->audio_mutex);
                    if (self->audio_dev) {
                        SDL_CloseAudioDevice(self->audio_dev);
                        self->audio_dev = 0;
                    }
                    return 1;
                }
            }
            if (self->running) {
                int samples_to_copy = samples - samples_copied;
                int dst_bytes;

                if (samples_to_copy > sample_space)
                    samples_to_copy = sample_space;
                dst_bytes = samples_to_copy * dst_stride;
                if (scrub || mlt_properties_get_double(frame_properties, "_speed") == 1) {
                    if (channels == self->out_channels) {
                        memcpy(&self->audio_buffer[self->audio_avail], pcm, dst_bytes);
                        pcm += samples_to_copy * channels;
                    } else {
                        float *dest = (float *) &self->audio_buffer[self->audio_avail];
                        int i = samples_to_copy + 1;
                        while (--i) {
                            memcpy(dest, pcm, dst_stride);
                            pcm += channels;
                            dest += self->out_channels;
                        }
                    }
                } else {
                    memset(&self->audio_buffer[self->audio_avail], 0, dst_bytes);
                    pcm += samples_to_copy * channels;
                }
                self->audio_avail += dst_bytes;
                samples_copied += samples_to_copy;
            }
            pthread_cond_broadcast(&self->audio_cond);
        }
        pthread_mutex_unlock(&self->audio_mutex);
    }
    return init_audio;
}

static int consumer_play_video(consumer_sdl self, mlt_frame frame)
{
    mlt_properties properties = self->properties;
    mlt_image_format format = mlt_image_vulkan;
    int width = self->width;
    int height = self->height;
    uint8_t *image = NULL;
    int video_off = mlt_properties_get_int(properties, "video_off");

    if (self->running && !video_off) {
        /* start() owns the window and the swapchain. Creating either here
           races melt's SDL_PollEvent and can build a swapchain on a hidden window. */
        if (!self->display.swapchain)
            return 1;
        mlt_frame_get_image(frame, &image, &format, &width, &height, 0);
        if (mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "get_image_error")) {
            image = NULL;
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "rendered", 0);
        }
        if (self->running && image && width > 0 && height > 0) {
            self->width = width;
            self->height = height;
            placebo_sdl_display_present(&self->display,
                                        MLT_CONSUMER_SERVICE(&self->parent),
                                        properties,
                                        frame,
                                        image,
                                        format,
                                        width,
                                        height);
        }
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
    } else if (self->running) {
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
    }
    return 0;
}

static void *video_thread(void *arg)
{
    consumer_sdl self = arg;
    struct timeval now;
    int64_t start = 0;
    int64_t elapsed = 0;
    struct timespec tm;
    mlt_frame next = NULL;
    mlt_properties properties = NULL;
    double speed = 0;
    int real_time = mlt_properties_get_int(self->properties, "real_time");

    gettimeofday(&now, NULL);
    start = (int64_t) now.tv_sec * 1000000 + now.tv_usec;

    while (self->running) {
        pthread_mutex_lock(&self->video_mutex);
        next = mlt_deque_pop_front(self->queue);
        while (next == NULL && self->running) {
            pthread_cond_wait(&self->video_cond, &self->video_mutex);
            next = mlt_deque_pop_front(self->queue);
        }
        pthread_mutex_unlock(&self->video_mutex);

        if (!self->running || next == NULL)
            break;

        properties = MLT_FRAME_PROPERTIES(next);
        speed = mlt_properties_get_double(properties, "_speed");
        gettimeofday(&now, NULL);
        elapsed = ((int64_t) now.tv_sec * 1000000 + now.tv_usec) - start;

        /* Same clock as the sdl2 consumer. real_time=1 leaves rendered=0
           when the read-ahead skips a frame. Drawing it here would run
           get_image on this thread and miss the next deadline. */
        if (mlt_properties_get_int(properties, "rendered") == 1 && self->running) {
            int64_t scheduled = mlt_properties_get_int(properties, "playtime");
            int64_t difference = scheduled - elapsed;

            if (real_time && (difference > 20000 && speed == 1.0)) {
                tm.tv_sec = difference / 1000000;
                tm.tv_nsec = (difference % 1000000) * 500;
                nanosleep(&tm, NULL);
            }

            if (!real_time
                || (difference > -10000 || speed != 1.0 || mlt_deque_count(self->queue) < 2)) {
                consumer_play_video(self, next);
            } else {
                mlt_log_verbose(MLT_CONSUMER_SERVICE(&self->parent),
                                "dropped late video frame at position %d (%d ms late)\n",
                                mlt_frame_get_position(next),
                                (int) (-difference / 1000));
            }

            if (real_time && (mlt_deque_count(self->queue) == 0 && speed == 1.0)) {
                gettimeofday(&now, NULL);
                start = ((int64_t) now.tv_sec * 1000000 + now.tv_usec) - scheduled + 20000;
            }
        } else {
            static int dropped = 0;
            mlt_log_info(MLT_CONSUMER_SERVICE(&self->parent), "dropped video frame %d\n", ++dropped);
        }

        mlt_frame_close(next);
        next = NULL;
    }

    if (next)
        mlt_frame_close(next);
    mlt_consumer_stopped(&self->parent);
    return NULL;
}

static void *consumer_thread(void *arg)
{
    consumer_sdl self = arg;
    mlt_consumer consumer = &self->parent;
    int terminate_on_pause = mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(consumer),
                                                    "terminate_on_pause");
    int terminated = 0;
    pthread_t thread;
    int init_audio = 1;
    int init_video = 1;
    mlt_frame frame = NULL;
    int duration = 0;
    int64_t playtime = 0;
    struct timespec tm = {0, 100000};

    while (self->running) {
        frame = !terminated ? mlt_consumer_rt_frame(consumer) : NULL;
        if (terminate_on_pause && frame)
            terminated = mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "_speed") == 0.0;

        if (frame) {
            init_audio = consumer_play_audio(self, frame, init_audio, &duration);
            if (init_video) {
                pthread_create(&thread, NULL, video_thread, self);
                init_video = 0;
            }
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "playtime", playtime);
            while (self->running && mlt_deque_count(self->queue) > 15)
                nanosleep(&tm, NULL);

            pthread_mutex_lock(&self->video_mutex);
            if (self->is_purge) {
                mlt_frame_close(frame);
                frame = NULL;
                self->is_purge = 0;
            } else {
                mlt_deque_push_back(self->queue, frame);
                pthread_cond_broadcast(&self->video_cond);
            }
            pthread_mutex_unlock(&self->video_mutex);
            playtime += (duration * 1000);
        } else if (terminated) {
            if (init_video || mlt_deque_count(self->queue) == 0)
                break;
            nanosleep(&tm, NULL);
        }
    }

    self->running = 0;
    if (init_video == 0) {
        pthread_mutex_lock(&self->video_mutex);
        pthread_cond_broadcast(&self->video_cond);
        pthread_mutex_unlock(&self->video_mutex);
        pthread_join(thread, NULL);
    }
    while (mlt_deque_count(self->queue))
        mlt_frame_close(mlt_deque_pop_back(self->queue));

    pthread_mutex_lock(&self->audio_mutex);
    self->audio_avail = 0;
    pthread_cond_broadcast(&self->audio_cond);
    pthread_mutex_unlock(&self->audio_mutex);
    return NULL;
}

static int consumer_start(mlt_consumer parent)
{
    consumer_sdl self = parent->child;
    mlt_properties properties = MLT_CONSUMER_PROPERTIES(parent);
    int win_w;
    int win_h;

    if (self->running)
        return 0;

    consumer_stop(parent);
    self->running = 1;
    self->joined = 0;

    if (!mlt_properties_get_int(properties, "resolution")) {
        if (mlt_properties_get_int(properties, "width") > 0)
            self->width = mlt_properties_get_int(properties, "width");
        if (mlt_properties_get_int(properties, "height") > 0)
            self->height = mlt_properties_get_int(properties, "height");
    }
    if (mlt_properties_get_int(properties, "resolution")) {
        win_w = self->width;
        win_h = self->height;
    } else {
        double display_ratio = mlt_properties_get_double(properties, "display_ratio");
        win_w = (double) self->height * display_ratio + 0.5;
        win_h = self->height;
    }
    /* stop() destroys the window. Recreate it here, on the thread that starts
       the consumer. melt polls SDL on this thread afterwards, and a swapchain
       built while the window is still hidden makes start_frame wait forever.
       The video thread must not create either one. */
    if (!mlt_properties_get_int(properties, "video_off")) {
        if (placebo_sdl_display_start(&self->display,
                                      MLT_CONSUMER_SERVICE(parent),
                                      properties,
                                      win_w,
                                      win_h)) {
            self->running = 0;
            self->joined = 1;
            return 1;
        }
    }

    if (!mlt_properties_get_int(properties, "audio_off"))
        SDL_InitSubSystem(SDL_INIT_AUDIO);

    pthread_create(&self->thread, NULL, consumer_thread, self);
    return 0;
}

static int consumer_stop(mlt_consumer parent)
{
    consumer_sdl self = parent->child;

    if (self->joined)
        return 0;

    self->joined = 1;
    self->running = 0;
    pthread_mutex_lock(&self->audio_mutex);
    pthread_cond_broadcast(&self->audio_cond);
    pthread_mutex_unlock(&self->audio_mutex);
    pthread_mutex_lock(&self->video_mutex);
    pthread_cond_broadcast(&self->video_cond);
    pthread_mutex_unlock(&self->video_mutex);
    pthread_join(self->thread, NULL);

    if (self->audio_dev) {
        SDL_CloseAudioDevice(self->audio_dev);
        self->audio_dev = 0;
    }
    placebo_sdl_display_destroy(&self->display);
    return 0;
}

static int consumer_is_stopped(mlt_consumer parent)
{
    consumer_sdl self = parent->child;
    return !self->running;
}

static void consumer_purge(mlt_consumer parent)
{
    consumer_sdl self = parent->child;

    if (!self->running)
        return;
    pthread_mutex_lock(&self->video_mutex);
    while (mlt_deque_count(self->queue))
        mlt_frame_close(mlt_deque_pop_back(self->queue));
    self->is_purge = 1;
    pthread_cond_broadcast(&self->video_cond);
    pthread_mutex_unlock(&self->video_mutex);
}

static void consumer_close(mlt_consumer parent)
{
    consumer_sdl self = parent->child;

    consumer_stop(parent);
    placebo_sdl_display_destroy(&self->display);
    mlt_consumer_close(parent);
    if (self->queue)
        mlt_deque_close(self->queue);
    pthread_mutex_destroy(&self->audio_mutex);
    pthread_cond_destroy(&self->audio_cond);
    pthread_mutex_destroy(&self->video_mutex);
    pthread_cond_destroy(&self->video_cond);
    free(self->audio_buffer);
    free(self);
}

mlt_consumer consumer_placebo_sdl_init(mlt_profile profile,
                                       mlt_service_type type,
                                       const char *id,
                                       char *arg)
{
    consumer_sdl self = calloc(1, sizeof(*self));
    (void) profile;
    (void) type;
    (void) id;

    if (self && mlt_consumer_init(&self->parent, self, profile) == 0) {
        mlt_consumer parent = &self->parent;

        self->queue = mlt_deque_init();
        parent->close = consumer_close;
        parent->start = consumer_start;
        parent->stop = consumer_stop;
        parent->is_stopped = consumer_is_stopped;
        parent->purge = consumer_purge;
        self->properties = MLT_CONSUMER_PROPERTIES(parent);
        self->joined = 1;

        pthread_mutex_init(&self->audio_mutex, NULL);
        pthread_cond_init(&self->audio_cond, NULL);
        pthread_mutex_init(&self->video_mutex, NULL);
        pthread_cond_init(&self->video_cond, NULL);

        mlt_properties_set_double(self->properties, "volume", 1.0);
        mlt_properties_set(self->properties, "rescale", "bilinear");
        mlt_properties_set(self->properties, "consumer.deinterlacer", "onefield");
        mlt_properties_set_int(self->properties, "top_field_first", -1);
        mlt_properties_set_int(self->properties, "buffer", 2);
        mlt_properties_set_int(self->properties, "audio_buffer", 2048);
        mlt_properties_set_int(self->properties, "scrub_audio", 1);
        mlt_properties_set(self->properties, "mlt_image_format", "vulkan");

        if (arg && sscanf(arg, "%dx%d", &self->width, &self->height) == 2) {
            mlt_properties_set_int(self->properties, "resolution", 1);
        } else {
            self->width = mlt_properties_get_int(self->properties, "width");
            self->height = mlt_properties_get_int(self->properties, "height");
        }
        self->display.window_width = self->width;
        self->display.window_height = self->height;

        mlt_events_register(self->properties, "consumer-frame-show");

        /* Publish a presentable device before returning. The swapchain itself
           is created in start(), after the window is shown. */
        if (placebo_sdl_display_init(&self->display,
                                     MLT_CONSUMER_SERVICE(parent),
                                     self->width,
                                     self->height)) {
            consumer_close(parent);
            return NULL;
        }
        return parent;
    }

    free(self);
    return NULL;
}
