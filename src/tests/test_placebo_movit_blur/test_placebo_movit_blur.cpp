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

#include <mlt++/Mlt.h>
#include <QDir>
#include <QLibrary>
#include <QtTest>

#include <cstdio>
#include <memory>

using namespace Mlt;

namespace {
using ParamFloatFn = int (*)(mlt_filter, const char *, float *);
using ScaledFloatFn = float (*)(mlt_filter, const char *, double, int, int *);
} // namespace

class TestPlaceboMovitBlur : public QObject
{
    Q_OBJECT
    QLibrary m_module;
    ParamFloatFn m_paramFloat = nullptr;
    ScaledFloatFn m_scaledFloat = nullptr;

private Q_SLOTS:
    void initTestCase()
    {
        Repository *repository = Factory::init();
        QVERIFY(repository);
        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        if (!mlt_properties_exists(filters, "placebo.movit.blur"))
            QSKIP("placebo.movit.blur is unavailable");

        const QString repo = QString::fromLocal8Bit(qgetenv("MLT_REPOSITORY"));
        const QStringList libs = QDir(repo).entryList({QStringLiteral("*mltplacebo*")}, QDir::Files);
        QVERIFY2(!libs.isEmpty(), qPrintable(repo));
        m_module.setFileName(QDir(repo).filePath(libs.constFirst()));
        QVERIFY2(m_module.load(), qPrintable(m_module.errorString()));
        m_paramFloat = reinterpret_cast<ParamFloatFn>(
            m_module.resolve("mltplacebo_shader_param_float"));
        m_scaledFloat = reinterpret_cast<ScaledFloatFn>(
            m_module.resolve("mltplacebo_shader_scaled_float"));
        QVERIFY(m_paramFloat);
        QVERIFY(m_scaledFloat);
    }

    void HalfWidthRadius_data()
    {
        QTest::addColumn<bool>("setRadius");
        QTest::addColumn<double>("radius");
        QTest::addColumn<float>("halfExpected");
        QTest::addColumn<float>("fullExpected");
        // Half of an explicit radius, then the same radius at the profile width.
        // The default row is the shipped hook initial 3, then that initial again.
        QTest::newRow("explicit") << true << 4.0 << 2.0f << 4.0f;
        QTest::newRow("default") << false << 3.0 << 1.5f << 3.0f;
    }

    void HalfWidthRadius()
    {
        QFETCH(bool, setRadius);
        QFETCH(double, radius);
        QFETCH(float, halfExpected);
        QFETCH(float, fullExpected);

        Profile profile;
        profile.set_width(160);
        profile.set_height(90);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(16, 9);
        profile.set_progressive(1);
        profile.set_frame_rate(25, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);
        QCOMPARE(profile.width(), 160);

        Producer producer(profile, "color:red");
        QVERIFY(producer.is_valid());
        producer.set("length", 2);
        producer.set_in_and_out(0, 1);

        Filter blur(profile, "placebo.movit.blur");
        QVERIFY(blur.is_valid());
        if (setRadius) {
            blur.set("param.radius", radius);
            QVERIFY(blur.property_exists("param.radius"));
        } else {
            QVERIFY(!blur.property_exists("param.radius"));
        }
        QCOMPARE(producer.attach(blur), 0);

        const int widths[] = {profile.width() / 2, profile.width()};
        const float expected[] = {halfExpected, fullExpected};
        for (int i = 0; i < 2; i++) {
            producer.seek(0);
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame);
            QVERIFY(frame->is_valid());
            mlt_image_format format = mlt_image_rgba;
            int width = widths[i];
            int height = profile.height();
            frame->get_image(format, width, height);
            QCOMPARE(width, widths[i]);

            float stored = 0.0f;
            const bool haveHook = m_paramFloat(blur.get_filter(), "radius", &stored) == 0;
            if (!haveHook) {
                int scaled = 0;
                stored = m_scaledFloat(blur.get_filter(), "radius", radius, width, &scaled);
                QVERIFY(scaled);
            }
            std::fprintf(stdout,
                         "radius-scale %s %s width %d %f\n",
                         QTest::currentDataTag(),
                         haveHook ? "hook" : "scaled_float",
                         widths[i],
                         stored);
            std::fflush(stdout);
            QCOMPARE(stored, expected[i]);
        }
    }

    void HalfWidthSharpen_data()
    {
        QTest::addColumn<bool>("setRadii");
        QTest::addColumn<double>("circle");
        QTest::addColumn<double>("gaussian");
        QTest::addColumn<float>("halfCircle");
        QTest::addColumn<float>("fullCircle");
        QTest::addColumn<float>("halfGaussian");
        QTest::addColumn<float>("fullGaussian");
        // Half of explicit radii, then the same radii at the profile width.
        // The default row is the shipped hook initials 2 and 0.
        QTest::newRow("explicit") << true << 4.0 << 6.0 << 2.0f << 4.0f << 3.0f << 6.0f;
        QTest::newRow("default") << false << 2.0 << 0.0 << 1.0f << 2.0f << 0.0f << 0.0f;
    }

    void HalfWidthSharpen()
    {
        QFETCH(bool, setRadii);
        QFETCH(double, circle);
        QFETCH(double, gaussian);
        QFETCH(float, halfCircle);
        QFETCH(float, fullCircle);
        QFETCH(float, halfGaussian);
        QFETCH(float, fullGaussian);

        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        if (!mlt_properties_exists(filters, "placebo.movit.sharpen"))
            QSKIP("placebo.movit.sharpen is unavailable");

        Profile profile;
        profile.set_width(160);
        profile.set_height(90);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(16, 9);
        profile.set_progressive(1);
        profile.set_frame_rate(25, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);
        QCOMPARE(profile.width(), 160);

        Producer producer(profile, "color:red");
        QVERIFY(producer.is_valid());
        producer.set("length", 2);
        producer.set_in_and_out(0, 1);

        Filter sharpen(profile, "placebo.movit.sharpen");
        QVERIFY(sharpen.is_valid());
        if (setRadii) {
            sharpen.set("param.circle_radius", circle);
            sharpen.set("param.gaussian_radius", gaussian);
            QVERIFY(sharpen.property_exists("param.circle_radius"));
            QVERIFY(sharpen.property_exists("param.gaussian_radius"));
        } else {
            QVERIFY(!sharpen.property_exists("param.circle_radius"));
            QVERIFY(!sharpen.property_exists("param.gaussian_radius"));
        }
        QCOMPARE(producer.attach(sharpen), 0);

        const int widths[] = {profile.width() / 2, profile.width()};
        const float expectCircle[] = {halfCircle, fullCircle};
        const float expectGaussian[] = {halfGaussian, fullGaussian};
        for (int i = 0; i < 2; i++) {
            producer.seek(0);
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame);
            QVERIFY(frame->is_valid());
            mlt_image_format format = mlt_image_rgba;
            int width = widths[i];
            int height = profile.height();
            frame->get_image(format, width, height);
            QCOMPARE(width, widths[i]);

            float storedCircle = 0.0f;
            float storedGaussian = 0.0f;
            const bool haveCircle
                = m_paramFloat(sharpen.get_filter(), "circle_radius", &storedCircle) == 0;
            const bool haveGaussian
                = m_paramFloat(sharpen.get_filter(), "gaussian_radius", &storedGaussian) == 0;
            QCOMPARE(haveCircle, haveGaussian);
            if (!haveCircle) {
                int scaled = 0;
                storedCircle
                    = m_scaledFloat(sharpen.get_filter(), "circle_radius", circle, width, &scaled);
                QVERIFY(scaled);
                storedGaussian = m_scaledFloat(sharpen.get_filter(),
                                               "gaussian_radius",
                                               gaussian,
                                               width,
                                               &scaled);
                QVERIFY(scaled);
            }
            std::fprintf(stdout,
                         "sharpen-scale %s %s width %d circle %f gaussian %f\n",
                         QTest::currentDataTag(),
                         (haveCircle && haveGaussian) ? "hook" : "scaled_float",
                         widths[i],
                         storedCircle,
                         storedGaussian);
            std::fflush(stdout);
            QCOMPARE(storedCircle, expectCircle[i]);
            QCOMPARE(storedGaussian, expectGaussian[i]);
        }
    }

    void HalfWidthGlow_data()
    {
        QTest::addColumn<bool>("setRadius");
        QTest::addColumn<double>("radius");
        QTest::addColumn<float>("halfExpected");
        QTest::addColumn<float>("fullExpected");
        // Half of an explicit radius, then the same radius at the profile width.
        // The default row is the shipped hook initial 20, then that initial again.
        QTest::newRow("explicit") << true << 10.0 << 5.0f << 10.0f;
        QTest::newRow("default") << false << 20.0 << 10.0f << 20.0f;
    }

    void HalfWidthGlow()
    {
        QFETCH(bool, setRadius);
        QFETCH(double, radius);
        QFETCH(float, halfExpected);
        QFETCH(float, fullExpected);

        mlt_properties filters = mlt_repository_filters(mlt_factory_repository());
        if (!mlt_properties_exists(filters, "placebo.movit.glow"))
            QSKIP("placebo.movit.glow is unavailable");

        Profile profile;
        profile.set_width(160);
        profile.set_height(90);
        profile.set_sample_aspect(1, 1);
        profile.set_display_aspect(16, 9);
        profile.set_progressive(1);
        profile.set_frame_rate(25, 1);
        profile.set_colorspace(709);
        profile.set_explicit(1);
        QCOMPARE(profile.width(), 160);

        Producer producer(profile, "color:red");
        QVERIFY(producer.is_valid());
        producer.set("length", 2);
        producer.set_in_and_out(0, 1);

        Filter glow(profile, "placebo.movit.glow");
        QVERIFY(glow.is_valid());
        if (setRadius) {
            glow.set("param.radius", radius);
            QVERIFY(glow.property_exists("param.radius"));
        } else {
            QVERIFY(!glow.property_exists("param.radius"));
        }
        QCOMPARE(producer.attach(glow), 0);

        const int widths[] = {profile.width() / 2, profile.width()};
        const float expected[] = {halfExpected, fullExpected};
        for (int i = 0; i < 2; i++) {
            producer.seek(0);
            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame);
            QVERIFY(frame->is_valid());
            mlt_image_format format = mlt_image_rgba;
            int width = widths[i];
            int height = profile.height();
            frame->get_image(format, width, height);
            QCOMPARE(width, widths[i]);

            float stored = 0.0f;
            const bool haveHook = m_paramFloat(glow.get_filter(), "radius", &stored) == 0;
            if (!haveHook) {
                int scaled = 0;
                stored = m_scaledFloat(glow.get_filter(), "radius", radius, width, &scaled);
                QVERIFY(scaled);
            }
            std::fprintf(stdout,
                         "glow-scale %s %s width %d %f\n",
                         QTest::currentDataTag(),
                         haveHook ? "hook" : "scaled_float",
                         widths[i],
                         stored);
            std::fflush(stdout);
            QCOMPARE(stored, expected[i]);
            if (haveHook) {
                float blurMix = -1.0f;
                float cutoff = -1.0f;
                QCOMPARE(m_paramFloat(glow.get_filter(), "blur_mix", &blurMix), 0);
                QCOMPARE(m_paramFloat(glow.get_filter(), "highlight_cutoff", &cutoff), 0);
                QCOMPARE(blurMix, 1.0f);
                QCOMPARE(cutoff, 0.2f);
            }
        }
    }
};

QTEST_APPLESS_MAIN(TestPlaceboMovitBlur)

#include "test_placebo_movit_blur.moc"
