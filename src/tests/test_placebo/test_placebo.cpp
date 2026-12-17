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

#include <framework/mlt.h>
#include <framework/mlt_vulkan_export.h>
#include <mlt++/Mlt.h>
#include <QtTest>

#include <cstring>
#include <memory>
#include <optional>
#include <vector>

struct Rgba64Px
{
    uint16_t r;
    uint16_t g;
    uint16_t b;
    uint16_t a;
};

static Rgba64Px rgba64Center(const uint8_t *image, int width, int height)
{
    Rgba64Px px;
    const int offset = 8 * ((height / 2) * width + (width / 2));
    memcpy(&px, image + offset, sizeof(px));
    return px;
}

static int channelDelta(int actual, int expected)
{
    int delta = actual - expected;
    return delta < 0 ? -delta : delta;
}

using namespace Mlt;

class TestPlacebo : public QObject
{
    Q_OBJECT
    Profile profile;
    std::unique_ptr<Filter> renderer;
    bool gpuAvailable = false;

private Q_SLOTS:
    void initTestCase()
    {
        Factory::init();
        profile.set_width(8);
        profile.set_height(8);
        profile.set_progressive(1);
        profile.set_colorspace(709);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(1, 1);
        profile.set_explicit(1);
        renderer = std::make_unique<Filter>(profile, "placebo.render");
        QVERIFY(renderer->is_valid());
        // scale's factory returns NULL until a placebo service has published a device.
        Filter scale(profile, "placebo.scale");
        gpuAvailable = scale.is_valid();
    }

    void CpuRoundTrip_data()
    {
        QTest::addColumn<int>("imageFormat");
        QTest::addColumn<int>("transfer");
        for (auto format : {mlt_image_rgba, mlt_image_rgba64}) {
            for (auto transfer :
                 {mlt_color_trc_bt709, mlt_color_trc_linear, mlt_color_trc_smpte2084})
                QTest::newRow(qPrintable(QString("%1-%2").arg(format).arg(transfer)))
                    << int(format) << int(transfer);
        }
    }

    void CpuRoundTrip()
    {
        QFETCH(int, imageFormat);
        QFETCH(int, transfer);
        auto format = static_cast<mlt_image_format>(imageFormat);
        const int size = mlt_image_format_size(format, 8, 8, nullptr);
        auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
        QVERIFY(pixels);
        QByteArray expected(size, '\0');
        for (int i = 0; i < 64; i++) {
            if (format == mlt_image_rgba64) {
                const uint16_t rgba[] = {12345, 23456, 34567, 65535};
                memcpy(expected.data() + 8 * i, rgba, sizeof(rgba));
            } else {
                const uint8_t rgba[] = {48, 96, 144, 255};
                memcpy(expected.data() + 4 * i, rgba, sizeof(rgba));
            }
        }
        memcpy(pixels, expected.constData(), size);
        mlt_frame raw = mlt_frame_init(nullptr);
        if (!raw) {
            mlt_pool_release(pixels);
            QFAIL("Failed to allocate frame");
        }
        Frame frame(raw);
        mlt_frame_close(raw);
        if (mlt_frame_set_image(frame.get_frame(), pixels, size, mlt_pool_release)) {
            mlt_pool_release(pixels);
            QFAIL("Failed to install CPU image");
        }
        frame.set("format", imageFormat);
        frame.set("width", 8);
        frame.set("height", 8);
        frame.set("colorspace", 709);
        frame.set("color_trc", transfer);
        renderer->process(frame);
        int width = 8;
        int height = 8;
        uint8_t *output = frame.get_image(format, width, height);
        QVERIFY(output);
        QCOMPARE(int(format), imageFormat);
        QCOMPARE(frame.get_int("test_image"), 0);
        QCOMPARE(width, 8);
        QCOMPARE(height, 8);
        QCOMPARE(mlt_image_color_trc_id(frame.get("color_trc")), transfer);
        for (int i = 0; i < size; i += format == mlt_image_rgba64 ? 2 : 1) {
            if (format == mlt_image_rgba64) {
                uint16_t actual, wanted;
                memcpy(&actual, output + i, 2);
                memcpy(&wanted, expected.constData() + i, 2);
                QVERIFY2(qAbs(int(actual) - int(wanted)) <= 4,
                         qPrintable(
                             QString("offset %1: %2 expected %3").arg(i).arg(actual).arg(wanted)));
            } else {
                QVERIFY(qAbs(int(output[i]) - int(static_cast<uint8_t>(expected[i]))) <= 1);
            }
        }
    }

    void FrameSequence_data()
    {
        QTest::addColumn<int>("imageFormat");
        QTest::addColumn<bool>("overlap");
        for (bool overlap : {false, true}) {
            QTest::newRow(overlap ? "private-overlapping" : "private-sequential")
                << int(mlt_image_private) << overlap;
            QTest::newRow(overlap ? "vulkan-overlapping" : "vulkan-sequential")
                << int(mlt_image_vulkan) << overlap;
        }
    }

    // Frames of different colors keep their own content whether or not their
    // textures were recycled from earlier frames or are alive at the same time.
    void FrameSequence()
    {
        QFETCH(int, imageFormat);
        QFETCH(bool, overlap);
        if (imageFormat == mlt_image_vulkan
            && !mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        const char *colors[] = {"#ff0000", "#00ff00", "#0000ff"};
        std::vector<std::unique_ptr<Frame>> frames;
        for (int i = 0; i < 9; i++) {
            if (!overlap)
                frames.clear(); // closing a frame returns its texture for the next one
            std::unique_ptr<Frame> frame
                = renderedColorFrame(colors[i % 3], 8, 8, mlt_image_format(imageFormat));
            QVERIFY(frame);
            if (!overlap)
                QCOMPARE(centerChannel(*frame, 8, 8), i % 3);
            frames.push_back(std::move(frame));
            if (overlap && frames.size() == 3) {
                for (int j = 0; j < 3; j++)
                    QCOMPARE(centerChannel(*frames[j], 8, 8), j);
                frames.clear();
            }
        }
    }

    // More distinct sizes than the renderer cache holds, twice, so entries are
    // evicted and then created again.
    void RendererCacheEviction()
    {
        for (int pass = 0; pass < 2; pass++) {
            for (int i = 0; i < 24; i++) {
                int width = 16 + 2 * i;
                int height = 8 + i;
                std::unique_ptr<Frame> frame
                    = renderedColorFrame("#00ff00", width, height, mlt_image_private);
                QVERIFY(frame);
                QCOMPARE(centerChannel(*frame, width, height), 1);
            }
        }
    }

    void ScaleIdentity_data()
    {
        QTest::addColumn<int>("outWidth");
        QTest::addColumn<int>("outHeight");
        QTest::addColumn<double>("aspect");
        QTest::addColumn<bool>("crop");
        QTest::addColumn<int>("inputFormat");
        QTest::addColumn<int>("requestedFormat");
        QTest::addColumn<bool>("passThrough");
        QTest::newRow("identity") << 8 << 8 << 1.0 << false << int(mlt_image_vulkan)
                                  << int(mlt_image_vulkan) << true;
        QTest::newRow("private-identity")
            << 8 << 8 << 1.0 << false << int(mlt_image_private) << int(mlt_image_private) << true;
        QTest::newRow("resize") << 4 << 4 << 1.0 << false << int(mlt_image_vulkan)
                                << int(mlt_image_vulkan) << false;
        QTest::newRow("letterbox")
            << 8 << 8 << 2.0 << false << int(mlt_image_vulkan) << int(mlt_image_vulkan) << false;
        QTest::newRow("crop") << 8 << 8 << 1.0 << true << int(mlt_image_vulkan)
                              << int(mlt_image_vulkan) << false;
        QTest::newRow("cpu-format")
            << 8 << 8 << 1.0 << false << int(mlt_image_vulkan) << int(mlt_image_rgba) << false;
    }

    void ScaleIdentity()
    {
        QFETCH(int, outWidth);
        QFETCH(int, outHeight);
        QFETCH(double, aspect);
        QFETCH(bool, crop);
        QFETCH(int, inputFormat);
        QFETCH(int, requestedFormat);
        QFETCH(bool, passThrough);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Filter scale(profile, "placebo.scale");
        QVERIFY(scale.is_valid());
        Producer producer(profile, "color", "#ff0000");
        QVERIFY(producer.is_valid());
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        mlt_image_format format = static_cast<mlt_image_format>(inputFormat);
        int width = 8;
        int height = 8;
        uint8_t *input = frame->get_image(format, width, height);
        QVERIFY(input);
        QCOMPARE(int(format), inputFormat);
        if (crop)
            reinterpret_cast<mlt_vulkan_image *>(input)->crop_left = 1;
        frame->set("meta.media.width", 8);
        frame->set("meta.media.height", 8);
        frame->set("consumer.rescale", "bilinear");
        mlt_frame_set_aspect_ratio(frame->get_frame(), aspect);
        scale.process(*frame);

        format = static_cast<mlt_image_format>(requestedFormat);
        width = outWidth;
        height = outHeight;
        uint8_t *output = frame->get_image(format, width, height);
        QVERIFY(output);
        QCOMPARE(int(format), requestedFormat);
        QCOMPARE(width, outWidth);
        QCOMPARE(height, outHeight);
        QCOMPARE(output == input, passThrough);
        if (aspect != 1.0) {
            QCOMPARE(mlt_frame_get_aspect_ratio(frame->get_frame()), 1.0);
            renderer->process(*frame);
            format = mlt_image_rgba;
            output = frame->get_image(format, width, height);
            QVERIFY(output);
            QCOMPARE(format, mlt_image_rgba);
            QVERIFY(output[0] < 4 && output[1] < 4 && output[2] < 4);
            int center = 4 * (4 * width + 4);
            QVERIFY(output[center] > 200 && output[center + 1] < 20 && output[center + 2] < 20);
        }
    }

    void VulkanSampleDepth_data()
    {
        QTest::addColumn<int>("depth");
        for (int depth : {8, 10, 12, 16})
            QTest::newRow(qPrintable(QString::number(depth))) << depth;
    }

    void VulkanSampleDepth()
    {
        QFETCH(int, depth);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");
        Filter scale(profile, "avfilter.scale_vulkan");
        if (!scale.is_valid())
            QSKIP("FFmpeg's Vulkan scaler is unavailable");
        scale.set("av.format", "rgba64le");
        scale.set("av.w", 8);
        scale.set("av.h", 8);
        scale.set("av.scaler", "nearest");

        int reference = 0;
        for (bool adjustDepth : {false, true}) {
            Producer producer(profile, "color", "#7f7f7f");
            QVERIFY(producer.is_valid());
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("color_trc", "bt709");
            renderer->process(*frame);
            scale.process(*frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            uint8_t *bytes = frame->get_image(format, width, height);
            QVERIFY(bytes);
            QCOMPARE(format, mlt_image_vulkan);
            auto *image = reinterpret_cast<mlt_vulkan_image *>(bytes);
            QCOMPARE(image->bit_depth, 16);
            image->alpha = 0;
            if (adjustDepth) {
                image->bit_depth = depth;
                image->bit_shift = 16 - depth;
            }
            renderer->process(*frame);
            format = mlt_image_rgba64;
            bytes = frame->get_image(format, width, height);
            QVERIFY(bytes);
            QCOMPARE(format, mlt_image_rgba64);
            QCOMPARE(frame->get_int("test_image"), 0);
            uint16_t rgba[4];
            memcpy(rgba, bytes + 8 * (3 * width + 3), sizeof(rgba));
            if (!adjustDepth) {
                reference = rgba[0];
                QVERIFY(reference > 30000 && reference < 35000);
                continue;
            }
            const int expected = qRound(double(reference) * 65535
                                        / (((1 << depth) - 1) * (1 << (16 - depth))));
            for (int component = 0; component < 3; component++)
                QVERIFY2(qAbs(int(rgba[component]) - expected) <= 4,
                         qPrintable(QString("depth %1 component %2: %3 expected %4")
                                        .arg(depth)
                                        .arg(component)
                                        .arg(rgba[component])
                                        .arg(expected)));
        }
    }

    void CpuFilterAboveGpuReturnsVulkan()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");
        Filter brightness(profile, "brightness");
        QVERIFY(brightness.is_valid());
        brightness.set("level", 0.5);
        Producer producer(profile, "color", "#7f7f7f");
        QVERIFY(producer.is_valid());
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        // The CPU filter runs first and leaves rgba, which is then converted
        // to the requested Vulkan image. Preview consumers import that VkImage.
        brightness.process(*frame);
        mlt_image_format format = mlt_image_vulkan;
        int width = 8;
        int height = 8;
        uint8_t *bytes = frame->get_image(format, width, height);
        QVERIFY(bytes);
        QCOMPARE(format, mlt_image_vulkan);
        QCOMPARE(frame->get_int("test_image"), 0);
        auto *image = reinterpret_cast<mlt_vulkan_image *>(bytes);
        QVERIFY(image->nb_planes >= 1);
        QCOMPARE(image->width, 8);
        QCOMPARE(image->height, 8);
    }

    // An importer reports its side and its drawn generations, and the module
    // keeps the state: renders arm only attached sides, and a detached module
    // hands back the last picture without rendering.
    void ExportApiTracksSides()
    {
        auto *props = static_cast<mlt_properties>(
            mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr));
        if (!props)
            QSKIP("The published placebo backend is not Vulkan");
        auto *api = static_cast<const mlt_vulkan_export_api *>(
            mlt_properties_get_data(props, "export_api", nullptr));
        if (!api)
            QSKIP("This libplacebo has no scRGB, so there is no display export");
        QVERIFY(api->size >= int(sizeof(mlt_vulkan_export_api)));

        Producer producer(profile, "color", "#7f7f7f");
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        mlt_image_format format = mlt_image_vulkan;
        int width = 8;
        int height = 8;
        auto *image = reinterpret_cast<mlt_vulkan_image *>(frame->get_image(format, width, height));
        QVERIFY(image);

        mlt_vulkan_export_params params{};
        params.size = sizeof(params);
        mlt_vulkan_export_desc none{};
        none.size = sizeof(none);
        // Nothing attached and nothing rendered yet: no picture, nothing signaled.
        QCOMPARE(api->render(image, &params, &none), 0);
        QCOMPARE(none.generation, 0);

        api->attach(0);
        mlt_vulkan_export_desc desc{};
        desc.size = sizeof(desc);
        if (api->render(image, &params, &desc) != 0) {
            api->detach(0);
            QSKIP("This Vulkan device cannot export images and semaphores");
        }
        QVERIFY(desc.generation > 0);
        QCOMPARE(desc.width, 8);
        QCOMPARE(desc.height, 8);
        QVERIFY(desc.memory);
        QCOMPARE(desc.side[0].armed, 1);
        QCOMPARE(desc.side[1].armed, 0);
        QVERIFY(desc.side[0].ready && desc.side[0].done);

        QCOMPARE(api->seen(0, desc.slot), 0);
        api->submitted(0, desc.slot, desc.generation);
        QCOMPARE(api->seen(0, desc.slot), desc.generation);
        api->submitted(0, desc.slot, desc.generation - 1); // never goes back
        QCOMPARE(api->seen(0, desc.slot), desc.generation);
        QCOMPARE(api->seen(1, desc.slot), 0);

        api->detach(0);
        mlt_vulkan_export_desc last{};
        last.size = sizeof(last);
        QCOMPARE(api->render(image, &params, &last), 0);
        QCOMPARE(last.generation, desc.generation);
        QCOMPARE(last.slot, desc.slot);

        // A caller built against a header whose desc ends after generation gets
        // those fields and nothing is written past them.
        struct
        {
            mlt_vulkan_export_desc whole;
            int guard;
        } padded{};
        padded.whole.size = offsetof(mlt_vulkan_export_desc, generation) + sizeof(int);
        padded.guard = 0x5a5a5a5a;
        QCOMPARE(api->render(image, &params, &padded.whole), 0);
        QCOMPARE(padded.whole.generation, desc.generation);
        QCOMPARE(padded.whole.width, 8);
        QCOMPARE(padded.whole.memory_size, uint64_t(0));
        QCOMPARE(padded.guard, 0x5a5a5a5a);
    }

    void ExportApiSwapsDimensionsForRotatedFrame()
    {
        auto *props = static_cast<mlt_properties>(
            mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr));
        if (!props)
            QSKIP("The published placebo backend is not Vulkan");
        auto *api = static_cast<const mlt_vulkan_export_api *>(
            mlt_properties_get_data(props, "export_api", nullptr));
        if (!api)
            QSKIP("This libplacebo has no scRGB, so there is no display export");

        Producer producer(profile, "color", "#ff0000");
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        mlt_image_format format = mlt_image_vulkan;
        int width = 8;
        int height = 4;
        auto *image = reinterpret_cast<mlt_vulkan_image *>(frame->get_image(format, width, height));
        QVERIFY(image);
        QCOMPARE(image->width, 8);
        QCOMPARE(image->height, 4);
        image->rotation = 90;

        mlt_vulkan_export_params params{};
        params.size = sizeof(params);
        mlt_vulkan_export_desc desc{};
        desc.size = sizeof(desc);
        api->attach(0);
        const int err = api->render(image, &params, &desc);
        if (err == 0 && desc.generation > 0)
            api->submitted(0, desc.slot, desc.generation);
        api->detach(0);
        if (err != 0)
            QSKIP("This Vulkan device cannot export images and semaphores");
        QCOMPARE(desc.width, 4);
        QCOMPARE(desc.height, 8);
    }

    void LinkAvfilterScaleVulkan()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");
        Link scale("avfilter.scale_vulkan");
        if (!scale.is_valid())
            QSKIP("avfilter.scale_vulkan link is unavailable");
        scale.set("av.w", 16);
        scale.set("av.h", 12);
        scale.set("av.scaler", "nearest");

        Filter render(profile, "placebo.render");
        QVERIFY(render.is_valid());
        Producer producer(profile, "color", "#ff0000");
        QVERIFY(producer.is_valid());
        QCOMPARE(producer.attach(render), 0);
        Chain chain(profile);
        QVERIFY(chain.is_valid());
        chain.set_source(producer);
        QCOMPARE(chain.attach(scale), 0);

        std::unique_ptr<Frame> frame(chain.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        mlt_image_format format = mlt_image_vulkan;
        int width = 8;
        int height = 8;
        uint8_t *bytes = frame->get_image(format, width, height);
        QVERIFY(bytes);
        QCOMPARE(format, mlt_image_vulkan);
        QCOMPARE(width, 16);
        QCOMPARE(height, 12);
        auto *image = reinterpret_cast<mlt_vulkan_image *>(bytes);
        QCOMPARE(image->width, 16);
        QCOMPARE(image->height, 12);

        format = mlt_image_rgba;
        bytes = frame->get_image(format, width, height);
        QVERIFY(bytes);
        QCOMPARE(format, mlt_image_rgba);
        const uint8_t *center = bytes + 4 * (6 * width + 8);
        QVERIFY2(center[0] > 200 && center[1] < 20 && center[2] < 20,
                 qPrintable(QString("scaled pixel (%1,%2,%3,%4)")
                                .arg(center[0])
                                .arg(center[1])
                                .arg(center[2])
                                .arg(center[3])));
    }

    void RenderAndShaderPreserveStraightAlpha()
    {
        static const char *kPassThroughHook = "//!HOOK MAIN\n"
                                              "//!BIND HOOKED\n"
                                              "vec4 hook() { return HOOKED_tex(HOOKED_pos); }\n";

        Filter shader(profile, "placebo.shader");
        QVERIFY(shader.is_valid());
        shader.set("shader_text", kPassThroughHook);

        for (const char *mode : {"render", "shader"}) {
            Producer producer(profile, "color", "0xff000080");
            QVERIFY(producer.is_valid());
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("color_trc", "bt709");
            if (!qstrcmp(mode, "render"))
                renderer->process(*frame);
            else
                shader.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 8;
            int height = 8;
            const uint8_t *rgba = frame->get_image(format, width, height);
            QVERIFY(rgba);
            QCOMPARE(format, mlt_image_rgba);
            const uint8_t *px = rgba + 4 * (4 * width + 4);
            QVERIFY2(qAbs(int(px[3]) - 128) <= 2,
                     qPrintable(QString("%1 alpha became %2 (rgba %3,%4,%5,%6)")
                                    .arg(mode)
                                    .arg(px[3])
                                    .arg(px[0])
                                    .arg(px[1])
                                    .arg(px[2])
                                    .arg(px[3])));
            QVERIFY2(px[0] >= 250 && px[1] <= 4 && px[2] <= 4,
                     qPrintable(QString("%1 straight red became (%2,%3,%4,%5)")
                                    .arg(mode)
                                    .arg(px[0])
                                    .arg(px[1])
                                    .arg(px[2])
                                    .arg(px[3])));
        }
    }

    void LinearHdrRoundTrip_data() { addHdrTransfers(); }

    // Linear light has no peak or black level of its own. A trip through it
    // must not tone map an HDR frame down to SDR white or lift its blacks.
    void LinearHdrRoundTrip()
    {
        QFETCH(QString, transfer);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        QVector<uint16_t> expected;
        for (int i = 0; i < 64; i++) {
            // Alternate 16-bit code values 6000 (about 9% signal, near black)
            // and 50000 (about 76% signal). For HLG and PQ the bright one is
            // above SDR white, so tone mapping it down to SDR would show.
            expected << (i % 2 ? 50000 : 6000);
        }
        std::unique_ptr<Frame> frame = greyFrame(transfer, expected);
        QVERIFY(frame);

        // A 400 code tolerance (about 0.6% of 65535) covers the precision lost
        // in half-float linear light. Lifted blacks or clipped highlights miss
        // by thousands.
        const QVector<uint16_t> actual = grade(*frame, {"linear", transfer});
        QVERIFY(!actual.isEmpty());
        for (int i = 0; i < 64; i++) {
            QVERIFY2(qAbs(int(actual[i]) - int(expected[i])) <= 400,
                     qPrintable(
                         QString("pixel %1: %2 expected %3").arg(i).arg(actual[i]).arg(expected[i])));
        }
    }

    void LinearHdrToSdr_data() { addHdrTransfers(); }

    // Going to SDR through linear light must tone map the highlights the way a
    // direct conversion does, not clip them at SDR white.
    void LinearHdrToSdr()
    {
        QFETCH(QString, transfer);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        // A ramp of 64 steps from 20000 (31% signal) to 64100 (98% signal),
        // 700 codes apart. Most of it is HDR highlight that an SDR output has
        // to compress.
        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (20000 + i * 700);
        std::unique_ptr<Frame> directFrame = greyFrame(transfer, levels);
        std::unique_ptr<Frame> linearFrame = greyFrame(transfer, levels);
        QVERIFY(directFrame && linearFrame);

        const QVector<uint16_t> direct = grade(*directFrame, {"bt709"});
        const QVector<uint16_t> viaLinear = grade(*linearFrame, {"linear", "bt709"});
        QVERIFY(!direct.isEmpty() && !viaLinear.isEmpty());
        for (int i = 0; i < 64; i++) {
            // Half-float rounding stays within a few codes of a direct
            // conversion. The tolerance of 300 is far below the thousands of
            // codes by which highlights that were not tone mapped miss.
            QVERIFY2(qAbs(int(viaLinear[i]) - int(direct[i])) <= 300,
                     qPrintable(QString("level %1: %2 via linear, %3 direct")
                                    .arg(levels[i])
                                    .arg(viaLinear[i])
                                    .arg(direct[i])));
        }
        // Steps 48 (53600) and 63 (64100) are both highlights. Clipping would
        // flatten them into one value.
        QVERIFY(viaLinear[63] > viaLinear[48]);
    }

    void CpuHdrToSdrViaColorTransform_data() { addHdrTransfers(); }

    // A CPU-decoded HDR frame entering color_transform on a GPU request
    // (LinearVulkan) must be uploaded and tone mapped to SDR on the way into
    // linear light, matching the direct GPU HDR-to-SDR conversion.
    void CpuHdrToSdrViaColorTransform()
    {
        QFETCH(QString, transfer);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (20000 + i * 700);
        std::unique_ptr<Frame> directFrame = greyFrame(transfer, levels, 2020, "bt2020", false);
        std::unique_ptr<Frame> cpuFrame = greyFrame(transfer, levels, 2020, "bt2020", false);
        QVERIFY(directFrame && cpuFrame);

        directFrame->set("consumer.color_trc", "bt709");
        Filter directTransform(profile, "color_transform");
        QVERIFY(directTransform.is_valid());
        directTransform.set("force_trc", "bt709");
        directTransform.process(*directFrame);
        mlt_image_format format = mlt_image_vulkan;
        int width = 8;
        int height = 8;
        QVERIFY(directFrame->get_image(format, width, height) != nullptr);
        QCOMPARE(format, mlt_image_vulkan);
        format = mlt_image_rgba64;
        uint8_t *directOut = directFrame->get_image(format, width, height);
        QVERIFY(directOut != nullptr);
        QCOMPARE(format, mlt_image_rgba64);
        QVector<uint16_t> direct;
        for (int i = 0; i < 64; i++) {
            uint16_t red;
            memcpy(&red, directOut + 8 * i, 2);
            direct << red;
        }

        cpuFrame->set("consumer.mlt_color_trc", "linear");
        cpuFrame->set("consumer.color_trc", "bt709");
        Filter colorTransform(profile, "color_transform");
        QVERIFY(colorTransform.is_valid());
        colorTransform.process(*cpuFrame);

        format = mlt_image_vulkan;
        width = 8;
        height = 8;
        uint8_t *vulkanImage = cpuFrame->get_image(format, width, height);
        QVERIFY(vulkanImage != nullptr);
        QCOMPARE(format, mlt_image_vulkan);
        QCOMPARE(mlt_image_color_trc_id(cpuFrame->get("color_trc")), mlt_color_trc_linear);

        // Read back as rgba64; download_vulkan encodes linear to consumer.color_trc (bt709).
        format = mlt_image_rgba64;
        uint8_t *output = cpuFrame->get_image(format, width, height);
        QVERIFY(output != nullptr);
        QCOMPARE(format, mlt_image_rgba64);

        QVector<uint16_t> viaCpu;
        for (int i = 0; i < 64; i++) {
            uint16_t red;
            memcpy(&red, output + 8 * i, 2);
            viaCpu << red;
        }
        for (int i = 0; i < 64; i++) {
            QVERIFY2(qAbs(int(viaCpu[i]) - int(direct[i])) <= 300,
                     qPrintable(QString("level %1: %2 via cpu, %3 direct")
                                    .arg(levels[i])
                                    .arg(viaCpu[i])
                                    .arg(direct[i])));
        }
        QVERIFY(viaCpu[63] > viaCpu[48]);
    }

    void SdrIntoHdr_data() { addHdrTransfers(); }

    // An SDR clip in an HDR project goes through linear light too. Linear
    // taking the HDR output's levels must not change how SDR content lands.
    void SdrIntoHdr()
    {
        QFETCH(QString, transfer);
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        // A ramp of 64 steps from 4000 (6% signal) to 60700 (93% signal), 900
        // codes apart, so it covers shadows through highlights of an SDR clip.
        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (4000 + i * 900);
        std::unique_ptr<Frame> directFrame = greyFrame("bt709", levels, 709, "bt709");
        std::unique_ptr<Frame> linearFrame = greyFrame("bt709", levels, 709, "bt709");
        QVERIFY(directFrame && linearFrame);

        const QVector<uint16_t> direct = grade(*directFrame, {transfer});
        const QVector<uint16_t> viaLinear = grade(*linearFrame, {"linear", transfer});
        QVERIFY(!direct.isEmpty() && !viaLinear.isEmpty());
        // Both sides agreeing only means something if the conversion did
        // something. Re-encoding SDR as HLG or PQ moves the middle step (index
        // 32, code 32800) by far more than 1000 codes.
        QVERIFY(qAbs(int(direct[32]) - int(levels[32])) > 1000);
        for (int i = 0; i < 64; i++) {
            // Same 300 code tolerance as the HDR to SDR test, for half-float
            // rounding only.
            QVERIFY2(qAbs(int(viaLinear[i]) - int(direct[i])) <= 300,
                     qPrintable(QString("level %1: %2 via linear, %3 direct")
                                    .arg(levels[i])
                                    .arg(viaLinear[i])
                                    .arg(direct[i])));
        }
    }

    void ConsumerTonemappingCurve()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (20000 + i * 700);

        auto runWithCurve = [&](const char *curve) -> QVector<uint16_t> {
            std::unique_ptr<Frame> frame = greyFrame("smpte2084", levels, 2020, "bt2020", false);
            if (!frame)
                return {};
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");
            frame->set("consumer.tonemapping", curve);
            Filter ct(profile, "color_transform");
            if (!ct.is_valid())
                return {};
            ct.process(*frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            if (!frame->get_image(format, width, height) || format != mlt_image_vulkan)
                return {};
            format = mlt_image_rgba64;
            uint8_t *out = frame->get_image(format, width, height);
            if (!out || format != mlt_image_rgba64)
                return {};
            QVector<uint16_t> result;
            for (int i = 0; i < 64; i++) {
                uint16_t red;
                memcpy(&red, out + 8 * i, 2);
                result << red;
            }
            return result;
        };

        const QVector<uint16_t> clipped = runWithCurve("clip");
        const QVector<uint16_t> bt2390 = runWithCurve("bt.2390");
        const QVector<uint16_t> bt2446a = runWithCurve("bt.2446a");
        const QVector<uint16_t> spline = runWithCurve("spline");
        QVERIFY(!clipped.isEmpty() && !bt2390.isEmpty() && !bt2446a.isEmpty() && !spline.isEmpty());

        // Clip flattens both highlights to SDR white; tone mapping curves separate them.
        QVERIFY(qAbs(int(clipped[63]) - int(clipped[48])) <= 16);
        QVERIFY(bt2390[63] > bt2390[48]);
        QVERIFY(bt2446a[63] > bt2446a[48]);
        QVERIFY(spline[63] > spline[48]);
    }

    void ColorTransformPeakDetectDefaultOff()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Filter ct(profile, "color_transform");
        QVERIFY(ct.is_valid());
        QCOMPARE(ct.get_int("peak_detect"), 0);

        auto evalMidPq = [&](const QVector<uint16_t> &levels) -> std::optional<uint16_t> {
            std::unique_ptr<Frame> frame = greyFrame("smpte2084", levels, 2020, "bt2020", false);
            if (!frame)
                return std::nullopt;
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");
            ct.process(*frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            if (!frame->get_image(format, width, height) || format != mlt_image_vulkan)
                return std::nullopt;
            format = mlt_image_rgba64;
            uint8_t *out = frame->get_image(format, width, height);
            if (!out || format != mlt_image_rgba64)
                return std::nullopt;
            uint16_t red = 0;
            memcpy(&red, out + 8 * 32, 2);
            return red;
        };

        QVector<uint16_t> dark(64, 10000);
        QVector<uint16_t> bright(64, 62000);
        QVector<uint16_t> probe(64, 42000);

        const auto darkVal = evalMidPq(dark);
        QVERIFY(darkVal.has_value());
        const auto afterDark = evalMidPq(probe);
        QVERIFY(afterDark.has_value() && *afterDark > 0);
        const auto brightVal = evalMidPq(bright);
        QVERIFY(brightVal.has_value());
        const auto afterBright = evalMidPq(probe);
        QVERIFY(afterBright.has_value() && *afterBright > 0);
        QCOMPARE(*afterDark, *afterBright);
    }

    void InverseTonemapExpandsSdrToHdr()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (4000 + i * 900);

        // Baseline: SDR into PQ without inverse tone mapping.
        std::unique_ptr<Frame> baseFrame = greyFrame("bt709", levels, 709, "bt709");
        QVERIFY(baseFrame);
        const QVector<uint16_t> baseline = grade(*baseFrame, {"linear", "smpte2084"});
        QVERIFY(!baseline.isEmpty());

        const QStringList curves = {"spline", "bt.2446a", "linear", "linearlight"};
        for (const QString &curve : curves) {
            std::unique_ptr<Frame> frame = greyFrame("bt709", levels, 709, "bt709", false);
            QVERIFY(frame);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "smpte2084");

            Filter ct(profile, "color_transform");
            Filter inv(profile, "placebo.inverse_tonemap");
            QVERIFY(ct.is_valid() && inv.is_valid());
            inv.set("tonemapping", qPrintable(curve));
            inv.set("target_peak", 1000.0);
            inv.set("gamut_expansion", curve == "spline" ? 1 : 0);

            ct.process(*frame);
            inv.process(*frame);

            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            QVERIFY(frame->get_image(format, width, height) != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            if (curve == "spline") {
                QCOMPARE(mlt_image_color_pri_id(frame->get("color_primaries")),
                         mlt_color_pri_bt2020);
            }

            format = mlt_image_rgba64;
            uint8_t *out = frame->get_image(format, width, height);
            QVERIFY(out != nullptr);
            QCOMPARE(format, mlt_image_rgba64);

            uint16_t peakRed = 0;
            uint16_t peakAlpha = 0;
            memcpy(&peakRed, out + 8 * 63, 2);
            memcpy(&peakAlpha, out + 8 * 63 + 6, 2);
            QVERIFY2(peakRed > baseline[63] + 3000,
                     qPrintable(QString("curve %1 peak %2 did not expand above baseline %3")
                                    .arg(curve)
                                    .arg(peakRed)
                                    .arg(baseline[63])));
            QCOMPARE(peakAlpha, uint16_t(65535));
        }
    }

    // Without an upstream color_transform, placebo.inverse_tonemap must still
    // produce float16 linear output, and a direct rgba64 CPU download must
    // encode consumer.color_trc without clipping highlights above 1.0.
    void InverseTonemapDirectRgba64FromSdr()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++)
            levels << (4000 + i * 900);

        std::unique_ptr<Frame> baseFrame = greyFrame("bt709", levels, 709, "bt709");
        QVERIFY(baseFrame);
        const QVector<uint16_t> baseline = grade(*baseFrame, {"linear", "smpte2084"});
        QVERIFY(!baseline.isEmpty());

        std::unique_ptr<Frame> frame = greyFrame("bt709", levels, 709, "bt709", false);
        QVERIFY(frame);
        frame->set("consumer.color_trc", "smpte2084");

        Filter inv(profile, "placebo.inverse_tonemap");
        QVERIFY(inv.is_valid());
        inv.set("tonemapping", "spline");
        inv.set("target_peak", 1000.0);
        inv.process(*frame);

        mlt_image_format format = mlt_image_rgba64;
        int width = 8;
        int height = 8;
        uint8_t *out = frame->get_image(format, width, height);
        QVERIFY(out != nullptr);
        QCOMPARE(format, mlt_image_rgba64);
        QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_smpte2084);

        uint16_t peakRed = 0;
        memcpy(&peakRed, out + 8 * 63, 2);
        QVERIFY2(peakRed > baseline[63] + 3000,
                 qPrintable(QString("direct rgba64 peak %1 did not expand above baseline %2")
                                .arg(peakRed)
                                .arg(baseline[63])));
    }

    // With peak_detect=1, independent filter instances must not share temporal
    // peak history, and seeking (non-sequential positions) must flush it.
    void ColorTransformPeakDetectIsolatedAndFlushed()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        auto evalAt =
            [&](Filter &ct, const QVector<uint16_t> &levels, int pos) -> std::optional<uint16_t> {
            std::unique_ptr<Frame> frame = greyFrame("smpte2084", levels, 2020, "bt2020", false);
            if (!frame)
                return std::nullopt;
            mlt_frame_set_position(frame->get_frame(), pos);
            mlt_properties_set_position(frame->get_properties(), "_position", pos);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");
            ct.process(*frame);
            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            if (!frame->get_image(format, width, height) || format != mlt_image_vulkan)
                return std::nullopt;
            format = mlt_image_rgba64;
            uint8_t *out = frame->get_image(format, width, height);
            if (!out || format != mlt_image_rgba64)
                return std::nullopt;
            uint16_t red = 0;
            memcpy(&red, out + 8 * 32, 2);
            return red;
        };

        QVector<uint16_t> bright(64, 62000);
        QVector<uint16_t> probe(64, 42000);

        Filter ctA(profile, "color_transform");
        Filter ctB(profile, "color_transform");
        Filter ctFresh(profile, "color_transform");
        QVERIFY(ctA.is_valid() && ctB.is_valid() && ctFresh.is_valid());
        ctA.set("peak_detect", 1);
        ctB.set("peak_detect", 1);
        ctFresh.set("peak_detect", 1);

        const auto freshVal = evalAt(ctFresh, probe, 0);
        QVERIFY(freshVal.has_value() && *freshVal > 0);

        // Prime ctA with a bright frame; ctB must stay isolated from ctA.
        const auto primeVal = evalAt(ctA, bright, 0);
        QVERIFY(primeVal.has_value() && *primeVal > 0);
        const auto isolatedVal = evalAt(ctB, probe, 0);
        QVERIFY(isolatedVal.has_value());
        QCOMPARE(*isolatedVal, *freshVal);

        // Jumping to a non-sequential position on ctA must flush peak history.
        const auto afterSeekVal = evalAt(ctA, probe, 100);
        QVERIFY(afterSeekVal.has_value());
        QCOMPARE(*afterSeekVal, *freshVal);
    }

    // Direct 8-bit YUV requests from placebo.inverse_tonemap must succeed both
    // with consumer.color_trc set (via encoded RGBA intermediate) and without.
    void InverseTonemapDirectYuv422()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        for (const char *consumerTrc : {"smpte2084", (const char *) nullptr}) {
            Producer producer(profile, "color:0xffffff");
            QVERIFY(producer.is_valid());
            Filter inv(profile, "placebo.inverse_tonemap");
            QVERIFY(inv.is_valid());
            inv.set("tonemapping", "spline");
            inv.set("target_peak", 1000.0);
            producer.attach(inv);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            if (consumerTrc)
                frame->set("consumer.color_trc", consumerTrc);

            mlt_image_format format = mlt_image_yuv422;
            int width = 64;
            int height = 64;
            uint8_t *out = frame->get_image(format, width, height);
            QVERIFY(out != nullptr);
            QCOMPARE(format, mlt_image_yuv422);
            QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_smpte2084);
        }
    }

    // With consumer.mlt_color_trc=linear and consumer.color_trc=bt709, an
    // intermediate GPU-to-CPU RGB download must preserve linear transfer so
    // downstream CPU filters (e.g. lift_gamma_gain) grade linear pixels.
    void IntermediateLinearDownloadPreservesLinearTrc()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        for (mlt_image_format reqFmt : {mlt_image_rgb, mlt_image_rgba, mlt_image_rgba64}) {
            Producer producer(profile, "loader", "color:0x808080ff");
            QVERIFY(producer.is_valid());
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");

            renderer->process(*frame);

            mlt_image_format format = reqFmt;
            int width = 8;
            int height = 8;
            uint8_t *out = frame->get_image(format, width, height);
            QVERIFY(out != nullptr);
            QCOMPARE(format, reqFmt);
            QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_linear);

            if (reqFmt != mlt_image_rgba64) {
                // Mid-gray 0x80 in linear is ~54; BT.709 encoded would be ~128.
                QVERIFY2(out[0] > 20 && out[0] < 90,
                         qPrintable(QString("%1 linear mid-gray became %2")
                                        .arg(mlt_image_format_name(reqFmt))
                                        .arg(out[0])));
            } else {
                uint16_t red = 0;
                memcpy(&red, out, 2);
                // Mid-gray 0x80 in 16-bit linear is ~14000; BT.709 encoded would be ~32800.
                QVERIFY2(red > 6000 && red < 22000,
                         qPrintable(QString("rgba64 linear mid-gray became %1").arg(red)));
            }
        }

        // Verify downstream CPU lift_gamma_gain produces the same output with
        // an upstream GPU filter as without one.
        Filter probeLgg(profile, "lift_gamma_gain");
        if (probeLgg.is_valid()) {
            auto runPipeline = [&](bool withGpu) -> int {
                Producer producer(profile, "loader", "color:0x808080ff");
                if (!producer.is_valid())
                    return -1;
                std::unique_ptr<Frame> frame(producer.get_frame());
                if (!frame || !frame->is_valid())
                    return -1;
                frame->set("consumer.mlt_color_trc", "linear");
                frame->set("consumer.color_trc", "bt709");

                if (withGpu)
                    renderer->process(*frame);

                Filter lgg(profile, "lift_gamma_gain");
                if (!lgg.is_valid())
                    return -1;
                lgg.set("gamma_r", 1.8);
                lgg.set("gamma_g", 1.8);
                lgg.set("gamma_b", 1.8);
                lgg.process(*frame);

                Filter encode(profile, "color_transform");
                if (!encode.is_valid())
                    return -1;
                encode.set("force_trc", "bt709");
                encode.process(*frame);

                mlt_image_format format = mlt_image_rgba;
                int width = 8;
                int height = 8;
                uint8_t *out = frame->get_image(format, width, height);
                return (out && format == mlt_image_rgba) ? int(out[0]) : -1;
            };

            const int cpuVal = runPipeline(false);
            const int gpuVal = runPipeline(true);
            QVERIFY(cpuVal > 0 && gpuVal > 0);
            QVERIFY2(qAbs(gpuVal - cpuVal) <= 4,
                     qPrintable(
                         QString("lift_gamma_gain mismatch: gpu=%1 cpu=%2").arg(gpuVal).arg(cpuVal)));
        }
    }

    // An upstream CPU gamut converter (such as avfilter.zscale) that updates
    // color_primaries during pull_image() must have its new primaries preserved
    // across both explicit and automatic GPU uploads in placebo.color_transform.
    void ColorTransformPreservesUpstreamCpuPrimaries()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        auto simulateCpuGamutToBt709 = [](mlt_frame frame,
                                          uint8_t **image,
                                          mlt_image_format *format,
                                          int *width,
                                          int *height,
                                          int writable) -> int {
            *format = mlt_image_rgba64;
            int error = mlt_frame_get_image(frame, image, format, width, height, writable);
            if (!error)
                mlt_properties_set_int(MLT_FRAME_PROPERTIES(frame),
                                       "color_primaries",
                                       mlt_color_pri_bt709);
            return error;
        };

        QVector<uint16_t> levels(64, 32768);
        for (bool autoUpload : {false, true}) {
            std::unique_ptr<Frame> frame = greyFrame("smpte2084", levels, 2020, "bt2020", false);
            QVERIFY(frame);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");

            mlt_frame_push_get_image(frame->get_frame(), simulateCpuGamutToBt709);

            Filter ct(profile, "color_transform");
            QVERIFY(ct.is_valid());
            ct.process(*frame);
            if (autoUpload)
                renderer->process(*frame);

            mlt_image_format format = mlt_image_vulkan;
            int width = 8;
            int height = 8;
            uint8_t *out = frame->get_image(format, width, height);
            QVERIFY(out != nullptr);
            QCOMPARE(format, mlt_image_vulkan);
            QCOMPARE(mlt_image_color_pri_id(frame->get("color_primaries")), mlt_color_pri_bt709);
            auto *vulkan = reinterpret_cast<mlt_vulkan_image *>(out);
            QCOMPARE(mlt_color_primaries(vulkan->color_primaries), mlt_color_pri_bt709);
        }
    }

    // timeremap nearest mode must deep-clone GPU frames rather than memcpy'ing
    // sizeof(void*) bytes of the mlt_vulkan_image struct. Slow motion (0.5x)
    // also exercises reusing the same source frame across multiple output frames.
    void TimeremapNearestVulkan()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Chain chain(profile, "color:0xff0000ff");
        QVERIFY(chain.is_valid());
        chain.attach_normalizers();

        Link remap("timeremap");
        QVERIFY(remap.is_valid());
        remap.set("speed_map", "0=0.5");
        remap.set("image_mode", "nearest");
        QCOMPARE(chain.attach(remap), 0);

        std::unique_ptr<Frame> frame0(chain.get_frame());
        std::unique_ptr<Frame> frame1(chain.get_frame());
        QVERIFY(frame0 && frame0->is_valid());
        QVERIFY(frame1 && frame1->is_valid());

        for (Frame *f : {frame0.get(), frame1.get()}) {
            f->set("consumer.mlt_color_trc", "linear");
            f->set("consumer.color_trc", "bt709");
        }

        mlt_image_format fmt0 = mlt_image_vulkan;
        int w0 = 32, h0 = 32;
        uint8_t *img0 = frame0->get_image(fmt0, w0, h0);
        QVERIFY(img0 != nullptr);
        QCOMPARE(fmt0, mlt_image_vulkan);
        QCOMPARE(w0, 32);
        QCOMPARE(h0, 32);

        mlt_image_format fmt1 = mlt_image_vulkan;
        int w1 = 32, h1 = 32;
        uint8_t *img1 = frame1->get_image(fmt1, w1, h1);
        QVERIFY(img1 != nullptr);
        QCOMPARE(fmt1, mlt_image_vulkan);
        QCOMPARE(w1, 32);
        QCOMPARE(h1, 32);
        QVERIFY(img0 != img1);

        auto *vk0 = reinterpret_cast<mlt_vulkan_image *>(img0);
        auto *vk1 = reinterpret_cast<mlt_vulkan_image *>(img1);
        for (const mlt_vulkan_image *vk : {vk0, vk1}) {
            QCOMPARE(vk->width, 32);
            QCOMPARE(vk->height, 32);
            QCOMPARE(vk->crop_left, 0);
            QCOMPARE(vk->crop_top, 0);
            QCOMPARE(vk->crop_right, 0);
            QCOMPARE(vk->crop_bottom, 0);
            QVERIFY(vk->nb_planes >= 1 && vk->nb_planes <= MLT_VULKAN_MAX_PLANES);
            QVERIFY(vk->planes[0].image != 0);
        }

        // Downloading frame0 to CPU must not invalidate frame1's Vulkan image.
        QCOMPARE(centerChannel(*frame0, 32, 32), 0);
        QCOMPARE(centerChannel(*frame1, 32, 32), 0);
    }

    // timeremap blend mode with speed > 1x must average distinguishable colors.
    // Returning either source frame alone fails, including the rgba64 buffer.
    void TimeremapBlendVulkan()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        const std::optional<Rgba64Px> red = linearColor("0xff0000ff");
        const std::optional<Rgba64Px> green = linearColor("0x00ff00ff");
        QVERIFY(red.has_value());
        QVERIFY(green.has_value());
        QVERIFY(red->r > green->r + 10000);
        QVERIFY(green->g > red->g + 10000);

        // mlt_playlist_new() leaves mlt_service unset, and chain set_source
        // strdup's that property.
        Playlist bin(profile);
        mlt_properties_set(MLT_PLAYLIST_PROPERTIES(bin.get_playlist()), "mlt_service", "playlist");
        Producer redClip(profile, "color", "0xff0000ff");
        Producer greenClip(profile, "color", "0x00ff00ff");
        QVERIFY(redClip.is_valid());
        QVERIFY(greenClip.is_valid());
        // Two pairs, so the second output frame blends a fresh red and green.
        QCOMPARE(bin.append(redClip, 0, 0), 0);
        QCOMPARE(bin.append(greenClip, 0, 0), 0);
        QCOMPARE(bin.append(redClip, 0, 0), 0);
        QCOMPARE(bin.append(greenClip, 0, 0), 0);

        Chain chain(profile);
        QVERIFY(chain.is_valid());
        chain.set_source(bin);
        chain.attach_normalizers();

        Link remap("timeremap");
        QVERIFY(remap.is_valid());
        remap.set("speed_map", "0=2.0");
        remap.set("image_mode", "blend");
        QCOMPARE(chain.attach(remap), 0);

        std::unique_ptr<Frame> frame(chain.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("consumer.mlt_color_trc", "linear");
        frame->set("consumer.color_trc", "bt709");

        mlt_image_format fmt64 = mlt_image_rgba64;
        int w64 = 32;
        int h64 = 32;
        uint8_t *img64 = frame->get_image(fmt64, w64, h64);
        QVERIFY(img64 != nullptr);
        QCOMPARE(fmt64, mlt_image_rgba64);
        QCOMPARE(w64, 32);
        QCOMPARE(h64, 32);
        int stored = 0;
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(frame->get_frame()), "image", &stored),
                 (void *) img64);
        QCOMPARE(stored, w64 * h64 * 8);
        QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_linear);

        const Rgba64Px mixed = rgba64Center(img64, w64, h64);
        QCOMPARE(mixed.r, uint16_t((int(red->r) + int(green->r)) / 2));
        QCOMPARE(mixed.g, uint16_t((int(red->g) + int(green->g)) / 2));
        QCOMPARE(mixed.b, uint16_t((int(red->b) + int(green->b)) / 2));
        QCOMPARE(mixed.a, uint16_t((int(red->a) + int(green->a)) / 2));

        // The same mix requested as Vulkan must still be a real image.
        std::unique_ptr<Frame> gpu(chain.get_frame());
        QVERIFY(gpu && gpu->is_valid());
        gpu->set("consumer.mlt_color_trc", "linear");
        gpu->set("consumer.color_trc", "bt709");
        mlt_image_format fmt = mlt_image_vulkan;
        int w = 32;
        int h = 32;
        uint8_t *img = gpu->get_image(fmt, w, h);
        QVERIFY(img != nullptr);
        QCOMPARE(fmt, mlt_image_vulkan);
        QCOMPARE(w, 32);
        QCOMPARE(h, 32);
        auto *vk = reinterpret_cast<mlt_vulkan_image *>(img);
        QCOMPARE(vk->width, 32);
        QCOMPARE(vk->height, 32);
        QCOMPARE(vk->crop_left, 0);
        QCOMPARE(vk->crop_top, 0);
        QCOMPARE(vk->crop_right, 0);
        QCOMPARE(vk->crop_bottom, 0);
        QVERIFY(vk->nb_planes >= 1 && vk->nb_planes <= MLT_VULKAN_MAX_PLANES);
        QVERIFY(vk->planes[0].image != 0);
    }

    // 0.5x nearest caches a linear Vulkan frame. The following 2x blend starts
    // on that frame. Its pixels must stay linear instead of being encoded to
    // bt709 and averaged with freshly linearized frames.
    void TimeremapBlendReuseTransfer()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        const std::optional<Rgba64Px> gray = linearColor("0x808080ff");
        QVERIFY(gray.has_value());
        // Linear mid-gray is well below the bt709 code. An encoded reference
        // would hide the mismatch this test exists to catch.
        QVERIFY(gray->r > 8000 && gray->r < 22000);
        QVERIFY(channelDelta(gray->r, gray->g) < 64);
        QVERIFY(channelDelta(gray->g, gray->b) < 64);

        Chain chain(profile, "color:0x808080ff");
        QVERIFY(chain.is_valid());
        chain.attach_normalizers();

        Link remap("timeremap");
        QVERIFY(remap.is_valid());
        remap.set("image_mode", "blend");
        remap.set("speed_map", "0=0.5;1=2");
        QCOMPARE(chain.attach(remap), 0);

        std::unique_ptr<Frame> slow(chain.get_frame());
        QVERIFY(slow && slow->is_valid());
        QVERIFY(remap.get_double("speed") < 0.75);
        slow->set("consumer.mlt_color_trc", "linear");
        slow->set("consumer.color_trc", "bt709");
        mlt_image_format slowFmt = mlt_image_vulkan;
        int slowWidth = 32;
        int slowHeight = 32;
        uint8_t *slowImage = slow->get_image(slowFmt, slowWidth, slowHeight);
        QVERIFY(slowImage != nullptr);
        QCOMPARE(slowFmt, mlt_image_vulkan);
        auto *vk = reinterpret_cast<mlt_vulkan_image *>(slowImage);
        QCOMPARE(vk->width, 32);
        QCOMPARE(vk->height, 32);
        QVERIFY(vk->nb_planes >= 1 && vk->nb_planes <= MLT_VULKAN_MAX_PLANES);
        QVERIFY(vk->planes[0].image != 0);

        std::unique_ptr<Frame> fast(chain.get_frame());
        QVERIFY(fast && fast->is_valid());
        QVERIFY(remap.get_double("speed") > 1.5);
        fast->set("consumer.mlt_color_trc", "linear");
        fast->set("consumer.color_trc", "bt709");
        mlt_image_format format = mlt_image_rgba64;
        int width = 32;
        int height = 32;
        uint8_t *image = fast->get_image(format, width, height);
        QVERIFY(image != nullptr);
        QCOMPARE(format, mlt_image_rgba64);
        int stored = 0;
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(fast->get_frame()), "image", &stored),
                 (void *) image);
        QCOMPARE(stored, width * height * 8);
        QCOMPARE(mlt_image_color_trc_id(fast->get("color_trc")), mlt_color_trc_linear);

        const Rgba64Px got = rgba64Center(image, width, height);
        // GPU and CPU linearization of this gray stay inside this tolerance.
        // Mixing one bt709 download with linear frames moves it by about
        // six thousand code values.
        const int tolerance = 128;
        QVERIFY2(channelDelta(got.r, gray->r) <= tolerance,
                 qPrintable(QString("red %1 expected %2").arg(got.r).arg(gray->r)));
        QVERIFY2(channelDelta(got.g, gray->g) <= tolerance,
                 qPrintable(QString("green %1 expected %2").arg(got.g).arg(gray->g)));
        QVERIFY2(channelDelta(got.b, gray->b) <= tolerance,
                 qPrintable(QString("blue %1 expected %2").arg(got.b).arg(gray->b)));
        QVERIFY2(channelDelta(got.a, gray->a) <= tolerance,
                 qPrintable(QString("alpha %1 expected %2").arg(got.a).arg(gray->a)));
    }

    // A downstream placebo filter attached after timeremap must receive a valid
    // GPU image both for Vulkan preview and CPU export requests.
    void TimeremapDownstreamPlaceboFilter()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Chain chain(profile, "color:0x0000ffff");
        QVERIFY(chain.is_valid());
        chain.attach_normalizers();

        Link remap("timeremap");
        QVERIFY(remap.is_valid());
        remap.set("speed_map", "0=1.0");
        QCOMPARE(chain.attach(remap), 0);

        for (mlt_image_format reqFmt : {mlt_image_vulkan, mlt_image_rgba}) {
            std::unique_ptr<Frame> frame(chain.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");
            renderer->process(*frame);

            mlt_image_format fmt = reqFmt;
            int w = 32, h = 32;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img != nullptr);
            QCOMPARE(fmt, reqFmt);
            if (reqFmt == mlt_image_vulkan) {
                auto *vk = reinterpret_cast<mlt_vulkan_image *>(img);
                QCOMPARE(vk->width, 32);
                QCOMPARE(vk->height, 32);
                QVERIFY(vk->nb_planes >= 1 && vk->nb_planes <= MLT_VULKAN_MAX_PLANES);
                QCOMPARE(centerChannel(*frame, 32, 32), 2);
            } else {
                const uint8_t *center = img + 4 * (16 * 32 + 16);
                QVERIFY(center[2] > 200);
                QVERIFY(center[0] < 40 && center[1] < 40);
            }
        }
    }

private:
    // The HDR transfers the linear tests run for.
    static void addHdrTransfers()
    {
        QTest::addColumn<QString>("transfer");
        QTest::newRow("hlg") << "arib-std-b67";
        QTest::newRow("pq") << "smpte2084";
    }

    // An 8x8 grey rgba64 frame of 64 code values, tagged with the transfer. It
    // is uploaded to the GPU, ready for color transforms. Null on failure.
    std::unique_ptr<Frame> greyFrame(const QString &transfer,
                                     const QVector<uint16_t> &levels,
                                     int colorspace = 2020,
                                     const char *primaries = "bt2020",
                                     bool upload = true)
    {
        if (levels.size() != 64)
            return nullptr;
        const int size = mlt_image_format_size(mlt_image_rgba64, 8, 8, nullptr);
        auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
        if (!pixels)
            return nullptr;
        for (int i = 0; i < 64; i++) {
            const uint16_t rgba[] = {levels[i], levels[i], levels[i], 65535};
            memcpy(pixels + 8 * i, rgba, sizeof(rgba));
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
        frame->set("format", int(mlt_image_rgba64));
        frame->set("width", 8);
        frame->set("height", 8);
        frame->set("colorspace", colorspace);
        frame->set("color_primaries", primaries);
        frame->set("color_trc", qPrintable(transfer));
        if (upload)
            renderer->process(*frame);
        return frame;
    }

    // Converts through one color transform per target transfer, in order, and
    // reads back the red channel. Empty on failure. Like the consumer, it tells
    // the frame which transfer it ends up in.
    QVector<uint16_t> grade(Frame &frame, const QStringList &targets)
    {
        if (targets.isEmpty())
            return {};
        frame.set("consumer.color_trc", qPrintable(targets.last()));
        std::vector<std::unique_ptr<Filter>> filters;
        for (const QString &target : targets) {
            filters.push_back(std::make_unique<Filter>(profile, "placebo.color_transform"));
            if (!filters.back()->is_valid())
                return {};
            filters.back()->set("force_trc", qPrintable(target));
            filters.back()->process(frame);
        }
        mlt_image_format format = mlt_image_rgba64;
        int width = 8;
        int height = 8;
        uint8_t *output = frame.get_image(format, width, height);
        if (!output || format != mlt_image_rgba64)
            return {};
        QVector<uint16_t> levels;
        for (int i = 0; i < 64; i++) {
            uint16_t red;
            memcpy(&red, output + 8 * i, 2);
            levels << red;
        }
        return levels;
    }

    // A color frame run through the render filter and requested in the format.
    std::unique_ptr<Frame> renderedColorFrame(const char *color,
                                              int width,
                                              int height,
                                              mlt_image_format format)
    {
        Producer producer(profile, "color", color);
        std::unique_ptr<Frame> frame(producer.get_frame());
        if (!frame || !frame->is_valid())
            return nullptr;
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        if (!frame->get_image(format, width, height))
            return nullptr;
        return frame;
    }

    // Center pixel of one color after the same linear normalizers blend uses.
    std::optional<Rgba64Px> linearColor(const char *color)
    {
        Producer producer(profile, "color", color);
        if (!producer.is_valid())
            return std::nullopt;
        Chain chain(profile);
        if (!chain.is_valid())
            return std::nullopt;
        chain.set_source(producer);
        chain.attach_normalizers();
        std::unique_ptr<Frame> frame(chain.get_frame());
        if (!frame || !frame->is_valid())
            return std::nullopt;
        frame->set("consumer.mlt_color_trc", "linear");
        frame->set("consumer.color_trc", "bt709");
        mlt_image_format format = mlt_image_rgba64;
        int width = 32;
        int height = 32;
        const uint8_t *image = frame->get_image(format, width, height);
        if (!image || format != mlt_image_rgba64 || width != 32 || height != 32)
            return std::nullopt;
        if (mlt_image_color_trc_id(frame->get("color_trc")) != mlt_color_trc_linear)
            return std::nullopt;
        return rgba64Center(image, width, height);
    }

    // The channel (0 red, 1 green, 2 blue) that is the only one lit at the center
    // of the frame, or -1.
    int centerChannel(Frame &frame, int width, int height)
    {
        renderer->process(frame);
        mlt_image_format format = mlt_image_rgba;
        const uint8_t *image = frame.get_image(format, width, height);
        if (!image || format != mlt_image_rgba)
            return -1;
        const uint8_t *center = image + 4 * (height / 2 * width + width / 2);
        int lit = -1;
        for (int i = 0; i < 3; i++) {
            if (center[i] > 200 && lit < 0)
                lit = i;
            else if (center[i] >= 40)
                return -1;
        }
        return lit;
    }
};

QTEST_APPLESS_MAIN(TestPlacebo)

#include "test_placebo.moc"
