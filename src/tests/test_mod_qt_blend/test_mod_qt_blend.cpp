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

class TestModQtBlend : public QObject
{
    Q_OBJECT

public:
    TestModQtBlend() { Factory::init(); }

private Q_SLOTS:
    void BackgroundColor()
    {
        Profile profile("square_ntsc");
        FilterPtr filter(mlt_factory_filter(profile.get_profile(), "qtblend", nullptr),
                         mlt_filter_close);
        QVERIFY(filter);

        mlt_filter_set_in_and_out(filter.get(), 0, 10);
        mlt_properties filterProps = MLT_FILTER_PROPERTIES(filter.get());
        // Position the source off-screen so pixel (0, 0) is pure background_color.
        mlt_properties_set(filterProps, "rect", "100 100 10 10 1");

        auto samplePixel = [&](mlt_image_format requestedFormat,
                               mlt_position position,
                               uint8_t &r,
                               uint8_t &g,
                               uint8_t &b,
                               uint8_t &a) {
            const int width = 8;
            const int height = 8;
            const int bytesPerPixel = (requestedFormat == mlt_image_rgba64) ? 8 : 4;
            const int srcSize = width * height * bytesPerPixel;
            uint8_t *src = static_cast<uint8_t *>(mlt_pool_alloc(srcSize));
            std::memset(src, 0, srcSize);

            FramePtr frame(mlt_frame_init(nullptr), mlt_frame_close);
            QVERIFY(frame);
            mlt_frame_set_position(frame.get(), position);
            mlt_properties frameProps = MLT_FRAME_PROPERTIES(frame.get());
            mlt_properties_set_int(frameProps, "width", width);
            mlt_properties_set_int(frameProps, "height", height);
            mlt_properties_set_int(frameProps, "format", requestedFormat);
            mlt_properties_set_double(frameProps, "aspect_ratio", 1.0);
            mlt_frame_set_image(frame.get(), src, srcSize, mlt_pool_release);

            mlt_filter_process(filter.get(), frame.get());

            uint8_t *pixels = nullptr;
            mlt_image_format format = requestedFormat;
            int outW = width;
            int outH = height;
            QCOMPARE(mlt_frame_get_image(frame.get(), &pixels, &format, &outW, &outH, 0), 0);
            QVERIFY(pixels);
            QCOMPARE(format, requestedFormat);
            if (format == mlt_image_rgba64) {
                const uint16_t *p = reinterpret_cast<const uint16_t *>(pixels);
                r = static_cast<uint8_t>(p[0] >> 8);
                g = static_cast<uint8_t>(p[1] >> 8);
                b = static_cast<uint8_t>(p[2] >> 8);
                a = static_cast<uint8_t>(p[3] >> 8);
            } else {
                r = pixels[0];
                g = pixels[1];
                b = pixels[2];
                a = pixels[3];
            }
        };

        uint8_t r = 0, g = 0, b = 0, a = 0;

        // Default (unset), empty, and "0": transparent black.
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0));
        QCOMPARE(g, uint8_t(0));
        QCOMPARE(b, uint8_t(0));
        QCOMPARE(a, uint8_t(0));

        mlt_properties_set(filterProps, "background_color", "");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(a, uint8_t(0));

        mlt_properties_set(filterProps, "background_color", "0");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(a, uint8_t(0));

        // Standard #RRGGBB color (opaque).
        mlt_properties_set(filterProps, "background_color", "#112233");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));

        // Standard #AARRGGBB color in both RGBA8 and RGBA64.
        mlt_properties_set(filterProps, "background_color", "#80112233");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0x80));
        samplePixel(mlt_image_rgba64, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0x80));

        // Legacy 0xAABBGGRR hex string in XML (0xff332211 -> R=0x11, G=0x22, B=0x33, A=0xff).
        mlt_properties_set(filterProps, "background_color", "0xff332211");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));
        samplePixel(mlt_image_rgba64, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));

        // Named color.
        mlt_properties_set(filterProps, "background_color", "red");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0xff));
        QCOMPARE(g, uint8_t(0x00));
        QCOMPARE(b, uint8_t(0x00));
        QCOMPARE(a, uint8_t(0xff));

        // mlt_properties_set_color().
        mlt_color c = {0x12, 0x34, 0x56, 0xfe};
        mlt_properties_set_color(filterProps, "background_color", c);
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x12));
        QCOMPARE(g, uint8_t(0x34));
        QCOMPARE(b, uint8_t(0x56));
        QCOMPARE(a, uint8_t(0xfe));

        // Animated mlt_color.
        mlt_properties_set(filterProps, "background_color", "0=#ff000000;10=#ffff8040");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x00));
        QCOMPARE(g, uint8_t(0x00));
        QCOMPARE(b, uint8_t(0x00));
        QCOMPARE(a, uint8_t(0xff));
        samplePixel(mlt_image_rgba, 5, r, g, b, a);
        QVERIFY(std::abs(int(r) - 127) <= 1);
        QVERIFY(std::abs(int(g) - 64) <= 1);
        QVERIFY(std::abs(int(b) - 32) <= 1);
        QCOMPARE(a, uint8_t(0xff));
        samplePixel(mlt_image_rgba, 10, r, g, b, a);
        QCOMPARE(r, uint8_t(0xff));
        QCOMPARE(g, uint8_t(0x80));
        QCOMPARE(b, uint8_t(0x40));
        QCOMPARE(a, uint8_t(0xff));

        // Legacy 0xAABBGGRR set via mlt_properties_set_int (signed decimal).
        mlt_properties_set_int(filterProps, "background_color", static_cast<int>(0xff332211u));
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));
        samplePixel(mlt_image_rgba64, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));

        // Legacy 0xAABBGGRR set as unsigned decimal string (0xff332211 == 4281541137).
        mlt_properties_set(filterProps, "background_color", " 4281541137 ");
        samplePixel(mlt_image_rgba, 0, r, g, b, a);
        QCOMPARE(r, uint8_t(0x11));
        QCOMPARE(g, uint8_t(0x22));
        QCOMPARE(b, uint8_t(0x33));
        QCOMPARE(a, uint8_t(0xff));

        // Programmatic keyframe animation via mlt_properties_anim_set_color().
        mlt_properties_clear(filterProps, "background_color");
        mlt_color startColor = {0x00, 0x20, 0x40, 0xff};
        mlt_color endColor = {0x80, 0x60, 0x00, 0xff};
        mlt_properties_anim_set_color(filterProps,
                                      "background_color",
                                      startColor,
                                      0,
                                      10,
                                      mlt_keyframe_linear);
        mlt_properties_anim_set_color(filterProps,
                                      "background_color",
                                      endColor,
                                      10,
                                      10,
                                      mlt_keyframe_linear);
        samplePixel(mlt_image_rgba, 5, r, g, b, a);
        QVERIFY(std::abs(int(r) - 0x40) <= 1);
        QVERIFY(std::abs(int(g) - 0x40) <= 1);
        QVERIFY(std::abs(int(b) - 0x20) <= 1);
        QCOMPARE(a, uint8_t(0xff));
    }
};

QTEST_APPLESS_MAIN(TestModQtBlend)

#include "test_mod_qt_blend.moc"
