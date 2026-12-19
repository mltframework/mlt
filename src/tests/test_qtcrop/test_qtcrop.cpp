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
 * License along with this library; if not, see
 * <http://www.gnu.org/licenses/>.
 */

#include <framework/mlt.h>
#include <mlt++/Mlt.h>
#include <QtTest>

using namespace Mlt;

namespace {

struct AlphaCapture
{
    int did = 0;
    int exists = 0;
    int value = 0;
};

struct RgbaSource
{
    int width;
    int height;
    AlphaCapture *capture;
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

int rgbaSquare(mlt_frame frame,
               uint8_t **image,
               mlt_image_format *format,
               int *width,
               int *height,
               int writable)
{
    Q_UNUSED(writable)
    auto *spec = (RgbaSource *) mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame),
                                                        "rgba_source",
                                                        NULL);
    if (!spec || spec->width < 1 || spec->height < 1)
        return 1;
    if (spec->capture) {
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        spec->capture->did = 1;
        spec->capture->exists = mlt_properties_exists(properties, "resize_alpha");
        spec->capture->value = mlt_properties_get_int(properties, "resize_alpha");
    }
    const int size = spec->width * spec->height * 4;
    uint8_t *buffer = (uint8_t *) mlt_pool_alloc(size);
    if (!buffer)
        return 1;
    for (int i = 0; i < spec->width * spec->height; ++i) {
        uint8_t *pixel = buffer + 4 * i;
        pixel[0] = spec->r;
        pixel[1] = spec->g;
        pixel[2] = spec->b;
        pixel[3] = spec->a;
    }
    mlt_frame_set_image(frame, buffer, size, mlt_pool_release);
    *image = buffer;
    *format = mlt_image_rgba;
    *width = spec->width;
    *height = spec->height;
    return 0;
}

} // namespace

class TestQtCrop : public QObject
{
    Q_OBJECT

public:
    TestQtCrop() { Factory::init(); }

private:
    // Square transparent picture inside a wider frame, then the real qtcrop filter.
    // Returns false when qtcrop is not built or the frame cannot be rendered.
    bool renderInside(int inside, AlphaCapture *capture, uint8_t **image, int *width, int *height)
    {
        Profile profile;
        profile.set_width(32);
        profile.set_height(16);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(2, 1);
        profile.set_progressive(1);
        profile.set_explicit(1);

        mlt_frame frame = mlt_frame_init(NULL);
        if (!frame)
            return false;
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set_int(properties, "meta.media.width", 16);
        mlt_properties_set_int(properties, "meta.media.height", 16);
        mlt_properties_set_double(properties, "aspect_ratio", 1.0);

        RgbaSource spec = {16, 16, capture};
        mlt_properties_set_data(properties, "rgba_source", &spec, 0, NULL, NULL);
        mlt_frame_push_get_image(frame, rgbaSquare);

        Filter resize(profile, "resize", NULL);
        if (!resize.is_valid()) {
            mlt_frame_close(frame);
            return false;
        }
        Filter crop(profile, "qtcrop", NULL);
        if (!crop.is_valid()) {
            mlt_frame_close(frame);
            return false;
        }
        crop.set("rect", "25%/25%:50%x50%");
        crop.set("color", "#ff0000ff");
        crop.set("inside", inside);
        mlt_filter_process(resize.get_filter(), frame);
        mlt_filter_process(crop.get_filter(), frame);

        if (m_heldFrame)
            mlt_frame_close(m_heldFrame);
        m_heldFrame = frame;

        mlt_image_format format = mlt_image_rgba;
        *width = 32;
        *height = 16;
        const int error = mlt_frame_get_image(frame, image, &format, width, height, 0);
        if (error != 0 || format != mlt_image_rgba)
            return false;
        return !QTest::currentTestFailed();
    }

    mlt_frame m_heldFrame = NULL;

private Q_SLOTS:
    void cleanup()
    {
        if (m_heldFrame) {
            mlt_frame_close(m_heldFrame);
            m_heldFrame = NULL;
        }
    }

    void resizeAlphaIsTransparentOnlyWhenInside()
    {
        Profile profile;
        Filter probe(profile, "qtcrop", NULL);
        if (!probe.is_valid())
            QSKIP("qtcrop is unavailable");
        for (int inside : {0, 1}) {
            AlphaCapture capture;
            uint8_t *image = NULL;
            int width = 0, height = 0;
            QVERIFY(renderInside(inside, &capture, &image, &width, &height));
            QVERIFY2(capture.did, "producer get_image did not run");
            QCOMPARE(capture.exists, 1);
            QCOMPARE(capture.value, inside ? 0 : 255);
        }
    }

    void insideCropDropsOpaqueSideBars()
    {
        Profile profile;
        Filter probe(profile, "qtcrop", NULL);
        if (!probe.is_valid())
            QSKIP("qtcrop is unavailable");
        AlphaCapture capture;
        uint8_t *image = NULL;
        int width = 0, height = 0;
        QVERIFY(renderInside(1, &capture, &image, &width, &height));
        QVERIFY(image);
        QCOMPARE(width, 32);
        QCOMPARE(height, 16);
        const uint8_t *side = image;
        const uint8_t *center = image + 4 * (8 * width + 16);
        QCOMPARE(int(side[3]), 0);
        QCOMPARE(int(center[0]), 0);
        QCOMPARE(int(center[1]), 0);
        QCOMPARE(int(center[2]), 255);
        QCOMPARE(int(center[3]), 255);
    }

    // Full-size frame, then qtcrop. No resize, so the shape pixels are the filter's.
    // Source color defaults to transparent. Padding defaults to opaque blue.
    bool renderShape(const char *rect,
                     double radius,
                     uint8_t **image,
                     int *width,
                     int *height,
                     const char *color = "#ff0000ff",
                     uint8_t sr = 0,
                     uint8_t sg = 0,
                     uint8_t sb = 0,
                     uint8_t sa = 0)
    {
        Profile profile;
        profile.set_width(64);
        profile.set_height(64);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(1, 1);
        profile.set_progressive(1);
        profile.set_explicit(1);

        mlt_frame frame = mlt_frame_init(NULL);
        if (!frame)
            return false;
        mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
        mlt_properties_set_int(properties, "meta.media.width", 64);
        mlt_properties_set_int(properties, "meta.media.height", 64);
        mlt_properties_set_double(properties, "aspect_ratio", 1.0);

        RgbaSource spec = {64, 64, NULL, sr, sg, sb, sa};
        mlt_properties_set_data(properties, "rgba_source", &spec, 0, NULL, NULL);
        mlt_frame_push_get_image(frame, rgbaSquare);

        Filter crop(profile, "qtcrop", NULL);
        if (!crop.is_valid()) {
            mlt_frame_close(frame);
            return false;
        }
        crop.set("circle", 1);
        crop.set("rect", rect);
        crop.set("radius", radius);
        crop.set("color", color);
        crop.set("inside", 1);
        mlt_filter_process(crop.get_filter(), frame);

        if (m_heldFrame)
            mlt_frame_close(m_heldFrame);
        m_heldFrame = frame;

        mlt_image_format format = mlt_image_rgba;
        *width = 64;
        *height = 64;
        const int error = mlt_frame_get_image(frame, image, &format, width, height, 0);
        if (error != 0 || format != mlt_image_rgba)
            return false;
        return !QTest::currentTestFailed();
    }

    static const uint8_t *pixel(const uint8_t *image, int width, int x, int y)
    {
        return image + 4 * (y * width + x);
    }

    void circleUsesRectCenter()
    {
        Profile profile;
        Filter probe(profile, "qtcrop", NULL);
        if (!probe.is_valid())
            QSKIP("qtcrop is unavailable");

        uint8_t *image = NULL;
        int width = 0, height = 0;
        // Default full-frame rect stays centered. Radius is a fraction of half the diagonal.
        QVERIFY(renderShape("0%/0%:100%x100%", 0.2, &image, &width, &height));
        QCOMPARE(width, 64);
        QCOMPARE(height, 64);
        const uint8_t *center = pixel(image, width, 32, 32);
        const uint8_t *corner = pixel(image, width, 0, 0);
        QCOMPARE(int(center[2]), 255);
        QCOMPARE(int(center[3]), 255);
        QCOMPARE(int(corner[3]), 0);

        // A zero-size rect uses x, y as the center, not the frame center.
        QVERIFY(renderShape("75%/25%:0%x0%", 0.2, &image, &width, &height));
        const uint8_t *atPoint = pixel(image, width, 48, 16);
        const uint8_t *frameCenter = pixel(image, width, 32, 32);
        QCOMPARE(int(atPoint[2]), 255);
        QCOMPARE(int(atPoint[3]), 255);
        QCOMPARE(int(frameCenter[3]), 0);
    }

    void negativeRadiusDrawsEllipse()
    {
        Profile profile;
        Filter probe(profile, "qtcrop", NULL);
        if (!probe.is_valid())
            QSKIP("qtcrop is unavailable");

        uint8_t *image = NULL;
        int width = 0, height = 0;
        // 25%/25%:50%x50% is the box from (16,16) to (48,48).
        QVERIFY(renderShape("25%/25%:50%x50%", -1.0, &image, &width, &height));
        const uint8_t *inside = pixel(image, width, 32, 32);
        const uint8_t *outsideBox = pixel(image, width, 4, 4);
        const uint8_t *boxCorner = pixel(image, width, 18, 18);
        QCOMPARE(int(inside[2]), 255);
        QCOMPARE(int(inside[3]), 255);
        QCOMPARE(int(outsideBox[3]), 0);
        QCOMPARE(int(boxCorner[3]), 0);
    }

    void insideKeepsOpaqueSourceOutsideShape()
    {
        Profile profile;
        Filter probe(profile, "qtcrop", NULL);
        if (!probe.is_valid())
            QSKIP("qtcrop is unavailable");

        uint8_t *image = NULL;
        int width = 0, height = 0;
        // Opaque green source and half-transparent blue padding (#AARRGGBB).
        // Source mode writes that padding inside the circle. SourceOver would
        // blend it to opaque cyan and hide the alpha.
        QVERIFY(
            renderShape("0%/0%:100%x100%", 0.2, &image, &width, &height, "#800000ff", 0, 255, 0, 255));
        const uint8_t *insidePx = pixel(image, width, 32, 32);
        const uint8_t *outsidePx = pixel(image, width, 0, 0);
        QCOMPARE(int(insidePx[0]), 0);
        QCOMPARE(int(insidePx[1]), 0);
        QCOMPARE(int(insidePx[2]), 255);
        QCOMPARE(int(insidePx[3]), 128);
        QCOMPARE(int(outsidePx[0]), 0);
        QCOMPARE(int(outsidePx[1]), 255);
        QCOMPARE(int(outsidePx[2]), 0);
        QCOMPARE(int(outsidePx[3]), 255);
    }
};

QTEST_APPLESS_MAIN(TestQtCrop)

#include "test_qtcrop.moc"
