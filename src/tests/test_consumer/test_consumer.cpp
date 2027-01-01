/*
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

#include <atomic>
#include <QElapsedTimer>
#include <QThread>
#include <QtTest>

#include <mlt++/Mlt.h>
using namespace Mlt;

class TestConsumer : public QObject
{
    Q_OBJECT

public:
    TestConsumer()
    {
        Factory::init();
        mlt_repository repository = mlt_factory_repository();
        mlt_repository_register(repository,
                                mlt_service_consumer_type,
                                "test_fail_start",
                                failStartInit);
        mlt_repository_register(repository,
                                mlt_service_consumer_type,
                                "test_fail_later",
                                failLaterInit);
    }

private:
    static int mock_start(mlt_consumer self)
    {
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "_mock_running", 1);
        return 0;
    }

    static int mock_stop(mlt_consumer self)
    {
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(self), "_mock_running", 0);
        return 0;
    }

    static int mock_is_stopped(mlt_consumer self)
    {
        return !mlt_properties_get_int(MLT_CONSUMER_PROPERTIES(self), "_mock_running");
    }

    // An output that cannot start.
    static void *failStartInit(mlt_profile profile, mlt_service_type, const char *, const void *)
    {
        mlt_consumer consumer = mlt_consumer_new(profile);
        consumer->start = [](mlt_consumer) { return 1; };
        consumer->is_stopped = mock_is_stopped;
        return consumer;
    }

    // An output that starts, but fails when it gets the frame at position 5.
    static void *failLaterInit(mlt_profile profile, mlt_service_type, const char *, const void *)
    {
        mlt_consumer consumer = mlt_factory_consumer(profile, "null", nullptr);
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_events_register(properties, "consumer-fatal-error");
        mlt_events_listen(properties, nullptr, "consumer-frame-show", (mlt_listener) failLaterShow);
        return consumer;
    }

    static void failLaterShow(mlt_properties properties, void *, mlt_event_data data)
    {
        if (mlt_frame_get_position(mlt_event_data_to_frame(data)) == 5) {
            mlt_events_fire(properties, "consumer-fatal-error", mlt_event_data_none());
            mlt_properties_set_int(properties, "running", 0);
        }
    }

    static void onFatalError(mlt_properties, std::atomic<int> *count) { ++*count; }

    static void onFrameShow(mlt_properties, std::atomic<int> *last, mlt_event_data data)
    {
        *last = qMax(last->load(), mlt_frame_get_position(mlt_event_data_to_frame(data)));
    }

    // Stop the consumer in another thread so that a deadlock aborts the test instead of hanging it.
    // Returning after a timeout is not safe: the caller would close a consumer that is still in use.
    static void stopOrAbort(Consumer &consumer)
    {
        mlt_consumer c = consumer.get_consumer();
        QThread *thread = QThread::create([c] { mlt_consumer_stop(c); });
        thread->start();
        if (!thread->wait(5000))
            qFatal("mlt_consumer_stop() did not return");
        delete thread;
    }

    static int resumeRaceGetFrame(mlt_producer self, mlt_frame_ptr frame, int index)
    {
        (void) index;
        *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        mlt_position pos = mlt_producer_position(self);
        mlt_frame_set_position(*frame, pos);
        mlt_properties props = MLT_PRODUCER_PROPERTIES(self);
        if (mlt_properties_get_int(props, "_resume_at_pos") == pos) {
            mlt_properties_set_int(props, "_resume_at_pos", -1);
            mlt_producer_set_speed(self, 1.0);
        }
        mlt_producer_prepare_next(self);
        return 0;
    }

    static int startupPurgeGetFrame(mlt_producer self, mlt_frame_ptr frame, int index)
    {
        (void) index;
        mlt_properties props = MLT_PRODUCER_PROPERTIES(self);
        mlt_position pos = mlt_producer_position(self);
        *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        mlt_frame_set_position(*frame, pos);
        if (mlt_properties_get_int(props, "_purge_on_first")) {
            mlt_properties_set_int(props, "_purge_on_first", 0);
            mlt_consumer consumer = static_cast<mlt_consumer>(
                mlt_properties_get_data(props, "_purge_consumer", NULL));
            mlt_producer_seek(self, 50);
            if (consumer)
                mlt_consumer_purge(consumer);
        }
        mlt_producer_prepare_next(self);
        return 0;
    }

    static int stalePrefillRequestGetFrame(mlt_producer self, mlt_frame_ptr frame, int index)
    {
        (void) index;
        mlt_properties props = MLT_PRODUCER_PROPERTIES(self);
        auto *fetches = static_cast<std::atomic<int> *>(
            mlt_properties_get_data(props, "_fetch_count", NULL));
        int count = fetches ? ++(*fetches) : 0;
        mlt_position pos = mlt_producer_position(self);
        *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        mlt_frame_set_position(*frame, pos);
        if (count == 2) {
            mlt_consumer consumer = static_cast<mlt_consumer>(
                mlt_properties_get_data(props, "_test_consumer", NULL));
            if (consumer) {
                mlt_events_fire(MLT_CONSUMER_PROPERTIES(consumer),
                                "consumer-paused-prefill",
                                mlt_event_data_none());
            }
            mlt_producer_set_speed(self, 1.0);
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame), "_force_speed_1", 1);
        }
        mlt_producer_prepare_next(self);
        return 0;
    }

    static mlt_frame forceSpeedFilterProcess(mlt_filter filter, mlt_frame frame)
    {
        (void) filter;
        if (mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "_force_speed_1"))
            mlt_properties_set_double(MLT_FRAME_PROPERTIES(frame), "_speed", 1.0);
        return frame;
    }

    static int unequalAudioGetAudio(mlt_frame frame,
                                    void **buffer,
                                    mlt_audio_format *format,
                                    int *frequency,
                                    int *channels,
                                    int *samples)
    {
        (void) frequency;
        mlt_properties fprops = MLT_FRAME_PROPERTIES(frame);
        int delta = mlt_properties_get_int(fprops, "_audio_delta");
        mlt_position pos = mlt_frame_get_position(frame);
        int count = *samples + ((pos % 2 == 0) ? delta : -delta);
        if (count < 1)
            count = 1;
        *format = mlt_audio_f32le;
        *channels = 2;
        *samples = count;
        int size = mlt_audio_format_size(*format, *samples, *channels);
        auto *pcm = static_cast<float *>(mlt_pool_alloc(size));
        if (!pcm)
            return 1;
        for (int s = 0; s < count; ++s) {
            float v = delta ? ((pos * 2000 + s) / 100000.0f) : 0.0f;
            pcm[s * 2] = v;
            pcm[s * 2 + 1] = v;
        }
        *buffer = pcm;
        mlt_frame_set_audio(frame, pcm, *format, size, mlt_pool_release);
        return 0;
    }

    static int unequalAudioGetFrame(mlt_producer self, mlt_frame_ptr frame, int index)
    {
        (void) index;
        *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(self));
        mlt_position pos = mlt_producer_position(self);
        mlt_frame_set_position(*frame, pos);
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame),
                               "_audio_delta",
                               mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(self),
                                                      "_audio_delta"));
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame), "test_audio", 0);
        mlt_frame_push_audio(*frame, (void *) unequalAudioGetAudio);
        mlt_producer_prepare_next(self);
        return 0;
    }

    static mlt_producer createUnequalAudioTrack(Profile &profile, int delta)
    {
        mlt_producer p = mlt_producer_new(profile.get_profile());
        if (p) {
            p->get_frame = unequalAudioGetFrame;
            mlt_properties props = MLT_PRODUCER_PROPERTIES(p);
            mlt_properties_set_int(props, "length", 100);
            mlt_properties_set_int(props, "_audio_delta", delta);
            mlt_producer_set_in_and_out(p, 0, 99);
        }
        return p;
    }

    void runMultitrackAudioMixPrefill(int realTime)
    {
        Profile profile("atsc_720p_25");
        auto buildTractor = [&](mlt_producer &trackA, mlt_producer &trackB) -> mlt_tractor {
            mlt_tractor tractor = mlt_tractor_new();
            if (!tractor)
                return nullptr;
            mlt_service_set_profile(MLT_TRACTOR_SERVICE(tractor), profile.get_profile());
            trackA = createUnequalAudioTrack(profile, 0);
            trackB = createUnequalAudioTrack(profile, 4);
            mlt_transition mix = mlt_factory_transition(profile.get_profile(), "mix", nullptr);
            if (!trackA || !trackB || !mix) {
                mlt_transition_close(mix);
                mlt_tractor_close(tractor);
                mlt_producer_close(trackA);
                mlt_producer_close(trackB);
                trackA = nullptr;
                trackB = nullptr;
                return nullptr;
            }
            mlt_tractor_set_track(tractor, trackA, 0);
            mlt_tractor_set_track(tractor, trackB, 1);
            mlt_properties mprops = MLT_TRANSITION_PROPERTIES(mix);
            mlt_properties_set_int(mprops, "a_track", 0);
            mlt_properties_set_int(mprops, "b_track", 1);
            mlt_properties_set_int(mprops, "always_active", 1);
            mlt_properties_set_int(mprops, "sum", 1);
            mlt_field_plant_transition(mlt_tractor_field(tractor), mix, 0, 1);
            mlt_transition_close(mix);
            mlt_tractor_refresh(tractor);
            mlt_producer_set_in_and_out(MLT_TRACTOR_PRODUCER(tractor), 0, 99);
            return tractor;
        };

        // Reference normal playback starting at position 10.
        QVector<QVector<float>> expectedAudio(4);
        {
            mlt_producer trackA = nullptr, trackB = nullptr;
            mlt_tractor ref = buildTractor(trackA, trackB);
            QVERIFY(ref != nullptr);
            mlt_producer refProd = MLT_TRACTOR_PRODUCER(ref);
            mlt_producer_seek(refProd, 10);
            mlt_producer_set_speed(refProd, 1.0);

            mlt_consumer consumer = createMockConsumer(profile);
            QVERIFY(consumer != nullptr);
            mlt_properties cprops = MLT_CONSUMER_PROPERTIES(consumer);
            mlt_properties_set_int(cprops, "real_time", realTime);
            mlt_properties_set_int(cprops, "buffer", 20);
            mlt_properties_set_int(cprops, "prefill", 4);
            mlt_properties_set_int(cprops, "audio_off", 0);
            mlt_properties_set_int(cprops, "video_off", 1);
            mlt_properties_set_int(cprops, "frequency", 48000);
            mlt_properties_set_int(cprops, "channels", 2);

            QCOMPARE(mlt_consumer_connect(consumer, MLT_TRACTOR_SERVICE(ref)), 0);
            QCOMPARE(mlt_consumer_start(consumer), 0);

            for (int i = 0; i < 4; ++i) {
                mlt_frame f = mlt_consumer_rt_frame(consumer);
                QVERIFY(f != nullptr);
                QCOMPARE(mlt_frame_get_position(f), 10 + i);
                mlt_audio_format fmt = mlt_audio_f32le;
                int freq = 48000, ch = 2, samples = 1920;
                void *buf = nullptr;
                QCOMPARE(mlt_frame_get_audio(f, &buf, &fmt, &freq, &ch, &samples), 0);
                QCOMPARE(samples, 1920);
                QVERIFY(buf != nullptr);
                const auto *pcm = static_cast<const float *>(buf);
                expectedAudio[i] = QVector<float>(pcm, pcm + samples * ch);
                mlt_frame_close(f);
            }

            mlt_consumer_stop(consumer);
            mlt_consumer_close(consumer);
            mlt_tractor_close(ref);
            mlt_producer_close(trackA);
            mlt_producer_close(trackB);
        }
        // Confirm frame 11 actually starts with frame 10's leftover sample (index 1920),
        // proving transition_mix retained the extra samples across frames.
        QVERIFY(expectedAudio[1].size() == 1920 * 2);
        QVERIFY(qAbs(expectedAudio[1][0] - (10 * 2000 + 1920) / 100000.0f) < 1e-5f);

        // Paused prefill starting at position 10 must preserve unequal-sample leftovers
        // identically to normal playback while keeping the visible playhead paused at 10.
        {
            mlt_producer trackA = nullptr, trackB = nullptr;
            mlt_tractor tractor = buildTractor(trackA, trackB);
            QVERIFY(tractor != nullptr);
            mlt_producer prod = MLT_TRACTOR_PRODUCER(tractor);
            mlt_producer_seek(prod, 10);
            mlt_producer_set_speed(prod, 0.0);

            mlt_consumer consumer = createMockConsumer(profile);
            QVERIFY(consumer != nullptr);
            mlt_properties cprops = MLT_CONSUMER_PROPERTIES(consumer);
            mlt_properties_set_int(cprops, "real_time", realTime);
            mlt_properties_set_int(cprops, "buffer", 20);
            mlt_properties_set_int(cprops, "prefill", 4);
            mlt_properties_set_int(cprops, "paused_prefill", 6);
            mlt_properties_set_int(cprops, "audio_off", 0);
            mlt_properties_set_int(cprops, "video_off", 1);
            mlt_properties_set_int(cprops, "frequency", 48000);
            mlt_properties_set_int(cprops, "channels", 2);

            QCOMPARE(mlt_consumer_connect(consumer, MLT_TRACTOR_SERVICE(tractor)), 0);
            QCOMPARE(mlt_consumer_start(consumer), 0);

            mlt_frame paused = mlt_consumer_rt_frame(consumer);
            QVERIFY(paused != nullptr);
            QCOMPARE(mlt_frame_get_position(paused), 10);
            mlt_frame_close(paused);

            mlt_events_fire(cprops, "consumer-paused-prefill", mlt_event_data_none());
            QVERIFY(waitForReady(consumer));
            QThread::msleep(100);

            QCOMPARE(mlt_producer_position(prod), 10);
            QCOMPARE(mlt_producer_get_speed(prod), 0.0);

            mlt_producer_set_speed(prod, 1.0);
            for (int i = 0; i < 4; ++i) {
                mlt_frame f = mlt_consumer_rt_frame(consumer);
                QVERIFY(f != nullptr);
                QCOMPARE(mlt_frame_get_position(f), 10 + i);
                mlt_audio_format fmt = mlt_audio_f32le;
                int freq = 48000, ch = 2, samples = 1920;
                void *buf = nullptr;
                QCOMPARE(mlt_frame_get_audio(f, &buf, &fmt, &freq, &ch, &samples), 0);
                QCOMPARE(samples, 1920);
                QVERIFY(buf != nullptr);
                const auto *pcm = static_cast<const float *>(buf);
                QVector<float> actual(pcm, pcm + samples * ch);
                QCOMPARE(actual, expectedAudio[i]);
                mlt_frame_close(f);
            }

            mlt_consumer_stop(consumer);
            mlt_consumer_close(consumer);
            mlt_tractor_close(tractor);
            mlt_producer_close(trackA);
            mlt_producer_close(trackB);
        }
    }

    static mlt_consumer createMockConsumer(Profile &profile)
    {
        mlt_consumer consumer = mlt_consumer_new(profile.get_profile());
        if (consumer) {
            mlt_service_set_profile(MLT_CONSUMER_SERVICE(consumer), profile.get_profile());
            consumer->start = mock_start;
            consumer->stop = mock_stop;
            consumer->is_stopped = mock_is_stopped;
        }
        return consumer;
    }

    static bool waitForReady(mlt_consumer consumer, int timeoutMs = 2000)
    {
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        QElapsedTimer timer;
        timer.start();
        while (timer.elapsed() < timeoutMs) {
            if (mlt_properties_get_int(props, "_paused_prefill_ready"))
                return true;
            QThread::msleep(5);
        }
        return false;
    }

    void runPausedPrefillResume(int realTime)
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "red");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", realTime);
        mlt_properties_set_int(props, "buffer", 25);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 10);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        // Fetch initial paused frame at position 10.
        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        QCOMPARE(mlt_frame_get_position(paused), 10);
        QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(paused), "_speed"), 0.0);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(paused), "rendered"), 1);
        mlt_frame_close(paused);

        // Trigger paused prefill while playhead is at rest.
        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        // Allow background rendering to fill frames.
        QThread::msleep(100);

        // Producer playhead and speed as seen by the app must remain untouched while paused.
        QCOMPARE(producer.position(), 10);
        QCOMPARE(producer.get_speed(), 0.0);

        // Resume normal playback at 1.0x without purging.
        // All 10 prefilled frames must arrive immediately, already rendered, with zero drops.
        producer.set_speed(1.0);
        for (int i = 0; i < 10; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(f), "_speed"), 1.0);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }
        QCOMPARE(mlt_properties_get_int(props, "drop_count"), 0);

        // Subsequent frames continue seamlessly from position 20 onward.
        for (int i = 10; i < 15; ++i) {
            if (realTime > 1)
                QThread::msleep(10);
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(f), "_speed"), 1.0);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void runPausedPrefillInvalidatedBySeek(int realTime)
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "blue");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", realTime);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 8);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        // Seek to a different position before resuming: prefilled frames must be discarded.
        producer.seek(50);
        producer.set_speed(1.0);

        mlt_frame f = mlt_consumer_rt_frame(consumer);
        QVERIFY(f != nullptr);
        QCOMPARE(mlt_frame_get_position(f), 50);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
        mlt_frame_close(f);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

private Q_SLOTS:
    void PausedPrefillResumeSingleThread() { runPausedPrefillResume(1); }

    void PausedPrefillResumeSingleThreadNoDrop() { runPausedPrefillResume(-1); }

    void PausedPrefillResumeWorkerThreads() { runPausedPrefillResume(2); }

    void PausedPrefillResumeWorkerThreadsNoDrop() { runPausedPrefillResume(-2); }

    void PausedPrefillInvalidatedBySeekSingleThread() { runPausedPrefillInvalidatedBySeek(1); }

    void PausedPrefillInvalidatedBySeekWorkerThreads() { runPausedPrefillInvalidatedBySeek(2); }

    void PausedPrefillClearedByPurge()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "green");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(5);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 8);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));

        mlt_consumer_purge(consumer);
        QCOMPARE(mlt_properties_get_int(props, "_paused_prefill_ready"), 0);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillNearEof()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "white");
        QVERIFY(producer.is_valid());
        producer.set("length", 20);
        producer.set_in_and_out(0, 19);
        producer.set_speed(0.0);
        producer.seek(17);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 10);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        producer.set_speed(1.0);
        for (int expected : {17, 18, 19}) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), expected);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillNearEofWorkerThreads()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "white");
        QVERIFY(producer.is_valid());
        producer.set("length", 20);
        producer.set_in_and_out(0, 19);
        producer.set_speed(0.0);
        producer.seek(17);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 10);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(100);

        producer.set_speed(1.0);
        for (int expected : {17, 18, 19}) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), expected);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillConsumerRestart()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "cyan");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 8);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));

        // Stop while prefilled, then restart at a different position.
        mlt_consumer_stop(consumer);
        QCOMPARE(mlt_properties_get_int(props, "_paused_prefill_ready"), 0);

        producer.seek(30);
        producer.set_speed(1.0);
        QCOMPARE(mlt_consumer_start(consumer), 0);
        mlt_frame f = mlt_consumer_rt_frame(consumer);
        QVERIFY(f != nullptr);
        QCOMPARE(mlt_frame_get_position(f), 30);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
        mlt_frame_close(f);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void WorkerResumeWaitsForPrefillWithoutPausedPrefill()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "yellow");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 6);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_consumer_purge(consumer);
        producer.set_speed(1.0);

        // First frames after resuming must be rendered (not dropped immediately).
        for (int i = 0; i < 4; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }
        QCOMPARE(mlt_properties_get_int(props, "drop_count"), 0);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void WorkerPurgeWhilePlayingDoesNotDeadlock()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "magenta");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(1.0);
        producer.seek(0);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        // Pull a few frames while playing so process_head advances to threads (> 0).
        for (int i = 0; i < 3; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            mlt_frame_close(f);
        }

        // Loop / seek + purge without pausing (speed stays 1.0).
        producer.seek(20);
        mlt_consumer_purge(consumer);

        for (int i = 0; i < 4; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 20 + i);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillSmallCountWorkerThreads()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "orange");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 1);
        mlt_properties_set_int(props, "paused_prefill", 1);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        producer.set_speed(1.0);
        // Leading uncached frames (positions 11 and 12) must not be skipped when resuming with real_time=2.
        for (int i = 0; i < 3; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }
        QCOMPARE(mlt_properties_get_int(props, "drop_count"), 0);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillNeedPreviousNext()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "purple");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set("_need_previous_next", 1);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 6);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(100);

        // Temporal-neighbor seeks during prefill must not move the shared paused playhead.
        QCOMPARE(producer.position(), 10);

        producer.set_speed(1.0);
        for (int i = 0; i < 6; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            mlt_properties fprops = MLT_FRAME_PROPERTIES(f);
            mlt_frame prev = MLT_FRAME(mlt_properties_get_data(fprops, "previous frame", nullptr));
            mlt_frame next = MLT_FRAME(mlt_properties_get_data(fprops, "next frame", nullptr));
            QVERIFY(prev != nullptr);
            QVERIFY(next != nullptr);
            QCOMPARE(mlt_frame_get_position(prev), 9 + i);
            QCOMPARE(mlt_frame_get_position(next), 11 + i);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillResumeDuringFetchDoesNotAdvancePlayhead()
    {
        Profile profile("atsc_720p_25");
        mlt_producer producer = mlt_producer_new(profile.get_profile());
        QVERIFY(producer != nullptr);
        producer->get_frame = resumeRaceGetFrame;
        mlt_properties pprops = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_int(pprops, "length", 100);
        mlt_producer_set_in_and_out(producer, 0, 99);
        mlt_properties_set_int(pprops, "_resume_at_pos", -1);
        mlt_producer_set_speed(producer, 0.0);
        mlt_producer_seek(producer, 10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 6);
        mlt_properties_set_int(props, "audio_off", 1);
        mlt_properties_set_int(props, "video_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(producer)), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        QCOMPARE(mlt_frame_get_position(paused), 10);
        mlt_frame_close(paused);

        // Simulate playback resuming mid-prefill before mlt_producer_prepare_next().
        mlt_properties_set_int(pprops, "_resume_at_pos", 12);
        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());

        // Shared playhead must still be at 10 so resume hits the prefilled queue.
        QCOMPARE(mlt_producer_get_speed(producer), 1.0);
        QCOMPARE(mlt_producer_position(producer), 10);

        for (int i = 0; i < 6; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 10 + i);
            if (i < 4)
                QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
        mlt_producer_close(producer);
    }

    void WorkerStartupPurgeDiscardsStaleFrame()
    {
        Profile profile("atsc_720p_25");
        mlt_producer producer = mlt_producer_new(profile.get_profile());
        QVERIFY(producer != nullptr);
        producer->get_frame = startupPurgeGetFrame;
        mlt_properties pprops = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_int(pprops, "length", 100);
        mlt_producer_set_in_and_out(producer, 0, 99);
        mlt_producer_set_speed(producer, 0.0);
        mlt_producer_seek(producer, 0);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 2);
        mlt_properties_set_int(props, "buffer", 10);
        mlt_properties_set_int(props, "prefill", 2);
        mlt_properties_set_int(props, "audio_off", 1);
        mlt_properties_set_int(props, "video_off", 1);

        mlt_properties_set_data(pprops, "_purge_consumer", consumer, 0, NULL, NULL);
        mlt_properties_set_int(pprops, "_purge_on_first", 1);

        QCOMPARE(mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(producer)), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        // A seek+purge during startup fill must discard the stale in-flight frame at 0.
        mlt_frame first = mlt_consumer_rt_frame(consumer);
        QVERIFY(first == nullptr);

        mlt_frame second = mlt_consumer_rt_frame(consumer);
        QVERIFY(second != nullptr);
        QCOMPARE(mlt_frame_get_position(second), 50);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(second), "rendered"), 1);
        mlt_frame_close(second);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
        mlt_producer_close(producer);
    }

    void PausedPrefillStaleRequestDoesNotBypassBufferLimit()
    {
        Profile profile("atsc_720p_25");
        mlt_producer producer = mlt_producer_new(profile.get_profile());
        QVERIFY(producer != nullptr);
        producer->get_frame = stalePrefillRequestGetFrame;
        mlt_properties pprops = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_int(pprops, "length", 100);
        mlt_properties_set(pprops, "eof", "loop");
        mlt_producer_set_in_and_out(producer, 0, 99);
        mlt_producer_set_speed(producer, 0.0);
        mlt_producer_seek(producer, 0);

        mlt_filter filter = mlt_filter_new();
        QVERIFY(filter != nullptr);
        filter->process = forceSpeedFilterProcess;
        QCOMPARE(mlt_producer_attach(producer, filter), 0);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 4);
        mlt_properties_set_int(props, "prefill", 1);
        mlt_properties_set_int(props, "paused_prefill", 4);
        mlt_properties_set_int(props, "audio_off", 1);
        mlt_properties_set_int(props, "video_off", 1);

        std::atomic<int> fetches{0};
        mlt_properties_set_data(pprops, "_fetch_count", &fetches, 0, NULL, NULL);
        mlt_properties_set_data(pprops, "_test_consumer", consumer, 0, NULL, NULL);

        QCOMPARE(mlt_consumer_connect(consumer, MLT_PRODUCER_SERVICE(producer)), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        // Fetch initial paused frame so the read-ahead thread advances to fetch #2,
        // which triggers paused_prefill_requested right as playback resumes.
        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        QThread::msleep(100);
        // Queue must stay bounded by buffer (+1 in-flight +1 consumed), not grow unboundedly.
        QVERIFY2(fetches.load() <= 10,
                 qPrintable(QStringLiteral("Unbounded read-ahead fetches: %1").arg(fetches.load())));

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
        mlt_filter_close(filter);
        mlt_producer_close(producer);
    }

    void PausedPrefillReprefillAtNewPositionSingleThread()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "teal");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 6);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        // Seek to a new position without purging and trigger prefill again.
        producer.seek(30);
        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        producer.set_speed(1.0);
        for (int i = 0; i < 6; ++i) {
            mlt_frame f = mlt_consumer_rt_frame(consumer);
            QVERIFY(f != nullptr);
            QCOMPARE(mlt_frame_get_position(f), 30 + i);
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(f), "rendered"), 1);
            mlt_frame_close(f);
        }

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PausedPrefillMultitrackAudioMixSingleThread() { runMultitrackAudioMixPrefill(1); }

    void PausedPrefillMultitrackAudioMixWorkerThreads() { runMultitrackAudioMixPrefill(2); }

    void PausedPrefillHandoffDoesNotOverwriteSeek()
    {
        Profile profile("atsc_720p_25");
        Producer producer(profile, "color", "olive");
        QVERIFY(producer.is_valid());
        producer.set("length", 100);
        producer.set_in_and_out(0, 99);
        producer.set_speed(0.0);
        producer.seek(10);

        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer != nullptr);
        mlt_properties props = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(props, "real_time", 1);
        mlt_properties_set_int(props, "buffer", 20);
        mlt_properties_set_int(props, "prefill", 4);
        mlt_properties_set_int(props, "paused_prefill", 6);
        mlt_properties_set_int(props, "audio_off", 1);

        QCOMPARE(mlt_consumer_connect(consumer, producer.get_service()), 0);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        mlt_frame paused = mlt_consumer_rt_frame(consumer);
        QVERIFY(paused != nullptr);
        mlt_frame_close(paused);

        mlt_events_fire(props, "consumer-paused-prefill", mlt_event_data_none());
        QVERIFY(waitForReady(consumer));
        QThread::msleep(50);

        // Hold the producer service lock across resume handoff so the read-ahead thread
        // reaches paused_prefill_commit_seek() right as a concurrent seek+purge arrives.
        mlt_service_lock(producer.get_service());
        producer.set_speed(1.0);
        mlt_frame first = mlt_consumer_rt_frame(consumer);
        QVERIFY(first != nullptr);
        QCOMPARE(mlt_frame_get_position(first), 10);
        mlt_frame_close(first);

        QThread::msleep(20);
        producer.seek(50);
        mlt_consumer_purge(consumer);
        mlt_service_unlock(producer.get_service());

        mlt_frame afterSeek = nullptr;
        for (int tries = 0; tries < 5 && !afterSeek; ++tries)
            afterSeek = mlt_consumer_rt_frame(consumer);
        QVERIFY(afterSeek != nullptr);
        QCOMPARE(mlt_frame_get_position(afterSeek), 50);
        mlt_frame_close(afterSeek);

        mlt_consumer_stop(consumer);
        mlt_consumer_close(consumer);
    }

    void PutModeStopBeforeFirstFrame_data()
    {
        QTest::addColumn<int>("realTime");
        QTest::newRow("no read-ahead") << 0;
        QTest::newRow("read-ahead") << -1;
        QTest::newRow("worker threads") << -2;
    }

    void PutModeStopBeforeFirstFrame()
    {
        QFETCH(int, realTime);
        Profile profile;
        Consumer consumer(profile, "null");
        consumer.set("put_mode", 1);
        consumer.set("real_time", realTime);
        QCOMPARE(consumer.start(), 0);
        // Let the consumer thread wait for its first frame
        QThread::msleep(100);
        stopOrAbort(consumer);
        QVERIFY(consumer.is_stopped());
    }

    void PutFrameAfterStoppedClosesFrame()
    {
        Profile profile;
        mlt_consumer consumer = createMockConsumer(profile);
        QVERIFY(consumer);
        QCOMPARE(mlt_consumer_start(consumer), 0);

        // The consumer ends on its own, without mlt_consumer_stop()
        mock_stop(consumer);
        mlt_consumer_stopped(consumer);

        static int closed;
        closed = 0;
        mlt_frame frame = mlt_frame_init(MLT_CONSUMER_SERVICE(consumer));
        mlt_properties_set_data(MLT_FRAME_PROPERTIES(frame),
                                "_test_closed",
                                &closed,
                                0,
                                [](void *count) { ++*static_cast<int *>(count); },
                                nullptr);
        mlt_consumer_put_frame(consumer, frame);
        QCOMPARE(closed, 1);

        mlt_consumer_close(consumer);
    }

    void MultiStopsIfOutputFailsToStart()
    {
        Profile profile;
        Producer producer(profile, "color", "red");
        Consumer multi(profile, "multi");
        multi.set("0", "null");
        multi.set("1", "test_fail_start");
        multi.connect(producer);
        QVERIFY(multi.start() != 0);
        QVERIFY(multi.is_stopped());
        Consumer healthy((mlt_consumer) multi.get_data("0.consumer"));
        QVERIFY(healthy.is_stopped());
    }

    void MultiContinuesIfOutputFailsLater()
    {
        Profile profile;
        Producer producer(profile, "color", "red");
        producer.set_in_and_out(0, 99);
        Consumer multi(profile, "multi");
        // multi relays consumer-frame-show from the first output
        multi.set("0", "null");
        multi.set("1", "test_fail_later");
        std::atomic<int> errors(0);
        std::atomic<int> last(-1);
        mlt_events_listen(multi.get_properties(),
                          &errors,
                          "consumer-fatal-error",
                          (mlt_listener) onFatalError);
        mlt_events_listen(multi.get_properties(),
                          &last,
                          "consumer-frame-show",
                          (mlt_listener) onFrameShow);
        multi.connect(producer);
        QCOMPARE(multi.start(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(multi.is_stopped(), 10000);
        stopOrAbort(multi);
        QCOMPARE(errors.load(), 1);
        QCOMPARE(last.load(), 99);
    }

    void MultiStopsIfAllOutputsFail()
    {
        Profile profile;
        Producer producer(profile, "color", "red");
        producer.set("eof", "loop");
        Consumer multi(profile, "multi");
        multi.set("0", "test_fail_later");
        multi.set("1", "test_fail_later");
        multi.connect(producer);
        QCOMPARE(multi.start(), 0);
        QTRY_VERIFY_WITH_TIMEOUT(multi.is_stopped(), 10000);
        stopOrAbort(multi);
    }
};

QTEST_APPLESS_MAIN(TestConsumer)

#include "test_consumer.moc"
