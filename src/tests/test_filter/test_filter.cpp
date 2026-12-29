/*
 * Copyright (C) 2015-2026 Meltytech, LLC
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

#include <cmath>
#include <cstring>
#include <memory>
#include <mlt++/Mlt.h>
#include <QtTest>

using namespace Mlt;

using FramePtr = std::unique_ptr<mlt_frame_s, decltype(&mlt_frame_close)>;
using FilterPtr = std::unique_ptr<mlt_filter_s, decltype(&mlt_filter_close)>;

class TestFilter : public QObject
{
    Q_OBJECT
    mlt_locale_t locale;

public:
    TestFilter()
    {
#if defined(__linux__) || defined(__APPLE__)
        locale = newlocale(LC_NUMERIC_MASK, "POSIX", NULL);
#endif
        Factory::init();
    }

    ~TestFilter()
    {
#if defined(__linux__) || defined(__APPLE__)
        freelocale(locale);
#endif
    }

private Q_SLOTS:
    void LiftGammaGainMatchesOriginalFormula_data()
    {
        QTest::addColumn<QSize>("size");
        QTest::addColumn<int>("preset");
        for (const QSize &size : {QSize(5, 3), QSize(17, 9), QSize(256, 256)}) {
            for (int preset = 0; preset < 6; preset++) {
                QByteArray name = QByteArray::number(size.width()) + "x"
                                  + QByteArray::number(size.height()) + "-"
                                  + QByteArray::number(preset);
                QTest::newRow(name.constData()) << size << preset;
            }
        }
    }

    void LiftGammaGainMatchesOriginalFormula()
    {
        QFETCH(QSize, size);
        QFETCH(int, preset);
        Profile profile("dv_ntsc");
        FilterPtr filter(mlt_factory_filter(profile.get_profile(), "lift_gamma_gain", nullptr),
                         mlt_filter_close);
        QVERIFY(filter);
        mlt_filter_set_in_and_out(filter.get(), 0, 99);
        mlt_properties properties = MLT_FILTER_PROPERTIES(filter.get());
        const char *names[] = {"lift_r",
                               "lift_g",
                               "lift_b",
                               "gamma_r",
                               "gamma_g",
                               "gamma_b",
                               "gain_r",
                               "gain_g",
                               "gain_b"};
        double values[] = {0.1, 0.03, 0.15, 0.85, 1.1, 1.25, 0.9, 1.02, 1.15};
        for (int group = 0; group < 3; group++) {
            int offset = group * 3;
            if (preset == 1 || preset == 2)
                values[offset + 1] = values[offset];
            if (preset == 1 || preset == 3)
                values[offset + 2] = values[offset];
            if (preset == 4)
                values[offset + 2] = values[offset + 1];
        }
        const char *animations[] = {"0=0.01;37=0.04;99=0.12",
                                    "0=0.03;37=0.04;99=0.15",
                                    "0=0.01;37=0.04;99=0.18",
                                    "0=0.8;37=1.1;99=1.2",
                                    "0=0.9;37=1.1;99=1.1",
                                    "0=0.8;37=1.1;99=0.9",
                                    "0=0.9;37=1;99=1.1",
                                    "0=1.1;37=1;99=0.9",
                                    "0=0.9;37=1;99=1.15"};
        for (int i = 0; i < 9; i++) {
            if (preset == 5)
                mlt_properties_set(properties, names[i], animations[i]);
            else
                mlt_properties_set_double(properties, names[i], values[i]);
        }
        const int guard = 16;
        const int pixels = size.width() * size.height();
        for (int position : {0, 37, 99, 0}) {
            double parameters[9];
            for (int i = 0; i < 9; i++)
                parameters[i] = mlt_properties_anim_get_double(properties, names[i], position, 100);
            for (mlt_image_format format :
                 {mlt_image_rgb, mlt_image_rgba64, mlt_image_rgba, mlt_image_rgba64}) {
                bool wide = format == mlt_image_rgba64;
                int channels = format == mlt_image_rgb ? 3 : 4;
                int imageSize = pixels * channels * (wide ? 2 : 1);
                int maximum = wide ? 65535 : 255;
                QByteArray image(imageSize + guard * 2, '\x5a');
                QByteArray alpha(pixels + guard * 2, '\x69');
                auto setSample = [&](QByteArray &buffer, int index, int value) {
                    if (wide)
                        reinterpret_cast<uint16_t *>(buffer.data() + guard)[index] = value;
                    else
                        buffer[guard + index] = char(value);
                };
                for (int i = 0; i < pixels; i++) {
                    for (int channel = 0; channel < channels; channel++)
                        setSample(image,
                                  i * channels + channel,
                                  (i * (73 + channel * 28) + 27 + channel * 19) & maximum);
                    alpha[guard + i] = char((i * 31 + 91) & 255);
                }
                QByteArray expected = image;
                QByteArray expectedAlpha = alpha;
                for (int i = 0; i < pixels; i++) {
                    for (int channel = 0; channel < 3; channel++) {
                        int index = i * channels + channel;
                        int input = wide ? reinterpret_cast<const uint16_t *>(image.constData()
                                                                              + guard)[index]
                                         : uint8_t(image[guard + index]);
                        double value = std::pow(double(input) / maximum, 1.0 / 2.2);
                        value += parameters[channel] * (1.0 - value);
                        value = std::fmax(value, 0.0);
                        value = std::pow(value, 2.2 / parameters[channel + 3]);
                        value *= std::pow(parameters[channel + 6], 1.0 / parameters[channel + 3]);
                        value = std::fmin(std::fmax(value, 0.0), 1.0);
                        setSample(expected, index, std::lrint(value * maximum));
                    }
                }

                FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
                QVERIFY(frame);
                mlt_frame_set_position(frame.get(), position);
                mlt_properties frameProperties = MLT_FRAME_PROPERTIES(frame.get());
                mlt_properties_set_int(frameProperties, "width", size.width());
                mlt_properties_set_int(frameProperties, "height", size.height());
                mlt_properties_set_int(frameProperties, "format", format);
                mlt_frame_set_image(frame.get(),
                                    reinterpret_cast<uint8_t *>(image.data() + guard),
                                    imageSize,
                                    nullptr);
                mlt_frame_set_alpha(frame.get(),
                                    reinterpret_cast<uint8_t *>(alpha.data() + guard),
                                    pixels,
                                    nullptr);
                mlt_filter_process(filter.get(), frame.get());
                uint8_t *output = nullptr;
                mlt_image_format actualFormat = format;
                int width = size.width();
                int height = size.height();
                QCOMPARE(mlt_frame_get_image(frame.get(), &output, &actualFormat, &width, &height, 0),
                         0);
                QCOMPARE(actualFormat, format);
                QCOMPARE(width, size.width());
                QCOMPARE(height, size.height());
                QVERIFY(output);
                QCOMPARE(QByteArray(reinterpret_cast<char *>(output), imageSize),
                         expected.mid(guard, imageSize));
                QCOMPARE(image, expected);
                QCOMPARE(alpha, expectedAlpha);
            }
        }
    }

    void ProcessModifiesFrame()
    {
        Profile profile("dv_ntsc");
        Producer producer(profile, "noise", NULL);
        Filter filter(profile, "resize");
        int width = 0;
        int height = 0;
        mlt_image_format format = mlt_image_rgb;

        // Get a frame from the producer
        Frame *frame = producer.get_frame();

        // Get the default image size: width should match profile
        frame->get_image(format, width, height, 0);
        QCOMPARE(width, 720);

        // Without applying the filter, the width request is not honored.
        width = 360;
        frame->get_image(format, width, height, 0);
        QCOMPARE(width, 720);

        // Apply the filter and the requested width will be provided
        width = 360;
        filter.process(*frame);
        frame->get_image(format, width, height, 0);
        QCOMPARE(width, 360);

        delete frame;
    }

    void MonoClampsMixdown_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<double>("left");
        QTest::addColumn<double>("right");
        QTest::addColumn<double>("expected");
        struct
        {
            const char *name;
            mlt_audio_format format;
            double silence;
            double scale;
        } formats[] = {{"u8", mlt_audio_u8, 128.0, 128.0},
                       {"s16", mlt_audio_s16, 0.0, 32768.0},
                       {"s32", mlt_audio_s32, 0.0, 2147483648.0},
                       {"s32le", mlt_audio_s32le, 0.0, 2147483648.0}};
        for (const auto &f : formats) {
            auto add = [&f](const char *name, double left, double right, double expected) {
                QTest::newRow((QByteArray(f.name) + "-" + name).constData())
                    << int(f.format) << f.silence + left * f.scale << f.silence + right * f.scale
                    << f.silence + expected;
            };
            add("silence", 0.0, 0.0, 0.0);
            add("in-range", 0.25, 0.5, 0.75 * f.scale);
            add("cancelled", 0.75, -0.75, 0.0);
            add("above-range", 0.75, 0.75, f.scale - 1.0);
            add("below-range", -0.75, -0.75, -f.scale);
        }
    }

    void MonoClampsMixdown()
    {
        QFETCH(int, format);
        QFETCH(double, left);
        QFETCH(double, right);
        QFETCH(double, expected);
        Profile profile("dv_ntsc");
        FilterPtr filter(mlt_factory_filter(profile.get_profile(), "mono", nullptr),
                         mlt_filter_close);
        QVERIFY(filter);
        FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
        QVERIFY(frame);
        const int sampleCount = 4;
        const mlt_audio_format audioFormat = mlt_audio_format(format);
        const bool planar = audioFormat == mlt_audio_s32;
        auto sampleAt = [&](void *data, int sample, int channel) -> double {
            int i = planar ? channel * sampleCount + sample : sample * 2 + channel;
            if (audioFormat == mlt_audio_u8)
                return static_cast<uint8_t *>(data)[i];
            if (audioFormat == mlt_audio_s16)
                return static_cast<int16_t *>(data)[i];
            return static_cast<int32_t *>(data)[i];
        };
        int size = mlt_audio_format_size(audioFormat, sampleCount, 2);
        void *input = mlt_pool_alloc(size);
        for (int i = 0; i < sampleCount * 2; i++) {
            double value = (planar ? i < sampleCount : i % 2 == 0) ? left : right;
            if (audioFormat == mlt_audio_u8)
                static_cast<uint8_t *>(input)[i] = uint8_t(value);
            else if (audioFormat == mlt_audio_s16)
                static_cast<int16_t *>(input)[i] = int16_t(value);
            else
                static_cast<int32_t *>(input)[i] = int32_t(value);
        }
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame.get());
        mlt_properties_set_int(properties, "audio_frequency", 48000);
        mlt_properties_set_int(properties, "audio_channels", 2);
        mlt_properties_set_int(properties, "audio_samples", sampleCount);
        mlt_properties_set_int(properties, "audio_format", audioFormat);
        mlt_frame_set_audio(frame.get(), input, audioFormat, size, mlt_pool_release);
        mlt_filter_process(filter.get(), frame.get());

        void *output = nullptr;
        mlt_audio_format actualFormat = audioFormat;
        int frequency = 48000;
        int channels = 2;
        int samples = sampleCount;
        QCOMPARE(mlt_frame_get_audio(frame.get(),
                                     &output,
                                     &actualFormat,
                                     &frequency,
                                     &channels,
                                     &samples),
                 0);
        QCOMPARE(actualFormat, audioFormat);
        QCOMPARE(channels, 2);
        QCOMPARE(samples, sampleCount);
        for (int sample = 0; sample < sampleCount; sample++) {
            QCOMPARE(sampleAt(output, sample, 0), expected);
            QCOMPARE(sampleAt(output, sample, 1), expected);
        }
    }

    void MirrorPreservesPatternedOutput()
    {
        Profile profile("dv_ntsc");
        const int widths[] = {2, 6, 8, 10, 12, 14, 66};
        const char *modes[] = {"horizontal", "flip"};
        const int height = 4;

        for (const char *mode : modes) {
            for (int width : widths) {
                for (int reverse = 0; reverse < 2; reverse++) {
                    for (int hasAlpha = 0; hasAlpha < 2; hasAlpha++) {
                        QByteArray image(width * height * 2, '\0');
                        QByteArray alpha(width * height, '\0');
                        for (int i = 0; i < image.size(); i++)
                            image[i] = char((i * 73 + i / 17 * 19 + 27) & 255);
                        for (int i = 0; i < alpha.size(); i++)
                            alpha[i] = char((i * 31 + i / 11 * 13 + 91) & 255);
                        QByteArray expectedImage = image;
                        QByteArray expectedAlpha = alpha;
                        const bool horizontal = !std::strcmp(mode, "horizontal");

                        for (int y = 0; y < height; y++) {
                            int row = y * width * 2;
                            int pairs = width / 2;
                            for (int pair = 0; pair < pairs; pair++) {
                                int other = pairs - pair - 1;
                                if (horizontal
                                    && ((!reverse && pair >= pairs / 2)
                                        || (reverse && pair < (pairs + 1) / 2)))
                                    continue;
                                int dst = row + pair * 4;
                                int src = row + other * 4;
                                expectedImage[dst] = image[src + 2];
                                expectedImage[dst + 1] = image[src + 1];
                                expectedImage[dst + 2] = image[src];
                                expectedImage[dst + 3] = image[src + 3];
                            }
                            if (horizontal && pairs % 2) {
                                int middle = row + (pairs / 2) * 4;
                                char luma = image[middle + (reverse ? 0 : 2)];
                                expectedImage[middle] = luma;
                                expectedImage[middle + 2] = luma;
                            }

                            int a = y * width;
                            int b = a + width - 1;
                            if (horizontal) {
                                while (a < b) {
                                    if (!reverse) {
                                        expectedAlpha[a++] = expectedAlpha[b--];
                                        expectedAlpha[a++] = expectedAlpha[b--];
                                    } else {
                                        expectedAlpha[b--] = expectedAlpha[a++];
                                        expectedAlpha[b--] = expectedAlpha[a++];
                                    }
                                }
                            } else {
                                for (int x = 0; x < width; x++)
                                    expectedAlpha[y * width + x] = alpha[y * width + width - x - 1];
                            }
                        }

                        FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
                        FilterPtr filter(mlt_factory_filter(profile.get_profile(), "mirror", mode),
                                         mlt_filter_close);
                        QVERIFY(frame);
                        QVERIFY(filter);
                        mlt_properties properties = MLT_FRAME_PROPERTIES(frame.get());
                        mlt_properties_set_int(properties, "width", width);
                        mlt_properties_set_int(properties, "height", height);
                        mlt_properties_set_int(properties, "format", mlt_image_yuv422);
                        mlt_frame_set_image(frame.get(),
                                            reinterpret_cast<uint8_t *>(image.data()),
                                            image.size(),
                                            nullptr);
                        if (hasAlpha)
                            mlt_frame_set_alpha(frame.get(),
                                                reinterpret_cast<uint8_t *>(alpha.data()),
                                                alpha.size(),
                                                nullptr);
                        mlt_properties_set_int(MLT_FILTER_PROPERTIES(filter.get()),
                                               "reverse",
                                               reverse);
                        mlt_filter_process(filter.get(), frame.get());
                        uint8_t *pixels = nullptr;
                        mlt_image_format format = mlt_image_yuv422;
                        int actualWidth = width;
                        int actualHeight = height;
                        QCOMPARE(mlt_frame_get_image(frame.get(),
                                                     &pixels,
                                                     &format,
                                                     &actualWidth,
                                                     &actualHeight,
                                                     0),
                                 0);
                        QCOMPARE(actualWidth, width);
                        QCOMPARE(actualHeight, height);
                        QVERIFY(pixels);
                        QCOMPARE(QByteArray(reinterpret_cast<char *>(pixels), image.size()),
                                 expectedImage);
                        if (hasAlpha) {
                            uint8_t *actualAlpha = mlt_frame_get_alpha(frame.get());
                            QVERIFY(actualAlpha);
                            QCOMPARE(QByteArray(reinterpret_cast<char *>(actualAlpha), alpha.size()),
                                     expectedAlpha);
                        }
                    }
                }
            }
        }
    }

    void MirrorFlopReversesRows_data()
    {
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<bool>("hasAlpha");
        QTest::addColumn<int>("reverse");
        const QSize sizes[] = {{8, 8}, {10, 9}, {2, 1}, {66, 65}};
        for (const QSize &size : sizes) {
            for (bool hasAlpha : {false, true}) {
                for (int reverse = 0; reverse < 2; reverse++) {
                    QByteArray name = QByteArray::number(size.width()) + "x"
                                      + QByteArray::number(size.height()) + "-alpha"
                                      + QByteArray::number(hasAlpha) + "-reverse"
                                      + QByteArray::number(reverse);
                    QTest::newRow(name.constData())
                        << size.width() << size.height() << hasAlpha << reverse;
                }
            }
        }
    }

    void MirrorFlopReversesRows()
    {
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(bool, hasAlpha);
        QFETCH(int, reverse);
        Profile profile("dv_ntsc");
        const int guard = 16;
        const int imageSize = width * height * 2;
        const int alphaSize = width * height;
        QByteArray image(imageSize + guard * 2, '\x5a');
        QByteArray alpha(alphaSize + guard * 2, '\x69');
        for (int i = 0; i < imageSize; i++)
            image[guard + i] = char((i * 73 + i / 17 * 19 + 27) & 255);
        for (int i = 0; i < alphaSize; i++)
            alpha[guard + i] = char((i * 31 + i / 11 * 13 + 91) & 255);
        QByteArray expectedImage = image;
        QByteArray expectedAlpha = alpha;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width * 2; x++)
                expectedImage[guard + y * width * 2 + x]
                    = image[guard + (height - y - 1) * width * 2 + x];
            for (int x = 0; x < width; x++)
                expectedAlpha[guard + y * width + x] = alpha[guard + (height - y - 1) * width + x];
        }

        FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
        FilterPtr filter(mlt_factory_filter(profile.get_profile(), "mirror", "flop"),
                         mlt_filter_close);
        QVERIFY(frame);
        QVERIFY(filter);
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame.get());
        mlt_properties_set_int(properties, "width", width);
        mlt_properties_set_int(properties, "height", height);
        mlt_properties_set_int(properties, "format", mlt_image_yuv422);
        mlt_frame_set_image(frame.get(),
                            reinterpret_cast<uint8_t *>(image.data() + guard),
                            imageSize,
                            nullptr);
        if (hasAlpha)
            mlt_frame_set_alpha(frame.get(),
                                reinterpret_cast<uint8_t *>(alpha.data() + guard),
                                alphaSize,
                                nullptr);
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(filter.get()), "reverse", reverse);
        mlt_filter_process(filter.get(), frame.get());
        uint8_t *pixels = nullptr;
        mlt_image_format format = mlt_image_yuv422;
        int actualWidth = width;
        int actualHeight = height;
        QCOMPARE(mlt_frame_get_image(frame.get(), &pixels, &format, &actualWidth, &actualHeight, 0),
                 0);
        QCOMPARE(actualWidth, width);
        QCOMPARE(actualHeight, height);
        QVERIFY(pixels);
        QCOMPARE(QByteArray(reinterpret_cast<char *>(pixels), imageSize),
                 expectedImage.mid(guard, imageSize));
        QCOMPARE(image, expectedImage);
        if (hasAlpha) {
            uint8_t *actualAlpha = mlt_frame_get_alpha(frame.get());
            QVERIFY(actualAlpha);
            QCOMPARE(QByteArray(reinterpret_cast<char *>(actualAlpha), alphaSize),
                     expectedAlpha.mid(guard, alphaSize));
            QCOMPARE(alpha, expectedAlpha);
        }
    }

    void MirrorDiagonalCopiesOppositeRow_data()
    {
        QTest::addColumn<QString>("mode");
        QTest::addColumn<int>("width");
        QTest::addColumn<int>("height");
        QTest::addColumn<bool>("hasAlpha");
        QTest::addColumn<int>("reverse");
        const QSize sizes[] = {{8, 4}, {10, 5}, {6, 9}, {66, 65}, {8, 1}, {7, 5}};
        for (const QSize &size : sizes) {
            for (bool hasAlpha : {false, true}) {
                for (int reverse = 0; reverse < 2; reverse++) {
                    QByteArray name = QByteArray::number(size.width()) + "x"
                                      + QByteArray::number(size.height()) + "-alpha"
                                      + QByteArray::number(hasAlpha) + "-reverse"
                                      + QByteArray::number(reverse);
                    for (const char *mode : {"diagonal", "xdiagonal"}) {
                        QByteArray rowName = QByteArray(mode) + "-" + name;
                        QTest::newRow(rowName.constData())
                            << QString::fromLatin1(mode) << size.width() << size.height()
                            << hasAlpha << reverse;
                    }
                }
            }
        }
    }

    void MirrorDiagonalCopiesOppositeRow()
    {
        QFETCH(QString, mode);
        QFETCH(int, width);
        QFETCH(int, height);
        QFETCH(bool, hasAlpha);
        QFETCH(int, reverse);
        Profile profile("dv_ntsc");
        const int guard = 16;
        const int imageSize = width * height * 2;
        const int alphaSize = width * height;
        QByteArray image(imageSize + guard * 2, '\x5a');
        QByteArray alpha(alphaSize + guard * 2, '\x69');
        for (int i = 0; i < imageSize; i++)
            image[guard + i] = char((i * 73 + i / 17 * 19 + 27) & 255);
        for (int i = 0; i < alphaSize; i++)
            alpha[guard + i] = char((i * 31 + i / 11 * 13 + 91) & 255);
        QByteArray expectedImage = image;
        QByteArray expectedAlpha = alpha;
        for (int y = 0; y < height; y++) {
            int count = width * (height - y) / height;
            int leftY = mode == "diagonal" ? y : height - y - 1;
            int rightY = height - leftY - 1;
            int leftRow = guard + leftY * width * 2;
            int rightRow = guard + rightY * width * 2;
            for (int pair = 0; pair < count / 2; pair++) {
                int left = leftRow + pair * 4;
                int right = rightRow + width * 2 - pair * 4;
                int chromaOffset = (width % 2) * 2;
                if (!reverse) {
                    expectedImage[left] = image[right - 2];
                    expectedImage[left + 1] = image[right - 3 - chromaOffset];
                    expectedImage[left + 2] = image[right - 4];
                    expectedImage[left + 3] = image[right - 1 - chromaOffset];
                } else {
                    expectedImage[right - 2] = image[left];
                    expectedImage[right - 3 - chromaOffset] = image[left + 1];
                    expectedImage[right - 4] = image[left + 2];
                    expectedImage[right - 1 - chromaOffset] = image[left + 3];
                }
            }
            for (int x = 0; x < count; x++) {
                int left = guard + leftY * width + x;
                int right = guard + rightY * width + width - x - 1;
                if (!reverse)
                    expectedAlpha[left] = alpha[right];
                else
                    expectedAlpha[right] = alpha[left];
            }
        }

        FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
        FilterPtr filter(mlt_factory_filter(profile.get_profile(),
                                            "mirror",
                                            mode.toLatin1().constData()),
                         mlt_filter_close);
        QVERIFY(frame);
        QVERIFY(filter);
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame.get());
        mlt_properties_set_int(properties, "width", width);
        mlt_properties_set_int(properties, "height", height);
        mlt_properties_set_int(properties, "format", mlt_image_yuv422);
        mlt_frame_set_image(frame.get(),
                            reinterpret_cast<uint8_t *>(image.data() + guard),
                            imageSize,
                            nullptr);
        if (hasAlpha)
            mlt_frame_set_alpha(frame.get(),
                                reinterpret_cast<uint8_t *>(alpha.data() + guard),
                                alphaSize,
                                nullptr);
        mlt_properties_set_int(MLT_FILTER_PROPERTIES(filter.get()), "reverse", reverse);
        mlt_filter_process(filter.get(), frame.get());
        uint8_t *pixels = nullptr;
        mlt_image_format format = mlt_image_yuv422;
        int actualWidth = width;
        int actualHeight = height;
        QCOMPARE(mlt_frame_get_image(frame.get(), &pixels, &format, &actualWidth, &actualHeight, 0),
                 0);
        QCOMPARE(actualWidth, width);
        QCOMPARE(actualHeight, height);
        QVERIFY(pixels);
        QCOMPARE(QByteArray(reinterpret_cast<char *>(pixels), imageSize),
                 expectedImage.mid(guard, imageSize));
        QCOMPARE(image, expectedImage);
        if (hasAlpha) {
            uint8_t *actualAlpha = mlt_frame_get_alpha(frame.get());
            QVERIFY(actualAlpha);
            QCOMPARE(QByteArray(reinterpret_cast<char *>(actualAlpha), alphaSize),
                     expectedAlpha.mid(guard, alphaSize));
            QCOMPARE(alpha, expectedAlpha);
        }
    }

    void TimerShowsExactTime_data()
    {
        QTest::addColumn<QString>("format");
        QTest::addColumn<QString>("direction");
        QTest::addColumn<int>("divisor");
        QTest::addColumn<bool>("minutes");
        for (const char *direction : {"up", "down"}) {
            auto add = [direction](const char *format, int divisor, bool minutes) {
                QTest::newRow((QByteArray(format) + "-" + direction).constData())
                    << QString(format) << QString(direction) << divisor << minutes;
            };
            add("HH:MM:SS", 1000, true);
            add("HH:MM:SS.S", 100, true);
            add("MM:SS", 1000, true);
            add("MM:SS.SS", 10, true);
            add("MM:SS.SSS", 1, true);
            add("SS", 1000, false);
            add("SS.S", 100, false);
            add("SS.SS", 10, false);
            add("SS.SSS", 1, false);
        }
    }

    void TimerShowsExactTime()
    {
        QFETCH(QString, format);
        QFETCH(QString, direction);
        QFETCH(int, divisor);
        QFETCH(bool, minutes);
        Profile profile("dv_pal");
        Producer producer(profile, "noise");
        QVERIFY(producer.is_valid());
        Filter filter(profile, "timer");
        if (!filter.is_valid())
            QSKIP("The timer filter requires a text filter");
        // At 25 fps each frame is exactly 40 ms. Use a duration of 100 seconds.
        const int frames = 2500;
        producer.set("length", frames + 1);
        producer.set_in_and_out(0, frames);
        filter.set_in_and_out(0, frames);
        filter.set("format", format.toLatin1().constData());
        filter.set("direction", direction.toLatin1().constData());
        filter.set("duration", "00:01:40.000");
        mlt_filter textFilter = static_cast<mlt_filter>(filter.get_data("_text_filter"));
        QVERIFY(textFilter);

        for (int position = 0; position <= frames; position++) {
            producer.seek(position);
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            filter.process(*frame);
            mlt_properties properties = mlt_frame_unique_properties(frame->get_frame(),
                                                                    MLT_FILTER_SERVICE(textFilter));
            QString text = QString::fromLatin1(mlt_properties_get(properties, "argument"));

            // Compute the expected text with integers only
            int ms = (direction == "up" ? position : frames - position) * 40;
            QString expected;
            if (format.startsWith("HH:"))
                expected += "00:";
            if (minutes)
                expected += QString("%1:").arg(ms / 60000, 2, 10, QChar('0'));
            int rest = minutes ? ms % 60000 : ms;
            expected += QString("%1").arg(rest / 1000, 2, 10, QChar('0'));
            if (divisor < 1000)
                expected += QString(".%1").arg(rest % 1000 / divisor,
                                               divisor == 1 ? 3 : (divisor == 10 ? 2 : 1),
                                               10,
                                               QChar('0'));
            QCOMPARE(text, expected);
        }
    }

    void TimerTruncatesFractionOfMillisecond_data()
    {
        QTest::addColumn<QString>("format");
        QTest::addColumn<QString>("expected");
        QTest::newRow("HH:MM:SS") << QString("HH:MM:SS") << QString("00:00:00");
        QTest::newRow("HH:MM:SS.S") << QString("HH:MM:SS.S") << QString("00:00:00.9");
        QTest::newRow("MM:SS") << QString("MM:SS") << QString("00:00");
        QTest::newRow("MM:SS.SS") << QString("MM:SS.SS") << QString("00:00.99");
        QTest::newRow("MM:SS.SSS") << QString("MM:SS.SSS") << QString("00:00.999");
        QTest::newRow("SS") << QString("SS") << QString("00");
        QTest::newRow("SS.S") << QString("SS.S") << QString("00.9");
        QTest::newRow("SS.SS") << QString("SS.SS") << QString("00.99");
        QTest::newRow("SS.SSS") << QString("SS.SSS") << QString("00.999");
    }

    void TimerTruncatesFractionOfMillisecond()
    {
        QFETCH(QString, format);
        QFETCH(QString, expected);
        Profile profile("dv_pal");
        Producer producer(profile, "noise");
        QVERIFY(producer.is_valid());
        Filter filter(profile, "timer");
        if (!filter.is_valid())
            QSKIP("The timer filter requires a text filter");
        // At 25 fps and speed 0.4, frame 63 is at 25 * 40 ms = 1 s.
        // The start time is scaled by the speed as well, which leaves 1 s - 0.4 ms = 999.6 ms.
        const int position = 63;
        producer.set("length", position + 1);
        producer.set_in_and_out(0, position);
        filter.set_in_and_out(0, position);
        filter.set("format", format.toLatin1().constData());
        filter.set("speed", 0.4);
        filter.set("start", "00:00:00.001");
        mlt_filter textFilter = static_cast<mlt_filter>(filter.get_data("_text_filter"));
        QVERIFY(textFilter);

        producer.seek(position);
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        filter.process(*frame);
        mlt_properties properties = mlt_frame_unique_properties(frame->get_frame(),
                                                                MLT_FILTER_SERVICE(textFilter));
        QCOMPARE(QString::fromLatin1(mlt_properties_get(properties, "argument")), expected);
    }
};

QTEST_APPLESS_MAIN(TestFilter)

#include "test_filter.moc"
