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

#include <QFile>
#include <QTemporaryDir>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>

using namespace Mlt;

namespace {

bool writeTextFile(const QString &path, const QByteArray &content)
{
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
        return false;
    return f.write(content) == content.size();
}

// 2x2x2 identity 3D .cube LUT: (r, g, b) -> (r, g, b).
QByteArray makeIdentityCube3D()
{
    QByteArray out;
    out += "TITLE \"Identity\"\n";
    out += "LUT_3D_SIZE 2\n";
    for (int b = 0; b < 2; b++) {
        for (int g = 0; g < 2; g++) {
            for (int r = 0; r < 2; r++) {
                out += QString("%1 %2 %3\n").arg(r).arg(g).arg(b).toUtf8();
            }
        }
    }
    return out;
}

// 2x2x2 3D .cube LUT swapping channels: (r, g, b) -> (b, r, g).
QByteArray makeSwapCube3D()
{
    QByteArray out;
    out += "TITLE \"Swap RGB\"\n";
    out += "LUT_3D_SIZE 2\n";
    for (int b = 0; b < 2; b++) {
        for (int g = 0; g < 2; g++) {
            for (int r = 0; r < 2; r++) {
                out += QString("%1 %2 %3\n").arg(b).arg(r).arg(g).toUtf8();
            }
        }
    }
    return out;
}

// 9x9x9 3D .cube LUT adding +0.25 to each channel (clamped to [0, 1]).
// This affine lift does not commute with gamma, distinguishing native vs normalized on linear frames.
QByteArray makeLiftCube3D()
{
    const int n = 9;
    QByteArray out;
    out += "TITLE \"Lift +0.25\"\n";
    out += QString("LUT_3D_SIZE %1\n").arg(n).toUtf8();
    for (int b = 0; b < n; b++) {
        for (int g = 0; g < n; g++) {
            for (int r = 0; r < n; r++) {
                double rf = std::min(1.0, double(r) / (n - 1) + 0.25);
                double gf = std::min(1.0, double(g) / (n - 1) + 0.25);
                double bf = std::min(1.0, double(b) / (n - 1) + 0.25);
                out += QString("%1 %2 %3\n")
                           .arg(rf, 0, 'f', 6)
                           .arg(gf, 0, 'f', 6)
                           .arg(bf, 0, 'f', 6)
                           .toUtf8();
            }
        }
    }
    return out;
}

// 17-entry 1D .cube LUT inverting RGB: x -> 1 - x.
QByteArray makeInvertCube1D()
{
    const int n = 17;
    QByteArray out;
    out += "TITLE \"Invert 1D\"\n";
    out += QString("LUT_1D_SIZE %1\n").arg(n).toUtf8();
    for (int i = 0; i < n; i++) {
        double v = 1.0 - double(i) / (n - 1);
        out += QString("%1 %2 %3\n").arg(v, 0, 'f', 6).arg(v, 0, 'f', 6).arg(v, 0, 'f', 6).toUtf8();
    }
    return out;
}

std::unique_ptr<Frame> makeSolidRgbaFrame(
    int w, int h, uint8_t r, uint8_t g, uint8_t b, uint8_t a, mlt_color_trc trc)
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
    frame->set("colorspace", 709);
    frame->set("color_trc", int(trc));
    return frame;
}

std::unique_ptr<Frame> makeSolidRgba64Frame(
    int w, int h, uint16_t r, uint16_t g, uint16_t b, uint16_t a, mlt_color_trc trc)
{
    const int size = mlt_image_format_size(mlt_image_rgba64, w, h, nullptr);
    auto *pixels = static_cast<uint8_t *>(mlt_pool_alloc(size));
    if (!pixels)
        return nullptr;
    const uint16_t val[4] = {r, g, b, a};
    for (int i = 0; i < w * h; i++)
        std::memcpy(pixels + i * 8, val, sizeof(val));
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
    frame->set("width", w);
    frame->set("height", h);
    frame->set("colorspace", 709);
    frame->set("color_trc", int(trc));
    return frame;
}

} // namespace

class TestPlaceboLut3D : public QObject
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
        if (!mlt_properties_exists(filters, "placebo.lut3d"))
            QSKIP("placebo.lut3d is unavailable");

        profile.set_width(8);
        profile.set_height(8);
        profile.set_progressive(1);
        profile.set_colorspace(709);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(1, 1);
        profile.set_explicit(1);

        Filter probe(profile, "placebo.lut3d");
        QVERIFY(probe.is_valid());
        Filter scale(profile, "placebo.scale");
        gpuAvailable = scale.is_valid();
    }

    void MetadataRegistered()
    {
        Repository *repo = Factory::init();
        std::unique_ptr<Properties> meta(repo->metadata(mlt_service_filter_type, "placebo.lut3d"));
        QVERIFY(meta && meta->is_valid());
        QCOMPARE(QString::fromUtf8(meta->get("identifier")), QStringLiteral("placebo.lut3d"));
    }

    void PassThroughWhenUnconfiguredOrInvalid()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString badPath = dir.filePath("bad.cube");
        QVERIFY(writeTextFile(badPath, "NOT A VALID CUBE FILE\n"));
        const QString swapPath = dir.filePath("swap.cube");
        QVERIFY(writeTextFile(swapPath, makeSwapCube3D()));

        // 1) Empty resource passes through unchanged.
        {
            Filter lut(profile, "placebo.lut3d");
            QVERIFY(lut.is_valid());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(img[0], uint8_t(200));
            QCOMPARE(img[1], uint8_t(100));
            QCOMPARE(img[2], uint8_t(50));
            QCOMPARE(img[3], uint8_t(255));
        }

        // 2) Missing file passes through unchanged.
        {
            Filter lut(profile, "placebo.lut3d");
            lut.set("resource", dir.filePath("does_not_exist.cube").toUtf8().constData());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY(qAbs(int(img[0]) - 200) <= 2);
            QVERIFY(qAbs(int(img[1]) - 100) <= 2);
            QVERIFY(qAbs(int(img[2]) - 50) <= 2);
        }

        // 3) Malformed .cube file passes through unchanged.
        {
            Filter lut(profile, "placebo.lut3d");
            lut.set("resource", badPath.toUtf8().constData());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY(qAbs(int(img[0]) - 200) <= 2);
            QVERIFY(qAbs(int(img[1]) - 100) <= 2);
            QVERIFY(qAbs(int(img[2]) - 50) <= 2);
        }

        // 4) intensity = 0, negative, and NaN pass through unchanged even with a valid LUT.
        for (const char *val : {"0.0", "-0.5", "nan"}) {
            Filter lut(profile, "placebo.lut3d", swapPath.toUtf8().constData());
            lut.set("intensity", val);
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(img[0], uint8_t(200));
            QCOMPARE(img[1], uint8_t(100));
            QCOMPARE(img[2], uint8_t(50));
        }

        // 5) Directory path fails cleanly and passes through unchanged.
        {
            Filter lut(profile, "placebo.lut3d", dir.path().toUtf8().constData());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY(qAbs(int(img[0]) - 200) <= 2);
            QVERIFY(qAbs(int(img[1]) - 100) <= 2);
            QVERIFY(qAbs(int(img[2]) - 50) <= 2);
        }

        // 6) mlt_image_none request passes through without error.
        {
            Filter lut(profile, "placebo.lut3d", swapPath.toUtf8().constData());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_none;
            int w = 8, h = 8;
            QVERIFY(frame->get_image(fmt, w, h));
            QCOMPARE(fmt, mlt_image_rgba);
        }
    }

    void Cube3DLutFormats()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString swapPath = dir.filePath("swap.cube");
        QVERIFY(writeTextFile(swapPath, makeSwapCube3D()));

        Filter lut(profile, "placebo.lut3d", swapPath.toUtf8().constData());
        QVERIFY(lut.is_valid());

        // 1) mlt_image_rgba: (200, 100, 50, 255) -> (50, 200, 100, 255).
        {
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_rgba);
            QVERIFY2(qAbs(int(img[0]) - 50) <= 2 && qAbs(int(img[1]) - 200) <= 2
                         && qAbs(int(img[2]) - 100) <= 2 && img[3] == 255,
                     qPrintable(
                         QString("rgba=%1,%2,%3,%4").arg(img[0]).arg(img[1]).arg(img[2]).arg(img[3])));
        }

        // 2) mlt_image_rgba64: preserves 16-bit precision.
        {
            auto frame = makeSolidRgba64Frame(8, 8, 50000, 25000, 10000, 65535, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba64;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_rgba64);
            uint16_t out[4];
            std::memcpy(out, img, sizeof(out));
            QVERIFY2(
                qAbs(int(out[0]) - 10000) <= 16 && qAbs(int(out[1]) - 50000) <= 16
                    && qAbs(int(out[2]) - 25000) <= 16 && out[3] >= 65530,
                qPrintable(
                    QString("rgba64=%1,%2,%3,%4").arg(out[0]).arg(out[1]).arg(out[2]).arg(out[3])));
        }

        // 3) mlt_image_private stays on the GPU as a placebo texture.
        {
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_private;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QCOMPARE(fmt, mlt_image_private);
            QCOMPARE(QString::fromUtf8(frame->get("mlt_image_private")), QStringLiteral("placebo"));
        }
    }

    void Cube1DLut()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString invPath = dir.filePath("invert1d.cube");
        QVERIFY(writeTextFile(invPath, makeInvertCube1D()));

        Filter lut(profile, "placebo.lut3d", invPath.toUtf8().constData());
        QVERIFY(lut.is_valid());
        auto frame = makeSolidRgbaFrame(8, 8, 40, 128, 220, 255, mlt_color_trc_bt709);
        QVERIFY(frame);
        lut.process(*frame);
        mlt_image_format fmt = mlt_image_rgba;
        int w = 8, h = 8;
        uint8_t *img = frame->get_image(fmt, w, h);
        QVERIFY(img);
        QVERIFY2(qAbs(int(img[0]) - 215) <= 3 && qAbs(int(img[1]) - 127) <= 3
                     && qAbs(int(img[2]) - 35) <= 3,
                 qPrintable(QString("rgb=%1,%2,%3").arg(img[0]).arg(img[1]).arg(img[2])));
    }

    void LinearLightLutTypes()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString liftPath = dir.filePath("lift.cube");
        QVERIFY(writeTextFile(liftPath, makeLiftCube3D()));

        Filter toLinear(profile, "placebo.color_transform");
        Filter toBt709(profile, "placebo.color_transform");
        QVERIFY(toLinear.is_valid() && toBt709.is_valid());
        toBt709.set("force_trc", "bt709");

        // 1) Baseline: bt709 frame with native LUT (+0.25 lift on 64 -> ~128).
        uint8_t directGamma = 0;
        {
            Filter lut(profile, "placebo.lut3d", liftPath.toUtf8().constData());
            auto frame = makeSolidRgbaFrame(8, 8, 64, 64, 64, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            directGamma = img[0];
            QVERIFY2(qAbs(int(directGamma) - 128) <= 3,
                     qPrintable(QString("directGamma=%1").arg(directGamma)));
        }

        // 2) Linear frame with lut_type=native and consumer.color_trc=bt709:
        //    must round-trip through bt709 so result matches directGamma and keeps color_trc=linear.
        {
            Filter lut(profile, "placebo.lut3d", liftPath.toUtf8().constData());
            lut.set("lut_type", "native");
            auto frame = makeSolidRgbaFrame(8, 8, 64, 64, 64, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");

            toLinear.process(*frame);
            lut.process(*frame);

            // Verify GPU frame stays in linear light after placebo.lut3d.
            mlt_image_format pfmt = mlt_image_private;
            int w = 8, h = 8;
            QVERIFY(frame->get_image(pfmt, w, h));
            QCOMPARE(mlt_image_color_trc_id(frame->get("color_trc")), mlt_color_trc_linear);

            // Convert back to bt709 for comparison.
            toBt709.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY2(qAbs(int(img[0]) - int(directGamma)) <= 3,
                     qPrintable(
                         QString("linearNative=%1 expected ~%2").arg(img[0]).arg(directGamma)));
        }

        // 3) Linear frame with lut_type=normalized: operates in linear light, producing
        //    a noticeably brighter result (~151 vs ~128) when converted back to bt709.
        {
            Filter lut(profile, "placebo.lut3d", liftPath.toUtf8().constData());
            lut.set("lut_type", "normalized");
            auto frame = makeSolidRgbaFrame(8, 8, 64, 64, 64, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");

            toLinear.process(*frame);
            lut.process(*frame);
            toBt709.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY2(int(img[0]) - int(directGamma) >= 15,
                     qPrintable(
                         QString("linearNormalized=%1 directGamma=%2").arg(img[0]).arg(directGamma)));
        }

        // 4) lut_type=conversion succeeds and applies the LUT.
        {
            Filter lut(profile, "placebo.lut3d", liftPath.toUtf8().constData());
            lut.set("lut_type", "conversion");
            auto frame = makeSolidRgbaFrame(8, 8, 64, 64, 64, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY2(qAbs(int(img[0]) - 128) <= 3, qPrintable(QString("conversion=%1").arg(img[0])));
        }

        // 5) Linear HDR (PQ) with identity LUT under lut_type=native preserves
        //    highlights above SDR white without tone-mapping or clipping.
        {
            const QString idPath = dir.filePath("identity.cube");
            QVERIFY(writeTextFile(idPath, makeIdentityCube3D()));
            Filter lut(profile, "placebo.lut3d", idPath.toUtf8().constData());
            lut.set("lut_type", "native");
            Filter toPq(profile, "placebo.color_transform");
            QVERIFY(toPq.is_valid());
            toPq.set("force_trc", "smpte2084");

            // PQ code value 49152/65535 (~0.75) corresponds to ~1000 nits (well above 203-nit SDR white).
            const uint16_t pqHighlight = 49152;
            auto frame = makeSolidRgba64Frame(8,
                                              8,
                                              pqHighlight,
                                              pqHighlight,
                                              pqHighlight,
                                              65535,
                                              mlt_color_trc_smpte2084);
            QVERIFY(frame);
            frame->set("colorspace", 2020);
            frame->set("color_primaries", int(mlt_color_pri_bt2020));
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "smpte2084");

            toLinear.process(*frame);
            lut.process(*frame);
            toPq.process(*frame);

            mlt_image_format fmt = mlt_image_rgba64;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            uint16_t out[4];
            std::memcpy(out, img, sizeof(out));
            QVERIFY2(qAbs(int(out[0]) - int(pqHighlight)) <= 64,
                     qPrintable(
                         QString("pqHighlight=%1 expected ~%2").arg(out[0]).arg(pqHighlight)));
        }
    }

    void IntensityAnimationAndAlpha()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString swapPath = dir.filePath("swap.cube");
        QVERIFY(writeTextFile(swapPath, makeSwapCube3D()));

        Filter lut(profile, "placebo.lut3d", swapPath.toUtf8().constData());
        QVERIFY(lut.is_valid());
        lut.set("intensity", "0=0.0;10=1.0");
        lut.set_in_and_out(0, 10);

        // Input: (200, 40, 80, 128), full LUT output: (80, 200, 40, 128).
        // Frame 0 (0.0): (200, 40, 80, 128)
        // Frame 5 (0.5): (140, 120, 60, 128)
        // Frame 10 (1.0): (80, 200, 40, 128)
        const int positions[3] = {0, 5, 10};
        const int expected[3][4] = {
            {200, 40, 80, 128},
            {140, 120, 60, 128},
            {80, 200, 40, 128},
        };

        for (int i = 0; i < 3; i++) {
            auto frame = makeSolidRgbaFrame(8, 8, 200, 40, 80, 128, mlt_color_trc_bt709);
            QVERIFY(frame);
            mlt_frame_set_position(frame->get_frame(), positions[i]);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            for (int c = 0; c < 4; c++) {
                QVERIFY2(qAbs(int(img[c]) - expected[i][c]) <= 3,
                         qPrintable(QString("pos=%1 ch=%2 got=%3 expected=%4")
                                        .arg(positions[i])
                                        .arg(c)
                                        .arg(img[c])
                                        .arg(expected[i][c])));
            }
        }
    }

    void HotReload()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString lutPath = dir.filePath("dynamic.cube");
        QVERIFY(writeTextFile(lutPath, makeSwapCube3D()));

        Filter lut(profile, "placebo.lut3d", lutPath.toUtf8().constData());
        QVERIFY(lut.is_valid());

        auto renderPixel = [&]() -> std::array<uint8_t, 4> {
            auto frame = makeSolidRgbaFrame(8, 8, 200, 100, 50, 255, mlt_color_trc_bt709);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            if (!img)
                return {0, 0, 0, 0};
            return {img[0], img[1], img[2], img[3]};
        };

        // Initial: swap LUT -> (50, 200, 100).
        auto p1 = renderPixel();
        QVERIFY(qAbs(int(p1[0]) - 50) <= 2 && qAbs(int(p1[1]) - 200) <= 2);

        // Overwrite same path with 1D invert LUT (different size triggers reload even within 1s).
        QVERIFY(writeTextFile(lutPath, makeInvertCube1D()));
        auto p2 = renderPixel();
        QVERIFY2(qAbs(int(p2[0]) - 55) <= 3 && qAbs(int(p2[1]) - 155) <= 3
                     && qAbs(int(p2[2]) - 205) <= 3,
                 qPrintable(QString("p2=%1,%2,%3").arg(p2[0]).arg(p2[1]).arg(p2[2])));

        // Corrupt the file -> graceful pass-through (200, 100, 50).
        QVERIFY(writeTextFile(lutPath, "INVALID\n"));
        auto p3 = renderPixel();
        QVERIFY(qAbs(int(p3[0]) - 200) <= 2 && qAbs(int(p3[1]) - 100) <= 2);

        // Restore swap LUT -> recovers.
        QVERIFY(writeTextFile(lutPath, makeSwapCube3D()));
        auto p4 = renderPixel();
        QVERIFY(qAbs(int(p4[0]) - 50) <= 2 && qAbs(int(p4[1]) - 200) <= 2);
    }

    void PartialIntensityAcrossFormats()
    {
        if (!gpuAvailable)
            QSKIP("No GPU available for libplacebo");

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString swapPath = dir.filePath("swap.cube");
        QVERIFY(writeTextFile(swapPath, makeSwapCube3D()));

        Filter lut(profile, "placebo.lut3d", swapPath.toUtf8().constData());
        QVERIFY(lut.is_valid());
        lut.set("intensity", 0.5);

        // 1) 16-bit rgba64 blend: (50000, 10000, 30000) mixed 50% with (30000, 50000, 10000)
        //    -> (40000, 30000, 20000), alpha preserved.
        {
            auto frame = makeSolidRgba64Frame(8, 8, 50000, 10000, 30000, 32768, mlt_color_trc_bt709);
            QVERIFY(frame);
            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba64;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            uint16_t out[4];
            std::memcpy(out, img, sizeof(out));
            QVERIFY2(qAbs(int(out[0]) - 40000) <= 64 && qAbs(int(out[1]) - 30000) <= 64
                         && qAbs(int(out[2]) - 20000) <= 64 && qAbs(int(out[3]) - 32768) <= 64,
                     qPrintable(QString("rgba64mix=%1,%2,%3,%4")
                                    .arg(out[0])
                                    .arg(out[1])
                                    .arg(out[2])
                                    .arg(out[3])));
        }

        // 2) Linear-light (rgba16hf) blend: verifies mix_textures on half-float textures.
        {
            Filter toLinear(profile, "placebo.color_transform");
            Filter toBt709(profile, "placebo.color_transform");
            QVERIFY(toLinear.is_valid() && toBt709.is_valid());
            toBt709.set("force_trc", "bt709");

            auto frame = makeSolidRgbaFrame(8, 8, 255, 0, 0, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            frame->set("consumer.mlt_color_trc", "linear");
            frame->set("consumer.color_trc", "bt709");
            toLinear.process(*frame);
            lut.process(*frame);
            toBt709.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            int w = 8, h = 8;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            // In linear light, 50% of (1, 0, 0) + 50% of (0, 1, 0) = (0.5, 0.5, 0);
            // BT.1886 encoded 0.5^(1/2.4) * 255 ~ 191.
            QVERIFY2(qAbs(int(img[0]) - int(img[1])) <= 3 && img[0] > 170 && img[2] <= 2,
                     qPrintable(QString("linearMix=%1,%2,%3").arg(img[0]).arg(img[1]).arg(img[2])));
        }

        // 3) mlt_image_vulkan input at intensity=0.5 (exercises non-reusable orig_tex render path).
        if (mlt_properties_get_data(mlt_global_properties(), "placebo.vulkan", nullptr)) {
            Filter renderer(profile, "placebo.render");
            QVERIFY(renderer.is_valid());
            auto frame = makeSolidRgbaFrame(8, 8, 200, 40, 80, 255, mlt_color_trc_bt709);
            QVERIFY(frame);
            renderer.process(*frame);
            mlt_image_format vfmt = mlt_image_vulkan;
            int w = 8, h = 8;
            QVERIFY(frame->get_image(vfmt, w, h));
            QCOMPARE(vfmt, mlt_image_vulkan);

            lut.process(*frame);
            mlt_image_format fmt = mlt_image_rgba;
            uint8_t *img = frame->get_image(fmt, w, h);
            QVERIFY(img);
            QVERIFY2(qAbs(int(img[0]) - 140) <= 3 && qAbs(int(img[1]) - 120) <= 3
                         && qAbs(int(img[2]) - 60) <= 3,
                     qPrintable(QString("vulkanMix=%1,%2,%3").arg(img[0]).arg(img[1]).arg(img[2])));
        }
    }
};

QTEST_APPLESS_MAIN(TestPlaceboLut3D)

#include "test_placebo_lut3d.moc"
