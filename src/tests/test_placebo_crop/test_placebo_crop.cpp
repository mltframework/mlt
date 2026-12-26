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

#include <cstring>
#include <memory>

using namespace Mlt;

namespace {

// Make a 16x16 RGBA frame: red border (4px on left/right, 2px on top/bottom),
// green interior (x in [4, 12), y in [2, 14)).
std::unique_ptr<Frame> makeBorderedFrame(int w, int h)
{
    const int size = mlt_image_format_size(mlt_image_rgba, w, h, nullptr);
    auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
    if (!pixels)
        return nullptr;
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t *p = pixels + (y * w + x) * 4;
            const bool inside = x >= 4 && x < w - 4 && y >= 2 && y < h - 2;
            p[0] = inside ? 0 : 255;
            p[1] = inside ? 255 : 0;
            p[2] = 0;
            p[3] = 255;
        }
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
    frame->set("colorspace", 709);
    frame->set("color_trc", int(mlt_color_trc_bt709));
    return frame;
}

bool hasFilterService(Producer &producer, const char *service)
{
    for (int i = 0; i < producer.filter_count(); i++) {
        std::unique_ptr<Filter> f(producer.filter(i));
        if (f && f->get("mlt_service") && !std::strcmp(f->get("mlt_service"), service))
            return true;
    }
    return false;
}

bool hasLinkService(Chain &chain, const char *service)
{
    for (int i = 0; i < chain.link_count(); i++) {
        std::unique_ptr<Link> link(chain.link(i));
        if (link && link->get("mlt_service") && !std::strcmp(link->get("mlt_service"), service))
            return true;
    }
    return false;
}

} // namespace

class TestPlaceboCrop : public QObject
{
    Q_OBJECT
    Profile profile;

private Q_SLOTS:
    void initTestCase()
    {
        Repository *repo = Factory::init();
        QVERIFY(repo);
        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        if (!mlt_properties_exists(filters, "placebo.crop"))
            QSKIP("placebo.crop is unavailable");

        profile.set_width(16);
        profile.set_height(16);
        profile.set_progressive(1);
        profile.set_colorspace(709);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(1, 1);
        profile.set_explicit(1);
    }

    // Must run before any test that publishes a GPU context.
    void RequiresPublishedGpu()
    {
        // Before any placebo publisher runs, placebo.crop must fail init
        // so loader.ini and chain_normalizers.ini fall through to CPU crop:1.
        Filter cropBefore(profile, "placebo.crop");
        QVERIFY(!cropBefore.is_valid());

        Producer producer(profile, "loader", "color:red");
        QVERIFY(producer.is_valid());
        QVERIFY(!hasFilterService(producer, "placebo.crop"));
        QVERIFY(hasFilterService(producer, "crop"));

        Chain chain(profile);
        Producer source(profile, "color:red");
        chain.set_source(source);
        chain.attach_normalizers();
        QVERIFY(!hasLinkService(chain, "placebo.crop"));
        QVERIFY(hasLinkService(chain, "crop"));

        // Confirm no GPU context was created or published.
        Filter scaleAfter(profile, "placebo.scale");
        QVERIFY(!scaleAfter.is_valid());
    }

    void MetadataRegistered()
    {
        Repository *repo = Factory::init();
        std::unique_ptr<Properties> filterMeta(
            repo->metadata(mlt_service_filter_type, "placebo.crop"));
        QVERIFY(filterMeta && filterMeta->is_valid());
        QCOMPARE(QString::fromUtf8(filterMeta->get("identifier")), QStringLiteral("placebo.crop"));

        std::unique_ptr<Properties> linkMeta(repo->metadata(mlt_service_link_type, "placebo.crop"));
        QVERIFY(linkMeta && linkMeta->is_valid());
    }

    void PublishedGpuCropsWithCoreCrop()
    {
        // Another placebo service publishes the GPU context first.
        Filter renderer(profile, "placebo.render");
        QVERIFY(renderer.is_valid());

        Filter norm(profile, "placebo.crop");
        if (!norm.is_valid())
            QSKIP("No GPU available for libplacebo");

        // Loader and chain normalizers now attach placebo.crop instead of crop:1.
        Producer producer(profile, "loader", "color:red");
        QVERIFY(producer.is_valid());
        QVERIFY(hasFilterService(producer, "placebo.crop"));
        QVERIFY(!hasFilterService(producer, "crop"));

        Chain chain(profile);
        Producer source(profile, "color:red");
        chain.set_source(source);
        chain.attach_normalizers();
        QVERIFY(hasLinkService(chain, "placebo.crop"));
        QVERIFY(!hasLinkService(chain, "crop"));

        // Core crop drives the parameters for placebo.crop.
        Filter user(profile, "crop");
        QVERIFY(user.is_valid());
        user.set("left", 4);
        user.set("right", 4);
        user.set("top", 2);
        user.set("bottom", 2);

        // 1) RGBA output matches the cropped green interior.
        {
            std::unique_ptr<Frame> frame = makeBorderedFrame(16, 16);
            QVERIFY(frame);
            norm.process(*frame);
            user.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 16;
            int h = 16;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_rgba);
            QCOMPARE(w, 8);
            QCOMPARE(h, 12);
            for (int i = 0; i < w * h; i++) {
                QVERIFY2(img[i * 4 + 0] <= 2 && img[i * 4 + 1] >= 253 && img[i * 4 + 2] <= 2,
                         qPrintable(QString("pixel %1: %2,%3,%4")
                                        .arg(i)
                                        .arg(img[i * 4 + 0])
                                        .arg(img[i * 4 + 1])
                                        .arg(img[i * 4 + 2])));
            }
        }

        // 2) Private GPU format stays on the GPU.
        {
            std::unique_ptr<Frame> frame = makeBorderedFrame(16, 16);
            QVERIFY(frame);
            norm.process(*frame);
            user.process(*frame);

            mlt_image_format fmt = mlt_image_private;
            int w = 16;
            int h = 16;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_private);
            QCOMPARE(QString::fromUtf8(frame->get("mlt_image_private")), QStringLiteral("placebo"));
            QCOMPARE(w, 8);
            QCOMPARE(h, 12);
        }

        // 3) Without crop parameters, frame passes through unchanged.
        {
            std::unique_ptr<Frame> frame = makeBorderedFrame(16, 16);
            QVERIFY(frame);
            norm.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 16;
            int h = 16;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(w, 16);
            QCOMPARE(h, 16);
        }

        // 4) Straight alpha is preserved without compositing onto black.
        {
            const int w0 = 16, h0 = 16;
            const int size = mlt_image_format_size(mlt_image_rgba, w0, h0, nullptr);
            auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
            QVERIFY(pixels);
            for (int i = 0; i < w0 * h0; i++) {
                pixels[i * 4 + 0] = 200;
                pixels[i * 4 + 1] = 100;
                pixels[i * 4 + 2] = 50;
                pixels[i * 4 + 3] = 128;
            }
            mlt_frame raw = mlt_frame_init(nullptr);
            QVERIFY(raw);
            Frame frame(raw);
            mlt_frame_close(raw);
            QCOMPARE(mlt_frame_set_image(frame.get_frame(), pixels, size, mlt_pool_release), 0);
            frame.set("format", int(mlt_image_rgba));
            frame.set("width", w0);
            frame.set("height", h0);
            frame.set("meta.media.width", w0);
            frame.set("meta.media.height", h0);
            frame.set("colorspace", 709);
            frame.set("color_trc", int(mlt_color_trc_bt709));

            norm.process(frame);
            user.process(frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = w0, h = h0;
            uint8_t *img = frame.get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(w, 8);
            QCOMPARE(h, 12);
            QVERIFY2(qAbs(int(img[0]) - 200) <= 2 && qAbs(int(img[1]) - 100) <= 2
                         && qAbs(int(img[2]) - 50) <= 2 && qAbs(int(img[3]) - 128) <= 2,
                     qPrintable(
                         QString("rgba=%1,%2,%3,%4").arg(img[0]).arg(img[1]).arg(img[2]).arg(img[3])));
        }

        // 5) Odd top flips top_field_first; negative crop values are clamped to 0.
        {
            std::unique_ptr<Frame> frame = makeBorderedFrame(16, 16);
            QVERIFY(frame);
            frame->set("top_field_first", 1);
            frame->set("crop.left", -4);
            frame->set("crop.right", 0);
            frame->set("crop.top", 3);
            frame->set("crop.bottom", 1);
            frame->set("crop.original_width", 16);
            frame->set("crop.original_height", 16);
            norm.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 16, h = 16;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(w, 16);
            QCOMPARE(h, 12);
            QCOMPARE(frame->get_int("top_field_first"), 0);
        }

        // 6) Scaled-down upstream delivery scales vertical crop without adding
        // horizontal crop on an odd-width image.
        {
            std::unique_ptr<Frame> frame = makeBorderedFrame(15, 16);
            QVERIFY(frame);
            frame->set("crop.left", 0);
            frame->set("crop.right", 0);
            frame->set("crop.top", 4);
            frame->set("crop.bottom", 4);
            frame->set("crop.original_width", 30);
            frame->set("crop.original_height", 32);
            norm.process(*frame);

            mlt_image_format fmt = mlt_image_rgba;
            int w = 15, h = 16;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(w, 15);
            QCOMPARE(h, 12);
        }

        // 7) rgba64 output preserves 16-bit precision.
        {
            const int w0 = 16, h0 = 16;
            const int size = mlt_image_format_size(mlt_image_rgba64, w0, h0, nullptr);
            auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
            QVERIFY(pixels);
            const uint16_t val[4] = {12345, 23456, 34567, 65535};
            for (int i = 0; i < w0 * h0; i++)
                std::memcpy(pixels + i * 8, val, sizeof(val));
            mlt_frame raw = mlt_frame_init(nullptr);
            QVERIFY(raw);
            Frame frame(raw);
            mlt_frame_close(raw);
            QCOMPARE(mlt_frame_set_image(frame.get_frame(), pixels, size, mlt_pool_release), 0);
            frame.set("format", int(mlt_image_rgba64));
            frame.set("width", w0);
            frame.set("height", h0);
            frame.set("meta.media.width", w0);
            frame.set("meta.media.height", h0);
            frame.set("colorspace", 709);
            frame.set("color_trc", int(mlt_color_trc_bt709));

            norm.process(frame);
            user.process(frame);

            mlt_image_format fmt = mlt_image_rgba64;
            int w = w0, h = h0;
            uint8_t *img = frame.get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_rgba64);
            QCOMPARE(w, 8);
            QCOMPARE(h, 12);
            uint16_t out[4];
            std::memcpy(out, img, sizeof(out));
            for (int c = 0; c < 4; c++)
                QVERIFY2(qAbs(int(out[c]) - int(val[c])) <= 8,
                         qPrintable(
                             QString("ch %1: %2 expected %3").arg(c).arg(out[c]).arg(val[c])));
        }
    }
};

QTEST_APPLESS_MAIN(TestPlaceboCrop)

#include "test_placebo_crop.moc"
