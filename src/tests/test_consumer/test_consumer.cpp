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

#include <QElapsedTimer>
#include <QThread>
#include <QtTest>

#include <mlt++/Mlt.h>
using namespace Mlt;

class TestConsumer : public QObject
{
    Q_OBJECT

public:
    TestConsumer() { Factory::init(); }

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
};

QTEST_APPLESS_MAIN(TestConsumer)

#include "test_consumer.moc"
