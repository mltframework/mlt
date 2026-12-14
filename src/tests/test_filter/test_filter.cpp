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
};

QTEST_APPLESS_MAIN(TestFilter)

#include "test_filter.moc"
