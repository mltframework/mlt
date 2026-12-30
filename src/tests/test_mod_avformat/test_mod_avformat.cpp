/*
 * Copyright (C) 2026 Julius Künzel <julius.kuenzel@kde.org>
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
 * License along with consumer library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <QtTest>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <QDir>
#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <framework/mlt.h>
#include <mlt++/Mlt.h>
using namespace Mlt;

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

// True if FFmpeg has the muxer but no encoder for any of its default codecs,
// so the avformat consumer is left with no stream to write.
static bool muxerHasNoDefaultEncoder(const char *name)
{
    const AVOutputFormat *format = av_guess_format(name, NULL, NULL);
    if (!format || strcmp(format->name, name))
        return false;
    const AVCodecID codecs[] = {format->video_codec, format->audio_codec};
    bool missing = false;
    for (AVCodecID codec : codecs) {
        if (codec == AV_CODEC_ID_NONE)
            continue;
        if (avcodec_find_encoder(codec))
            return false;
        missing = true;
    }
    return missing;
}

namespace {
std::atomic<void *> loggedProducer;
std::atomic<void *> loggedReference;
std::atomic<int> referenceHardwareFrames;
std::atomic<int> vulkanFrames;

void logCallback(void *service, int level, const char *format, va_list args)
{
    if (service == loggedReference.load() && !strcmp(format, "Decoded hardware frame: %s\n"))
        ++referenceHardwareFrames;
    if (service == loggedProducer.load()) {
        va_list copy;
        va_copy(copy, args);
        if (!strcmp(format, "Decoded hardware frame: %s\n")
            && !strcmp(va_arg(copy, const char *), "vulkan"))
            ++vulkanFrames;
        va_end(copy);
    }
    if (level <= mlt_log_get_level())
        vfprintf(stderr, format, args);
}
} // namespace

static void countEvent(mlt_properties, void *data, mlt_event_data)
{
    auto calls = static_cast<std::atomic<int> *>(data);
    ++*calls;
}

// Ask the avformat consumer whether FFmpeg has an encoder; kind is "acodec" or "vcodec".
// Returns 1 if it does, 0 if it does not, and -1 if the encoders could not be listed.
static int hasEncoder(const char *kind, const char *name)
{
    Profile profile;
    Consumer consumer(profile, "avformat", "unused");
    if (!consumer.is_valid())
        return -1;
    consumer.set("real_time", 0);
    consumer.set(kind, "list");
    consumer.start();
    consumer.stop();
    mlt_properties codecs = static_cast<mlt_properties>(
        mlt_properties_get_data(MLT_CONSUMER_PROPERTIES(consumer.get_consumer()), kind, NULL));
    if (!codecs)
        return -1;
    for (int i = 0; i < mlt_properties_count(codecs); ++i)
        if (!strcmp(mlt_properties_get_value(codecs, i), name))
            return 1;
    return 0;
}

static void onRunningChanged(mlt_properties owner, void *data, mlt_event_data eventData)
{
    if (qstrcmp(mlt_event_data_to_string(eventData), "running") == 0
        && mlt_properties_get_int(owner, "running"))
        countEvent(owner, data, eventData);
}

class TestModAvformat : public QObject
{
    Q_OBJECT

public:
    TestModAvformat()
    {
        Factory::init();
        mlt_log_set_callback(logCallback);
    }

    ~TestModAvformat() { mlt_log_set_callback(nullptr); }

private:
    // A deadlocked export cannot be safely stopped as a thread. Run it in a child
    // process so the parent can terminate it on timeout without hanging the suite.
    // The environment variable identifies the child and provides its temporary
    // directory, preventing it from recursively starting another subprocess.
    void runExportInSubprocess()
    {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        QProcess child;
        QProcessEnvironment environment = QProcessEnvironment::systemEnvironment();
        environment.insert("MLT_TEST_EXPORT_COMPLETION_CHILD", directory.path());
        child.setProcessEnvironment(environment);
        child.start(QCoreApplication::applicationFilePath(),
                    {QString::fromLatin1(QTest::currentTestFunction()),
                     QStringLiteral("-o"),
                     directory.filePath("result.txt") + QStringLiteral(",txt")});
        QVERIFY2(child.waitForStarted(), qPrintable(child.errorString()));
        bool finished = child.waitForFinished(15000);
        if (!finished) {
            child.kill();
            child.waitForFinished();
        }
        QByteArray output = child.readAllStandardOutput() + child.readAllStandardError();
        QFile result(directory.filePath("result.txt"));
        if (result.open(QIODevice::ReadOnly))
            output += result.readAll();
        if (!finished || child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0)
            fprintf(stderr, "Export test did not complete successfully:\n%s", output.constData());
        QVERIFY2(finished, "Export test did not finish within 15 seconds");
        QVERIFY2(child.exitStatus() == QProcess::NormalExit && child.exitCode() == 0,
                 output.constData());
    }

private Q_SLOTS:
    void BasicAvformatProducer()
    {
        Profile profile;
        Producer producer(profile, "avformat:blue.mpg");
    }

    void BasicAvformatNovalidateProducer()
    {
        Profile profile;
        Producer producer(profile, "avformat-novalidate:blue.mpg");
    }

    void VideoFilterOutput_data()
    {
        QTest::addColumn<QString>("codec");
        QTest::addColumn<int>("imageFormat");
        QTest::addColumn<bool>("vulkan");
        QTest::addColumn<bool>("invalidGraph");
        QTest::addColumn<int>("angle");
        for (bool vulkan : {false, true}) {
            const QByteArray backend = vulkan ? "vulkan" : "software";
            for (int angle : {90, 180, 270}) {
                const QByteArray name = backend + "-" + QByteArray::number(angle);
                QTest::newRow(("8bit-" + name).constData())
                    << QString("libx264") << int(mlt_image_yuv420p) << vulkan << false << angle;
                QTest::newRow(("10bit-" + name).constData())
                    << QString("libx265") << int(mlt_image_yuv420p10) << vulkan << false << angle;
            }
            QTest::newRow(("invalid-graph-" + backend).constData())
                << QString("libx264") << int(mlt_image_yuv420p) << vulkan << true << 180;
        }
    }

    void VideoFilterOutput()
    {
        QFETCH(QString, codec);
        QFETCH(int, imageFormat);
        QFETCH(bool, vulkan);
        QFETCH(bool, invalidGraph);
        QFETCH(int, angle);
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg is required to generate the rotation test clip");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("rotation.mp4");
        QProcess encoder;
        encoder
            .start(ffmpeg,
                   {"-v",
                    "error",
                    "-f",
                    "lavfi",
                    "-i",
                    "nullsrc=size=128x128:rate=25,"
                    "geq=lum='if(lt(X,64),if(lt(Y,64),32,96),if(lt(Y,64),160,224))':cb=128:cr=128",
                    "-frames:v",
                    "3",
                    "-c:v",
                    codec,
                    "-pix_fmt",
                    imageFormat == mlt_image_yuv420p10 ? "yuv420p10le" : "yuv420p",
                    "-threads",
                    "1",
                    path});
        QVERIFY(encoder.waitForFinished(30000));
        const QByteArray encoderError = encoder.readAllStandardError();
        if (encoderError.contains("Unknown encoder"))
            QSKIP(encoderError.constData());
        QCOMPARE(encoder.exitStatus(), QProcess::NormalExit);
        QVERIFY2(encoder.exitCode() == 0, encoderError.constData());

        const char *environmentKeys[] = {"MLT_AVFORMAT_HWACCEL",
                                         "MLT_AVFORMAT_HWACCEL_DEVICE",
                                         "MLT_AVFORMAT_HWACCEL_PPS"};
        QList<QByteArray> environmentValues;
        for (const char *key : environmentKeys)
            environmentValues.append(qgetenv(key));
        const auto restoreEnvironment = qScopeGuard([&] {
            for (int i = 0; i < 3; i++) {
                if (environmentValues[i].isNull())
                    qunsetenv(environmentKeys[i]);
                else
                    qputenv(environmentKeys[i], environmentValues[i]);
            }
        });
        for (const char *key : environmentKeys)
            QVERIFY(qunsetenv(key));

        Profile profile;
        const QByteArray resource
            = ("mov:" + path + (vulkan ? "?hwaccel=vulkan" : "?hwaccel=none")).toUtf8();
        Producer producer(profile, "avformat", resource.constData());
        QVERIFY(producer.is_valid());
        producer.set("rotate", angle);
        producer.set("noimagecache", 1);
        Producer reference(profile,
                           "avformat",
                           ("mov:" + path + "?hwaccel=none").toUtf8().constData());
        QVERIFY(reference.is_valid());
        reference.set("rotate", angle);
        reference.set("noimagecache", 1);
        vulkanFrames = 0;
        referenceHardwareFrames = 0;
        loggedProducer = MLT_PRODUCER_SERVICE(producer.get_producer());
        loggedReference = MLT_PRODUCER_SERVICE(reference.get_producer());
        const auto resetLog = qScopeGuard([] {
            loggedProducer = nullptr;
            loggedReference = nullptr;
        });
        if (invalidGraph)
            producer.set("filtergraph", "mlt_nonexistent_filter");
        for (int position = 0; position < 3; position++) {
            producer.seek(position);
            QScopedPointer<Frame> frame(producer.get_frame());
            QVERIFY(frame);
            mlt_image_format format = mlt_image_none;
            int width = 128, height = 128;
            uint8_t *image = nullptr;
            // Test the producer's error, before mlt_frame_get_image substitutes a test image.
            mlt_get_image getImage = mlt_frame_pop_get_image(frame->get_frame());
            QVERIFY(getImage);
            const int error = getImage(frame->get_frame(), &image, &format, &width, &height, 0);
            if (invalidGraph) {
                QVERIFY(error != 0);
            } else {
                QCOMPARE(error, 0);
                QVERIFY(image);
                QCOMPARE(int(format), imageFormat);
                reference.seek(position);
                QScopedPointer<Frame> expected(reference.get_frame());
                mlt_image_format expectedFormat = mlt_image_none;
                int expectedWidth = 128, expectedHeight = 128;
                const uint8_t *expectedImage = expected->get_image(expectedFormat,
                                                                   expectedWidth,
                                                                   expectedHeight);
                QCOMPARE(referenceHardwareFrames.load(), 0);
                QVERIFY(expectedImage);
                QCOMPARE(format, expectedFormat);
                QCOMPARE(width, expectedWidth);
                QCOMPARE(height, expectedHeight);
                qint64 difference = 0;
                for (int y : {32, 96}) {
                    for (int x : {32, 96}) {
                        const int i = y * width + x;
                        if (format == mlt_image_yuv420p10) {
                            difference += qAbs(
                                int(reinterpret_cast<const uint16_t *>(image)[i])
                                - int(reinterpret_cast<const uint16_t *>(expectedImage)[i]));
                        } else {
                            difference += qAbs(int(image[i]) - int(expectedImage[i]));
                        }
                    }
                }
                QVERIFY2(difference <= (format == mlt_image_yuv420p10 ? 32 : 8),
                         "Rotated quadrant luma differs from software reference");
            }
        }
        if (vulkan && !invalidGraph) {
            if (!vulkanFrames)
                QSKIP("Vulkan hardware decoding is unavailable");
            QCOMPARE(vulkanFrames.load(), 3);
        }
    }

    // Exercise serialized start/stop cycles with each framework rendering mode.
    void RepeatedStartStop_data()
    {
        QTest::addColumn<int>("realTime");
        QTest::newRow("synchronous") << 0;
        QTest::newRow("read-ahead") << -1;
        QTest::newRow("parallel-render") << -2;
    }

    // Each stop must join the worker and leave the consumer ready for another start.
    void RepeatedStartStop()
    {
        QFETCH(int, realTime);
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        Producer producer(profile, "color", "black");
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(producer.is_valid());
        QVERIFY(consumer.is_valid());
        producer.set("eof", "loop");
        consumer.set("f", "null");
        consumer.set("vcodec", "rawvideo");
        consumer.set("an", 1);
        consumer.set("real_time", realTime);
        consumer.connect(producer);

        for (int i = 0; i < 3; ++i) {
            QCOMPARE(consumer.start(), 0);
            QCOMPARE(consumer.stop(), 0);
            QVERIFY(consumer.is_stopped());
        }
    }

    // Startup failure must deliver a fatal event before start returns an error,
    // and the same consumer must be reusable after stop and configuration correction.
    void StartupFailureAndRecovery()
    {
        Profile profile;
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(consumer.is_valid());
        consumer.set("f", "null");
        consumer.set("an", 1);
        consumer.set("vn", 1);
        consumer.set("real_time", -1);
        std::atomic<int> calls{0};
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        mlt_event event = mlt_events_listen(properties, &calls, "consumer-fatal-error", countEvent);
        QVERIFY(event != nullptr);
        QVERIFY(consumer.start() != 0);
        QCOMPARE(calls.load(), 1);
        QVERIFY(consumer.is_valid());
        QVERIFY(consumer.is_stopped());
        mlt_events_disconnect(properties, &calls);
        QCOMPARE(consumer.stop(), 0);

        consumer.set("vn", 0);
        consumer.set("vcodec", "rawvideo");
        Producer producer(profile, "color", "black");
        QVERIFY(producer.is_valid());
        consumer.connect(producer);
        QCOMPARE(consumer.start(), 0);
        QCOMPARE(consumer.stop(), 0);
    }

    // A video encoder that fails to open must make startup fail with a fatal event,
    // not crash on the first frame or fall back to audio only.
    // H.261 only supports 176x144 and 352x288, so it fails to open at 32x16.
    // Runs in a subprocess so that a crash or hang fails the test, not the suite.
    void VideoEncoderOpenFailure()
    {
        if (!qEnvironmentVariableIsSet("MLT_TEST_EXPORT_COMPLETION_CHILD")) {
            const int video = hasEncoder("vcodec", "h261");
            const int audio = hasEncoder("acodec", "pcm_s16le");
            QVERIFY2(video >= 0 && audio >= 0, "Could not list the FFmpeg encoders");
            if (!video || !audio)
                QSKIP("h261 or pcm_s16le encoder is unavailable");
            runExportInSubprocess();
            return;
        }

        // Declared before the consumer so that it outlives any late fatal event.
        std::atomic<int> calls{0};
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        Producer producer(profile, "color", "black");
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(producer.is_valid());
        QVERIFY(consumer.is_valid());
        consumer.set("f", "null");
        consumer.set("vcodec", "h261");
        consumer.set("acodec", "pcm_s16le");
        consumer.set("real_time", -1);
        consumer.connect(producer);
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        mlt_event event = mlt_events_listen(properties, &calls, "consumer-fatal-error", countEvent);
        QVERIFY(event != nullptr);
        QVERIFY(consumer.start() != 0);
        QCOMPARE(calls.load(), 1);
        QVERIFY(consumer.is_stopped());
        mlt_events_disconnect(properties, &calls);
        QCOMPARE(consumer.stop(), 0);
    }

    // A format whose default codec has no encoder must fail startup, not crash.
    // FFmpeg has VC-1 (video) and ATRAC3 (audio) decoders but no encoders.
    // Runs in a subprocess so that a crash fails the test, not the suite.
    void MissingDefaultEncoder()
    {
        QList<const char *> formats;
        for (const char *format : {"vc1", "oma"})
            if (muxerHasNoDefaultEncoder(format))
                formats.append(format);
        if (!qEnvironmentVariableIsSet("MLT_TEST_EXPORT_COMPLETION_CHILD")) {
            if (formats.isEmpty())
                QSKIP("No muxer without an encoder for its default codecs is available");
            runExportInSubprocess();
            return;
        }

        for (const char *format : formats) {
            // Declared before the consumer so that it outlives any late fatal event.
            std::atomic<int> calls{0};
            Profile profile;
            profile.set_width(32);
            profile.set_height(16);
            Producer producer(profile, "color", "black");
            Consumer consumer(profile, "avformat", "unused");
            QVERIFY(producer.is_valid());
            QVERIFY(consumer.is_valid());
            consumer.set("f", format);
            // Write through a callback, so no file is opened and only the codec check can fail.
            consumer.set("redirect", 1);
            consumer.set("real_time", -1);
            consumer.connect(producer);
            mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
            mlt_event event
                = mlt_events_listen(properties, &calls, "consumer-fatal-error", countEvent);
            QVERIFY(event != nullptr);
            QVERIFY2(consumer.start() != 0, format);
            QCOMPARE(calls.load(), 1);
            QVERIFY(consumer.is_stopped());
            mlt_events_disconnect(properties, &calls);
            QCOMPARE(consumer.stop(), 0);
        }
    }

    // Failed startup must return without deadlocking and retain both notifications.
    void ExportMissingDirectoryWithFatalAndCompletionWait()
    {
        if (!qEnvironmentVariableIsSet("MLT_TEST_EXPORT_COMPLETION_CHILD")) {
            runExportInSubprocess();
            return;
        }

        QDir directory(qEnvironmentVariable("MLT_TEST_EXPORT_COMPLETION_CHILD"));
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        Producer producer(profile, "color", "black");
        Consumer consumer(profile,
                          "avformat",
                          directory.filePath("missing/export.nut").toUtf8().constData());
        QVERIFY(producer.is_valid());
        QVERIFY(consumer.is_valid());
        producer.set_in_and_out(0, 4);
        consumer.set("f", "nut");
        consumer.set("vcodec", "rawvideo");
        consumer.set("an", 1);
        consumer.set("real_time", 0);
        consumer.connect(producer);

        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        mlt_event fatal = mlt_events_setup_wait_for(properties, "consumer-fatal-error");
        mlt_event stopped = mlt_events_setup_wait_for(properties, "consumer-stopped");
        QVERIFY(fatal != nullptr);
        QVERIFY(stopped != nullptr);
        QVERIFY(consumer.start() != 0);
        mlt_events_wait_for(properties, fatal);
        mlt_events_wait_for(properties, stopped);
        QCOMPARE(consumer.stop(), 0);
        mlt_events_close_wait_for(properties, fatal);
        mlt_events_close_wait_for(properties, stopped);
    }

    // A format-list request returns without creating a worker, but must still
    // restore the framework property listener before the consumer is reused.
    void FormatListRestoresPropertyListener()
    {
        Profile profile;
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(consumer.is_valid());
        consumer.set("real_time", 0);
        consumer.set("f", "list");
        QVERIFY(consumer.start() != 0);
        QCOMPARE(consumer.stop(), 0);
        consumer.set("width", 32);
        QCOMPARE(mlt_service_profile(MLT_CONSUMER_SERVICE(consumer.get_consumer()))->width, 32);
    }

    // An audio-only export that is told to stop by its first frame, before any audio
    // arrives, must stop cleanly. The audio fifo is only created by the first audio.
    // Runs in a subprocess so that a crash fails the test, not the suite.
    void AudioOnlyStopBeforeFirstAudio()
    {
        if (!qEnvironmentVariableIsSet("MLT_TEST_EXPORT_COMPLETION_CHILD")) {
            const int audio = hasEncoder("acodec", "pcm_s16le");
            QVERIFY2(audio >= 0, "Could not list the FFmpeg encoders");
            if (!audio)
                QSKIP("pcm_s16le encoder is unavailable");
            runExportInSubprocess();
            return;
        }

        // Declared before the consumer so that it outlives any late fatal event.
        std::atomic<int> calls{0};
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        Producer producer(profile, "color", "black");
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(producer.is_valid());
        QVERIFY(consumer.is_valid());
        // Paused, so that the first frame already ends the export.
        producer.set_speed(0);
        consumer.set("f", "null");
        consumer.set("vn", 1);
        consumer.set("acodec", "pcm_s16le");
        consumer.set("terminate_on_pause", 1);
        consumer.set("real_time", -1);
        consumer.connect(producer);
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        // A fatal error would also stop the consumer, without reaching the fifo.
        mlt_event fatal = mlt_events_listen(properties, &calls, "consumer-fatal-error", countEvent);
        QVERIFY(fatal != nullptr);
        mlt_event stopped = mlt_events_setup_wait_for(properties, "consumer-stopped");
        QVERIFY(stopped != nullptr);
        QCOMPARE(consumer.start(), 0);
        mlt_events_wait_for(properties, stopped);
        mlt_events_close_wait_for(properties, stopped);
        QVERIFY(consumer.is_stopped());
        QCOMPARE(consumer.stop(), 0);
        mlt_events_disconnect(properties, &calls);
        QCOMPARE(calls.load(), 0);
    }

    // A listener must observe the worker setting "running" before start returns,
    // and the consumer must remain usable for a subsequent stop.
    void RunningPropertyIsReportedBeforeStartReturns()
    {
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        Producer producer(profile, "color", "black");
        Consumer consumer(profile, "avformat", "unused");
        QVERIFY(producer.is_valid());
        QVERIFY(consumer.is_valid());
        producer.set("eof", "loop");
        consumer.set("f", "null");
        consumer.set("vcodec", "rawvideo");
        consumer.set("an", 1);
        consumer.set("real_time", 0);
        consumer.connect(producer);

        std::atomic<int> calls{0};
        mlt_properties properties = MLT_CONSUMER_PROPERTIES(consumer.get_consumer());
        QVERIFY(mlt_events_listen(properties, &calls, "property-changed", onRunningChanged));
        QCOMPARE(consumer.start(), 0);
        QCOMPARE(calls.load(), 1);
        QVERIFY(consumer.is_valid());
        QCOMPARE(consumer.stop(), 0);
        mlt_events_disconnect(properties, &calls);
    }

    void LoaderAttachesImageConverters()
    {
        // The loader producer must attach at least one image converter (avcolor_space or
        // imageconvert) via loader.ini image_convert so that frames produced through it
        // have mlt_frame_has_convert_image() == true.
        Profile profile;
        // Use loader explicitly wrapping the color producer so no file system access is needed.
        mlt_producer raw = mlt_factory_producer(profile.get_profile(), "loader", "color:black");
        QVERIFY(raw != NULL);

        mlt_frame frame = NULL;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(raw), &frame, 0);
        QVERIFY(frame != NULL);

        QVERIFY(mlt_frame_has_convert_image(frame));

        mlt_frame_close(frame);
        mlt_producer_close(raw);
    }

    void LoaderNoGlSkipsMovitConverter()
    {
        // loader-nogl must not attach movit.convert but still attach a CPU converter.
        Profile profile;
        mlt_producer raw = mlt_factory_producer(profile.get_profile(), "loader-nogl", "color:black");
        QVERIFY(raw != NULL);

        mlt_frame frame = NULL;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(raw), &frame, 0);
        QVERIFY(frame != NULL);
        QVERIFY(mlt_frame_has_convert_image(frame));

        // Verify movit.convert is not among the attached filters.
        mlt_service svc = MLT_PRODUCER_SERVICE(raw);
        int count = mlt_service_filter_count(svc);
        for (int i = 0; i < count; i++) {
            mlt_filter f = mlt_service_filter(svc, i);
            const char *id = mlt_properties_get(MLT_FILTER_PROPERTIES(f), "mlt_service");
            QVERIFY(qstrcmp(id, "movit.convert") != 0);
        }

        mlt_frame_close(frame);
        mlt_producer_close(raw);
    }

    // Sample the center pixel after a decode. Limited-range red and blue survive
    // the round trip well enough to tell the two source frames apart.
    static int centerColor(Producer &producer, int position)
    {
        producer.seek(position);
        QScopedPointer<Frame> frame(producer.get_frame());
        if (!frame)
            return -1;
        mlt_image_format format = mlt_image_rgb;
        int width = 0;
        int height = 0;
        uint8_t *image = frame->get_image(format, width, height);
        if (!image || width < 1 || height < 1)
            return -1;
        const uint8_t *pixel = image + ((height / 2) * width + width / 2) * 3;
        if (pixel[0] > 150 && pixel[1] < 80 && pixel[2] < 80)
            return 0;
        if (pixel[2] > 150 && pixel[0] < 80 && pixel[1] < 80)
            return 1;
        return -1;
    }

    static void setSquare(Profile &profile)
    {
        profile.set_width(32);
        profile.set_height(16);
        profile.set_progressive(1);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(2, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);
    }

    static bool encodeTwoFrames(Profile &profile, const QByteArray &path)
    {
        Producer red(profile, "color", "red");
        Producer blue(profile, "color", "blue");
        if (!red.is_valid() || !blue.is_valid())
            return false;
        Playlist playlist(profile);
        playlist.append(red, 0, 0);
        playlist.append(blue, 0, 0);
        Consumer encoder(profile, "avformat", path.constData());
        if (!encoder.is_valid())
            return false;
        // MPEG-2 cannot store a rate below 1 fps. libx264 can, and it is what
        // the slow-clip repro uses.
        encoder.set("vcodec", "libx264");
        encoder.set("pix_fmt", "yuv420p");
        encoder.set("preset", "ultrafast");
        encoder.set("an", 1);
        encoder.set("progressive", 1);
        encoder.set("g", 1);
        encoder.set("real_time", 0);
        encoder.set("terminate_on_pause", 1);
        encoder.connect(playlist);
        encoder.run();
        const QFileInfo info(QString::fromUtf8(path));
        return info.exists() && info.size() > 0;
    }

    void SlowFrameHoldAndFastRounding()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());

        // Two source frames at 1/2 fps: red, then blue. Each source frame is
        // two seconds, so a 25 fps project holds red through frame 49.
        Profile slow;
        setSquare(slow);
        slow.set_frame_rate(1, 2);
        const QByteArray slowPath = dir.filePath("slow.mp4").toUtf8();
        if (!encodeTwoFrames(slow, slowPath))
            QSKIP("libx264 did not produce a file");

        Profile project;
        setSquare(project);
        project.set_frame_rate(25, 1);
        Producer slowClip(project, "avformat", slowPath.constData());
        QVERIFY(slowClip.is_valid());
        const double probedRate = slowClip.get_double("meta.media.0.stream.frame_rate");
        QVERIFY(probedRate > 0.0 && probedRate < 1.0);
        QVERIFY(slowClip.get_length() >= 100);
        QCOMPARE(centerColor(slowClip, 0), 0);
        // frame_rate_num is stored when the decoder opens, during the first image.
        const double slowRate = slowClip.get_double("meta.media.frame_rate_num")
                                / slowClip.get_double("meta.media.frame_rate_den");
        QVERIFY(slowRate > 0.0 && slowRate < 1.0);
        QCOMPARE(centerColor(slowClip, 49), 0);
        QCOMPARE(centerColor(slowClip, 50), 1);
        QCOMPARE(centerColor(slowClip, 99), 1);

        // 24 fps in a 30 fps project. Nearest-frame rounding shows the second
        // source frame at project frame 1. Holding for the full source frame
        // would still show the first.
        Profile film;
        setSquare(film);
        film.set_frame_rate(24, 1);
        const QByteArray filmPath = dir.filePath("film.mp4").toUtf8();
        if (!encodeTwoFrames(film, filmPath))
            QSKIP("libx264 did not produce a file");
        Profile video;
        setSquare(video);
        video.set_frame_rate(30, 1);
        Producer filmClip(video, "avformat", filmPath.constData());
        QVERIFY(filmClip.is_valid());
        QVERIFY(filmClip.get_double("meta.media.0.stream.frame_rate") >= 1.0);
        QVERIFY(filmClip.get_length() >= 2);
        QCOMPARE(centerColor(filmClip, 0), 0);
        const double filmRate = filmClip.get_double("meta.media.frame_rate_num")
                                / filmClip.get_double("meta.media.frame_rate_den");
        QVERIFY(filmRate >= 1.0);
        QCOMPARE(centerColor(filmClip, 1), 1);
    }

    void DeinterlacerSourceDiscontinuity()
    {
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        profile.set_frame_rate(25, 1);
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray path = dir.filePath("interlaced.mkv").toUtf8();
        {
            // Encode an interlaced clip: black, except a white flash at frame 25
            Producer blipflash(profile, "blipflash");
            if (!blipflash.is_valid())
                QSKIP("blipflash producer not available");
            blipflash.set_in_and_out(0, 29);
            Consumer encoder(profile, "avformat", path.constData());
            encoder.set("vcodec", "mpeg2video");
            encoder.set("an", 1);
            encoder.set("progressive", 0);
            encoder.set("top_field_first", 1);
            encoder.set("real_time", 0);
            encoder.set("terminate_on_pause", 1);
            encoder.connect(blipflash);
            encoder.run();
        }
        // Loader constructor: avdeinterlace is attached as a normalizer link
        Chain chain(profile, path.constData());
        QVERIFY(chain.is_valid());
        bool hasDeinterlacer = false;
        for (int i = 0; i < chain.link_count(); i++) {
            QScopedPointer<Link> link(chain.link(i));
            hasDeinterlacer |= qstrcmp(link->get("mlt_service"), "avdeinterlace") == 0;
        }
        QVERIFY(hasDeinterlacer);
        Playlist playlist(profile);
        // Two cuts of the same chain on black frame 24; stale look-ahead would return frame 25.
        playlist.append(chain, 24, 24);
        playlist.append(chain, 24, 24);
        // After a gap, continue the source at the flash frame 25: timeline jumps, source does not.
        playlist.blank(4);
        playlist.append(chain, 25, 26);
        for (int position : {0, 1, 7, 8}) {
            playlist.seek(position);
            QScopedPointer<Frame> frame(playlist.get_frame());
            frame->set("consumer.progressive", 1);
            frame->set("consumer.deinterlacer", "yadif");
            mlt_image_format format = mlt_image_yuv422;
            int width = 32;
            int height = 16;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image != nullptr);
            QCOMPARE(image[0] > 128, position == 7);
        }
    }

    void ChainPlaceboScaleSkipsResizer()
    {
        Profile profile;
        setSquare(profile);
        Filter publisher(profile, "placebo.render");
        if (!publisher.is_valid())
            QSKIP("placebo.render is unavailable");
        Filter probe(profile, "placebo.scale");
        if (!probe.is_valid())
            QSKIP("placebo GPU context was not published");

        Producer source(profile, "color", "red");
        QVERIFY(source.is_valid());
        Chain chain(profile);
        QVERIFY(chain.is_valid());
        chain.set_source(source);
        chain.attach_normalizers();

        bool hasPlaceboScale = false;
        bool hasResizer = false;
        for (int i = 0; i < chain.link_count(); i++) {
            QScopedPointer<Link> link(chain.link(i));
            const char *service = link->get("mlt_service");
            if (!qstrcmp(service, "placebo.scale"))
                hasPlaceboScale = true;
            if (!qstrcmp(service, "resize") || !qstrcmp(service, "movit.resize"))
                hasResizer = true;
        }
        QVERIFY(hasPlaceboScale);
        QVERIFY(!hasResizer);
    }

    void VulkanEncoderSmoke()
    {
        Profile profile;
        profile.set_width(256);
        profile.set_height(128);
        profile.set_frame_rate(25, 1);
        profile.set_progressive(1);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(2, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);

        Filter publisher(profile, "placebo.render");
        if (!publisher.is_valid())
            QSKIP("placebo.render is unavailable");
        auto *vkProps = static_cast<mlt_properties>(
            mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr));
        if (!vkProps || mlt_properties_get_int(vkProps, "queue_encode_count") <= 0)
            QSKIP("Shared placebo Vulkan device has no video encode queue");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray path = dir.filePath("vulkan_enc.mp4").toUtf8();

        Producer red(profile, "color", "red");
        QVERIFY(red.is_valid());
        red.set_in_and_out(0, 2);
        QCOMPARE(red.attach(publisher), 0);

        Consumer encoder(profile, "avformat", path.constData());
        QVERIFY(encoder.is_valid());
        encoder.set("vcodec", "h264_vulkan");
        encoder.set("pix_fmt", "nv12");
        encoder.set("mlt_image_format", "vulkan");
        encoder.set("an", 1);
        encoder.set("real_time", 0);
        encoder.set("terminate_on_pause", 1);
        encoder.connect(red);
        if (encoder.run() != 0)
            QSKIP("h264_vulkan encoder could not initialize on this device");

        const QFileInfo info(QString::fromUtf8(path));
        QVERIFY2(info.exists() && info.size() > 0, "Vulkan encoder produced an empty output file");
        Producer decoded(profile, "avformat", path.constData());
        QVERIFY(decoded.is_valid());
        QCOMPARE(centerColor(decoded, 0), 0);
    }

    void V360VulkanSingleInput()
    {
        Profile profile;
        profile.set_width(256);
        profile.set_height(128);
        profile.set_frame_rate(25, 1);
        profile.set_progressive(1);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(2, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);

        Filter v360(profile, "avfilter.v360_vulkan");
        if (!v360.is_valid())
            QSKIP("avfilter.v360_vulkan is unavailable");

        mlt_properties meta = mlt_repository_metadata(mlt_factory_repository(),
                                                      mlt_service_filter_type,
                                                      "avfilter.v360_vulkan");
        QVERIFY(meta != nullptr);
        mlt_properties tags = static_cast<mlt_properties>(
            mlt_properties_get_data(meta, "tags", nullptr));
        QVERIFY(tags != nullptr);
        QCOMPARE(QString::fromUtf8(mlt_properties_get(tags, "0")), QStringLiteral("Video"));
        mlt_properties imageFormats = static_cast<mlt_properties>(
            mlt_properties_get_data(meta, "image_formats", nullptr));
        QVERIFY(imageFormats != nullptr);
        QCOMPARE(QString::fromUtf8(mlt_properties_get(imageFormats, "0")), QStringLiteral("vulkan"));

        Link v360Link("avfilter.v360_vulkan");
        QVERIFY(v360Link.is_valid());
        mlt_properties linkMeta = mlt_repository_metadata(mlt_factory_repository(),
                                                          mlt_service_link_type,
                                                          "avfilter.v360_vulkan");
        QVERIFY(linkMeta != nullptr);
        mlt_properties linkTags = static_cast<mlt_properties>(
            mlt_properties_get_data(linkMeta, "tags", nullptr));
        QVERIFY(linkTags != nullptr);
        QCOMPARE(QString::fromUtf8(mlt_properties_get(linkTags, "0")), QStringLiteral("Video"));

        Filter publisher(profile, "placebo.render");
        if (!publisher.is_valid())
            QSKIP("placebo.render is unavailable");

        Producer red(profile, "color", "red");
        QVERIFY(red.is_valid());
        QCOMPARE(red.attach(publisher), 0);
        v360.set("av.input", "equirect");
        v360.set("av.output", "flat");
        v360.set("av.w", 128);
        v360.set("av.h", 64);
        QCOMPARE(red.attach(v360), 0);

        // Single-input usage succeeds and outputs the requested projection size.
        {
            QScopedPointer<Frame> frame(red.get_frame());
            QVERIFY(frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 256;
            int height = 128;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            QCOMPARE(width, 128);
            QCOMPARE(height, 64);
        }

        // Multi-input mode (gopromax) is rejected cleanly without crashing.
        v360.set("av.input", "gopromax");
        {
            QScopedPointer<Frame> frame(red.get_frame());
            QVERIFY(frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 256;
            int height = 128;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            QCOMPARE(width, 256);
            QCOMPARE(height, 128);
        }

        // Switching back to single-input mode recovers cleanly.
        v360.set("av.input", "equirect");
        {
            QScopedPointer<Frame> frame(red.get_frame());
            QVERIFY(frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 256;
            int height = 128;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            QCOMPARE(width, 128);
            QCOMPARE(height, 64);
        }

        // Also exercise the avfilter link path on a chain.
        Producer linkSrc(profile, "color", "blue");
        QVERIFY(linkSrc.is_valid());
        Filter linkPublisher(profile, "placebo.render");
        QVERIFY(linkPublisher.is_valid());
        QCOMPARE(linkSrc.attach(linkPublisher), 0);
        Chain chain(profile);
        QVERIFY(chain.is_valid());
        chain.set_source(linkSrc);
        v360Link.set("av.input", "equirect");
        v360Link.set("av.output", "flat");
        v360Link.set("av.w", 128);
        v360Link.set("av.h", 64);
        QCOMPARE(chain.attach(v360Link), 0);
        {
            QScopedPointer<Frame> frame(chain.get_frame());
            QVERIFY(frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 256;
            int height = 128;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            QCOMPARE(width, 128);
            QCOMPARE(height, 64);
        }
    }

    void SeekAccuracy_data()
    {
        QTest::addColumn<int>("gopSize");
        QTest::addColumn<int>("bFrames");
        QTest::addColumn<bool>("openGop");
        QTest::addColumn<QString>("extension");
        QTest::newRow("gop-bframes") << 15 << 2 << false << QStringLiteral("mp4");
        QTest::newRow("open-gop") << 15 << 2 << true << QStringLiteral("mp4");
        QTest::newRow("intra-only") << 1 << 0 << false << QStringLiteral("mp4");
        QTest::newRow("mpegts") << 15 << 2 << false << QStringLiteral("ts");
    }

    void SeekAccuracy()
    {
        QFETCH(int, gopSize);
        QFETCH(int, bFrames);
        QFETCH(bool, openGop);
        QFETCH(QString, extension);
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg is required to generate the seek accuracy test clip");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString clipPath = dir.filePath(QStringLiteral("seek_test.") + extension);

        // Generate a 60-frame test clip where every frame is visually distinct.
        QStringList args{"-y",
                         "-v",
                         "error",
                         "-f",
                         "lavfi",
                         "-i",
                         "testsrc2=size=160x90:rate=25:duration=2.4",
                         "-c:v",
                         "libx264",
                         "-pix_fmt",
                         "yuv420p",
                         "-g",
                         QString::number(gopSize),
                         "-bf",
                         QString::number(bFrames)};
        if (openGop)
            args << "-x264-params"
                 << "open-gop=1:scenecut=0";
        args << clipPath;
        QProcess enc;
        enc.start(ffmpeg, args);
        QVERIFY(enc.waitForFinished(15000));
        const QByteArray encError = enc.readAllStandardError();
        if (encError.contains("Unknown encoder"))
            QSKIP(encError.constData());
        QCOMPARE(enc.exitStatus(), QProcess::NormalExit);
        QVERIFY2(enc.exitCode() == 0, encError.constData());

        auto hashFrame = [](Producer &p, int pos) -> quint64 {
            p.seek(pos);
            QScopedPointer<Frame> frame(p.get_frame());
            if (!frame || !frame->is_valid())
                return 0;
            mlt_image_format fmt = mlt_image_yuv420p;
            int w = 160, h = 90;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img)
                return 0;
            const size_t sz = size_t(w) * size_t(h) * 3 / 2;
            quint64 hash = 14695981039346656037ULL;
            for (size_t i = 0; i < sz; ++i) {
                hash ^= img[i];
                hash *= 1099511628211ULL;
            }
            return hash;
        };

        Profile profile("atsc_720p_25");
        profile.set_width(160);
        profile.set_height(90);

        constexpr int kFrames = 55;
        QVector<quint64> truth(kFrames);
        {
            Producer seq(profile, "avformat", clipPath.toUtf8().constData());
            QVERIFY(seq.is_valid());
            seq.set_speed(1.0);
            for (int i = 0; i < kFrames; ++i) {
                truth[i] = hashFrame(seq, i);
                QVERIFY(truth[i] != 0);
            }
        }

        Producer scrub(profile, "avformat", clipPath.toUtf8().constData());
        QVERIFY(scrub.is_valid());
        scrub.set_speed(0.0);
        scrub.set("noimagecache", 1);

        // Reverse seek across every frame (tests I, P, and B frame targets).
        for (int i = kFrames - 1; i >= 0; --i) {
            QCOMPARE(hashFrame(scrub, i), truth[i]);
        }

        // Forward jumps both within and across GOP boundaries.
        const int jumps[] = {0, 4, 9, 13, 14, 15, 16, 17, 29, 30, 31, 44, 45, 50, 54};
        for (int pos : jumps) {
            QCOMPARE(hashFrame(scrub, pos), truth[pos]);
        }
    }

    void ScrubKeyframe()
    {
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg is required to generate the keyframe scrub test clip");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString clipPath = dir.filePath("scrub_keyframe.mp4");

        // 15-frame fixed GOP (keyframes at 0, 15, 30, 45) with B-frames.
        QProcess enc;
        enc.start(ffmpeg,
                  {"-y",
                   "-v",
                   "error",
                   "-f",
                   "lavfi",
                   "-i",
                   "testsrc2=size=160x90:rate=25:duration=2.4",
                   "-c:v",
                   "libx264",
                   "-pix_fmt",
                   "yuv420p",
                   "-g",
                   "15",
                   "-keyint_min",
                   "15",
                   "-x264-params",
                   "scenecut=0",
                   "-bf",
                   "2",
                   clipPath});
        QVERIFY(enc.waitForFinished(15000));
        const QByteArray encError = enc.readAllStandardError();
        if (encError.contains("Unknown encoder"))
            QSKIP(encError.constData());
        QCOMPARE(enc.exitStatus(), QProcess::NormalExit);
        QVERIFY2(enc.exitCode() == 0, encError.constData());

        auto hashFrame = [](Producer &p, int pos, bool scrubKeyframe) -> quint64 {
            p.seek(pos);
            QScopedPointer<Frame> frame(p.get_frame());
            if (!frame || !frame->is_valid())
                return 0;
            frame->set("consumer.scrub_keyframe", scrubKeyframe ? 1 : 0);
            mlt_image_format fmt = mlt_image_yuv420p;
            int w = 160, h = 90;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img)
                return 0;
            const size_t sz = size_t(w) * size_t(h) * 3 / 2;
            quint64 hash = 14695981039346656037ULL;
            for (size_t i = 0; i < sz; ++i) {
                hash ^= img[i];
                hash *= 1099511628211ULL;
            }
            return hash;
        };

        Profile profile("atsc_720p_25");
        profile.set_width(160);
        profile.set_height(90);

        constexpr int kFrames = 55;
        QVector<quint64> truth(kFrames);
        {
            Producer seq(profile, "avformat", clipPath.toUtf8().constData());
            QVERIFY(seq.is_valid());
            seq.set_speed(1.0);
            for (int i = 0; i < kFrames; ++i) {
                truth[i] = hashFrame(seq, i, false);
                QVERIFY(truth[i] != 0);
            }
        }

        // Keep image cache enabled to verify keyframe scrubbing never pollutes it.
        Producer scrub(profile, "avformat", clipPath.toUtf8().constData());
        QVERIFY(scrub.is_valid());
        scrub.set_speed(0.0);

        // Scrubbing into GOP [15..29] returns keyframe 15.
        QCOMPARE(hashFrame(scrub, 20, true), truth[15]);
        // Continuing within the same GOP reuses keyframe 15.
        QCOMPARE(hashFrame(scrub, 23, true), truth[15]);
        QCOMPARE(hashFrame(scrub, 26, true), truth[15]);
        // Crossing into GOP [30..44] switches to keyframe 30.
        QCOMPARE(hashFrame(scrub, 35, true), truth[30]);
        // Releasing scrub (scrub_keyframe=0) at 35 decodes exact frame 35.
        QCOMPARE(hashFrame(scrub, 35, false), truth[35]);
        // Seeking back to 20 with scrub_keyframe=0 decodes exact frame 20 (no stale cache).
        QCOMPARE(hashFrame(scrub, 20, false), truth[20]);
        // Scrubbing into GOP [30..44] and releasing backward on B-frames right after keyframe 30
        // must not return a later frame due to non-reference frame discarding during keyframe scrub.
        QCOMPARE(hashFrame(scrub, 40, true), truth[30]);
        QCOMPARE(hashFrame(scrub, 31, false), truth[31]);
        // Starting a new keyframe scrub after an exact decode seeks to the GOP keyframe
        // rather than reusing the non-keyframe frame, then reuses that keyframe within the GOP.
        QCOMPARE(hashFrame(scrub, 40, true), truth[30]);
        QCOMPARE(hashFrame(scrub, 42, true), truth[30]);
        QCOMPARE(hashFrame(scrub, 32, false), truth[32]);
        // Fresh keyframe scrub into GOP [45..54] followed by release on uncached B-frame 47.
        QCOMPARE(hashFrame(scrub, 50, true), truth[45]);
        QCOMPARE(hashFrame(scrub, 47, false), truth[47]);
        // Targets immediately before GOP boundaries (where MP4 DTS-based keyframe indexes can
        // land on the next GOP's keyframe) must still return the preceding keyframe.
        QCOMPARE(hashFrame(scrub, 44, true), truth[30]);
        QCOMPARE(hashFrame(scrub, 29, true), truth[15]);
        QCOMPARE(hashFrame(scrub, 28, true), truth[15]);
        QCOMPARE(hashFrame(scrub, 14, true), truth[0]);

        // Holding an exact frame near the end of a GOP (where its PTS >= the next keyframe's
        // DTS in the MP4 index) must not reuse across the GOP boundary when scrubbing forward.
        Producer boundaryScrub(profile, "avformat", clipPath.toUtf8().constData());
        QVERIFY(boundaryScrub.is_valid());
        boundaryScrub.set_speed(0.0);
        boundaryScrub.set("noimagecache", 1);

        QCOMPARE(hashFrame(boundaryScrub, 29, false), truth[29]);
        QCOMPARE(hashFrame(boundaryScrub, 35, true), truth[30]);

        QCOMPARE(hashFrame(boundaryScrub, 28, false), truth[28]);
        QCOMPARE(hashFrame(boundaryScrub, 30, true), truth[30]);

        QCOMPARE(hashFrame(boundaryScrub, 28, false), truth[28]);
        QCOMPARE(hashFrame(boundaryScrub, 35, true), truth[30]);

        QCOMPARE(hashFrame(boundaryScrub, 14, false), truth[14]);
        QCOMPARE(hashFrame(boundaryScrub, 20, true), truth[15]);

        QCOMPARE(hashFrame(boundaryScrub, 29, false), truth[29]);
        QCOMPARE(hashFrame(boundaryScrub, 29, true), truth[29]);

        QCOMPARE(hashFrame(boundaryScrub, 32, true), truth[30]);
        QCOMPARE(hashFrame(boundaryScrub, 40, true), truth[30]);
    }

    // Converting a BT.2020 clip's YUV matrix to a BT.709 profile in
    // producer_avformat must preserve its BT.2020 color_primaries because
    // sws_scale does not convert RGB primaries.
    void ProducerPreservesColorPrimariesAcrossMatrixConversion()
    {
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg executable not found");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString clipPath = dir.filePath("bt2020_hdr.mkv");

        QProcess enc;
        enc.start(ffmpeg,
                  {"-y",
                   "-v",
                   "error",
                   "-f",
                   "lavfi",
                   "-i",
                   "color=c=gray:s=64x64:r=25:d=0.2",
                   "-vf",
                   "setparams=colorspace=bt2020nc:color_primaries=bt2020:color_trc=smpte2084",
                   "-c:v",
                   "ffv1",
                   "-pix_fmt",
                   "yuv420p10le",
                   "-colorspace",
                   "bt2020nc",
                   "-color_primaries",
                   "bt2020",
                   "-color_trc",
                   "smpte2084",
                   clipPath});
        QVERIFY(enc.waitForFinished(15000));
        const QByteArray encError = enc.readAllStandardError();
        if (encError.contains("Unknown encoder"))
            QSKIP(encError.constData());
        QCOMPARE(enc.exitStatus(), QProcess::NormalExit);
        QVERIFY2(enc.exitCode() == 0, encError.constData());

        Profile bt709Profile("atsc_720p_25");
        bt709Profile.set_width(64);
        bt709Profile.set_height(64);
        bt709Profile.set_colorspace(709);

        Producer producer(bt709Profile, "avformat", clipPath.toUtf8().constData());
        QVERIFY(producer.is_valid());
        QScopedPointer<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());

        mlt_image_format fmt = mlt_image_yuv422;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        QVERIFY(img != nullptr);
        QCOMPARE(fmt, mlt_image_yuv422);
        QCOMPARE(mlt_image_colorspace_id(frame->get("colorspace")), mlt_colorspace_bt709);
        QCOMPARE(mlt_image_color_pri_id(frame->get("color_primaries")), mlt_color_pri_bt2020);
    }

    // Closing the last frame of a closed producer must not access the producer. This is
    // only certain to fail under a memory checker.
    void FrameOutlivesProducer()
    {
        const QString ffmpeg = QStandardPaths::findExecutable("ffmpeg");
        if (ffmpeg.isEmpty())
            QSKIP("ffmpeg is required to generate the test clip");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString clipPath = dir.filePath("clip.mkv");
        QProcess enc;
        enc.start(ffmpeg,
                  {"-y",
                   "-v",
                   "error",
                   "-f",
                   "lavfi",
                   "-i",
                   "testsrc2=size=64x64:rate=25:duration=1",
                   "-c:v",
                   "ffv1",
                   clipPath});
        QVERIFY(enc.waitForFinished(15000));
        const QByteArray encError = enc.readAllStandardError();
        if (encError.contains("Unknown encoder"))
            QSKIP(encError.constData());
        QVERIFY2(enc.exitCode() == 0, encError.constData());

        Profile profile("atsc_720p_25");
        QScopedPointer<Frame> oldFrame;
        for (int i = 0; i < 10; ++i) {
            QScopedPointer<Producer> producer(
                new Producer(profile, "avformat", clipPath.toUtf8().constData()));
            QVERIFY(producer->is_valid());
            QScopedPointer<Frame> frame(producer->get_frame());
            QVERIFY(frame && frame->is_valid());
            producer.reset();
            // Close the frame of the previous producer while this one is in use.
            oldFrame.reset();
            mlt_image_format format = mlt_image_rgb;
            int w = 64, h = 64;
            QVERIFY(frame->get_image(format, w, h));
            oldFrame.swap(frame);
        }
    }

    void LavfiNotPermitted()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString markerPath = dir.filePath("marker.txt");
        QString escapedMarkerPath = QDir::fromNativeSeparators(markerPath);
        escapedMarkerPath.replace(QLatin1Char('\\'), QStringLiteral("\\\\"));
        escapedMarkerPath.replace(QLatin1Char('\''), QStringLiteral("'\\''"));
        escapedMarkerPath.replace(QLatin1Char(':'), QStringLiteral("\\:"));
        const QString resource
            = QStringLiteral("lavfi:color=s=64x64:d=1,metadata=mode=print:direct=1:file='%1'")
                  .arg(escapedMarkerPath);

        Profile profile("atsc_720p_25");
        {
            Producer producer(profile, "avformat", "lavfi:color=s=64x64:d=1");
            QVERIFY(!producer.is_valid());
        }
        {
            Producer producer(profile, "avformat", resource.toUtf8().constData());
            QVERIFY(!producer.is_valid());
        }
        {
            Producer producer(profile, "avformat-novalidate", resource.toUtf8().constData());
            if (producer.is_valid()) {
                QScopedPointer<Frame> frame(producer.get_frame());
                if (frame) {
                    mlt_image_format format = mlt_image_rgb;
                    int w = 64, h = 64;
                    frame->get_image(format, w, h);
                }
            }
        }
        QVERIFY(!QFile::exists(markerPath));
    }
};

QTEST_GUILESS_MAIN(TestModAvformat)

#include "test_mod_avformat.moc"
