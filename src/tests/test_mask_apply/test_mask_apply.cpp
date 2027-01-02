/*
 * Copyright (C) 2027 Meltytech, LLC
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

#include <QLatin1String>
#include <QtTest>

#include <framework/mlt.h>
#include <mlt++/Mlt.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>

using namespace Mlt;

static void note(const char *message)
{
    if (!message)
        return;
    fprintf(stderr, "%s\n", message);
    fflush(stderr);
}

namespace {

const int kWidth = 64;
const int kHeight = 64;
const int kFrames = 24;
// Baseline is taken after this many frames have been closed.
const int kWarmup = 4;
const char *kOpaqueColor = "#ff804020";

struct Pixel
{
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 0;
    bool valid = false;

    bool operator==(const Pixel &other) const
    {
        return valid && other.valid && r == other.r && g == other.g && b == other.b && a == other.a;
    }

    bool operator!=(const Pixel &other) const { return !(*this == other); }
};

struct PullResult
{
    bool ok = false;
    Pixel pixel;
    Pixel corner;
    Pixel leftMid;
    Pixel rightMid;
    uint64_t warmupUsed = 0;
    uint64_t endUsed = 0;
    std::string error;
};

uint64_t g_poolUsed = 0;
int g_poolSeen = 0;

void poolLogCallback(void *service, int level, const char *fmt, va_list ap)
{
    (void) service;
    (void) level;
    char buf[1024];
    vsnprintf(buf, sizeof(buf), fmt, ap);
    const char *marker = strstr(buf, "bytes, used ");
    if (!marker)
        return;
    marker += strlen("bytes, used ");
    char *end = nullptr;
    unsigned long long value = strtoull(marker, &end, 10);
    if (end != marker) {
        g_poolUsed = value;
        g_poolSeen = 1;
    }
}

uint64_t poolUsedBytes()
{
    g_poolSeen = 0;
    mlt_pool_stat();
    return g_poolSeen ? g_poolUsed : 0;
}

// Same rounding mlt_pool_alloc uses, plus room for its release header.
int poolBlockBytes(int payload)
{
    int size = payload + 64;
    int block = 256;
    while (block < size)
        block *= 2;
    return block;
}

QString pixelText(const Pixel &pixel)
{
    if (!pixel.valid)
        return QStringLiteral("invalid");
    return QStringLiteral("(%1,%2,%3,%4)").arg(pixel.r).arg(pixel.g).arg(pixel.b).arg(pixel.a);
}

// Profile's destructor closes its mlt_profile and the class copies that
// pointer. A named return can close the caller's profile too. This prvalue
// owns a clone; C++20 constructs it in the caller, and the local profile is
// the only one closed here.
Profile makeProfile()
{
    Profile profile;
    profile.set_explicit(1);
    profile.set_width(kWidth);
    profile.set_height(kHeight);
    profile.set_sample_aspect(1, 1);
    profile.set_display_aspect(1, 1);
    profile.set_frame_rate(25, 1);
    profile.set_progressive(1);
    profile.set_colorspace(709);
    return Profile(mlt_profile_clone(profile.get_profile()));
}

Producer makeColor(Profile &profile, const char *color)
{
    Producer producer(profile, "color", color);
    producer.set("length", 40);
    producer.set_in_and_out(0, 39);
    producer.set("mlt_image_format", "rgba");
    return producer;
}

Pixel readPixel(const uint8_t *image, int width, int x, int y)
{
    Pixel pixel;
    if (!image || x < 0 || y < 0 || x >= width)
        return pixel;
    const uint8_t *p = image + (y * width + x) * 4;
    pixel.r = p[0];
    pixel.g = p[1];
    pixel.b = p[2];
    pixel.a = p[3];
    pixel.valid = true;
    return pixel;
}

// Pull one frame through the real producer, read one pixel, then close it.
PullResult pullOne(Producer &producer, int x, int y)
{
    PullResult result;
    std::unique_ptr<Frame> frame(producer.get_frame());
    if (!frame || !frame->get_frame()) {
        result.error = "get_frame returned null";
        note(result.error.c_str());
        return result;
    }
    mlt_image_format format = mlt_image_rgba;
    int width = kWidth;
    int height = kHeight;
    uint8_t *image = nullptr;
    int error = mlt_frame_get_image(frame->get_frame(), &image, &format, &width, &height, 0);
    if (error || !image) {
        result.error = "get_image failed";
        note(result.error.c_str());
        return result;
    }
    if (format != mlt_image_rgba || width != kWidth || height != kHeight) {
        char buf[128];
        snprintf(buf,
                 sizeof(buf),
                 "unexpected image geometry format %d %dx%d",
                 (int) format,
                 width,
                 height);
        result.error = buf;
        note(buf);
        return result;
    }
    result.pixel = readPixel(image, width, x, y);
    result.corner = readPixel(image, width, kWidth - 1, kHeight / 2);
    if (!result.pixel.valid) {
        result.error = "pixel read failed";
        return result;
    }
    result.ok = true;
    return result;
}

// The opaque shortcut keeps the mask clone on the output frame and drops
// its image before get_image returns. Closing the frame would hide that.
QString releasedCloneImage(mlt_frame frame)
{
    bool sawClone = false;
    mlt_properties properties = MLT_FRAME_PROPERTIES(frame);
    int count = mlt_properties_count(properties);
    for (int i = 0; i < count; i++) {
        const char *key = mlt_properties_get_name(properties, i);
        if (!key || strncmp(key, "_mask_applied_", 14) != 0)
            continue;
        sawClone = true;
        mlt_frame clone = (mlt_frame) mlt_properties_get_data(properties, key, NULL);
        if (!clone)
            return QStringLiteral("retained mask clone is null");
        if (mlt_properties_get_data(MLT_FRAME_PROPERTIES(clone), "image", NULL))
            return QStringLiteral("retained clone image is still set");
    }
    if (!sawClone)
        return QStringLiteral("retained mask clone is missing");
    return {};
}

// Pull kFrames through the real filter chain. Read a pixel before each close.
// When requireCloneImageReleased is set, the retained mask clone must already
// have no image. Paths that return the clone buffer leave that image in place.
PullResult pullMany(const char *name, Producer &producer, bool requireCloneImageReleased)
{
    PullResult result;
    for (int i = 0; i < kFrames; i++) {
        std::unique_ptr<Frame> frame(producer.get_frame());
        if (!frame || !frame->get_frame()) {
            result.error = "get_frame returned null";
            return result;
        }
        mlt_image_format format = mlt_image_rgba;
        int width = kWidth;
        int height = kHeight;
        uint8_t *image = nullptr;
        int error = mlt_frame_get_image(frame->get_frame(), &image, &format, &width, &height, 0);
        if (error || !image) {
            result.error = "get_image failed";
            return result;
        }
        if (format != mlt_image_rgba || width != kWidth || height != kHeight) {
            result.error = "unexpected image geometry";
            return result;
        }
        Pixel pixel = readPixel(image, width, 0, 0);
        Pixel corner = readPixel(image, width, kWidth - 1, kHeight / 2);
        Pixel leftMid = readPixel(image, width, width / 4, height / 2);
        Pixel rightMid = readPixel(image, width, (width * 3) / 4, height / 2);
        if (!pixel.valid || !corner.valid || !leftMid.valid || !rightMid.valid) {
            result.error = "pixel read failed";
            return result;
        }
        if (i == 0) {
            result.pixel = pixel;
            result.corner = corner;
            result.leftMid = leftMid;
            result.rightMid = rightMid;
        } else if (pixel != result.pixel || corner != result.corner || leftMid != result.leftMid
                   || rightMid != result.rightMid) {
            result.error = "picture changed between frames";
            result.pixel = pixel;
            result.corner = corner;
            result.leftMid = leftMid;
            result.rightMid = rightMid;
            return result;
        }
        if (requireCloneImageReleased) {
            QString clone = releasedCloneImage(frame->get_frame());
            if (!clone.isEmpty()) {
                result.error = clone.toStdString();
                note(result.error.c_str());
                return result;
            }
            if (i == 0) {
                char buf[160];
                snprintf(buf, sizeof(buf), "%s clone-image absent before close", name);
                note(buf);
            }
        }
        // unique_ptr closes the frame, including the mask clone, before the next pull.
        frame.reset();
        uint64_t used = poolUsedBytes();
        if (!g_poolSeen) {
            result.error = "mlt_pool_stat did not report used bytes";
            return result;
        }
        if (i + 1 == kWarmup)
            result.warmupUsed = used;
        result.endUsed = used;
        char buf[160];
        snprintf(buf, sizeof(buf), "%s frame %d pool-used %llu", name, i, (unsigned long long) used);
        note(buf);
    }
    result.ok = true;
    return result;
}

// Empty string means the run stayed flat. Failure text is returned to the test slot
// so QVERIFY2 there aborts the slot.
QString expectFlat(const char *name, const PullResult &result)
{
    const uint64_t limit = static_cast<uint64_t>(poolBlockBytes(kWidth * kHeight * 4)) * 2;
    uint64_t growth = 0;
    if (result.endUsed > result.warmupUsed)
        growth = result.endUsed - result.warmupUsed;
    note(QStringLiteral("%1 warmup %2 end %3 growth %4 limit %5 pixel %6 corner %7")
             .arg(name)
             .arg(result.warmupUsed)
             .arg(result.endUsed)
             .arg(growth)
             .arg(limit)
             .arg(pixelText(result.pixel))
             .arg(pixelText(result.corner))
             .toUtf8()
             .constData());
    if (!result.ok) {
        note(result.error.c_str());
        return QString::fromStdString(result.error);
    }
    if (result.warmupUsed == 0)
        return QStringLiteral("%1 pool used bytes were zero").arg(name);
    if (growth >= limit) {
        return QStringLiteral("%1 retained %2 bytes after warmup (limit %3)")
            .arg(name)
            .arg(growth)
            .arg(limit);
    }
    return {};
}

QString pixelMismatch(const char *what, const Pixel &actual, const Pixel &expected)
{
    if (actual == expected)
        return {};
    return QStringLiteral("%1 %2 != %3").arg(what, pixelText(actual), pixelText(expected));
}

} // namespace

class TestMaskApply : public QObject
{
    Q_OBJECT

public:
    TestMaskApply()
    {
        note("ctor");
        mlt_log_set_callback(poolLogCallback);
        note("callback set");
        Factory::init();
        note("factory init");
    }

private Q_SLOTS:
    void opaqueQtblendDoesNotLeakAndKeepsThePicture()
    {
        mlt_properties transitions = mlt_repository_transitions(mlt_factory_repository());
        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        QVERIFY(transitions);
        QVERIFY(filters);
        QVERIFY2(mlt_properties_exists(transitions, "qtblend"), "qtblend transition is required");
        QVERIFY2(mlt_properties_exists(transitions, "composite"),
                 "composite transition is required");
        QVERIFY2(mlt_properties_exists(filters, "mask_start"), "mask_start is required");
        QVERIFY2(mlt_properties_exists(filters, "mask_apply"), "mask_apply is required");
        QVERIFY2(mlt_properties_exists(filters, "brightness"), "brightness is required");
        QVERIFY2(mlt_properties_exists(filters, "imageconvert"), "imageconvert is required");

        Profile profile = makeProfile();
        QVERIFY(profile.is_valid());
        note("slot begin");

        // Reference pictures come from the real producers, not from literal channel values.
        Producer plain(makeColor(profile, kOpaqueColor));
        QVERIFY(plain.is_valid());
        PullResult bottom = pullOne(plain, 0, 0);
        QVERIFY2(bottom.ok, bottom.error.c_str());

        Producer darkened(makeColor(profile, kOpaqueColor));
        Filter darken(profile, "brightness", nullptr);
        QVERIFY(darken.is_valid());
        darken.set_in_and_out(0, 39);
        darken.set("level", 0.5);
        darkened.attach(darken);
        PullResult top = pullOne(darkened, 0, 0);
        QVERIFY2(top.ok, top.error.c_str());
        QVERIFY(top.pixel != bottom.pixel);

        Producer faded(makeColor(profile, kOpaqueColor));
        Filter fade(profile, "brightness", nullptr);
        QVERIFY(fade.is_valid());
        fade.set_in_and_out(0, 39);
        fade.set("level", 0.0);
        fade.set("alpha", 0.38);
        faded.attach(fade);
        PullResult fadedPixel = pullOne(faded, 0, 0);
        QVERIFY2(fadedPixel.ok, fadedPixel.error.c_str());
        QVERIFY(fadedPixel.pixel != bottom.pixel);

        // Issue chain: opaque color, mask_start brightness level 1, default mask_apply.
        // The default transition is qtblend. frei0r.cairoblend returns this same
        // buffer when every pixel is opaque.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter maskStart(profile, "mask_start", "brightness");
            Filter maskApply(profile, "mask_apply", nullptr);
            QVERIFY(maskStart.is_valid());
            QVERIFY(maskApply.is_valid());
            const char *transition = maskApply.get("transition");
            QVERIFY(transition);
            QCOMPARE(QLatin1String(transition), QLatin1String("qtblend"));
            maskStart.set_in_and_out(0, 39);
            maskApply.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            producer.attach(maskStart);
            producer.attach(maskApply);
            PullResult result = pullMany("opaque-qtblend", producer, true);
            QString flat = expectFlat("opaque-qtblend", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QString pixels = pixelMismatch("opaque pixel", result.pixel, bottom.pixel);
            QVERIFY2(pixels.isEmpty(), qPrintable(pixels));
        }

        // Fully opaque cover whose top image differs from the pre-mask clone.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter maskStart(profile, "mask_start", "brightness");
            Filter between(profile, "brightness", nullptr);
            Filter maskApply(profile, "mask_apply", nullptr);
            QVERIFY(maskStart.is_valid());
            QVERIFY(between.is_valid());
            QVERIFY(maskApply.is_valid());
            maskStart.set_in_and_out(0, 39);
            between.set_in_and_out(0, 39);
            maskApply.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            between.set("level", 0.5);
            producer.attach(maskStart);
            producer.attach(between);
            producer.attach(maskApply);
            PullResult result = pullMany("opaque-top-differs", producer, true);
            QString flat = expectFlat("opaque-top-differs", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QString pixels = pixelMismatch("top pixel", result.pixel, top.pixel);
            QVERIFY2(pixels.isEmpty(), qPrintable(pixels));
            QVERIFY(result.pixel != bottom.pixel);
        }

        // Partial alpha (~0.38) must blend and stay flat.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter maskStart(profile, "mask_start", "brightness");
            Filter between(profile, "brightness", nullptr);
            Filter maskApply(profile, "mask_apply", nullptr);
            QVERIFY(maskStart.is_valid());
            QVERIFY(between.is_valid());
            QVERIFY(maskApply.is_valid());
            maskStart.set_in_and_out(0, 39);
            between.set_in_and_out(0, 39);
            maskApply.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            between.set("level", 0.0);
            between.set("alpha", 0.38);
            producer.attach(maskStart);
            producer.attach(between);
            producer.attach(maskApply);
            PullResult result = pullMany("partial-alpha", producer, false);
            QString flat = expectFlat("partial-alpha", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QVERIFY(result.pixel != bottom.pixel);
            QVERIFY(result.pixel != fadedPixel.pixel);
        }

        // transition=composite on an opaque image stays flat.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter convert(profile, "imageconvert", nullptr);
            Filter maskStart(profile, "mask_start", "brightness");
            Filter maskApply(profile, "mask_apply", "composite");
            QVERIFY(convert.is_valid());
            QVERIFY(maskStart.is_valid());
            QVERIFY(maskApply.is_valid());
            convert.set_in_and_out(0, 39);
            maskStart.set_in_and_out(0, 39);
            maskApply.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            producer.attach(convert);
            producer.attach(maskStart);
            producer.attach(maskApply);
            PullResult result = pullMany("composite", producer, false);
            QString flat = expectFlat("composite", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QVERIFY(result.pixel.valid);
            QVERIFY(result.pixel.r != 0 || result.pixel.g != 0 || result.pixel.b != 0);
        }

        // A mask geometry that does not cover the frame stays flat and keeps both parents.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter maskStart(profile, "mask_start", "brightness");
            Filter between(profile, "brightness", nullptr);
            Filter maskApply(profile, "mask_apply", nullptr);
            QVERIFY(maskStart.is_valid());
            QVERIFY(between.is_valid());
            QVERIFY(maskApply.is_valid());
            maskStart.set_in_and_out(0, 39);
            between.set_in_and_out(0, 39);
            maskApply.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            between.set("level", 0.5);
            // Left half, in pixels, stretched to the rect. Percent strings are
            // scaled again by qtblend only when the stored text still contains %.
            QByteArray rect = QStringLiteral("0 0 %1 %2 1").arg(kWidth / 2).arg(kHeight).toUtf8();
            maskApply.set("transition.rect", rect.constData());
            maskApply.set("transition.distort", 1);
            producer.attach(maskStart);
            producer.attach(between);
            producer.attach(maskApply);
            PullResult result = pullMany("partial-cover", producer, false);
            QString flat = expectFlat("partial-cover", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QString left = pixelMismatch("covered pixel", result.leftMid, top.pixel);
            QVERIFY2(left.isEmpty(), qPrintable(left));
            QString right = pixelMismatch("uncovered pixel", result.rightMid, bottom.pixel);
            QVERIFY2(right.isEmpty(), qPrintable(right));
        }

        // mask_start alone stays flat.
        {
            Producer producer(makeColor(profile, kOpaqueColor));
            Filter maskStart(profile, "mask_start", "brightness");
            QVERIFY(maskStart.is_valid());
            maskStart.set_in_and_out(0, 39);
            maskStart.set("filter.level", 1);
            producer.attach(maskStart);
            PullResult result = pullMany("mask-start-only", producer, false);
            QString flat = expectFlat("mask-start-only", result);
            QVERIFY2(flat.isEmpty(), qPrintable(flat));
            QString pixels = pixelMismatch("mask_start pixel", result.pixel, bottom.pixel);
            QVERIFY2(pixels.isEmpty(), qPrintable(pixels));
        }
    }
};

QTEST_APPLESS_MAIN(TestMaskApply)

#include "test_mask_apply.moc"
