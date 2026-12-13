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

#include <framework/mlt.h>
#include <memory>
#include <mlt++/Mlt.h>
#include <QtTest>
using namespace Mlt;

// --- helpers for convert_image tests ---

static int g_convert_calls = 0;
static int g_convert_b_calls = 0;

// A converter that always succeeds (returns 0).
static int convert_always(mlt_frame, uint8_t **, mlt_image_format *format, mlt_image_format output)
{
    ++g_convert_calls;
    *format = output;
    return 0;
}

// A converter that always fails (returns 1), letting the next one try.
static int convert_fail(mlt_frame frame,
                        uint8_t **image,
                        mlt_image_format *format,
                        mlt_image_format output)
{
    ++g_convert_calls;
    return mlt_frame_next_convert_image(frame, image, format, output);
}

// A second succeed converter used to verify fallback ordering.
static int convert_b(mlt_frame, uint8_t **, mlt_image_format *format, mlt_image_format output)
{
    ++g_convert_b_calls;
    *format = output;
    return 0;
}

static int fail_get_image(mlt_frame, uint8_t **, mlt_image_format *, int *, int *, int)
{
    return 1;
}

static int g_clone_calls = 0;
static uint8_t g_cloned_payload[16] = {42};

static int clone_gpu_stub(mlt_frame dst, mlt_frame src)
{
    ++g_clone_calls;
    mlt_image_format format = static_cast<mlt_image_format>(
        mlt_properties_get_int(MLT_FRAME_PROPERTIES(src), "format"));
    mlt_properties_set_int(MLT_FRAME_PROPERTIES(dst), "format", format);
    mlt_frame_set_image(dst, g_cloned_payload, 0, nullptr);
    return 0;
}

class TestFrame : public QObject
{
    Q_OBJECT

public:
    TestFrame() {}

private Q_SLOTS:
    void SharedImagePrivateType_data()
    {
        QTest::addColumn<int>("imageFormat");
        QTest::addColumn<QByteArray>("sourceType");
        QTest::addColumn<QByteArray>("destinationType");
        QTest::addColumn<bool>("nested");
        const int formats[] = {mlt_image_private, mlt_image_rgb, mlt_image_rgba, mlt_image_yuv422};
        const QByteArray types[] = {QByteArray(), QByteArray("alpha"), QByteArray("beta")};
        const QByteArray stale[] = {QByteArray(), QByteArray("stale"), QByteArray("alpha")};
        for (int format : formats) {
            for (int source = 0; source < 3; ++source) {
                for (int destination = 0; destination < 3; ++destination) {
                    for (bool nested : {false, true}) {
                        const QByteArray name = QByteArray::number(format) + '-'
                                                + QByteArray::number(source) + '-'
                                                + QByteArray::number(destination) + '-'
                                                + QByteArray::number(nested);
                        QTest::newRow(name.constData())
                            << format << types[source] << stale[destination] << nested;
                    }
                }
            }
        }
    }

    void SharedImagePrivateType()
    {
        QFETCH(int, imageFormat);
        QFETCH(QByteArray, sourceType);
        QFETCH(QByteArray, destinationType);
        QFETCH(bool, nested);
        using FrameOwner = std::unique_ptr<mlt_frame_s, decltype(&mlt_frame_close)>;
        FrameOwner source(mlt_frame_init(nullptr), mlt_frame_close);
        FrameOwner middle(mlt_frame_init(nullptr), mlt_frame_close);
        FrameOwner destination(mlt_frame_init(nullptr), mlt_frame_close);
        QVERIFY(source && middle && destination);
        uint8_t payload[64] = {};
        const auto sourceProperties = MLT_FRAME_PROPERTIES(source.get());
        const auto destinationProperties = MLT_FRAME_PROPERTIES(destination.get());
        mlt_frame_set_image(source.get(), payload, sizeof(payload), nullptr);
        mlt_properties_set_int(sourceProperties, "format", imageFormat);
        mlt_properties_set_int(sourceProperties, "width", 4);
        mlt_properties_set_int(sourceProperties, "height", 4);
        mlt_properties_set(sourceProperties,
                           "mlt_image_private",
                           sourceType.isNull() ? nullptr : sourceType.constData());
        mlt_properties_set(destinationProperties,
                           "mlt_image_private",
                           destinationType.isNull() ? nullptr : destinationType.constData());
        mlt_properties_set(MLT_FRAME_PROPERTIES(middle.get()),
                           "mlt_image_private",
                           "intermediate-stale");
        if (nested) {
            QCOMPARE(mlt_frame_prepend_image_from_service(middle.get(), source.get()), 0);
            QCOMPARE(mlt_frame_prepend_image_from_service(destination.get(), middle.get()), 0);
        } else {
            QCOMPARE(mlt_frame_prepend_image_from_service(destination.get(), source.get()), 0);
        }
        auto format = static_cast<mlt_image_format>(imageFormat);
        uint8_t *image = nullptr;
        int width = 0, height = 0;
        QCOMPARE(mlt_frame_get_image(destination.get(), &image, &format, &width, &height, 0), 0);
        QVERIFY(image == payload);
        QCOMPARE(int(format), imageFormat);
        QCOMPARE(width, 4);
        QCOMPARE(height, 4);
        const QByteArray expected = format == mlt_image_private ? sourceType : QByteArray();
        const char *actual = mlt_properties_get(destinationProperties, "mlt_image_private");
        QCOMPARE(actual == nullptr, expected.isNull());
        if (actual)
            QCOMPARE(QByteArray(actual), expected);
        QCOMPARE(QByteArray(mlt_properties_get(sourceProperties, "mlt_image_private")), sourceType);
        mlt_properties_set(sourceProperties, "mlt_image_private", "changed-after-share");
        actual = mlt_properties_get(destinationProperties, "mlt_image_private");
        QCOMPARE(actual == nullptr, expected.isNull());
        if (actual)
            QCOMPARE(QByteArray(actual), expected);
    }

    void FrameConstructorAddsReference()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_properties_ref_count(MLT_FRAME_PROPERTIES(frame)), 1);
        Frame f(frame);
        QCOMPARE(f.ref_count(), 2);
        mlt_frame_close(frame);
    }

    void CopyConstructorAddsReference()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_properties_ref_count(MLT_FRAME_PROPERTIES(frame)), 1);
        Frame f1(frame);
        QCOMPARE(f1.ref_count(), 2);
        Frame f2(f1);
        QCOMPARE(f1.ref_count(), 3);
        mlt_frame_close(frame);
    }

    void ConstCopyConstructorAddsReference()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_properties_ref_count(MLT_FRAME_PROPERTIES(frame)), 1);
        Frame f1(frame);
        QCOMPARE(f1.ref_count(), 2);
        const Frame &cf1 = f1; // Force const to avoid non-const constructor.
        Frame f2(cf1);
        QCOMPARE(f1.ref_count(), 3);
        QCOMPARE(f2.ref_count(), 3);
        mlt_frame_close(frame);
    }

    void DefaultConstructorIsNotValid()
    {
        Frame f1;
        QCOMPARE(f1.is_valid(), false);
        QCOMPARE(f1.ref_count(), 0);
    }

    void OperatorEqualsAddsReference()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_properties_ref_count(MLT_FRAME_PROPERTIES(frame)), 1);
        Frame f1(frame);
        QCOMPARE(f1.ref_count(), 2);
        Frame f2;
        f2 = f1;
        QCOMPARE(f1.ref_count(), 3);
        QCOMPARE(f2.ref_count(), 3);
        mlt_frame_close(frame);
    }

    void DestructionRemovesReference()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_properties_ref_count(MLT_FRAME_PROPERTIES(frame)), 1);
        Frame f1(frame);
        QCOMPARE(f1.ref_count(), 2);
        Frame *f2 = new Frame(f1);
        QCOMPARE(f2->ref_count(), 3);
        delete f2;
        QCOMPARE(f1.ref_count(), 2);
        mlt_frame_close(frame);
    }

    // --- convert_image dispatch tests ---

    void ConvertImageShimSetOnInit()
    {
        // mlt_frame_init must install the shim so the field is never NULL.
        mlt_frame frame = mlt_frame_init(NULL);
        QVERIFY(frame->convert_image == mlt_frame_convert_image);
        mlt_frame_close(frame);
    }

    void HasConvertImageFalseWhenEmpty()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        QCOMPARE(mlt_frame_has_convert_image(frame), 0);
        mlt_frame_close(frame);
    }

    void HasConvertImageTrueAfterAppend()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(frame, convert_always);
        QCOMPARE(mlt_frame_has_convert_image(frame), 1);
        mlt_frame_close(frame);
    }

    void AppendConvertImageDeduplicate()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(frame, convert_always);
        mlt_frame_append_convert_image(frame, convert_always); // duplicate — must be ignored
        // Invoke the dispatcher: a single converter should be called exactly once.
        g_convert_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        mlt_frame_convert_image(frame, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(g_convert_calls, 1);
        mlt_frame_close(frame);
    }

    void HasConvertImageTrueAfterPrepend()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_prepend_convert_image(frame, convert_always);
        QCOMPARE(mlt_frame_has_convert_image(frame), 1);
        mlt_frame_close(frame);
    }

    void PrependConvertImageDeduplicate()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_prepend_convert_image(frame, convert_always);
        mlt_frame_prepend_convert_image(frame, convert_always); // duplicate — must be ignored
        // Invoke the dispatcher: a single converter should be called exactly once.
        g_convert_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        mlt_frame_convert_image(frame, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(g_convert_calls, 1);
        mlt_frame_close(frame);
    }

    void ConvertImageFirstSuccessWins()
    {
        // fail → b: only b should run and succeed; fail tries next via mlt_frame_next_convert_image.
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(frame, convert_fail);
        mlt_frame_append_convert_image(frame, convert_b);
        g_convert_calls = 0;
        g_convert_b_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        int error = mlt_frame_convert_image(frame, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(error, 0);
        QCOMPARE(g_convert_calls, 1);   // convert_fail was called once
        QCOMPARE(g_convert_b_calls, 1); // convert_b succeeded
        QCOMPARE(fmt, mlt_image_rgba);
        mlt_frame_close(frame);
    }

    void ConvertImageAllFailReturnsError()
    {
        mlt_frame frame = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(frame, convert_fail);
        g_convert_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        int error = mlt_frame_convert_image(frame, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(error, 1); // no converter succeeded
        mlt_frame_close(frame);
    }

    void CopyConvertImagePropagatesToClone()
    {
        mlt_frame src = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(src, convert_always);
        mlt_frame dst = mlt_frame_clone(src, 0);
        QCOMPARE(mlt_frame_has_convert_image(dst), 1);
        g_convert_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        int error = mlt_frame_convert_image(dst, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(error, 0);
        QCOMPARE(g_convert_calls, 1);
        mlt_frame_close(dst);
        mlt_frame_close(src);
    }

    void CopyConvertImageDoesNotCopyTwice()
    {
        // mlt_frame_copy_convert_image() must not overwrite an existing list on dst.
        mlt_frame src = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(src, convert_always);
        mlt_frame dst = mlt_frame_init(NULL);
        mlt_frame_append_convert_image(dst, convert_b);
        mlt_frame_copy_convert_image(dst, src);
        // dst already had a list — its own converter (convert_b) must still be there.
        g_convert_calls = 0;
        g_convert_b_calls = 0;
        mlt_image_format fmt = mlt_image_rgb;
        mlt_frame_convert_image(dst, NULL, &fmt, mlt_image_rgba);
        QCOMPARE(g_convert_b_calls, 1); // dst's original converter ran
        QCOMPARE(g_convert_calls, 0);   // src's converter was NOT copied over
        mlt_frame_close(dst);
        mlt_frame_close(src);
    }

    void ToneOmitsGetImageError()
    {
        Factory::init();
        Profile profile;
        Producer producer(profile, "tone");
        QVERIFY(producer.is_valid());
        std::unique_ptr<Frame> frame(producer.get_frame());
        QVERIFY(frame && frame->is_valid());
        mlt_image_format format = mlt_image_yuv422;
        int width = 640;
        int height = 360;
        uint8_t *image = frame->get_image(format, width, height);
        QVERIFY(image != nullptr);
        QCOMPARE(frame->get_int("test_image"), 1);
        QCOMPARE(frame->get_int("get_image_error"), 0);
    }

    void FailedImageCallbackSetsGetImageError()
    {
        mlt_frame raw = mlt_frame_init(NULL);
        mlt_frame_push_get_image(raw, fail_get_image);
        mlt_image_format format = mlt_image_yuv422;
        int width = 320;
        int height = 240;
        uint8_t *image = NULL;
        mlt_frame_get_image(raw, &image, &format, &width, &height, 0);
        QVERIFY(image != nullptr);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(raw), "get_image_error"), 1);
        mlt_frame_close(raw);
    }

    void PrependImageFromServiceSharesGetImageError()
    {
        // Tractor output prepends the top track, which prepends the picture.
        // The consumer sees the outer frame after both shares.
        mlt_frame picture = mlt_frame_init(NULL);
        mlt_frame_push_get_image(picture, fail_get_image);
        mlt_frame track = mlt_frame_init(NULL);
        QCOMPARE(mlt_frame_prepend_image_from_service(track, picture), 0);
        mlt_frame output = mlt_frame_init(NULL);
        QCOMPARE(mlt_frame_prepend_image_from_service(output, track), 0);

        mlt_image_format format = mlt_image_yuv422;
        int width = 320;
        int height = 240;
        uint8_t *image = NULL;
        int error = mlt_frame_get_image(output, &image, &format, &width, &height, 0);
        QCOMPARE(error, 0);
        QVERIFY(image != nullptr);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(picture), "get_image_error"), 1);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(track), "get_image_error"), 1);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(output), "get_image_error"), 1);
        QCOMPARE(mlt_properties_get_int(MLT_FRAME_PROPERTIES(output), "test_image"), 0);

        mlt_frame_close(output);
        mlt_frame_close(track);
        mlt_frame_close(picture);
    }

    void DeepCloneDispatchesGpuHooks()
    {
        uint8_t src_payload[16] = {7};
        mlt_properties globals = mlt_global_properties();
        void *prev_vk = mlt_properties_get_data(globals, "mlt.clone.vulkan", nullptr);

        mlt_properties_set_data(globals,
                                "mlt.clone.vulkan",
                                (void *) clone_gpu_stub,
                                0,
                                nullptr,
                                nullptr);
        mlt_properties_set_data(globals,
                                "mlt.clone.private.testgpu",
                                (void *) clone_gpu_stub,
                                0,
                                nullptr,
                                nullptr);

        // Vulkan deep clone via mlt_frame_clone and mlt_frame_clone_image.
        mlt_frame vk_src = mlt_frame_init(nullptr);
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(vk_src), "format", mlt_image_vulkan);
        mlt_frame_set_image(vk_src, src_payload, 0, nullptr);
        g_clone_calls = 0;
        mlt_frame vk_clone = mlt_frame_clone(vk_src, 1);
        QCOMPARE(g_clone_calls, 1);
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(vk_clone), "image", nullptr),
                 (void *) g_cloned_payload);
        mlt_frame vk_img_clone = mlt_frame_clone_image(vk_src, 1);
        QCOMPARE(g_clone_calls, 2);
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(vk_img_clone), "image", nullptr),
                 (void *) g_cloned_payload);
        mlt_frame_close(vk_img_clone);
        mlt_frame_close(vk_clone);
        mlt_frame_close(vk_src);

        // Private subtype deep clone dispatches only matching subtype.
        mlt_frame priv_src = mlt_frame_init(nullptr);
        mlt_properties_set_int(MLT_FRAME_PROPERTIES(priv_src), "format", mlt_image_private);
        mlt_properties_set(MLT_FRAME_PROPERTIES(priv_src), "mlt_image_private", "testgpu");
        mlt_frame_set_image(priv_src, src_payload, 0, nullptr);
        g_clone_calls = 0;
        mlt_frame priv_clone = mlt_frame_clone(priv_src, 1);
        QCOMPARE(g_clone_calls, 1);
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(priv_clone), "image", nullptr),
                 (void *) g_cloned_payload);
        mlt_frame_close(priv_clone);

        // Unknown private subtype leaves image NULL without invoking hook.
        mlt_properties_set(MLT_FRAME_PROPERTIES(priv_src), "mlt_image_private", "other");
        g_clone_calls = 0;
        mlt_frame other_clone = mlt_frame_clone(priv_src, 1);
        QCOMPARE(g_clone_calls, 0);
        QCOMPARE(mlt_properties_get_data(MLT_FRAME_PROPERTIES(other_clone), "image", nullptr),
                 (void *) nullptr);
        mlt_frame_close(other_clone);
        mlt_frame_close(priv_src);

        if (prev_vk)
            mlt_properties_set_data(globals, "mlt.clone.vulkan", prev_vk, 0, nullptr, nullptr);
        else
            mlt_properties_clear(globals, "mlt.clone.vulkan");
        mlt_properties_clear(globals, "mlt.clone.private.testgpu");
    }
};

QTEST_APPLESS_MAIN(TestFrame)

#include "test_frame.moc"
