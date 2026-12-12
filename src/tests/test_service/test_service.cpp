/*
 * Copyright (C) 2019-2026 Meltytech, LLC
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
 * License along with consumer library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <mlt++/Mlt.h>
#include <QtTest>
using namespace Mlt;

class TestService : public QObject
{
    Q_OBJECT

public:
    TestService() { repo = Factory::init(); }

    ~TestService() { Factory::close(); }

private Q_SLOTS:
    void CanIdentifyServicesFromFactory()
    {
        Profile profile;
        Producer producer(profile, "color");
        QCOMPARE(mlt_service_identify(producer.get_service()), mlt_service_producer_type);
        Filter filter(profile, "resize");
        QCOMPARE(mlt_service_identify(filter.get_service()), mlt_service_filter_type);
        Transition transition(profile, "mix");
        QCOMPARE(mlt_service_identify(transition.get_service()), mlt_service_transition_type);
        Consumer consumer(profile, "null");
        QCOMPARE(mlt_service_identify(consumer.get_service()), mlt_service_consumer_type);
    }

    void CanIdentifyServicesFromAPI()
    {
        mlt_profile profile = mlt_profile_init(NULL);

        mlt_playlist playlist = mlt_playlist_new(profile);
        QCOMPARE(mlt_service_identify(MLT_PLAYLIST_SERVICE(playlist)), mlt_service_playlist_type);
        mlt_tractor tractor = mlt_tractor_new();
        QCOMPARE(mlt_service_identify(MLT_TRACTOR_SERVICE(tractor)), mlt_service_tractor_type);
        QCOMPARE(mlt_service_identify(MLT_MULTITRACK_SERVICE(mlt_tractor_multitrack(tractor))),
                 mlt_service_multitrack_type);

        mlt_producer producer = mlt_producer_new(profile);
        QCOMPARE(mlt_service_identify(MLT_PRODUCER_SERVICE(producer)), mlt_service_producer_type);
        mlt_filter filter = mlt_filter_new();
        QCOMPARE(mlt_service_identify(MLT_FILTER_SERVICE(filter)), mlt_service_filter_type);
        mlt_transition transition = mlt_transition_new();
        QCOMPARE(mlt_service_identify(MLT_TRANSITION_SERVICE(transition)),
                 mlt_service_transition_type);
        mlt_consumer consumer = mlt_consumer_new(profile);
        QCOMPARE(mlt_service_identify(MLT_CONSUMER_SERVICE(consumer)), mlt_service_consumer_type);
    }

    void GetSetConsumer()
    {
        Service *service;
        Profile profile;
        Producer producer(profile, "color");

        // Test a default consumer (should be null or invalid)
        service = producer.consumer();
        QVERIFY(!service->is_valid());
        delete service;

        // Test a service connected to a consumer
        Consumer c(profile, "xml", "string");
        c.connect(producer);
        c.start();
        service = producer.consumer();
        QCOMPARE(c.get_service(), service->get_service());
        delete service;

        // Replace the consumer service
        Service invalidService;
        producer.set_consumer(invalidService);
        service = producer.consumer();
        QCOMPARE(invalidService.get_service(), service->get_service());
        delete service;

        // Restore the consumer service
        producer.set_consumer(c);
        service = producer.consumer();
        QCOMPARE(c.get_service(), service->get_service());
        delete service;
    }

    void ConsumerPlaybackChain()
    {
        Profile profile;
        Producer source(profile, "color");
        QVERIFY(source.is_valid());
        mlt_producer original = source.get_producer();
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(original), "length", 200);
        mlt_producer_set_in_and_out(original, 10, 109);

        Consumer direct(profile, "null");
        QCOMPARE(mlt_consumer_connect(direct.get_consumer(), source.get_service()), 0);
        QCOMPARE(mlt_service_producer(direct.get_service()), source.get_service());
        QCOMPARE(mlt_producer_get_length(original), 200);
        QCOMPARE(mlt_producer_get_in(original), 10);
        QCOMPARE(mlt_producer_get_out(original), 109);
        QCOMPARE(mlt_producer_get_speed(original), 1.0);
        mlt_producer_set_speed(original, 2.0);
        mlt_frame directFrame = mlt_consumer_get_frame(direct.get_consumer());
        QVERIFY(directFrame);
        QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(directFrame), "_speed"), 2.0);
        mlt_frame_close(directFrame);
        directFrame = mlt_consumer_get_frame(direct.get_consumer());
        QVERIFY(directFrame);
        int directPosition = mlt_frame_get_position(directFrame);
        QVERIFY(directPosition > 0);
        mlt_events_fire(MLT_CONSUMER_PROPERTIES(direct.get_consumer()),
                        "consumer-frame-show",
                        mlt_event_data_from_frame(directFrame));
        mlt_frame_close(directFrame);
        mlt_properties_set_double(MLT_CONSUMER_PROPERTIES(direct.get_consumer()),
                                  "playback_speed",
                                  1.0);
        directFrame = mlt_consumer_get_frame(direct.get_consumer());
        QVERIFY(directFrame);
        mlt_chain directChain = MLT_CHAIN(mlt_service_producer(direct.get_service()));
        QCOMPARE(mlt_service_identify(MLT_CHAIN_SERVICE(directChain)), mlt_service_chain_type);
        QCOMPARE(mlt_chain_get_source(directChain), original);
        QCOMPARE(mlt_frame_get_position(directFrame), directPosition);
        mlt_link directLink = mlt_chain_link(directChain, 0);
        QVERIFY(directLink);
        QCOMPARE(mlt_properties_anim_get_double(MLT_LINK_PROPERTIES(directLink),
                                                "time_map",
                                                directPosition,
                                                0)
                     * profile.fps(),
                 10.0 + directPosition);
        mlt_frame_close(directFrame);
        QCOMPARE(mlt_consumer_connect(direct.get_consumer(), nullptr), 0);
        mlt_producer_set_speed(original, 1.0);
        mlt_producer_seek(original, 0);

        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_double(properties, "playback_speed", 2.0);
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(original), "meta.media.frame_rate_num", 50);
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(original), "meta.media.frame_rate_den", 1);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        QCOMPARE(mlt_service_identify(MLT_CHAIN_SERVICE(chain)), mlt_service_chain_type);
        mlt_producer playback = MLT_CHAIN_PRODUCER(chain);
        QCOMPARE(mlt_producer_get_playtime(playback), 50);
        mlt_link link = mlt_chain_link(chain, 0);
        QVERIFY(link);
        mlt_properties map = MLT_LINK_PROPERTIES(link);

        mlt_frame frame = nullptr;
        for (int i = 0; i < 10; ++i) {
            frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            mlt_frame_close(frame);
        }
        QCOMPARE(mlt_profile_fps(mlt_service_profile(source.get_service())), profile.fps());
        mlt_properties_set(properties, "playback_pitch", "wsola");
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(QString(mlt_properties_get(map, "pitch_method")), QString("wsola"));
        mlt_frame_close(frame);
        int shown = mlt_consumer_position(c);
        double before = mlt_properties_anim_get_double(map, "time_map", shown, 0);
        mlt_properties_set_double(properties, "playback_speed", 0.5);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", shown, 0), before);
        QVERIFY(mlt_producer_get_playtime(playback) > 50);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);

        mlt_properties_set_double(properties, "playback_speed", 0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_producer_get_speed(playback), 0.0);
        mlt_frame_close(frame);

        shown = mlt_consumer_position(c);
        before = mlt_properties_anim_get_double(map, "time_map", shown, 0);
        mlt_properties_set_double(properties, "playback_speed", -1);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_producer_get_speed(playback), 1.0);
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", shown, 0), before);
        QVERIFY(mlt_properties_anim_get_double(map, "time_map", shown + 1, 0) < before);
        mlt_frame_close(frame);

        mlt_properties_set_int(properties, "_playback_restart", 1);
        mlt_properties_set_double(properties, "playback_speed", 1);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_frame_get_position(frame), 0);
        mlt_frame_close(frame);

        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        QCOMPARE(mlt_producer_get_length(original), 200);
        QCOMPARE(mlt_producer_get_in(original), 10);
        QCOMPARE(mlt_producer_get_out(original), 109);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(original), "resource", "red");
    }

    void ConsumerPlaybackChangesWhileRunning()
    {
        Profile profile;
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()),
                                    "length",
                                    10000000);
        mlt_producer_set_in_and_out(source.get_producer(), 0, 9999999);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "terminate_on_pause", 0);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_consumer_start(c), 0);
        mlt_properties_set_double(properties, "playback_speed", 2.0);
        auto chainIsConnected = [c]() {
            mlt_service service = MLT_CONSUMER_SERVICE(c);
            mlt_service_lock(service);
            bool result = mlt_service_identify(mlt_service_producer(service))
                          == mlt_service_chain_type;
            mlt_service_unlock(service);
            return result;
        };
        QTRY_VERIFY_WITH_TIMEOUT(chainIsConnected(), 5000);
        QCOMPARE(mlt_consumer_stop(c), 0);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

private:
    Repository *repo;
};

QTEST_APPLESS_MAIN(TestService)

#include "test_service.moc"
