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
#include <mlt++/Mlt.h>
#include <QtTest>

#include <cstring>
#include <memory>

using namespace Mlt;

namespace {

static const char *kLeftHalfMaskHook = "//!HOOK MAIN\n"
                                       "//!BIND HOOKED\n"
                                       "vec4 hook() {\n"
                                       "    vec4 c = HOOKED_tex(HOOKED_pos);\n"
                                       "    c.a = HOOKED_pos.x < 0.5 ? 1.0 : 0.0;\n"
                                       "    return c;\n"
                                       "}\n";

static const char *kTopHalfMaskHook = "//!HOOK MAIN\n"
                                      "//!BIND HOOKED\n"
                                      "vec4 hook() {\n"
                                      "    vec4 c = HOOKED_tex(HOOKED_pos);\n"
                                      "    c.a = HOOKED_pos.y < 0.5 ? 1.0 : 0.0;\n"
                                      "    return c;\n"
                                      "}\n";

static const char *kAddTopHalfMaskHook = "//!HOOK MAIN\n"
                                         "//!BIND HOOKED\n"
                                         "vec4 hook() {\n"
                                         "    vec4 c = HOOKED_tex(HOOKED_pos);\n"
                                         "    c.a = max(c.a, HOOKED_pos.y < 0.5 ? 1.0 : 0.0);\n"
                                         "    return c;\n"
                                         "}\n";

static const char *kMakeBlueHook = "//!HOOK MAIN\n"
                                   "//!BIND HOOKED\n"
                                   "vec4 hook() {\n"
                                   "    vec4 c = HOOKED_tex(HOOKED_pos);\n"
                                   "    return vec4(0.0, 0.0, 1.0, c.a);\n"
                                   "}\n";

static const char *kMakeGreenHook = "//!HOOK MAIN\n"
                                    "//!BIND HOOKED\n"
                                    "vec4 hook() {\n"
                                    "    vec4 c = HOOKED_tex(HOOKED_pos);\n"
                                    "    return vec4(0.0, 1.0, 0.0, c.a);\n"
                                    "}\n";

struct Pixel
{
    int r;
    int g;
    int b;
    int a;
};

Pixel pixelAt(const uint8_t *rgba, int width, int x, int y)
{
    const uint8_t *p = rgba + 4 * (y * width + x);
    return {p[0], p[1], p[2], p[3]};
}

Pixel pixelAt64(const uint8_t *rgba64, int width, int x, int y)
{
    uint16_t p[4];
    memcpy(p, rgba64 + 8 * (y * width + x), sizeof(p));
    return {p[0] >> 8, p[1] >> 8, p[2] >> 8, p[3] >> 8};
}

} // namespace

class TestPlaceboMask : public QObject
{
    Q_OBJECT
    Profile profile;
    std::unique_ptr<Filter> renderer;
    bool gpuAvailable = false;

private:
    void expectColor(Pixel got, Pixel want, int tol, const char *label)
    {
        const bool ok = qAbs(got.r - want.r) <= tol && qAbs(got.g - want.g) <= tol
                        && qAbs(got.b - want.b) <= tol && qAbs(got.a - want.a) <= tol;
        QVERIFY2(ok,
                 qPrintable(QString("%1 got (%2,%3,%4,%5) want (%6,%7,%8,%9) +- %10")
                                .arg(label)
                                .arg(got.r)
                                .arg(got.g)
                                .arg(got.b)
                                .arg(got.a)
                                .arg(want.r)
                                .arg(want.g)
                                .arg(want.b)
                                .arg(want.a)
                                .arg(tol)));
    }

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
        mlt_image_format out = format;
        if (!frame->get_image(out, width, height) || out != format)
            return nullptr;
        return frame;
    }

    Pixel downloadPixel(mlt_frame frame, int x, int y, int width = 8, int height = 8)
    {
        mlt_image_format format = mlt_image_rgba;
        uint8_t *image = nullptr;
        if (mlt_frame_get_image(frame, &image, &format, &width, &height, 0) || !image
            || format != mlt_image_rgba)
            return {-1, -1, -1, -1};
        return pixelAt(image, width, x, y);
    }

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
        Filter scale(profile, "placebo.scale");
        gpuAvailable = scale.is_valid();
    }

    void init()
    {
        if (!gpuAvailable)
            QSKIP("No placebo GPU backend is available");
    }

    void CloneGpuFrames_data()
    {
        QTest::addColumn<int>("imageFormat");
        QTest::addColumn<bool>("imageOnly");
        for (bool imageOnly : {false, true}) {
            QTest::newRow(imageOnly ? "private-image-only" : "private-full")
                << int(mlt_image_private) << imageOnly;
            QTest::newRow(imageOnly ? "vulkan-image-only" : "vulkan-full")
                << int(mlt_image_vulkan) << imageOnly;
        }
    }

    void CloneGpuFrames()
    {
        QFETCH(int, imageFormat);
        QFETCH(bool, imageOnly);
        auto format = static_cast<mlt_image_format>(imageFormat);
        if (format == mlt_image_vulkan
            && !mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        std::unique_ptr<Frame> src = renderedColorFrame("#ff0000", 8, 8, format);
        QVERIFY(src);
        src->set("_placebo_requested", 2);
        void *srcImage = mlt_properties_get_data(MLT_FRAME_PROPERTIES(src->get_frame()),
                                                 "image",
                                                 nullptr);
        QVERIFY(srcImage);

        mlt_frame clone = imageOnly ? mlt_frame_clone_image(src->get_frame(), 1)
                                    : mlt_frame_clone(src->get_frame(), 1);
        QVERIFY(clone);
        mlt_properties cloneProps = MLT_FRAME_PROPERTIES(clone);
        void *cloneImage = mlt_properties_get_data(cloneProps, "image", nullptr);
        QVERIFY(cloneImage);
        QVERIFY(cloneImage != srcImage);
        QCOMPARE(mlt_properties_get_int(cloneProps, "format"), imageFormat);
        QCOMPARE(mlt_properties_get_int(cloneProps, "_placebo_requested"), 0);
        if (format == mlt_image_private)
            QCOMPARE(QString(mlt_properties_get(cloneProps, "mlt_image_private")),
                     QString("placebo"));
        else
            QVERIFY(!mlt_properties_get(cloneProps, "mlt_image_private"));

        // Release source so its pooled texture can be overwritten by a green frame.
        src.reset();
        std::unique_ptr<Frame> overwrite = renderedColorFrame("#00ff00", 8, 8, format);
        QVERIFY(overwrite);

        expectColor(downloadPixel(clone, 4, 4), {255, 0, 0, 255}, 4, "cloned red");
        mlt_frame_close(clone);
    }

    void CloneRotatedVulkanFrame()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        std::unique_ptr<Frame> src = renderedColorFrame("#ff0000", 8, 4, mlt_image_vulkan);
        QVERIFY(src);
        auto *vk = static_cast<mlt_vulkan_image *>(
            mlt_properties_get_data(MLT_FRAME_PROPERTIES(src->get_frame()), "image", nullptr));
        QVERIFY(vk);
        vk->rotation = 90;

        mlt_frame clone = mlt_frame_clone(src->get_frame(), 1);
        QVERIFY(clone);
        mlt_properties cloneProps = MLT_FRAME_PROPERTIES(clone);
        QCOMPARE(mlt_properties_get_int(cloneProps, "format"), int(mlt_image_vulkan));
        QCOMPARE(mlt_properties_get_int(cloneProps, "width"), 4);
        QCOMPARE(mlt_properties_get_int(cloneProps, "height"), 8);
        src.reset();

        expectColor(downloadPixel(clone, 2, 4, 4, 8), {255, 0, 0, 255}, 4, "rotated clone");
        mlt_frame_close(clone);
    }

    void GpuMaskPipeline_data()
    {
        QTest::addColumn<int>("requestedFormat");
        QTest::newRow("private") << int(mlt_image_private);
        QTest::newRow("vulkan") << int(mlt_image_vulkan);
        QTest::newRow("rgba") << int(mlt_image_rgba);
        QTest::newRow("rgba64") << int(mlt_image_rgba64);
    }

    void GpuMaskPipeline()
    {
        QFETCH(int, requestedFormat);
        auto req = static_cast<mlt_image_format>(requestedFormat);
        if (req == mlt_image_vulkan
            && !mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Producer producer(profile, "color", "#ff0000");
        QVERIFY(producer.is_valid());
        Filter maskStart(profile, "mask_start", "placebo.shader");
        QVERIFY(maskStart.is_valid());
        maskStart.set("filter.shader_text", kLeftHalfMaskHook);

        Filter makeBlue(profile, "placebo.shader");
        QVERIFY(makeBlue.is_valid());
        makeBlue.set("shader_text", kMakeBlueHook);

        Filter maskApply(profile, "mask_apply", "placebo.blend");
        QVERIFY(maskApply.is_valid());

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = req;
        int width = 8;
        int height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(int(format), requestedFormat);
        QCOMPARE(frame->get_int("test_image"), 0);
        QCOMPARE(frame->get_int("get_image_error"), 0);
        QCOMPARE(width, 8);
        QCOMPARE(height, 8);
        if (req == mlt_image_private)
            QCOMPARE(QString(frame->get("mlt_image_private")), QString("placebo"));

        if (req == mlt_image_rgba) {
            expectColor(pixelAt(image, width, 2, 4), {0, 0, 255, 255}, 4, "left masked");
            expectColor(pixelAt(image, width, 6, 4), {255, 0, 0, 255}, 4, "right unmasked");
        } else if (req == mlt_image_rgba64) {
            expectColor(pixelAt64(image, width, 2, 4), {0, 0, 255, 255}, 4, "left masked 64");
            expectColor(pixelAt64(image, width, 6, 4), {255, 0, 0, 255}, 4, "right unmasked 64");
        } else {
            expectColor(downloadPixel(frame->get_frame(), 2, 4),
                        {0, 0, 255, 255},
                        4,
                        "left masked gpu");
            expectColor(downloadPixel(frame->get_frame(), 6, 4),
                        {255, 0, 0, 255},
                        4,
                        "right unmasked gpu");
        }
    }

    void LinearLightGpuMaskPipeline()
    {
        Producer producer(profile, "color", "#ff0000");
        QVERIFY(producer.is_valid());
        Filter toLinear(profile, "placebo.color_transform");
        QVERIFY(toLinear.is_valid());
        toLinear.set("force_trc", "linear");
        Filter maskStart(profile, "mask_start", "placebo.shader");
        maskStart.set("filter.shader_text", kLeftHalfMaskHook);
        Filter makeBlue(profile, "placebo.shader");
        makeBlue.set("shader_text", kMakeBlueHook);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        toLinear.process(*frame);
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_private;
        int width = 8;
        int height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_private);
        QCOMPARE(QString(frame->get("mlt_image_private")), QString("placebo"));
        QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_linear);
        expectColor(downloadPixel(frame->get_frame(), 2, 4), {0, 0, 255, 255}, 4, "linear left");
        expectColor(downloadPixel(frame->get_frame(), 6, 4), {255, 0, 0, 255}, 4, "linear right");
    }

    void ClipBlendModeDoesNotOverrideMaskApply()
    {
        Producer producer(profile, "color", "#ff0000");
        QVERIFY(producer.is_valid());
        Filter blendMode(profile, "placebo.blend_mode", "13"); // multiply
        QVERIFY(blendMode.is_valid());
        Filter maskStart(profile, "mask_start", "placebo.shader");
        maskStart.set("filter.shader_text", kLeftHalfMaskHook);
        Filter makeBlue(profile, "placebo.shader");
        makeBlue.set("shader_text", kMakeBlueHook);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        blendMode.process(*frame);
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_rgba;
        int width = 8;
        int height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_rgba);
        // Multiply of blue over red would be black; Source Over keeps blue.
        expectColor(pixelAt(image, width, 2, 4), {0, 0, 255, 255}, 4, "left source-over");
        expectColor(pixelAt(image, width, 6, 4), {255, 0, 0, 255}, 4, "right unmasked");
        // The clip's blend mode remains intact for track compositing.
        QCOMPARE(QString(frame->get("placebo.blend.mode")), QString("13"));
    }

    void StackedAndSequentialMasks()
    {
        // Stacked: two mask_start filters combined before one mask_apply.
        {
            Producer producer(profile, "color", "#ff0000");
            Filter maskStart1(profile, "mask_start", "placebo.shader");
            maskStart1.set("filter.shader_text", kLeftHalfMaskHook);
            Filter maskStart2(profile, "mask_start", "placebo.shader");
            maskStart2.set("filter.shader_text", kAddTopHalfMaskHook);
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("color_trc", "bt709");
            renderer->process(*frame);
            maskStart1.process(*frame);
            maskStart2.process(*frame);
            makeBlue.process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 8, height = 8;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 2, 2), {0, 0, 255, 255}, 4, "stacked top-left");
            expectColor(pixelAt(image, width, 2, 6), {0, 0, 255, 255}, 4, "stacked bottom-left");
            expectColor(pixelAt(image, width, 6, 2), {0, 0, 255, 255}, 4, "stacked top-right");
            expectColor(pixelAt(image, width, 6, 6), {255, 0, 0, 255}, 4, "stacked bottom-right");
        }

        // Sequential: two independent mask_start -> filter -> mask_apply pairs.
        {
            Producer producer(profile, "color", "#ff0000");
            Filter maskStart1(profile, "mask_start", "placebo.shader");
            maskStart1.set("filter.shader_text", kLeftHalfMaskHook);
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply1(profile, "mask_apply", "placebo.blend");

            Filter maskStart2(profile, "mask_start", "placebo.shader");
            maskStart2.set("filter.shader_text", kTopHalfMaskHook);
            Filter makeGreen(profile, "placebo.shader");
            makeGreen.set("shader_text", kMakeGreenHook);
            Filter maskApply2(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("color_trc", "bt709");
            renderer->process(*frame);
            maskStart1.process(*frame);
            makeBlue.process(*frame);
            maskApply1.process(*frame);
            maskStart2.process(*frame);
            makeGreen.process(*frame);
            maskApply2.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 8, height = 8;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 2, 2), {0, 255, 0, 255}, 4, "seq top-left");
            expectColor(pixelAt(image, width, 6, 2), {0, 255, 0, 255}, 4, "seq top-right");
            expectColor(pixelAt(image, width, 2, 6), {0, 0, 255, 255}, 4, "seq bottom-left");
            expectColor(pixelAt(image, width, 6, 6), {255, 0, 0, 255}, 4, "seq bottom-right");
        }
    }

    void MixedCpuAndGpuMaskPipeline()
    {
        // GPU mask -> CPU brightness -> GPU mask_apply(placebo.blend) -> Vulkan output.
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Producer producer(profile, "color", "#ff0000");
        Filter maskStart(profile, "mask_start", "placebo.shader");
        maskStart.set("filter.shader_text", kLeftHalfMaskHook);
        Filter brightness(profile, "brightness");
        QVERIFY(brightness.is_valid());
        brightness.set("level", 0.5);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        maskStart.process(*frame);
        brightness.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_vulkan;
        int width = 8, height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_vulkan);
        // Left half dimmed to ~128 red; right half stays full 255 red.
        expectColor(downloadPixel(frame->get_frame(), 2, 4), {128, 0, 0, 255}, 6, "mixed left");
        expectColor(downloadPixel(frame->get_frame(), 6, 4), {255, 0, 0, 255}, 4, "mixed right");
    }

    void MaskApplyWithoutMaskStartPassesThrough()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Producer producer(profile, "color", "#ff0000");
        Filter maskApply(profile, "mask_apply", "placebo.blend");
        QVERIFY(maskApply.is_valid());

        for (mlt_image_format req : {mlt_image_vulkan, mlt_image_private, mlt_image_rgba}) {
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            frame->set("color_trc", "bt709");
            renderer->process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = req;
            int width = 8, height = 8;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QCOMPARE(format, req);
            QCOMPARE(frame->get_int("get_image_error"), 0);
            if (req == mlt_image_rgba)
                expectColor(pixelAt(image, width, 4, 4), {255, 0, 0, 255}, 4, "passthrough rgba");
            else
                expectColor(downloadPixel(frame->get_frame(), 4, 4),
                            {255, 0, 0, 255},
                            4,
                            "passthrough gpu");
        }
    }

    void CpuMaskApplyWithGpuMaskStartAndVulkanConsumer()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Filter maskApply(profile, "mask_apply", "qtblend");
        if (!maskApply.is_valid())
            QSKIP("qtblend transition is unavailable");

        Producer producer(profile, "color", "#ff0000");
        Filter maskStart(profile, "mask_start", "placebo.shader");
        maskStart.set("filter.shader_text", kLeftHalfMaskHook);
        Filter makeBlue(profile, "placebo.shader");
        makeBlue.set("shader_text", kMakeBlueHook);

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_vulkan;
        int width = 8, height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_vulkan);
        QCOMPARE(frame->get_int("get_image_error"), 0);
        expectColor(downloadPixel(frame->get_frame(), 2, 4), {0, 0, 255, 255}, 4, "qtblend left");
        expectColor(downloadPixel(frame->get_frame(), 6, 4), {255, 0, 0, 255}, 4, "qtblend right");
    }

    void VignetteAlphaChannelMaskWithBlur()
    {
        Filter vignetteCheck(profile, "placebo.movit.vignette");
        if (!vignetteCheck.is_valid())
            QSKIP("placebo.movit.vignette shader is unavailable");

        Producer producer(profile, "color", "#ff0000");
        Filter maskStart(profile, "mask_start", "placebo.movit.vignette");
        maskStart.set("filter.param.channels", 8);
        maskStart.set("filter.param.inner_radius", 0.2);
        maskStart.set("filter.param.radius", 0.1);
        Filter makeBlue(profile, "placebo.shader");
        makeBlue.set("shader_text", kMakeBlueHook);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        frame->set("color_trc", "bt709");
        renderer->process(*frame);
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_private;
        int width = 8, height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_private);
        QCOMPARE(frame->get_int("get_image_error"), 0);
        // Inside vignette center -> blue; far corner outside vignette -> red.
        expectColor(downloadPixel(frame->get_frame(), 4, 4), {0, 0, 255, 255}, 4, "vignette center");
        expectColor(downloadPixel(frame->get_frame(), 0, 0), {255, 0, 0, 255}, 4, "vignette corner");
    }

    void CpuShapeMaskWithGpuFilterAndApply()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Filter shapeCheck(profile, "shape");
        if (!shapeCheck.is_valid())
            QSKIP("shape filter is unavailable");

        // loader attaches avcolor_space/imageconvert so shape's yuv422+alpha converts for GPU upload.
        Producer producer(profile, "loader", "color:#ff0000");
        QVERIFY(producer.is_valid());
        Filter maskStart(profile, "mask_start", "shape");
        maskStart.set("filter.resource", "%luma01.pgm");
        maskStart.set("filter.mix", 50);
        maskStart.set("filter.softness", 0);
        maskStart.set("filter.use_luminance", 1);
        maskStart.set("filter.use_mix", 1);
        Filter makeBlue(profile, "placebo.shader");
        makeBlue.set("shader_text", kMakeBlueHook);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        maskStart.process(*frame);
        makeBlue.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_vulkan;
        int width = 8, height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QCOMPARE(format, mlt_image_vulkan);
        QCOMPARE(frame->get_int("get_image_error"), 0);
        // %luma01.pgm is a horizontal bar wipe: left and right sides must differ (one blue, one red).
        Pixel left = downloadPixel(frame->get_frame(), 0, 4);
        Pixel right = downloadPixel(frame->get_frame(), 7, 4);
        const bool leftBlueRightRed = (left.b > 200 && left.r < 30 && right.r > 200 && right.b < 30);
        const bool leftRedRightBlue = (left.r > 200 && left.b < 30 && right.b > 200 && right.r < 30);
        QVERIFY2(leftBlueRightRed || leftRedRightBlue,
                 qPrintable(QString("shape mask left=(%1,%2,%3,%4) right=(%5,%6,%7,%8)")
                                .arg(left.r)
                                .arg(left.g)
                                .arg(left.b)
                                .arg(left.a)
                                .arg(right.r)
                                .arg(right.g)
                                .arg(right.b)
                                .arg(right.a)));
    }

    void CpuMaskWithPlaceboApplyConvertImage()
    {
        if (!mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr))
            QSKIP("The published placebo backend is not Vulkan");

        Filter shapeCheck(profile, "shape");
        if (!shapeCheck.is_valid())
            QSKIP("shape filter is unavailable");

        // loader attaches CPU converters to frame; no GPU filter runs on frame before mask_apply.
        // Fetching mlt_image_none returns a GPU image from placebo.blend on clone, whose GPU
        // converter must be merged onto frame so downstream convert_image() succeeds.
        Producer producer(profile, "loader", "color:#ff0000");
        QVERIFY(producer.is_valid());
        Filter maskStart(profile, "mask_start", "shape");
        maskStart.set("filter.resource", "%luma01.pgm");
        maskStart.set("filter.mix", 50);
        maskStart.set("filter.softness", 0);
        maskStart.set("filter.use_luminance", 1);
        maskStart.set("filter.use_mix", 1);
        Filter maskApply(profile, "mask_apply", "placebo.blend");

        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        maskStart.process(*frame);
        maskApply.process(*frame);

        mlt_image_format format = mlt_image_none;
        int width = 8, height = 8;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image);
        QVERIFY(mlt_image_format_is_gpu(format));
        QCOMPARE(frame->get_int("get_image_error"), 0);

        QCOMPARE(mlt_frame_convert_image(frame->get_frame(), &image, &format, mlt_image_rgba), 0);
        QCOMPARE(format, mlt_image_rgba);
        QVERIFY(image);
        Pixel p = {image[0], image[1], image[2], image[3]};
        expectColor(p, {255, 0, 0, 255}, 4, "converted cpu-mask gpu-apply pixel");
    }

    void PlaceboMatteFillRectangleAndCircle()
    {
        if (!gpuAvailable)
            QSKIP("No libplacebo GPU available");

        // Rectangle crop with opaque blue fill outside
        {
            Producer producer(profile, "color:#ff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte");
            QVERIFY(matte.is_valid());
            matte.set("shape", "rectangle");
            matte.set("rect", "25%/25%:50%x50%");
            matte.set("operation", "fill");
            matte.set("color", "#ff0000ff");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QCOMPARE(format, mlt_image_rgba);
            expectColor(pixelAt(image, width, 16, 16), {255, 0, 0, 255}, 4, "rect center");
            expectColor(pixelAt(image, width, 2, 2), {0, 0, 255, 255}, 4, "rect outside");
        }

        // Circle crop with transparent fill outside
        {
            Producer producer(profile, "color:#00ff00");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte", "circle");
            QVERIFY(matte.is_valid());
            matte.set("radius", 0.25);
            matte.set("operation", "fill");
            matte.set("color", "#00000000");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QCOMPARE(format, mlt_image_rgba);
            expectColor(pixelAt(image, width, 16, 16), {0, 255, 0, 255}, 4, "circle center");
            expectColor(pixelAt(image, width, 1, 1), {0, 0, 0, 0}, 4, "circle corner");
        }
    }

    void PlaceboMatteFillInvertCoverage()
    {
        if (!gpuAvailable)
            QSKIP("No libplacebo GPU available");

        // Fully transparent source: padding fills the rectangle, source alpha stays outside.
        {
            Producer producer(profile, "color:#00000000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte");
            QVERIFY(matte.is_valid());
            matte.set("shape", "rectangle");
            matte.set("rect", "25%/25%:50%x50%");
            matte.set("operation", "fill");
            matte.set("invert", 1);
            matte.set("color", "#ff0000ff");
            matte.set("softness", 0.0);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QCOMPARE(format, mlt_image_rgba);
            expectColor(pixelAt(image, width, 16, 16), {0, 0, 255, 255}, 8, "invert fill center");
            expectColor(pixelAt(image, width, 1, 1), {0, 0, 0, 0}, 8, "invert fill outside");
        }

        // Partially transparent red: outside keeps that alpha instead of the padding.
        {
            Producer producer(profile, "color:#80ff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte");
            QVERIFY(matte.is_valid());
            matte.set("shape", "rectangle");
            matte.set("rect", "25%/25%:50%x50%");
            matte.set("operation", "fill");
            matte.set("invert", 1);
            matte.set("color", "#ff0000ff");
            matte.set("softness", 0.0);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 16, 16), {0, 0, 255, 255}, 8, "partial center");
            Pixel outside = pixelAt(image, width, 1, 1);
            QVERIFY2(qAbs(outside.a - 128) <= 12,
                     qPrintable(QString("partial outside alpha %1").arg(outside.a)));
            QVERIFY(outside.r > outside.b);
        }

        // Feathered circle on a partially transparent source. Padding replaces
        // the interior, the source color and alpha stay outside, and the edge
        // blends instead of overwriting.
        {
            Producer producer(profile, "color:#80ff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte", "circle");
            QVERIFY(matte.is_valid());
            matte.set("radius", 0.35);
            matte.set("operation", "fill");
            matte.set("invert", 1);
            matte.set("color", "#ff0000ff");
            matte.set("softness", 0.2);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 16, 16), {0, 0, 255, 255}, 8, "feather center");
            Pixel outside = pixelAt(image, width, 0, 0);
            QVERIFY2(qAbs(outside.a - 128) <= 12,
                     qPrintable(QString("feather outside alpha %1").arg(outside.a)));
            QVERIFY(outside.r > 200 && outside.b < 40);
            bool feathered = false;
            for (int x = 0; x < width; ++x) {
                Pixel edge = pixelAt(image, width, x, 16);
                if (edge.a > outside.a + 20 && edge.a < 235 && edge.r > 40 && edge.b > 40)
                    feathered = true;
            }
            QVERIFY2(feathered, "feathered circle has no blended boundary");
        }
    }

    void PlaceboMatteShapesAndGradientsInMask()
    {
        if (!gpuAvailable)
            QSKIP("No libplacebo GPU available");

        const char *shapes[] = {"ellipse", "triangle", "diamond"};
        for (const char *shape : shapes) {
            Producer producer(profile, "color:#ff0000");
            QVERIFY(producer.is_valid());
            Filter maskStart(profile, "mask_start", "placebo.matte");
            maskStart.set("filter.shape", shape);
            maskStart.set("filter.rect", "20%/20%:60%x60%");
            maskStart.set("filter.operation", "overwrite");
            maskStart.set("filter.softness", 0.0);
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            maskStart.process(*frame);
            makeBlue.process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 16, 16), {0, 0, 255, 255}, 6, shape);
            expectColor(pixelAt(image, width, 1, 1), {255, 0, 0, 255}, 6, shape);
        }

        // Linear gradient: left side affected (blue), right side unaffected (red), middle blended
        {
            Producer producer(profile, "color:#ff0000");
            QVERIFY(producer.is_valid());
            Filter maskStart(profile, "mask_start", "placebo.matte");
            maskStart.set("filter.shape", "linear_gradient");
            maskStart.set("filter.rect", "0%/0%:100%x100%");
            maskStart.set("filter.softness", 1.0);
            maskStart.set("filter.operation", "overwrite");
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            maskStart.process(*frame);
            makeBlue.process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            Pixel left = pixelAt(image, width, 0, 16);
            Pixel mid = pixelAt(image, width, 16, 16);
            Pixel right = pixelAt(image, width, 31, 16);
            QVERIFY(left.b > 200 && left.r < 30);
            QVERIFY(right.r > 200 && right.b < 30);
            QVERIFY(mid.r > 80 && mid.b > 80);
        }
    }

    void PlaceboSourceMatteLumaAndAlpha()
    {
        if (!gpuAvailable)
            QSKIP("No libplacebo GPU available");

        // Luma wipe (%luma01.pgm) via placebo.source_matte inside mask_start/mask_apply
        {
            Producer producer(profile, "color:#ff0000");
            QVERIFY(producer.is_valid());
            Filter maskStart(profile, "mask_start", "placebo.source_matte");
            maskStart.set("filter.resource", "%luma01.pgm");
            maskStart.set("filter.use_luminance", 1);
            maskStart.set("filter.use_mix", 1);
            maskStart.set("filter.mix", 50.0);
            maskStart.set("filter.softness", 0.0);
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            maskStart.process(*frame);
            makeBlue.process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 16, height = 16;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            Pixel left = pixelAt(image, width, 1, 8);
            Pixel right = pixelAt(image, width, 14, 8);
            const bool leftBlueRightRed = (left.b > 200 && left.r < 30 && right.r > 200
                                           && right.b < 30);
            const bool leftRedRightBlue = (left.r > 200 && left.b < 30 && right.b > 200
                                           && right.r < 30);
            QVERIFY2(leftBlueRightRed || leftRedRightBlue,
                     qPrintable(QString("source_matte luma left=(%1,%2,%3,%4) right=(%5,%6,%7,%8)")
                                    .arg(left.r)
                                    .arg(left.g)
                                    .arg(left.b)
                                    .arg(left.a)
                                    .arg(right.r)
                                    .arg(right.g)
                                    .arg(right.b)
                                    .arg(right.a)));
        }

        // Alpha channel mode (use_luminance=0, use_mix=0) with semi-transparent color producer
        {
            Producer producer(profile, "color:#ffff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.source_matte", "color:#80000000");
            QVERIFY(matte.is_valid());
            matte.set("use_luminance", 0);
            matte.set("use_mix", 0);
            matte.set("operation", "overwrite");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 8, height = 8;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            Pixel p = pixelAt(image, width, 4, 4);
            expectColor(p, {255, 0, 0, 128}, 4, "source_matte alpha");
        }

        // Luma mix=100% with softness>0 must still reach full alpha on white pixels
        {
            Producer producer(profile, "color:#ffff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.source_matte", "color:#ffffffff");
            QVERIFY(matte.is_valid());
            matte.set("use_luminance", 1);
            matte.set("use_mix", 1);
            matte.set("mix", 100.0);
            matte.set("softness", 0.5);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            matte.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 8, height = 8;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 4, 4), {255, 0, 0, 255}, 4, "source_matte mix=100");
        }

        // Image file loaded via qimage/pixbuf + placebo.scale must not cache a GPU handle as CPU bytes
        {
            static const unsigned char kBmp2x1[] = {
                'B', 'M', 62, 0, 0, 0, 0,    0,    0,    0,    54,   0,    0,  0, 40, 0,
                0,   0,   2,  0, 0, 0, 1,    0,    0,    0,    1,    0,    24, 0, 0,  0,
                0,   0,   8,  0, 0, 0, 0,    0,    0,    0,    0,    0,    0,  0, 0,  0,
                0,   0,   0,  0, 0, 0, 0xff, 0xff, 0xff, 0x00, 0x00, 0x00, 0,  0,
            };
            QTemporaryFile tmp(QDir::tempPath() + "/mlt_source_matte_XXXXXX.bmp");
            QVERIFY(tmp.open());
            QCOMPARE(tmp.write(reinterpret_cast<const char *>(kBmp2x1), sizeof(kBmp2x1)),
                     qint64(sizeof(kBmp2x1)));
            tmp.flush();

            Producer producer(profile, "color:#ffff0000");
            QVERIFY(producer.is_valid());
            Filter maskStart(profile, "mask_start", "placebo.source_matte");
            maskStart.set("filter.resource", tmp.fileName().toUtf8().constData());
            maskStart.set("filter.use_luminance", 1);
            maskStart.set("filter.use_mix", 1);
            maskStart.set("filter.mix", 50.0);
            maskStart.set("filter.softness", 0.0);
            Filter makeBlue(profile, "placebo.shader");
            makeBlue.set("shader_text", kMakeBlueHook);
            Filter maskApply(profile, "mask_apply", "placebo.blend");

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            maskStart.process(*frame);
            makeBlue.process(*frame);
            maskApply.process(*frame);

            mlt_image_format format = mlt_image_rgba;
            int width = 16, height = 16;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            Pixel left = pixelAt(image, width, 1, 8);
            Pixel right = pixelAt(image, width, 14, 8);
            const bool leftBlueRightRed = (left.b > 200 && left.r < 30 && right.r > 200
                                           && right.b < 30);
            const bool leftRedRightBlue = (left.r > 200 && left.b < 30 && right.b > 200
                                           && right.r < 30);
            QVERIFY(leftBlueRightRed || leftRedRightBlue);
        }
    }

    void PlaceboMatteEdgeCasesAndOperations()
    {
        if (!gpuAvailable)
            QSKIP("No libplacebo GPU available");

        // Zero-radius circle must produce completely empty mask (no 1-pixel center dot)
        {
            Producer producer(profile, "color:#ff00ff00");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte", "circle");
            matte.set("radius", 0.0);
            matte.set("operation", "fill");
            matte.set("color", "#00000000");

            std::unique_ptr<Frame> frame(producer.get_frame());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 16, height = 16;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            expectColor(pixelAt(image, width, 8, 8), {0, 0, 0, 0}, 1, "zero-radius circle center");
        }

        // Radial gradient + invert
        {
            Producer producer(profile, "color:#ffff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte", "radial_gradient");
            matte.set("rect", "0%/0%:100%x100%");
            matte.set("softness", 1.0);
            matte.set("invert", 1);
            matte.set("operation", "overwrite");

            std::unique_ptr<Frame> frame(producer.get_frame());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 32, height = 32;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QVERIFY(pixelAt(image, width, 16, 16).a < 16);
            QVERIFY(pixelAt(image, width, 0, 0).a > 240);
        }

        // Alpha subtract operation: opaque source minus left-half rectangle => left alpha=0, right alpha=255
        {
            Producer producer(profile, "color:#ffff0000");
            QVERIFY(producer.is_valid());
            Filter matte(profile, "placebo.matte", "rectangle");
            matte.set("rect", "0%/0%:50%x100%");
            matte.set("operation", "subtract");

            std::unique_ptr<Frame> frame(producer.get_frame());
            matte.process(*frame);
            mlt_image_format format = mlt_image_rgba;
            int width = 16, height = 16;
            uint8_t *image = frame->get_image(format, width, height);
            QVERIFY(image);
            QVERIFY(pixelAt(image, width, 2, 8).a < 4);
            QVERIFY(pixelAt(image, width, 13, 8).a > 250);
        }
    }
};

QTEST_APPLESS_MAIN(TestPlaceboMask)

#include "test_placebo_mask.moc"
