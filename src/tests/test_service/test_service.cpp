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

#include <atomic>
#include <cmath>
#include <mlt++/Mlt.h>
#include <thread>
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
        mlt_properties_set_double(MLT_CONSUMER_PROPERTIES(direct.get_consumer()),
                                  "playback_speed",
                                  0.5);
        QCOMPARE(mlt_consumer_connect(direct.get_consumer(), source.get_service()), 0);
        QCOMPARE(mlt_service_producer(direct.get_service()), source.get_service());
        QCOMPARE(mlt_producer_get_length(original), 200);
        QCOMPARE(mlt_producer_get_in(original), 10);
        QCOMPARE(mlt_producer_get_out(original), 109);
        QCOMPARE(mlt_producer_get_speed(original), 1.0);
        QCOMPARE(mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(original), "static_profile"), 0);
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
        mlt_properties_set_int(MLT_CONSUMER_PROPERTIES(direct.get_consumer()),
                               "playback_control",
                               1);
        directFrame = mlt_consumer_get_frame(direct.get_consumer());
        QVERIFY(directFrame);
        QCOMPARE(mlt_service_producer(direct.get_service()), source.get_service());
        QVERIFY(mlt_frame_get_position(directFrame) > directPosition);
        mlt_frame_close(directFrame);
        QCOMPARE(mlt_service_disconnect_producer(direct.get_service(), 0), 0);
        mlt_producer_seek(original, 17);

        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", 2.0);
        mlt_properties_set(properties, "playback_pitch", "auto");
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(original), "meta.media.frame_rate_num", 50);
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(original), "meta.media.frame_rate_den", 1);
        QCOMPARE(consumer.connect(source), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        QCOMPARE(mlt_service_identify(MLT_CHAIN_SERVICE(chain)), mlt_service_chain_type);
        mlt_producer playback = MLT_CHAIN_PRODUCER(chain);
        QCOMPARE(mlt_producer_get_playtime(playback), 50);
        mlt_link link = mlt_chain_link(chain, 0);
        QVERIFY(link);
        mlt_properties map = MLT_LINK_PROPERTIES(link);
        QCOMPARE(mlt_properties_get_int(map, "pitch"), 1);
        QVERIFY(!mlt_properties_get(map, "pitch_method"));
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", 0, 0), 0.0);
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);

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
        mlt_properties_set(properties, "playback_pitch", "auto");
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_get_int(map, "pitch"), 1);
        QVERIFY(!mlt_properties_get(map, "pitch_method"));
        mlt_frame_close(frame);
        mlt_properties_set(properties, "playback_pitch", "off");
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_get_int(map, "pitch"), 0);
        mlt_frame_close(frame);
        int shown = mlt_properties_get_position(properties, "playback_current_position");
        double before = double(shown) / profile.fps();
        mlt_properties_set_double(properties, "playback_speed", 0.5);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", mlt_frame_get_position(frame), 0),
                 before);
        mlt_animation animation = mlt_properties_get_animation(map, "time_map");
        QVERIFY(animation);
        QCOMPARE(mlt_animation_key_count(animation), 2);
        struct mlt_animation_item_s firstKey = {};
        QCOMPARE(mlt_animation_key_get(animation, &firstKey, 0), 0);
        QCOMPARE(firstKey.frame, 0);
        QVERIFY(mlt_producer_get_playtime(playback) > 50);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);

        mlt_properties_set_double(properties, "playback_speed", 0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_producer_get_speed(playback), 0.0);
        QVERIFY(!mlt_properties_exists(map, "time_map"));
        mlt_frame_close(frame);

        shown = mlt_properties_get_position(properties, "playback_current_position");
        before = double(shown) / profile.fps();
        mlt_properties_set_double(properties, "playback_speed", -1);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_producer_get_speed(playback), 1.0);
        int outputPosition = mlt_frame_get_position(frame);
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", outputPosition, 0), before);
        QVERIFY(mlt_properties_anim_get_double(map, "time_map", outputPosition + 1, 0) < before);
        mlt_frame_close(frame);

        mlt_properties_set_position(properties, "playback_seek_position", 0);
        mlt_properties_set_double(properties, "playback_speed", 1);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        mlt_frame_close(frame);

        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        QCOMPARE(mlt_producer_get_length(original), 200);
        QCOMPARE(mlt_producer_get_in(original), 10);
        QCOMPARE(mlt_producer_get_out(original), 109);
        QCOMPARE(mlt_producer_get_speed(original), 0.0);
        QCOMPARE(mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(original), "static_profile"), 1);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(original), "resource", "red");
        QVERIFY(!mlt_properties_exists(MLT_PRODUCER_PROPERTIES(original), "preserve_points"));
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(original), "preserve_points", 1);
        mlt_chain ordinaryChain = mlt_chain_init(profile.get_profile());
        QVERIFY(ordinaryChain);
        mlt_chain_set_source(ordinaryChain, original);
        QCOMPARE(mlt_producer_get_length(MLT_CHAIN_PRODUCER(ordinaryChain)), 200);
        QCOMPARE(mlt_producer_get_in(MLT_CHAIN_PRODUCER(ordinaryChain)), 10);
        QCOMPARE(mlt_producer_get_out(MLT_CHAIN_PRODUCER(ordinaryChain)), 109);
        mlt_events_disconnect(MLT_PRODUCER_PROPERTIES(original), ordinaryChain);
        mlt_chain_close(ordinaryChain);
    }

    void ChainPreservePoints_data()
    {
        QTest::addColumn<bool>("attachLink");
        QTest::addColumn<bool>("ignorePoints");
        QTest::addColumn<bool>("preconfigured");
        QTest::addColumn<int>("chainIn");
        QTest::addColumn<int>("position");
        for (bool attachLink : {false, true}) {
            for (bool ignorePoints : {false, true}) {
                for (int position : {0, 40, ignorePoints ? 199 : 99}) {
                    QByteArray name = QByteArray(attachLink ? "link-" : "direct-")
                                      + (ignorePoints ? "ignore-" : "trimmed-")
                                      + QByteArray::number(position);
                    QTest::newRow(name.constData())
                        << attachLink << ignorePoints << false << 0 << position;
                }
            }
            QByteArray name = QByteArray(attachLink ? "link" : "direct") + "-retrimmed";
            QTest::newRow(name.constData()) << attachLink << false << false << 20 << 59;
            name = QByteArray(attachLink ? "link" : "direct") + "-preconfigured";
            QTest::newRow(name.constData()) << attachLink << false << true << 0 << 7;
        }
    }

    void ChainPreservePoints()
    {
        QFETCH(bool, attachLink);
        QFETCH(bool, ignorePoints);
        QFETCH(bool, preconfigured);
        QFETCH(int, chainIn);
        QFETCH(int, position);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame),
                                        "source_frame",
                                        mlt_producer_frame(producer));
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_position(properties, "length", 200);
        mlt_producer_set_in_and_out(producer, 10, 109);
        mlt_properties_set_int(properties, "ignore_points", ignorePoints);
        mlt_chain chain = mlt_chain_init(profile.get_profile());
        QVERIFY(chain);
        mlt_properties_set_int(MLT_CHAIN_PROPERTIES(chain), "preserve_points", 1);
        if (preconfigured) {
            mlt_properties_set_position(MLT_CHAIN_PROPERTIES(chain), "length", 80);
            mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), 5, 79);
        }
        mlt_chain_set_source(chain, producer);
        int length = preconfigured ? 80 : ignorePoints ? 200 : 100;
        if (!preconfigured) {
            QVERIFY(!mlt_properties_exists(MLT_CHAIN_PROPERTIES(chain), "length"));
            QVERIFY(!mlt_properties_exists(MLT_CHAIN_PROPERTIES(chain), "in"));
            QVERIFY(!mlt_properties_exists(MLT_CHAIN_PROPERTIES(chain), "out"));
            mlt_properties_set_position(MLT_CHAIN_PROPERTIES(chain), "length", length);
            mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), 0, -1);
        }
        QCOMPARE(mlt_producer_get_length(MLT_CHAIN_PRODUCER(chain)), length);
        QCOMPARE(mlt_producer_get_in(MLT_CHAIN_PRODUCER(chain)), preconfigured ? 5 : 0);
        QCOMPARE(mlt_producer_get_out(MLT_CHAIN_PRODUCER(chain)), length - 1);
        QCOMPARE(mlt_producer_get_in(producer), 10);
        QCOMPARE(mlt_producer_get_out(producer), 109);
        QCOMPARE(mlt_producer_get_length(producer), 200);
        if (chainIn)
            mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), chainIn, length - 1);
        if (attachLink) {
            mlt_link link = mlt_factory_link("timeremap", nullptr);
            QVERIFY(link);
            QCOMPARE(mlt_chain_attach(chain, link), 0);
            mlt_link_close(link);
        }
        QCOMPARE(mlt_producer_seek(MLT_CHAIN_PRODUCER(chain), position), 0);
        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
        QVERIFY(frame);
        int actual = mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "source_frame");
        mlt_frame_close(frame);
        mlt_events_disconnect(properties, chain);
        mlt_chain_close(chain);
        QCOMPARE(actual, (preconfigured ? 5 : chainIn) + position + (ignorePoints ? 0 : 10));
    }

    void ChainPreservePointsFrameRate_data()
    {
        QTest::addColumn<int>("sourceFps");
        QTest::addColumn<int>("sourceDenominator");
        QTest::addColumn<int>("chainFps");
        QTest::addColumn<bool>("staticProfile");
        QTest::addColumn<bool>("attachLink");
        QTest::addColumn<int>("speed");
        QTest::addColumn<int>("expectedLength");
        QTest::addColumn<int>("position");
        QTest::addColumn<int>("expectedLastFrame");
        QTest::newRow("same") << 25 << 1 << 25 << true << false << 1 << 100 << 99 << 109;
        QTest::newRow("downsample") << 50 << 1 << 25 << true << false << 1 << 50 << 49 << 108;
        QTest::newRow("upsample") << 25 << 1 << 50 << true << false << 1 << 200 << 199 << 109;
        QTest::newRow("fractional") << 30000 << 1001 << 25 << true << false << 1 << 84 << 83 << 109;
        QTest::newRow("dynamic-profile")
            << 50 << 1 << 25 << false << false << 1 << 100 << 99 << 109;
        QTest::newRow("mapped") << 25 << 1 << 25 << true << true << 2 << 100 << 49 << 108;
        QTest::newRow("mapped-downsample") << 50 << 1 << 25 << true << true << 2 << 50 << 24 << 106;
        QTest::newRow("dynamic-frc-downsample")
            << 50 << 1 << 25 << false << true << 1 << 50 << 49 << 108;
    }

    void ChainPreservePointsFrameRate()
    {
        QFETCH(int, sourceFps);
        QFETCH(int, sourceDenominator);
        QFETCH(int, chainFps);
        QFETCH(bool, staticProfile);
        QFETCH(bool, attachLink);
        QFETCH(int, speed);
        QFETCH(int, expectedLength);
        QFETCH(int, position);
        QFETCH(int, expectedLastFrame);
        Profile profile;
        profile.set_frame_rate(chainFps, 1);
        Profile sourceProfile;
        sourceProfile.set_frame_rate(sourceFps, sourceDenominator);
        Producer source(sourceProfile, "color");
        while (mlt_service_filter_count(source.get_service()))
            mlt_service_detach(source.get_service(), mlt_service_filter(source.get_service(), 0));
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            auto image = static_cast<uint8_t *>(mlt_pool_alloc(4));
            image[0] = mlt_producer_frame(producer);
            image[1] = image[2] = 0;
            image[3] = 255;
            mlt_frame_set_image(*frame, image, 4, mlt_pool_release);
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame), "format", mlt_image_rgba);
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame), "width", 1);
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame), "height", 1);
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_position(properties, "length", 200);
        mlt_producer_set_in_and_out(producer, 10, 109);
        mlt_properties_set_int(properties, "static_profile", staticProfile);
        mlt_properties_set_int(properties, "meta.media.frame_rate_num", sourceFps);
        mlt_properties_set_int(properties, "meta.media.frame_rate_den", sourceDenominator);
        mlt_chain chain = mlt_chain_init(profile.get_profile());
        QVERIFY(chain);
        mlt_properties_set_int(MLT_CHAIN_PROPERTIES(chain), "preserve_points", 1);
        mlt_chain_set_source(chain, producer);
        if (attachLink) {
            mlt_link link = mlt_factory_link("timeremap", nullptr);
            QVERIFY(link);
            if (speed == 2) {
                mlt_properties map = MLT_LINK_PROPERTIES(link);
                mlt_properties_anim_set_double(map, "time_map", 0.0, 0, 0, mlt_keyframe_linear);
                mlt_properties_anim_set_double(map, "time_map", 8.0, 100, 0, mlt_keyframe_linear);
            }
            QCOMPARE(mlt_chain_attach(chain, link), 0);
            mlt_link_close(link);
        }
        QVERIFY(!mlt_properties_exists(MLT_CHAIN_PROPERTIES(chain), "length"));
        mlt_properties_set_position(MLT_CHAIN_PROPERTIES(chain), "length", expectedLength);
        mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), 0, -1);
        QCOMPARE(mlt_producer_get_length(MLT_CHAIN_PRODUCER(chain)), expectedLength);
        QCOMPARE(mlt_producer_get_out(MLT_CHAIN_PRODUCER(chain)), expectedLength - 1);
        QCOMPARE(mlt_producer_seek(MLT_CHAIN_PRODUCER(chain), position), 0);
        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
        QVERIFY(frame);
        uint8_t *image = nullptr;
        mlt_image_format format = mlt_image_rgba;
        int width = 1;
        int height = 1;
        QCOMPARE(mlt_frame_get_image(frame, &image, &format, &width, &height, 0), 0);
        QVERIFY(image);
        QCOMPARE(image[0], expectedLastFrame);
        mlt_frame_close(frame);
        mlt_events_disconnect(properties, chain);
        mlt_chain_close(chain);
    }

    void ChainSourcePoints_data()
    {
        QTest::addColumn<bool>("attachLink");
        QTest::addColumn<int>("chainIn");
        QTest::addColumn<int>("position");
        for (bool attachLink : {false, true}) {
            for (int chainIn : {10, 20}) {
                for (int position : {0, 40, 99 - chainIn, 109 - chainIn}) {
                    QByteArray name = QByteArray(attachLink ? "link" : "direct") + "-in"
                                      + QByteArray::number(chainIn) + "-seek"
                                      + QByteArray::number(position);
                    QTest::newRow(name.constData()) << attachLink << chainIn << position;
                }
            }
        }
    }

    void ChainSourcePoints()
    {
        QFETCH(bool, attachLink);
        QFETCH(int, chainIn);
        QFETCH(int, position);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame),
                                        "source_frame",
                                        mlt_producer_frame(producer));
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties properties = MLT_PRODUCER_PROPERTIES(producer);
        mlt_properties_set_position(properties, "length", 200);
        mlt_producer_set_in_and_out(producer, 10, 109);
        mlt_chain chain = mlt_chain_init(profile.get_profile());
        QVERIFY(chain);
        mlt_chain_set_source(chain, producer);
        QCOMPARE(mlt_producer_get_in(MLT_CHAIN_PRODUCER(chain)), 10);
        QCOMPARE(mlt_producer_get_out(MLT_CHAIN_PRODUCER(chain)), 109);
        QCOMPARE(mlt_producer_get_length(MLT_CHAIN_PRODUCER(chain)), 200);
        QCOMPARE(mlt_producer_get_in(producer), 0);
        QCOMPARE(mlt_producer_get_out(producer), INT32_MAX - 1);
        QCOMPARE(mlt_producer_get_length(producer), INT32_MAX);
        QCOMPARE(mlt_producer_get_speed(producer), 0.0);
        if (attachLink) {
            mlt_link link = mlt_factory_link("timeremap", nullptr);
            QVERIFY(link);
            QCOMPARE(mlt_chain_attach(chain, link), 0);
            mlt_link_close(link);
        }
        mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), chainIn, 109);
        QCOMPARE(mlt_producer_seek(MLT_CHAIN_PRODUCER(chain), position), 0);
        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
        QVERIFY(frame);
        int actual = mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "source_frame");
        mlt_frame_close(frame);
        mlt_events_disconnect(properties, chain);
        mlt_chain_close(chain);
        QCOMPARE(actual, chainIn + position);
    }

    void ChainCut_data()
    {
        QTest::addColumn<bool>("preserve");
        QTest::newRow("default") << false;
        QTest::newRow("preserved") << true;
    }

    void ChainCut()
    {
        QFETCH(bool, preserve);
        Profile profile;
        Producer parent(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(parent.get_producer()), "length", 200);
        mlt_producer_set_in_and_out(parent.get_producer(), 0, 199);
        mlt_producer cut = mlt_producer_cut(parent.get_producer(), 10, 109);
        QVERIFY(cut);
        mlt_chain chain = mlt_chain_init(profile.get_profile());
        QVERIFY(chain);
        if (preserve)
            mlt_properties_set_int(MLT_CHAIN_PROPERTIES(chain), "preserve_points", 1);
        mlt_chain_set_source(chain, cut);
        if (preserve) {
            mlt_properties_set_position(MLT_CHAIN_PROPERTIES(chain), "length", 100);
            mlt_producer_set_in_and_out(MLT_CHAIN_PRODUCER(chain), 0, -1);
        }
        mlt_link link = mlt_factory_link("timeremap", nullptr);
        QVERIFY(link);
        QCOMPARE(mlt_chain_attach(chain, link), 0);
        mlt_link_close(link);
        for (int position : {0, 40, 99}) {
            QCOMPARE(mlt_producer_seek(MLT_CHAIN_PRODUCER(chain), position), 0);
            mlt_frame frame = nullptr;
            QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
            QVERIFY(frame);
            int actual = mlt_frame_original_position(frame);
            mlt_frame_close(frame);
            QCOMPARE(actual, position + 10);
        }
        mlt_events_disconnect(MLT_PRODUCER_PROPERTIES(cut), chain);
        mlt_chain_close(chain);
        mlt_producer_close(cut);
    }

    void ChainSourceFrameRate()
    {
        Profile profile;
        profile.set_frame_rate(25, 1);
        Profile sourceProfile;
        sourceProfile.set_frame_rate(30, 1);
        for (int staticProfile = 0; staticProfile <= 1; ++staticProfile) {
            for (int frc = 0; frc <= 1; ++frc) {
                Producer source(sourceProfile, "color");
                mlt_properties sourceProperties = MLT_PRODUCER_PROPERTIES(source.get_producer());
                mlt_properties_set_int(sourceProperties, "meta.media.frame_rate_num", 50);
                mlt_properties_set_int(sourceProperties, "meta.media.frame_rate_den", 1);
                mlt_chain chain = mlt_chain_init(profile.get_profile());
                QVERIFY(chain);
                if (staticProfile)
                    mlt_properties_set_int(sourceProperties, "static_profile", 1);
                mlt_chain_set_source(chain, source.get_producer());
                if (frc) {
                    mlt_link link = mlt_factory_link("timeremap", nullptr);
                    QVERIFY(link);
                    QCOMPARE(mlt_chain_attach(chain, link), 0);
                    mlt_link_close(link);
                }
                mlt_frame frame = nullptr;
                QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
                QVERIFY(frame);
                QCOMPARE(mlt_profile_fps(mlt_service_profile(source.get_service())),
                         staticProfile ? 30.0
                         : frc         ? 50.0
                                       : 25.0);
                if (staticProfile)
                    QCOMPARE(mlt_service_profile(source.get_service()), sourceProfile.get_profile());
                mlt_frame_close(frame);
                if (staticProfile && !frc) {
                    mlt_producer_seek(MLT_CHAIN_PRODUCER(chain), 5);
                    QCOMPARE(mlt_service_get_frame(MLT_CHAIN_SERVICE(chain), &frame, 0), 0);
                    QVERIFY(frame);
                    QVERIFY(mlt_producer_frame(source.get_producer()) >= 6);
                    mlt_frame_close(frame);
                }
                mlt_events_disconnect(sourceProperties, chain);
                mlt_chain_close(chain);
            }
        }
    }

    void ConsumerPlaybackEof_data()
    {
        QTest::addColumn<bool>("loop");
        QTest::newRow("pause") << false;
        QTest::newRow("loop") << true;
    }

    void ConsumerPlaybackEof()
    {
        QFETCH(bool, loop);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame),
                                        "source_frame",
                                        mlt_producer_frame(producer));
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", 30);
        mlt_producer_set_in_and_out(producer, 10, 12);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", loop ? "loop" : "pause");
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(consumer.connect(source), 0);
        for (int i = 0; i < 6; i++) {
            int position = loop ? i % 3 : qMin(i, 2);
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            QCOMPARE(mlt_frame_get_position(frame), position);
            QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "source_frame"),
                     position + 10);
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), position);
            mlt_frame_close(frame);
        }
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackFullMap_data()
    {
        QTest::addColumn<bool>("loop");
        QTest::addColumn<bool>("changeSpeed");
        QTest::addColumn<double>("speed");
        QTest::addColumn<int>("position");
        QTest::addColumn<QList<int>>("expected");
        QTest::newRow("loop-speed-change")
            << true << true << 2.0 << 97 << QList<int>({98, 0, 2, 4});
        QTest::newRow("loop-seek") << true << false << 2.0 << 97 << QList<int>({98, 0, 2, 4});
        QTest::newRow("loop-fractional")
            << true << false << 1.5 << 97 << QList<int>({97, 99, 0, 1, 3});
        QTest::newRow("loop-slow") << true << false << 0.5 << 99 << QList<int>({99, 99, 0, 0, 1});
        QTest::newRow("loop-reverse") << true << false << -2.0 << 3 << QList<int>({3, 1, 99, 97});
        QTest::newRow("pause-speed-change")
            << false << true << 2.0 << 97 << QList<int>({98, 98, 98});
        QTest::newRow("pause-reverse") << false << false << -2.0 << 3 << QList<int>({3, 1, 1});
    }

    void ConsumerPlaybackFullMap()
    {
        QFETCH(bool, loop);
        QFETCH(bool, changeSpeed);
        QFETCH(double, speed);
        QFETCH(int, position);
        QFETCH(QList<int>, expected);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame),
                                        "source_frame",
                                        mlt_producer_frame(producer));
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", 120);
        mlt_producer_set_in_and_out(producer, 10, 109);
        mlt_properties_set(MLT_PRODUCER_PROPERTIES(producer), "eof", loop ? "loop" : "pause");
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", changeSpeed ? 0.0 : speed);
        QCOMPARE(consumer.connect(source), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        mlt_link link = mlt_chain_link(chain, 0);
        mlt_properties_set_position(properties, "playback_seek_position", position);
        if (changeSpeed) {
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), position);
            mlt_frame_close(frame);
            mlt_properties_set_double(properties, "playback_speed", speed);
        }
        for (int expectedPosition : expected) {
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_properties frameProperties = mlt_frame_get_unique_properties(frame,
                                                                             MLT_LINK_SERVICE(link));
            QByteArray key = QByteArray::number(expectedPosition);
            mlt_frame sourceFrame = static_cast<mlt_frame>(
                mlt_properties_get_data(frameProperties, key.constData(), nullptr));
            QVERIFY(sourceFrame);
            QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(sourceFrame), "source_frame"),
                     expectedPosition + 10);
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"),
                     expectedPosition);
            mlt_frame_close(frame);
        }
        if (loop && changeSpeed) {
            for (int i = 0; i < 100; ++i) {
                mlt_frame frame = mlt_consumer_get_frame(c);
                QVERIFY(frame);
                mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
                QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"),
                         (6 + i * 2) % 100);
                mlt_frame_close(frame);
            }
        }
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackSeek()
    {
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()), "length", 200);
        mlt_producer_set_in_and_out(source.get_producer(), 10, 109);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", 2);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);

        mlt_frame oldFrame = mlt_consumer_get_frame(c);
        QVERIFY(oldFrame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(oldFrame));
        QVERIFY(mlt_properties_exists(MLT_FRAME_PROPERTIES(oldFrame), "playback_position"));
        QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(oldFrame), "playback_position"),
                 0);
        mlt_properties_set_position(properties, "playback_seek_position", 30);
        mlt_frame frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 30);
        QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "playback_position"), 30);
        QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(oldFrame), "playback_position"),
                 0);
        mlt_frame_close(frame);

        // A queued frame retains its original source position after the map changes.
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(oldFrame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        mlt_frame_close(oldFrame);

        mlt_properties_set_double(properties, "playback_speed", 0);
        mlt_properties_set_position(properties, "playback_seek_position", 30);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "_speed"), 0.0);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 30);
        mlt_frame_close(frame);

        mlt_properties_set_double(properties, "playback_speed", -1);
        mlt_properties_set_position(properties, "playback_seek_position", 50);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 50);
        mlt_frame_close(frame);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 49);
        mlt_frame_close(frame);

        mlt_properties_set_position(properties, "playback_seek_position", 500);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 99);
        mlt_frame_close(frame);

        mlt_properties_set_position(properties, "playback_seek_position", -50);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);

        Producer nextSource(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(nextSource.get_producer()),
                                    "length",
                                    200);
        mlt_producer_set_in_and_out(nextSource.get_producer(), 10, 109);
        mlt_properties_set_position(properties, "playback_seek_position", 12);
        mlt_properties_set_position(properties, "playback_seek_position", 15);
        QCOMPARE(mlt_consumer_connect(c, nextSource.get_service()), 0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 15);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);

        mlt_properties_set_double(properties, "playback_speed", 2);
        QCOMPARE(mlt_consumer_connect(c, nextSource.get_service()), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        QCOMPARE(mlt_producer_get_in(MLT_CHAIN_PRODUCER(chain)), 0);
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackDifferentProfiles_data()
    {
        QTest::addColumn<int>("sourceFps");
        QTest::addColumn<int>("sourceDenominator");
        QTest::addColumn<int>("projectFps");
        QTest::addColumn<int>("sourceIn");
        QTest::addColumn<int>("sourceLength");
        QTest::addColumn<double>("speed");
        QTest::addColumn<int>("duration");
        QTest::addColumn<int>("lastPosition");
        QTest::newRow("downsample") << 50 << 1 << 25 << 10 << 100 << 2.0 << 25 << 48;
        QTest::newRow("upsample-fractional") << 30 << 1 << 50 << 10 << 100 << 2.0 << 84 << 166;
        QTest::newRow("fractional-source-rate")
            << 30000 << 1001 << 25 << 1000 << 1200 << 1.0 << 1001 << 1000;
        QTest::newRow("large-fractional-source-in")
            << 30000 << 1001 << 25 << 2000000006 << 100 << 1.0 << 84 << 83;
    }

    void ConsumerPlaybackDifferentProfiles()
    {
        QFETCH(int, sourceFps);
        QFETCH(int, sourceDenominator);
        QFETCH(int, projectFps);
        QFETCH(int, sourceIn);
        QFETCH(int, sourceLength);
        QFETCH(double, speed);
        QFETCH(int, duration);
        QFETCH(int, lastPosition);
        Profile sourceProfile;
        sourceProfile.set_frame_rate(sourceFps, sourceDenominator);
        Producer source(sourceProfile, "color");
        mlt_producer producer = source.get_producer();
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer),
                                    "length",
                                    sourceIn + sourceLength);
        mlt_producer_set_in_and_out(producer, sourceIn, sourceIn + sourceLength - 1);
        mlt_producer_seek(producer, 20);
        mlt_consumer consumer = mlt_consumer_new(nullptr);
        QVERIFY(consumer);
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer);
        mlt_properties_set_int(properties, "frame_rate_num", projectFps);
        mlt_properties_set_int(properties, "frame_rate_den", 1);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", speed);
        QCOMPARE(mlt_consumer_connect(consumer, source.get_service()), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(MLT_CONSUMER_SERVICE(consumer)));
        QCOMPARE(mlt_producer_get_playtime(MLT_CHAIN_PRODUCER(chain)), duration);
        mlt_link link = mlt_chain_link(chain, 0);
        mlt_properties map = MLT_LINK_PROPERTIES(link);
        double inputFps = double(sourceFps) / sourceDenominator;
        QCOMPARE(mlt_properties_anim_get_double(map, "time_map", 0, 0), 0.0);

        mlt_frame frame = mlt_consumer_get_frame(consumer);
        QVERIFY(frame);
        mlt_properties frameProperties = mlt_frame_get_unique_properties(frame,
                                                                         MLT_LINK_SERVICE(link));
        QCOMPARE(mlt_properties_get_double(frameProperties, "source_fps"), inputFps);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 0);
        mlt_frame_close(frame);

        mlt_properties_set_position(properties, "playback_seek_position", 12);
        frame = mlt_consumer_get_frame(consumer);
        QVERIFY(frame);
        frameProperties = MLT_FRAME_PROPERTIES(frame);
        QVERIFY(mlt_properties_exists(frameProperties, "timeremap.source_time"));
        QVERIFY(qAbs(mlt_properties_get_double(frameProperties, "timeremap.source_time")
                     - 12.0 / projectFps)
                < 1e-8);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 12);
        mlt_frame_close(frame);

        mlt_properties_set_position(properties, "playback_seek_position", 10000);
        frame = mlt_consumer_get_frame(consumer);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), lastPosition);
        mlt_frame_close(frame);
        if (speed == 1.0 && sourceIn > 1000000000) {
            for (int position = 0; position < duration; ++position) {
                mlt_properties_set_position(properties, "playback_seek_position", position);
                frame = mlt_consumer_get_frame(consumer);
                QVERIFY(frame);
                frameProperties = mlt_frame_get_unique_properties(frame, MLT_LINK_SERVICE(link));
                qint64 sourcePosition = qint64(position) * sourceFps
                                        / (qint64(sourceDenominator) * projectFps);
                QByteArray key = QByteArray::number(sourcePosition);
                QVERIFY(mlt_properties_get_data(frameProperties, key.constData(), nullptr));
                mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
                QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"),
                         position);
                mlt_frame_close(frame);
            }
        }
        mlt_properties_set_double(properties, "playback_speed", 0.5);
        frame = mlt_consumer_get_frame(consumer);
        QVERIFY(frame);
        qint64 numerator = qint64(sourceLength) * projectFps * sourceDenominator * 2;
        int halfSpeedDuration = (numerator + sourceFps - 1) / sourceFps;
        QCOMPARE(mlt_producer_get_length(MLT_CHAIN_PRODUCER(chain)), halfSpeedDuration);
        QCOMPARE(mlt_producer_get_playtime(MLT_CHAIN_PRODUCER(chain)), halfSpeedDuration);
        mlt_frame_close(frame);
        mlt_consumer_close(consumer);
        QCOMPARE(mlt_service_profile(source.get_service()), sourceProfile.get_profile());
        QCOMPARE(mlt_producer_get_fps(producer), inputFps);
    }

    void ConsumerPlaybackGenericDisconnect_data()
    {
        QTest::addColumn<bool>("disconnectAll");
        QTest::addColumn<bool>("explicitCleanup");
        QTest::newRow("single-explicit") << false << true;
        QTest::newRow("single-close") << false << false;
        QTest::newRow("all-explicit") << true << true;
        QTest::newRow("all-close") << true << false;
    }

    void ConsumerPlaybackGenericDisconnect()
    {
        QFETCH(bool, disconnectAll);
        QFETCH(bool, explicitCleanup);
        Profile profile;
        Producer source(profile, "color");
        std::atomic<int> destroyed{0};
        {
            Consumer consumer(profile, "null");
            mlt_consumer c = consumer.get_consumer();
            mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
            mlt_properties_set_int(properties, "playback_control", 1);
            mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(source.get_producer()),
                                   "ignore_points",
                                   1);
            QCOMPARE(consumer.connect(source), 0);
            mlt_service chain = mlt_service_producer(consumer.get_service());
            QVERIFY(chain);
            mlt_properties_set_data(
                MLT_SERVICE_PROPERTIES(chain),
                "_test_chain_destroyed",
                &destroyed,
                0,
                +[](void *value) { ++*static_cast<std::atomic<int> *>(value); },
                nullptr);

            if (disconnectAll)
                QCOMPARE(consumer.disconnect_all_producers(), 1);
            else
                QCOMPARE(consumer.disconnect_producer(), 0);
            QCOMPARE(destroyed.load(), 0);
            mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()),
                                        "length",
                                        200);
            mlt_properties_set_double(properties, "playback_speed", 2.0);
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_frame_close(frame);
            QCOMPARE(mlt_producer_get_playtime(MLT_PRODUCER(chain)), 100);
            if (explicitCleanup)
                QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        }
        QCOMPARE(destroyed.load(), 1);
        source.set("length", 250);
    }

    void ConsumerPlaybackFailedConnection()
    {
        Profile profile;
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", 200);
        mlt_producer_set_in_and_out(producer, 10, 109);
        Consumer consumer(profile, "null");
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set(properties, "playback_pitch", "invalid");
        QVERIFY(consumer.connect(source) != 0);
        QCOMPARE(mlt_producer_get_in(producer), 10);
        QCOMPARE(mlt_producer_get_out(producer), 109);
        QCOMPARE(mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(producer), "static_profile"), 1);
        QCOMPARE(mlt_service_profile(source.get_service()), profile.get_profile());
    }

    void ConsumerPlaybackChangesWhileRunning_data()
    {
        QTest::addColumn<int>("realTime");
        QTest::newRow("synchronous") << 0;
        QTest::newRow("read-ahead") << -1;
        QTest::newRow("workers") << 2;
    }

    void ConsumerPlaybackChangesWhileRunning()
    {
        QFETCH(int, realTime);
        Profile profile;
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()),
                                    "length",
                                    10000000);
        mlt_producer_set_in_and_out(source.get_producer(), 0, 9999999);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "real_time", realTime);
        mlt_properties_set_int(properties, "terminate_on_pause", 0);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_properties_get_double(properties, "playback_speed"), 1.0);
        mlt_properties_set_int(properties, "playback_control", 0);
        QCOMPARE(mlt_consumer_start(c), 0);
        mlt_properties_set_double(properties, "playback_speed", 2.0);
        auto speedApplied = [c]() {
            mlt_service service = MLT_CONSUMER_SERVICE(c);
            mlt_service_lock(service);
            mlt_service chain = mlt_service_producer(service);
            bool result = chain && mlt_producer_get_playtime(MLT_PRODUCER(chain)) < 7000000;
            mlt_service_unlock(service);
            return result;
        };
        QTRY_VERIFY_WITH_TIMEOUT(speedApplied(), 5000);
        mlt_properties_set_double(properties, "playback_speed", 0);
        mlt_properties_set_position(properties, "playback_seek_position", 1234);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  1234,
                                  5000);
        mlt_properties_set_position(properties, "playback_seek_position", 4321);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  4321,
                                  5000);
        QCOMPARE(mlt_consumer_stop(c), 0);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackPreservedPoints_data()
    {
        QTest::addColumn<double>("speed");
        QTest::newRow("identity") << 1.0;
        QTest::newRow("mapped") << 2.0;
    }

    void ConsumerPlaybackPreservedPoints()
    {
        QFETCH(double, speed);
        Profile profile;
        for (int ignorePoints = 0; ignorePoints <= 1; ++ignorePoints) {
            Producer source(profile, "color");
            mlt_producer producer = source.get_producer();
            producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
                *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
                mlt_frame_set_position(*frame, mlt_producer_position(producer));
                mlt_properties_set_position(MLT_FRAME_PROPERTIES(*frame),
                                            "source_frame",
                                            mlt_producer_frame(producer));
                mlt_producer_prepare_next(producer);
                return 0;
            };
            mlt_properties sourceProperties = MLT_PRODUCER_PROPERTIES(producer);
            mlt_properties_set_position(sourceProperties, "length", 200);
            mlt_producer_set_in_and_out(producer, 10, 109);
            mlt_properties_set_int(sourceProperties, "ignore_points", ignorePoints);
            Consumer consumer(profile, "null");
            mlt_consumer c = consumer.get_consumer();
            mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
            mlt_properties_set_int(properties, "playback_control", 1);
            mlt_properties_set_double(properties, "playback_speed", speed);
            QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
            mlt_chain chain = MLT_CHAIN(mlt_service_producer(MLT_CONSUMER_SERVICE(c)));
            mlt_link link = mlt_chain_link(chain, 0);
            for (int position : {0, 30, 99, 150, -10}) {
                mlt_properties_set_position(properties, "playback_seek_position", position);
                mlt_frame frame = mlt_consumer_get_frame(c);
                QVERIFY(frame);
                mlt_properties frameProperties
                    = mlt_frame_get_unique_properties(frame, MLT_LINK_SERVICE(link));
                int expectedPosition = qBound(0, position, ignorePoints ? 199 : 99);
                if (speed == 2.0)
                    expectedPosition = qMin((expectedPosition + 1) / 2 * 2, ignorePoints ? 198 : 98);
                QByteArray key = QByteArray::number(expectedPosition);
                mlt_frame sourceFrame = speed == 1.0 ? frame
                                                     : static_cast<mlt_frame>(
                                                         mlt_properties_get_data(frameProperties,
                                                                                 key.constData(),
                                                                                 nullptr));
                QVERIFY(sourceFrame);
                QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(sourceFrame),
                                                     "source_frame"),
                         expectedPosition + (ignorePoints ? 0 : 10));
                mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
                QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"),
                         expectedPosition);
                mlt_frame_close(frame);
            }
            QCOMPARE(mlt_producer_get_in(producer), 10);
            QCOMPARE(mlt_producer_get_out(producer), 109);
            QCOMPARE(mlt_producer_get_length(producer), 200);
            QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        }
    }

    void TimeremapFrozenFrame_data()
    {
        QTest::addColumn<double>("time");
        QTest::addColumn<double>("nextTime");
        QTest::addColumn<int>("sourcePosition");
        const double boundary = 1.0 / 25.0;
        const double below = std::nextafter(boundary, 0.0);
        QTest::newRow("snapped-frozen") << below << below << 1;
        QTest::newRow("snapped-tiny-interval") << std::nextafter(below, 0.0) << below << 1;
        QTest::newRow("exact-boundary") << boundary << boundary << 1;
        QTest::newRow("below-tolerance") << 0.03999999 << 0.03999999 << 0;
        QTest::newRow("fractional-frame") << 0.06 << 0.06 << 1;
    }

    void TimeremapFrozenFrame()
    {
        QFETCH(double, time);
        QFETCH(double, nextTime);
        QFETCH(int, sourcePosition);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        QVERIFY(source.is_valid());
        Chain chain(profile);
        Link link("timeremap");
        QVERIFY(link.is_valid());
        chain.set_source(source);
        QCOMPARE(mlt_properties_anim_set_double(link.get_properties(),
                                                "time_map",
                                                time,
                                                0,
                                                0,
                                                mlt_keyframe_linear),
                 0);
        QCOMPARE(mlt_properties_anim_set_double(link.get_properties(),
                                                "time_map",
                                                nextTime,
                                                1,
                                                0,
                                                mlt_keyframe_linear),
                 0);
        QCOMPARE(mlt_properties_anim_get_double(link.get_properties(), "time_map", 0, 0), time);
        QCOMPARE(chain.attach(link), 0);

        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(chain.get_service(), &frame, 0), 0);
        QVERIFY(frame);
        mlt_properties mapped = mlt_frame_get_unique_properties(frame, link.get_service());
        QVERIFY(mapped);
        QByteArray key = QByteArray::number(sourcePosition);
        mlt_frame sourceFrame = static_cast<mlt_frame>(
            mlt_properties_get_data(mapped, key.constData(), nullptr));
        QVERIFY(sourceFrame);
        QCOMPARE(mlt_frame_get_position(sourceFrame), sourcePosition);
        mlt_frame_close(frame);
    }

    void TimeremapPassThroughClearsCache()
    {
        Profile profile;
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            mlt_properties_set_int(MLT_FRAME_PROPERTIES(*frame),
                                   "test_value",
                                   mlt_properties_get_int(MLT_PRODUCER_PROPERTIES(producer),
                                                          "test_value"));
            mlt_producer_prepare_next(producer);
            return 0;
        };
        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(producer), "test_value", 1);
        Chain chain(profile);
        Link link("timeremap");
        QVERIFY(link.is_valid());
        chain.set_source(source);
        link.set("time_map", 0.0);
        QCOMPARE(chain.attach(link), 0);

        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(chain.get_service(), &frame, 0), 0);
        QVERIFY(frame);
        mlt_properties mapped = mlt_frame_get_unique_properties(frame, link.get_service());
        QVERIFY(mapped);
        mlt_frame sourceFrame = static_cast<mlt_frame>(
            mlt_properties_get_data(mapped, "0", nullptr));
        QVERIFY(sourceFrame);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(sourceFrame), "test_value"), 1);
        mlt_frame_close(frame);

        mlt_properties_set_int(MLT_PRODUCER_PROPERTIES(producer), "test_value", 2);
        mlt_properties_clear(link.get_properties(), "time_map");
        chain.seek(0);
        QCOMPARE(mlt_service_get_frame(chain.get_service(), &frame, 0), 0);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(frame), "test_value"), 2);
        mlt_frame_close(frame);

        link.set("time_map", 0.0);
        chain.seek(0);
        QCOMPARE(mlt_service_get_frame(chain.get_service(), &frame, 0), 0);
        QVERIFY(frame);
        mapped = mlt_frame_get_unique_properties(frame, link.get_service());
        QVERIFY(mapped);
        sourceFrame = static_cast<mlt_frame>(mlt_properties_get_data(mapped, "0", nullptr));
        QVERIFY(sourceFrame);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(sourceFrame), "test_value"), 2);
        mlt_frame_close(frame);
    }

    void TimeremapSourceTimeWithNestedLinks()
    {
        Profile profile;
        profile.set_frame_rate(25, 1);
        profile.set_width(16);
        profile.set_height(16);
        Producer source(profile, "color");
        Chain chain(profile);
        Link inner("timeremap");
        Link outer("timeremap");
        QVERIFY(inner.is_valid());
        QVERIFY(outer.is_valid());
        chain.set_source(source);
        inner.set("time_map", 1.0);
        QCOMPARE(chain.attach(inner), 0);
        QCOMPARE(chain.attach(outer), 0);
        chain.seek(10);

        mlt_frame frame = nullptr;
        QCOMPARE(mlt_service_get_frame(chain.get_service(), &frame, 0), 0);
        QVERIFY(frame);
        QCOMPARE(mlt_properties_get_double(MLT_FRAME_PROPERTIES(frame), "timeremap.source_time"),
                 0.4);
        mlt_properties innerProperties = mlt_frame_get_unique_properties(frame, inner.get_service());
        QVERIFY(innerProperties);
        QCOMPARE(mlt_properties_get_double(innerProperties, "source_time"), 1.0);
        QVERIFY(mlt_properties_get_data(innerProperties, "25", nullptr));
        uint8_t *image = nullptr;
        mlt_image_format format = mlt_image_rgba;
        int width = 16;
        int height = 16;
        QCOMPARE(mlt_frame_get_image(frame, &image, &format, &width, &height, 0), 0);
        QVERIFY(image);
        mlt_frame_close(frame);
    }

    void ConsumerPlaybackIdentity_data()
    {
        QTest::addColumn<int>("numerator");
        QTest::addColumn<int>("denominator");
        QTest::addColumn<int>("position");
        QTest::newRow("start") << 25 << 1 << 0;
        QTest::newRow("25fps-large") << 25 << 1 << 2000000006;
        QTest::newRow("23.976fps-large") << 24000 << 1001 << 2000000006;
        QTest::newRow("29.97fps-large") << 30000 << 1001 << 2000000006;
        QTest::newRow("59.94fps-large") << 60000 << 1001 << 2000000006;
    }

    void ConsumerPlaybackIdentity()
    {
        QFETCH(int, numerator);
        QFETCH(int, denominator);
        QFETCH(int, position);
        Profile profile;
        profile.set_frame_rate(numerator, denominator);
        profile.set_width(16);
        profile.set_height(16);
        Producer source(profile, "color");
        mlt_producer producer = source.get_producer();
        const int length = 2000000100;
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer), "length", length);
        mlt_producer_set_in_and_out(producer, 0, length - 1);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(consumer.connect(source), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        mlt_link link = mlt_chain_link(chain, 0);
        QVERIFY(link);
        mlt_properties map = MLT_LINK_PROPERTIES(link);
        QVERIFY(!mlt_properties_exists(map, "time_map"));

        mlt_properties_set_position(properties, "playback_seek_position", position);
        mlt_frame frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QCOMPARE(mlt_frame_get_position(frame), position);
        QCOMPARE(mlt_frame_original_position(frame), position);
        mlt_properties frameProperties = MLT_FRAME_PROPERTIES(frame);
        QVERIFY(mlt_properties_exists(frameProperties, "timeremap.source_time"));
        uint8_t *image = nullptr;
        mlt_image_format format = mlt_image_rgba;
        int width = 16;
        int height = 16;
        QCOMPARE(mlt_frame_get_image(frame, &image, &format, &width, &height, 0), 0);
        QVERIFY(image);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), position);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackIdentityTransitions()
    {
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()), "length", 1000);
        mlt_producer_set_in_and_out(source.get_producer(), 0, 999);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(consumer.connect(source), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        mlt_link link = mlt_chain_link(chain, 0);
        QVERIFY(link);
        mlt_properties map = MLT_LINK_PROPERTIES(link);

        mlt_properties_set_position(properties, "playback_seek_position", 100);
        mlt_frame frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);

        mlt_properties_set_double(properties, "playback_speed", 2.0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QVERIFY(mlt_properties_exists(map, "time_map"));
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);
        mlt_frame oldFrame = mlt_consumer_get_frame(c);
        QVERIFY(oldFrame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(oldFrame));
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 102);
        mlt_frame_close(oldFrame);

        mlt_properties_set_double(properties, "playback_speed", 1.0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QVERIFY(!mlt_properties_exists(map, "time_map"));
        QCOMPARE(mlt_frame_get_position(frame), 102);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_position(c), 102);
        QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"), 102);

        mlt_properties_set_double(properties, "playback_speed", 0.0);
        mlt_properties_set_position(properties, "playback_seek_position", 42);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QVERIFY(!mlt_properties_exists(map, "time_map"));
        QCOMPARE(mlt_frame_get_position(frame), 42);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);

        mlt_properties_set_double(properties, "playback_speed", 0.5);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QVERIFY(mlt_properties_exists(map, "time_map"));
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        mlt_frame_close(frame);
        mlt_properties_set_double(properties, "playback_speed", 1.0);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        QVERIFY(!mlt_properties_exists(map, "time_map"));
        QCOMPARE(mlt_frame_get_position(frame), 42);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackIdentityAudio_data()
    {
        QTest::addColumn<int>("sourceIn");
        QTest::newRow("untrimmed") << 0;
        QTest::newRow("trimmed") << 10;
    }

    void ConsumerPlaybackIdentityAudio()
    {
        QFETCH(int, sourceIn);
        Profile profile;
        profile.set_frame_rate(30000, 1001);
        Producer source(profile, "tone:");
        Producer reference(profile, "tone:");
        QVERIFY(source.is_valid());
        QVERIFY(reference.is_valid());
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()), "length", 500);
        mlt_producer_set_in_and_out(source.get_producer(), sourceIn, 499);
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(reference.get_producer()),
                                    "length",
                                    500);
        mlt_producer_set_in_and_out(reference.get_producer(), sourceIn, 499);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(consumer.connect(source), 0);

        for (int position = 0; position < 120; ++position) {
            mlt_frame frame = mlt_consumer_get_frame(c);
            mlt_frame referenceFrame = nullptr;
            QVERIFY(frame);
            QCOMPARE(mlt_service_get_frame(reference.get_service(), &referenceFrame, 0), 0);
            QVERIFY(referenceFrame);
            mlt_audio_format format = mlt_audio_float;
            mlt_audio_format referenceFormat = format;
            int frequency = 48000;
            int referenceFrequency = frequency;
            int channels = 2;
            int referenceChannels = channels;
            int samples = mlt_audio_calculate_frame_samples(profile.fps(), frequency, position);
            int referenceSamples = samples;
            void *audio = nullptr;
            void *referenceAudio = nullptr;
            QCOMPARE(mlt_frame_get_audio(frame, &audio, &format, &frequency, &channels, &samples),
                     0);
            QCOMPARE(mlt_frame_get_audio(referenceFrame,
                                         &referenceAudio,
                                         &referenceFormat,
                                         &referenceFrequency,
                                         &referenceChannels,
                                         &referenceSamples),
                     0);
            QVERIFY(audio);
            QVERIFY(referenceAudio);
            QCOMPARE(format, referenceFormat);
            QCOMPARE(frequency, referenceFrequency);
            QCOMPARE(channels, referenceChannels);
            QCOMPARE(samples, referenceSamples);
            const auto *actual = static_cast<const float *>(audio);
            const auto *expected = static_cast<const float *>(referenceAudio);
            for (int i = 0; i < samples * channels; ++i)
                QVERIFY(qAbs(actual[i] - expected[i]) < 1e-5);
            mlt_frame_close(frame);
            mlt_frame_close(referenceFrame);
        }
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackTrimmedFilter_data()
    {
        QTest::addColumn<double>("speed");
        QTest::newRow("identity") << 1.0;
        QTest::newRow("mapped") << 2.0;
    }

    void ConsumerPlaybackTrimmedFilter()
    {
        QFETCH(double, speed);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer source(profile, "color");
        Producer reference(profile, "color");
        for (Producer *producer : {&source, &reference}) {
            mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer->get_producer()),
                                        "length",
                                        100);
            mlt_producer_set_in_and_out(producer->get_producer(), 10, 89);
            mlt_filter filter = mlt_filter_new();
            QVERIFY(filter);
            filter->process = +[](mlt_filter filter, mlt_frame frame) {
                mlt_properties_set_position(MLT_FRAME_PROPERTIES(frame),
                                            "test_filter_position",
                                            mlt_filter_get_position(filter, frame));
                mlt_properties_set_position(MLT_FRAME_PROPERTIES(frame),
                                            "test_filter_length",
                                            mlt_filter_get_length2(filter, frame));
                return frame;
            };
            QCOMPARE(mlt_service_attach(producer->get_service(), filter), 0);
            mlt_filter_close(filter);
            filter = mlt_filter_new();
            QVERIFY(filter);
            filter->process = +[](mlt_filter, mlt_frame frame) {
                mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame), "test_ranged_filter", 1);
                return frame;
            };
            mlt_filter_set_in_and_out(filter, 12, 14);
            QCOMPARE(mlt_service_attach(producer->get_service(), filter), 0);
            mlt_filter_close(filter);
        }

        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", speed);
        QCOMPARE(consumer.connect(source), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(consumer.get_service()));
        mlt_link link = mlt_chain_link(chain, 0);
        for (int position : {0, 2, 12}) {
            mlt_properties_set_position(properties, "playback_seek_position", position);
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_properties frameProperties = mlt_frame_get_unique_properties(frame,
                                                                             MLT_LINK_SERVICE(link));
            QByteArray key = QByteArray::number(position);
            mlt_frame sourceFrame = speed == 1.0 ? frame
                                                 : static_cast<mlt_frame>(
                                                     mlt_properties_get_data(frameProperties,
                                                                             key.constData(),
                                                                             nullptr));
            QVERIFY(sourceFrame);
            mlt_producer_seek(reference.get_producer(), position);
            mlt_frame referenceFrame = nullptr;
            QCOMPARE(mlt_service_get_frame(reference.get_service(), &referenceFrame, 0), 0);
            QVERIFY(referenceFrame);
            for (const char *name : {"test_filter_length", "test_filter_position"}) {
                QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(sourceFrame), name),
                         mlt_properties_get_position(MLT_FRAME_PROPERTIES(referenceFrame), name));
            }
            QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(sourceFrame), "test_ranged_filter"),
                     mlt_properties_get_int(MLT_FRAME_PROPERTIES(referenceFrame),
                                            "test_ranged_filter"));
            mlt_frame_close(referenceFrame);
            mlt_frame_close(frame);
        }
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackFrameAccuracy_data()
    {
        QTest::addColumn<int>("sourceFps");
        QTest::addColumn<int>("chainFps");
        QTest::addColumn<double>("speed");
        QTest::addColumn<int>("sourceIn");
        QTest::newRow("normal") << 25 << 25 << 1.0 << 0;
        QTest::newRow("paused") << 25 << 25 << 0.0 << 0;
        QTest::newRow("upsample") << 30 << 60 << 1.0 << 0;
        QTest::newRow("downsample") << 60 << 30 << 1.0 << 0;
        QTest::newRow("half-speed") << 25 << 25 << 0.5 << 0;
        QTest::newRow("trimmed-normal") << 25 << 25 << 1.0 << 10;
        QTest::newRow("trimmed-upsampling") << 30 << 60 << 1.0 << 10;
        QTest::newRow("trimmed-downsampling") << 60 << 30 << 1.0 << 10;
        QTest::newRow("trimmed-half-speed") << 25 << 25 << 0.5 << 10;
    }

    void ConsumerPlaybackFrameAccuracy()
    {
        QFETCH(int, sourceFps);
        QFETCH(int, chainFps);
        QFETCH(double, speed);
        QFETCH(int, sourceIn);
        Profile sourceProfile;
        sourceProfile.set_frame_rate(sourceFps, 1);
        Profile profile;
        profile.set_frame_rate(chainFps, 1);
        Producer source(sourceProfile, "color");
        QVERIFY(source.is_valid());
        while (mlt_service_filter_count(source.get_service()))
            mlt_service_detach(source.get_service(), mlt_service_filter(source.get_service(), 0));
        mlt_producer producer = source.get_producer();
        producer->get_frame = +[](mlt_producer producer, mlt_frame_ptr frame, int) {
            *frame = mlt_frame_init(MLT_PRODUCER_SERVICE(producer));
            mlt_frame_set_position(*frame, mlt_producer_position(producer));
            auto image = static_cast<uint8_t *>(mlt_pool_alloc(4));
            image[0] = mlt_producer_frame(producer);
            image[1] = image[2] = 0;
            image[3] = 255;
            mlt_frame_set_image(*frame, image, 4, mlt_pool_release);
            mlt_properties properties = MLT_FRAME_PROPERTIES(*frame);
            mlt_properties_set_int(properties, "format", mlt_image_rgba);
            mlt_properties_set_int(properties, "width", 1);
            mlt_properties_set_int(properties, "height", 1);
            mlt_frame_push_get_image(
                *frame,
                +[](mlt_frame frame,
                    uint8_t **image,
                    mlt_image_format *format,
                    int *width,
                    int *height,
                    int) {
                    *image = static_cast<uint8_t *>(
                        mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame), "image", nullptr));
                    *format = mlt_image_rgba;
                    *width = *height = 1;
                    return 0;
                });
            mlt_producer_prepare_next(producer);
            return 0;
        };
        int sourceLength = int(100 * (speed == 0.0 ? 1.0 : speed) * sourceFps / chainFps);
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(producer),
                                    "length",
                                    sourceIn + sourceLength);
        mlt_producer_set_in_and_out(producer, sourceIn, sourceIn + sourceLength - 1);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", speed);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);

        for (int position = 0; position < 100; ++position) {
            if (speed == 0.0)
                mlt_properties_set_position(properties, "playback_seek_position", position);
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            uint8_t *image = nullptr;
            mlt_image_format format = mlt_image_rgba;
            int width = 1;
            int height = 1;
            int result = mlt_frame_get_image(frame, &image, &format, &width, &height, 0);
            int actual = image ? image[0] : -1;
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            mlt_frame_close(frame);
            QCOMPARE(result, 0);
            int expected = sourceIn
                           + int(position * (speed == 0.0 ? 1.0 : speed) * sourceFps / chainFps);
            QCOMPARE(actual, expected);
        }
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackFullSource()
    {
        Profile profile;
        Producer source(profile, "color");
        mlt_properties sourceProperties = MLT_PRODUCER_PROPERTIES(source.get_producer());
        mlt_properties_set_position(sourceProperties, "length", 100);
        mlt_producer_set_in_and_out(source.get_producer(), 10, 89);
        mlt_properties_set_int(sourceProperties, "ignore_points", 1);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", 2);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_producer_get_length(source.get_producer()), 100);
        QCOMPARE(mlt_producer_get_in(source.get_producer()), 10);
        QCOMPARE(mlt_producer_get_out(source.get_producer()), 89);

        mlt_properties_set_position(sourceProperties, "length", 200);
        mlt_properties_set_double(properties, "playback_speed", 0.5);
        mlt_properties_set(properties, "playback_pitch", "wsola");
        mlt_properties_set_position(properties, "playback_seek_position", 120);
        mlt_properties_set_position(properties, "playback_seek_position", 150);
        mlt_properties_set_position(properties, "playback_seek_position", 150);
        mlt_frame frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "playback_position"), 150);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(MLT_CONSUMER_SERVICE(c)));
        QCOMPARE(mlt_producer_get_playtime(MLT_CHAIN_PRODUCER(chain)), 400);
        QCOMPARE(mlt_producer_get_out(MLT_CHAIN_PRODUCER(chain)) - mlt_frame_get_position(frame) + 1,
                 100);
        mlt_link link = mlt_chain_link(chain, 0);
        QCOMPARE(QString(mlt_properties_get(MLT_LINK_PROPERTIES(link), "pitch_method")),
                 QString("wsola"));
        mlt_properties frameProperties = mlt_frame_get_unique_properties(frame,
                                                                         MLT_LINK_SERVICE(link));
        mlt_frame sourceFrame = static_cast<mlt_frame>(
            mlt_properties_get_data(frameProperties, "150", nullptr));
        QVERIFY(sourceFrame);
        QCOMPARE(mlt_frame_get_position(sourceFrame), 150);
        mlt_frame_close(frame);

        mlt_properties_set_position(sourceProperties, "length", 50);
        frame = mlt_consumer_get_frame(c);
        QVERIFY(frame);
        mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
        QCOMPARE(mlt_properties_get_position(MLT_FRAME_PROPERTIES(frame), "playback_position"), 49);
        mlt_frame_close(frame);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackCut_data()
    {
        QTest::addColumn<double>("speed");
        QTest::newRow("identity") << 1.0;
        QTest::newRow("mapped") << 2.0;
    }

    void ConsumerPlaybackCut()
    {
        QFETCH(double, speed);
        Profile profile;
        profile.set_frame_rate(25, 1);
        Producer parent(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(parent.get_producer()), "length", 200);
        mlt_producer_set_in_and_out(parent.get_producer(), 0, 199);
        mlt_producer cut = mlt_producer_cut(parent.get_producer(), 10, 109);
        QVERIFY(cut);
        Consumer consumer(profile, "null");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", speed);
        QCOMPARE(mlt_consumer_connect(c, MLT_PRODUCER_SERVICE(cut)), 0);
        mlt_chain chain = MLT_CHAIN(mlt_service_producer(MLT_CONSUMER_SERVICE(c)));
        mlt_link link = mlt_chain_link(chain, 0);
        for (int position : {0, 10, 50, 0, 99, -10, 150}) {
            mlt_properties_set_position(properties, "playback_seek_position", position);
            mlt_frame frame = mlt_consumer_get_frame(c);
            QVERIFY(frame);
            mlt_properties frameProperties = mlt_frame_get_unique_properties(frame,
                                                                             MLT_LINK_SERVICE(link));
            int expectedPosition = qBound(0, position, 99);
            if (speed == 2.0)
                expectedPosition = qMin((expectedPosition + 1) / 2 * 2, 98);
            QByteArray key = QByteArray::number(expectedPosition);
            mlt_frame sourceFrame = speed == 1.0 ? frame
                                                 : static_cast<mlt_frame>(
                                                     mlt_properties_get_data(frameProperties,
                                                                             key.constData(),
                                                                             nullptr));
            QVERIFY(sourceFrame);
            QCOMPARE(mlt_frame_original_position(sourceFrame), expectedPosition + 10);
            mlt_events_fire(properties, "consumer-frame-show", mlt_event_data_from_frame(frame));
            QCOMPARE(mlt_properties_get_position(properties, "playback_current_position"),
                     expectedPosition);
            mlt_frame_close(frame);
        }
        QCOMPARE(mlt_producer_get_in(cut), 10);
        QCOMPARE(mlt_producer_get_out(cut), 109);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        mlt_producer_close(cut);
    }

    void ConsumerPlaybackSeekWithSdl()
    {
        if (qgetenv("SDL_AUDIODRIVER") != "dummy")
            QSKIP("SDL playback test requires the dummy audio driver");
        Profile profile;
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()), "length", 10000);
        mlt_producer_set_in_and_out(source.get_producer(), 0, 9999);
        Consumer consumer(profile, "sdl2_audio");
        if (!consumer.is_valid())
            QSKIP("SDL2 audio consumer is unavailable");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "terminate_on_pause", 0);
        mlt_properties_set_int(properties, "playback_control", 1);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_consumer_start(c), 0);
        mlt_properties_set_position(properties, "playback_seek_position", 900);
        QTRY_VERIFY_WITH_TIMEOUT(mlt_properties_get_position(properties, "playback_current_position")
                                     >= 900,
                                 5000);
        QVERIFY(mlt_properties_get_position(properties, "playback_current_position") < 1000);
        mlt_properties_set_double(properties, "playback_speed", 0);
        mlt_properties_set_position(properties, "playback_seek_position", 1234);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  1234,
                                  5000);
        mlt_properties_set_position(properties, "playback_seek_position", 1235);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  1235,
                                  5000);
        std::atomic_bool seekRequested{false};
        auto onPosition = [](mlt_properties owner, void *data, mlt_event_data event) {
            const char *name = mlt_event_data_to_string(event);
            auto requested = static_cast<std::atomic_bool *>(data);
            if (name && !strcmp(name, "playback_current_position")
                && mlt_properties_get_position(owner, name) == 1236 && !requested->exchange(true))
                mlt_properties_set_position(owner, "playback_seek_position", 2000);
        };
        mlt_events_listen(properties,
                          &seekRequested,
                          "property-changed",
                          (mlt_listener) + onPosition);
        mlt_properties_set_position(properties, "playback_seek_position", 1236);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  2000,
                                  5000);
        mlt_events_disconnect(properties, &seekRequested);
        QCOMPARE(mlt_consumer_stop(c), 0);
        mlt_properties_set_position(properties, "playback_seek_position", 2100);
        QCOMPARE(mlt_consumer_start(c), 0);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  2100,
                                  5000);
        mlt_properties_set_position(properties, "playback_seek_position", 2200);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  2200,
                                  5000);
        QCOMPARE(mlt_consumer_stop(c), 0);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

    void ConsumerPlaybackStopDuringUpdates()
    {
        for (int realTime : {0, -1, -2}) {
            Profile profile;
            Producer source(profile, "color");
            QVERIFY(source.is_valid());
            mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()),
                                        "length",
                                        10000);
            mlt_producer_set_in_and_out(source.get_producer(), 0, 9999);
            Consumer consumer(profile, "null");
            QVERIFY(consumer.is_valid());
            mlt_consumer c = consumer.get_consumer();
            mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
            mlt_properties_set_int(properties, "real_time", realTime);
            mlt_properties_set_int(properties, "terminate_on_pause", 0);
            mlt_properties_set_int(properties, "playback_control", 1);
            mlt_properties_set_double(properties, "playback_speed", 0);
            QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);

            for (int i = 0; i < 10; ++i) {
                const int position = 1000 + i * 100;
                mlt_properties_set_position(properties, "playback_seek_position", position);
                QCOMPARE(mlt_consumer_start(c), 0);
                QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                                      "playback_current_position"),
                                          position,
                                          5000);
                mlt_properties_set_position(properties, "playback_seek_position", position + 1);
                QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                                      "playback_current_position"),
                                          position + 1,
                                          5000);
                std::atomic_bool updating{true};
                std::thread updates([&]() {
                    int next = position + 2;
                    while (updating.load()) {
                        mlt_properties_set_position(properties, "playback_seek_position", next);
                        next = next == position + 20 ? position + 2 : next + 1;
                    }
                });
                QTest::qWait(10);
                const int result = mlt_consumer_stop(c);
                updating.store(false);
                updates.join();
                QCOMPARE(result, 0);
            }
            QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
        }
    }

    void ConsumerPlaybackPausedPrefillWithSdl()
    {
        if (qgetenv("SDL_AUDIODRIVER") != "dummy")
            QSKIP("SDL playback test requires the dummy audio driver");
        Profile profile;
        Producer source(profile, "color");
        mlt_properties_set_position(MLT_PRODUCER_PROPERTIES(source.get_producer()), "length", 10000);
        mlt_producer_set_in_and_out(source.get_producer(), 0, 9999);
        Consumer consumer(profile, "sdl2_audio");
        if (!consumer.is_valid())
            QSKIP("SDL2 audio consumer is unavailable");
        mlt_consumer c = consumer.get_consumer();
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(c);
        mlt_properties_set_int(properties, "real_time", -1);
        mlt_properties_set_int(properties, "buffer", 20);
        mlt_properties_set_int(properties, "prefill", 4);
        mlt_properties_set_int(properties, "paused_prefill", 6);
        mlt_properties_set_int(properties, "paused_prefill_delay", 20);
        mlt_properties_set_int(properties, "terminate_on_pause", 0);
        mlt_properties_set_int(properties, "playback_control", 1);
        mlt_properties_set_double(properties, "playback_speed", 0);
        QCOMPARE(mlt_consumer_connect(c, source.get_service()), 0);
        QCOMPARE(mlt_consumer_start(c), 0);
        mlt_properties_set_position(properties, "playback_seek_position", 100);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  100,
                                  5000);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_int(properties, "_paused_prefill_ready"),
                                  1,
                                  5000);
        mlt_properties_set_double(properties, "playback_speed", 2);
        QTRY_VERIFY_WITH_TIMEOUT(mlt_properties_get_position(properties, "playback_current_position")
                                     >= 110,
                                 5000);
        mlt_properties_set_double(properties, "playback_speed", 0);
        mlt_properties_set_position(properties, "playback_seek_position", 200);
        QTRY_COMPARE_WITH_TIMEOUT(mlt_properties_get_position(properties,
                                                              "playback_current_position"),
                                  200,
                                  5000);
        QCOMPARE(mlt_consumer_stop(c), 0);
        QCOMPARE(mlt_consumer_connect(c, nullptr), 0);
    }

private:
    Repository *repo;
};

QTEST_APPLESS_MAIN(TestService)

#include "test_service.moc"
