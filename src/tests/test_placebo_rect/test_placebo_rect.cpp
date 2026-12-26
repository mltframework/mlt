/*
 * Copyright (C) 2026 Meltytech, LLC
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation; either version 2.1 of the License,
 * or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 * FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public License for more
 * details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this library; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA
 */

#include <framework/mlt.h>
#include <mlt++/Mlt.h>
#include <QtTest>

#include <cmath>
#include <cstring>
#include <memory>

using namespace Mlt;

namespace {

std::unique_ptr<Frame> makeSolidFrame(int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    const int size = mlt_image_format_size(mlt_image_rgba, w, h, nullptr);
    auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
    if (!pixels)
        return nullptr;
    for (int i = 0; i < w * h; i++) {
        pixels[i * 4 + 0] = r;
        pixels[i * 4 + 1] = g;
        pixels[i * 4 + 2] = b;
        pixels[i * 4 + 3] = a;
    }
    mlt_frame raw = mlt_frame_init(nullptr);
    if (!raw) {
        mlt_pool_release(pixels);
        return nullptr;
    }
    auto frame = std::make_unique<Frame>(raw);
    mlt_frame_close(raw);
    if (mlt_frame_set_image(frame->get_frame(), pixels, size, mlt_pool_release)) {
        mlt_pool_release(pixels);
        return nullptr;
    }
    frame->set("format", int(mlt_image_rgba));
    frame->set("width", w);
    frame->set("height", h);
    frame->set("meta.media.width", w);
    frame->set("meta.media.height", h);
    frame->set("aspect_ratio", 1.0);
    frame->set("colorspace", 709);
    frame->set("color_trc", int(mlt_color_trc_bt709));
    return frame;
}

const uint8_t *pixelAt(const uint8_t *img, int strideW, int x, int y)
{
    return img + (y * strideW + x) * 4;
}

} // namespace

class TestPlaceboRect : public QObject
{
    Q_OBJECT
    Profile profile;
    bool gpuAvailable = false;

private Q_SLOTS:
    void initTestCase()
    {
        Repository *repo = Factory::init();
        QVERIFY(repo);
        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        if (!mlt_properties_exists(filters, "placebo.rect"))
            QSKIP("placebo.rect is unavailable");

        profile.set_width(64);
        profile.set_height(64);
        profile.set_progressive(1);
        profile.set_colorspace(709);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(1, 1);
        profile.set_explicit(1);

        Filter probe(profile, "placebo.rect");
        QVERIFY(probe.is_valid());
        Filter scale(profile, "placebo.scale");
        gpuAvailable = scale.is_valid();
    }

    void MetadataContract()
    {
        mlt_properties meta = mlt_repository_metadata(mlt_factory_repository(),
                                                      mlt_service_filter_type,
                                                      "placebo.rect");
        QVERIFY(meta);
        QCOMPARE(QString::fromUtf8(mlt_properties_get(meta, "identifier")), QString("placebo.rect"));
        mlt_properties params = static_cast<mlt_properties>(
            mlt_properties_get_data(meta, "parameters", nullptr));
        QVERIFY(params);
        QCOMPARE(mlt_properties_count(params), 8);
    }

    void StandalonePositionAndTransparentBorder()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        QVERIFY(rect.is_valid());

        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        QVERIFY(frame);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(w, 64);
        QCOMPARE(h, 64);
        // Outside the rect: transparent black
        const uint8_t *outside = pixelAt(img, w, 4, 4);
        QCOMPARE(int(outside[0]), 0);
        QCOMPARE(int(outside[1]), 0);
        QCOMPARE(int(outside[2]), 0);
        QCOMPARE(int(outside[3]), 0);

        // Inside the rect [16, 48) x [16, 48): opaque green
        const uint8_t *inside = pixelAt(img, w, 32, 32);
        QVERIFY(inside[1] > 240);
        QCOMPARE(int(inside[3]), 255);
    }

    void PreservesSourceAlpha()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        QVERIFY(rect.is_valid());

        auto frame = makeSolidFrame(64, 64, 255, 0, 0, 128);
        QVERIFY(frame);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        const uint8_t *outside = pixelAt(img, w, 2, 2);
        QCOMPARE(int(outside[3]), 0);

        const uint8_t *inside = pixelAt(img, w, 32, 32);
        QVERIFY(std::abs(int(inside[3]) - 128) <= 2);
    }

    void AspectPreservationAndDistort()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // 32x16 (2:1) source placed into 32x32 rect at (0, 0)
        // With distort=0, content should be 32x16 at y in [0, 16) (valign=top)
        {
            Filter rect(profile, "placebo.rect", "0 0 32 32");
            rect.set("distort", 0);
            rect.set("halign", "left");
            rect.set("valign", "top");
            auto frame = makeSolidFrame(32, 16, 0, 0, 255, 255);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            // Top half of 32x32 rect has blue
            QVERIFY(pixelAt(img, w, 16, 8)[2] > 240);
            QCOMPARE(int(pixelAt(img, w, 16, 8)[3]), 255);
            // Bottom half of 32x32 rect is transparent
            QCOMPARE(int(pixelAt(img, w, 16, 24)[3]), 0);
        }

        // With distort=1, content stretches to full 32x32
        {
            Filter rect(profile, "placebo.rect", "0 0 32 32");
            rect.set("distort", 1);
            auto frame = makeSolidFrame(32, 16, 0, 0, 255, 255);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            QVERIFY(pixelAt(img, w, 16, 24)[2] > 240);
            QCOMPARE(int(pixelAt(img, w, 16, 24)[3]), 255);
        }
    }

    void FillAndAlignment()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // 16x16 source into 64x64 rect with fill=0, halign=right, valign=bottom
        // Content is constrained to 16x16 and aligned to [48, 64) x [48, 64).
        Filter rect(profile, "placebo.rect", "0 0 64 64");
        rect.set("fill", 0);
        rect.set("distort", 0);
        rect.set("halign", "right");
        rect.set("valign", "bottom");

        auto frame = makeSolidFrame(16, 16, 255, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(int(pixelAt(img, w, 8, 8)[3]), 0);
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 0);
        QVERIFY(pixelAt(img, w, 56, 56)[0] > 240);
        QCOMPARE(int(pixelAt(img, w, 56, 56)[3]), 255);
    }

    void PercentCoordsAndAnimation()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "0=0% 0% 25% 25%;10=50% 50% 25% 25%");
        QVERIFY(rect.is_valid());

        // At frame 0: [0, 16) x [0, 16)
        {
            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            mlt_frame_set_position(frame->get_frame(), 0);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");
            QCOMPARE(int(pixelAt(img, w, 8, 8)[3]), 255);
            QCOMPARE(int(pixelAt(img, w, 40, 40)[3]), 0);
        }

        // At frame 10: [32, 48) x [32, 48)
        {
            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            mlt_frame_set_position(frame->get_frame(), 10);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");
            QCOMPARE(int(pixelAt(img, w, 8, 8)[3]), 0);
            QCOMPARE(int(pixelAt(img, w, 40, 40)[3]), 255);
        }
    }

    void PreviewScaling()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Profile is 64x64, rect is "16 16 32 32". At half resolution (32x32),
        // content should occupy [8, 24) x [8, 24).
        Filter rect(profile, "placebo.rect", "16 16 32 32");
        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 32, h = 32;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(w, 32);
        QCOMPARE(h, 32);
        QCOMPARE(int(pixelAt(img, w, 4, 4)[3]), 0);
        QCOMPARE(int(pixelAt(img, w, 16, 16)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 28, 28)[3]), 0);

        // fill=0 at half preview resolution on a track-like frame that still
        // carries a clip's meta.media.* (64x64) while delivered at 32x32:
        // should stay 32x32, not double-scale down to 16x16.
        {
            Filter rectNoFill(profile, "placebo.rect", "0 0 64 64");
            rectNoFill.set("fill", 0);
            auto trackFrame = makeSolidFrame(32, 32, 0, 255, 0, 255);
            trackFrame->set("meta.media.width", 64);
            trackFrame->set("meta.media.height", 64);
            trackFrame->set("consumer.rescale", "nearest");
            rectNoFill.process(*trackFrame);

            mlt_image_format tfmt = mlt_image_rgba;
            int tw = 32, th = 32;
            uint8_t *timg = trackFrame->get_image(tfmt, tw, th);
            if (!timg || tfmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");
            QCOMPARE(int(pixelAt(timg, tw, 24, 24)[3]), 255);
        }
    }

    void NestedRectsCompose()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Inner rect places solid green in top-left 32x32; outer rect shifts the
        // whole 64x64 frame down-right by (16, 16) at 1:1 scale -> green lands in
        // [16, 48) x [16, 48).
        Filter inner(profile, "placebo.rect", "0 0 32 32");
        Filter outer(profile, "placebo.rect", "16 16 64 64");
        QVERIFY(inner.is_valid() && outer.is_valid());

        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        inner.process(*frame);
        outer.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(int(pixelAt(img, w, 8, 8)[3]), 0);
        QVERIFY(pixelAt(img, w, 32, 32)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 56, 56)[3]), 0);
    }

    void PartiallyOffscreenRect()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Rect extends from x=-16..16, y=-16..16 -> visible quadrant [0, 16) x [0, 16)
        Filter rect(profile, "placebo.rect", "-16 -16 32 32");
        auto frame = makeSolidFrame(64, 64, 0, 0, 255, 255);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QVERIFY(pixelAt(img, w, 8, 8)[2] > 240);
        QCOMPARE(int(pixelAt(img, w, 8, 8)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 24, 24)[3]), 0);
    }

    void OffscreenRect()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Completely off-screen rect should produce a clean transparent frame
        Filter rect(profile, "placebo.rect", "100 100 32 32");
        auto frame = makeSolidFrame(64, 64, 255, 0, 0, 255);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(int(pixelAt(img, w, 0, 0)[3]), 0);
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 0);
        QCOMPARE(int(pixelAt(img, w, 63, 63)[3]), 0);
    }

    void CooperatesWithPlaceboScale()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // placebo.rect publishes GPU context; placebo.scale can then init.
        Filter rect(profile, "placebo.rect", "16 16 32 32");
        QVERIFY(rect.is_valid());
        Filter scale(profile, "placebo.scale");
        if (!scale.is_valid())
            QSKIP("placebo.scale unavailable (no published GPU)");

        // 128x64 (2:1) source processed by placebo.scale then placebo.rect.
        // placebo.scale should handle resize.rect in a single pass with transparent
        // borders and set _placebo_rect_handled = 1.
        auto frame = makeSolidFrame(128, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        scale.process(*frame);
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(frame->get_int("_placebo_rect_handled"), 1);
        // Outside rect is transparent (not opaque black letterbox)
        QCOMPARE(int(pixelAt(img, w, 4, 4)[3]), 0);
        // 2:1 image inside 32x32 rect at (16,16) with valign=top -> [16,48) x [16,32)
        QVERIFY(pixelAt(img, w, 32, 24)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 24)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 32, 40)[3]), 0);
    }

    void Rotate90Clockwise()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Top half red, bottom half blue
        auto frame = makeSolidFrame(64, 64, 0, 0, 255, 255);
        QVERIFY(frame);
        uint8_t *raw = static_cast<uint8_t *>(frame->get_data("image"));
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 64; x++) {
                uint8_t *p = raw + (y * 64 + x) * 4;
                p[0] = 255;
                p[1] = 0;
                p[2] = 0;
                p[3] = 255;
            }
        }

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", 90.0);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        // Outside the rect is transparent
        QCOMPARE(int(pixelAt(img, w, 4, 4)[3]), 0);
        // +90 deg clockwise moves top (red) to right side and bottom (blue) to left side
        const uint8_t *right = pixelAt(img, w, 40, 32);
        QVERIFY(right[0] > 240);
        QVERIFY(right[2] < 15);
        QCOMPARE(int(right[3]), 255);

        const uint8_t *left = pixelAt(img, w, 24, 32);
        QVERIFY(left[2] > 240);
        QVERIFY(left[0] < 15);
        QCOMPARE(int(left[3]), 255);
    }

    void RotatePivotAlignment()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // halign=left, valign=top (default): pivot at top-left (32, 32).
        // +90 deg clockwise moves [32,48) x [32,48) to [16,32) x [32,48).
        {
            Filter rect(profile, "placebo.rect", "32 32 16 16");
            rect.set("halign", "left");
            rect.set("valign", "top");
            rect.set("rotate", 90.0);
            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            QVERIFY(pixelAt(img, w, 24, 40)[1] > 240);
            QCOMPARE(int(pixelAt(img, w, 24, 40)[3]), 255);
            QCOMPARE(int(pixelAt(img, w, 40, 40)[3]), 0);
        }

        // halign=right, valign=bottom: pivot at bottom-right (32, 32).
        // +90 deg clockwise moves [16,32) x [16,32) to [32,48) x [16,32).
        {
            Filter rect(profile, "placebo.rect", "16 16 16 16");
            rect.set("halign", "right");
            rect.set("valign", "bottom");
            rect.set("rotate", 90.0);
            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            QVERIFY(pixelAt(img, w, 40, 24)[1] > 240);
            QCOMPARE(int(pixelAt(img, w, 40, 24)[3]), 255);
            QCOMPARE(int(pixelAt(img, w, 24, 24)[3]), 0);
        }

        // Offscreen rect rotated 180 deg around bottom-right pivot (32, 0) swings onscreen
        // into [32, 48) x [0, 16); center-based visibility culling would falsely skip it.
        {
            Filter rect(profile, "placebo.rect", "16 -16 16 16");
            rect.set("halign", "right");
            rect.set("valign", "bottom");
            rect.set("rotate", 180.0);
            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            QVERIFY(pixelAt(img, w, 40, 8)[1] > 240);
            QCOMPARE(int(pixelAt(img, w, 40, 8)[3]), 255);
            QCOMPARE(int(pixelAt(img, w, 24, 8)[3]), 0);
        }

        // Rotational motion blur with halign=left, valign=top pivots around (32, 32).
        {
            Filter rect(profile, "placebo.rect", "32 32 16 16");
            rect.set("halign", "left");
            rect.set("valign", "top");
            rect.set("rotate", "0=0;1=90");
            rect.set("shutter_angle", 360.0);
            rect.set("samples", 9);
            rect.set_in_and_out(0, 1);

            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            mlt_frame_set_position(frame->get_frame(), 1);
            frame->set("consumer.rescale", "bilinear");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            // At 0 deg (frame 0) it covered [32,48)x[32,48); at 90 deg (frame 1) [16,32)x[32,48).
            // Both mid-quadrants should have partial alpha from the sweep around (32, 32).
            const uint8_t *trail = pixelAt(img, w, 40, 40);
            QVERIFY2(trail[3] > 20 && trail[3] < 220,
                     qPrintable(QString("Expected pivot blur trail, got a=%1").arg(trail[3])));
            QVERIFY(trail[1] > 240);
            const uint8_t *dest = pixelAt(img, w, 24, 40);
            QVERIFY2(dest[3] > 20 && dest[3] < 220,
                     qPrintable(QString("Expected pivot blur dest, got a=%1").arg(dest[3])));
            QVERIFY(dest[1] > 240);
            // Above the pivot (y < 32) is never swept by [0, 90] deg clockwise rotation.
            QCOMPARE(int(pixelAt(img, w, 40, 24)[3]), 0);
        }
    }

    void Rotate45TransparentCorners()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", 45.0);
        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "bilinear");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        // Center is opaque green
        QVERIFY(pixelAt(img, w, 32, 32)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 255);
        // Unrotated corner (17, 17) is outside the 45-degree rotated diamond
        QCOMPARE(int(pixelAt(img, w, 17, 17)[3]), 0);
        // Rotated tip extends beyond unrotated top edge y=16 up to ~y=9.4
        QVERIFY(pixelAt(img, w, 32, 12)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 12)[3]), 255);
    }

    void RotateWithoutRect()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", 45.0);
        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "bilinear");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        // Center opaque green, far corner transparent
        QVERIFY(pixelAt(img, w, 32, 32)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 2, 2)[3]), 0);
    }

    void RotateCooperatesWithPlaceboScale()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", 90.0);
        rect.set("distort", 1);
        Filter scale(profile, "placebo.scale");
        if (!scale.is_valid())
            QSKIP("placebo.scale unavailable (no published GPU)");

        auto frame = makeSolidFrame(128, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        scale.process(*frame);
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(frame->get_int("_placebo_rect_handled"), 1);
        // Outside rect is transparent (no opaque black letterbox)
        QCOMPARE(int(pixelAt(img, w, 4, 4)[3]), 0);
        // With distort=1 preserved across placebo.scale defer, full 32x32 square is opaque green
        QVERIFY(pixelAt(img, w, 32, 20)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 20)[3]), 255);
        QVERIFY(pixelAt(img, w, 32, 44)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 44)[3]), 255);
    }

    void RotateBringsOffscreenCornerIntoView()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Unrotated 40x12 rect centered at (32, -4): y in [-10, 2) -> barely inside,
        // so place at (32, -8): y in [-14, -2), completely above y=0 when unrotated,
        // but rotated 90 degrees its height becomes 40 -> y in [-28, 12), visible in [0, 12)!
        Filter rect(profile, "placebo.rect", "12 -14 40 12");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("distort", 1);
        rect.set("rotate", 90.0);
        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QVERIFY(pixelAt(img, w, 32, 6)[1] > 240);
        QCOMPARE(int(pixelAt(img, w, 32, 6)[3]), 255);
        QCOMPARE(int(pixelAt(img, w, 32, 20)[3]), 0);
    }

    void RotateAnimated()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        Filter rect(profile, "placebo.rect", "16 16 32 32");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", "0=0;10=90");
        rect.set_in_and_out(0, 10);

        // Top half red, bottom half blue at frame 10 -> 90 deg clockwise -> right red, left blue
        auto frame = makeSolidFrame(64, 64, 0, 0, 255, 255);
        uint8_t *raw = static_cast<uint8_t *>(frame->get_data("image"));
        for (int y = 0; y < 32; y++) {
            for (int x = 0; x < 64; x++) {
                uint8_t *p = raw + (y * 64 + x) * 4;
                p[0] = 255;
                p[1] = 0;
                p[2] = 0;
                p[3] = 255;
            }
        }
        mlt_frame_set_position(frame->get_frame(), 10);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QVERIFY(pixelAt(img, w, 40, 32)[0] > 240);
        QVERIFY(pixelAt(img, w, 24, 32)[2] > 240);
    }

    void MotionBlurTranslation()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Move a 16x16 green square horizontally by 16 px/frame:
        // frame 0: x=16..32, frame 1: x=32..48.
        // At frame 1 with shutter_angle=360, samples=9, samples span x=32..16.
        Filter rect(profile, "placebo.rect");
        rect.set("rect", "0=16 24 16 16;1=32 24 16 16");
        rect.set("shutter_angle", 360.0);
        rect.set("samples", 9);
        rect.set_in_and_out(0, 1);

        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        mlt_frame_set_position(frame->get_frame(), 1);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        // Trail behind the current rect (x=24, y=32) has semi-transparent pure green
        const uint8_t *trail = pixelAt(img, w, 24, 32);
        QVERIFY2(trail[3] > 60 && trail[3] < 200,
                 qPrintable(QString("Expected semi-transparent trail, got a=%1").arg(trail[3])));
        QVERIFY2(trail[1] > 240 && trail[0] < 15 && trail[2] < 15,
                 qPrintable(QString("Expected pure straight green in trail, got (%1,%2,%3,%4)")
                                .arg(trail[0])
                                .arg(trail[1])
                                .arg(trail[2])
                                .arg(trail[3])));
        // Ahead of the current rect (x=54, y=32) is transparent
        QCOMPARE(int(pixelAt(img, w, 54, 32)[3]), 0);
        // Far above the path is transparent
        QCOMPARE(int(pixelAt(img, w, 32, 4)[3]), 0);
    }

    void MotionBlurRotationLandingOnZero()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Rotate from 45 deg at frame 0 to 0 deg at frame 1.
        // Even though rotate==0 on frame 1, motion blur must still run!
        Filter rect(profile, "placebo.rect", "16 16 32 32");
        rect.set("halign", "center");
        rect.set("valign", "middle");
        rect.set("rotate", "0=45;1=0");
        rect.set("shutter_angle", 360.0);
        rect.set("samples", 9);
        rect.set_in_and_out(0, 1);

        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        mlt_frame_set_position(frame->get_frame(), 1);
        frame->set("consumer.rescale", "bilinear");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        // Center is opaque green
        QCOMPARE(int(pixelAt(img, w, 32, 32)[3]), 255);
        // Above unrotated top edge (32, 13): outside 0 deg square, inside 45 deg tip -> blurred!
        const uint8_t *tip = pixelAt(img, w, 32, 13);
        QVERIFY2(tip[3] > 20 && tip[3] < 220,
                 qPrintable(QString("Expected rotational blur at tip, got a=%1").arg(tip[3])));
        QVERIFY(tip[1] > 240);
    }

    void MotionBlurCooperatesWithPlaceboScale()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Translation-only motion blur (rotate == 0) with placebo.scale upstream:
        // placebo.scale must defer so placebo.rect renders motion blur with transparent borders.
        Filter rect(profile, "placebo.rect");
        rect.set("rect", "0=16 24 16 16;1=32 24 16 16");
        rect.set("distort", 1);
        rect.set("shutter_angle", 360.0);
        rect.set("samples", 9);
        rect.set_in_and_out(0, 1);

        Filter scale(profile, "placebo.scale");
        if (!scale.is_valid())
            QSKIP("placebo.scale unavailable (no published GPU)");

        auto frame = makeSolidFrame(128, 64, 0, 255, 0, 255);
        mlt_frame_set_position(frame->get_frame(), 1);
        frame->set("consumer.rescale", "nearest");
        scale.process(*frame);
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        QCOMPARE(frame->get_int("_placebo_rect_handled"), 1);
        // Outside is transparent (no opaque letterbox)
        QCOMPARE(int(pixelAt(img, w, 4, 4)[3]), 0);
        // Trail behind moving square is semi-transparent green
        const uint8_t *trail = pixelAt(img, w, 24, 32);
        QVERIFY(trail[3] > 60 && trail[3] < 200);
        QVERIFY(trail[1] > 240);
    }

    void MotionBlurTrailVisibleWhenRectOffscreen()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        // Frame 0: x=40..56 (onscreen). Frame 1: x=70..86 (completely offscreen right).
        // With shutter_angle=360, samples=9, trail extends back into [40, 64) and must not be culled.
        Filter rect(profile, "placebo.rect");
        rect.set("rect", "0=40 24 16 16;1=70 24 16 16");
        rect.set("shutter_angle", 360.0);
        rect.set("samples", 9);
        rect.set_in_and_out(0, 1);

        auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
        mlt_frame_set_position(frame->get_frame(), 1);
        frame->set("consumer.rescale", "nearest");
        rect.process(*frame);

        mlt_image_format fmt = mlt_image_rgba;
        int w = 64, h = 64;
        uint8_t *img = frame->get_image(fmt, w, h);
        if (!img || fmt != mlt_image_rgba)
            QSKIP("GPU rendering unavailable");

        const uint8_t *trail = pixelAt(img, w, 58, 32);
        QVERIFY2(trail[3] > 20 && trail[3] < 220,
                 qPrintable(QString("Expected visible blur trail near right edge, got a=%1")
                                .arg(trail[3])));
        QVERIFY(trail[1] > 240);
    }

    void MotionBlurDisabledWhenShutterOrSamplesOff()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        for (int mode = 0; mode < 2; mode++) {
            Filter rect(profile, "placebo.rect");
            rect.set("rect", "0=16 24 16 16;1=32 24 16 16");
            rect.set("shutter_angle", mode == 0 ? 0.0 : 360.0);
            rect.set("samples", mode == 0 ? 9 : 1);
            rect.set_in_and_out(0, 1);

            auto frame = makeSolidFrame(64, 64, 0, 255, 0, 255);
            mlt_frame_set_position(frame->get_frame(), 1);
            frame->set("consumer.rescale", "nearest");
            rect.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 64, h = 64;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img || fmt != mlt_image_rgba)
                QSKIP("GPU rendering unavailable");

            // Behind current rect must stay completely transparent (no blur)
            QCOMPARE(int(pixelAt(img, w, 24, 32)[3]), 0);
            // Inside current rect is opaque green
            QCOMPARE(int(pixelAt(img, w, 40, 32)[3]), 255);
            QVERIFY(pixelAt(img, w, 40, 32)[1] > 240);
        }
    }
};

QTEST_APPLESS_MAIN(TestPlaceboRect)

#include "test_placebo_rect.moc"
