/*
 * Copyright (C) 2021-2026 Meltytech, LLC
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

#include <QFile>
#include <QString>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>
#include <mlt++/Mlt.h>
using namespace Mlt;

class TestProducer : public QObject
{
    Q_OBJECT

    std::unique_ptr<Repository> m_repo;

public:
    TestProducer()
        : m_repo(Factory::init())
    {}

private Q_SLOTS:

    void DefaultConstructorIsInvalid()
    {
        Producer p;
        QVERIFY(!p.is_valid());
    }

    void CutIdentifiesAsProducer()
    {
        Profile profile;
        Producer producer(profile, "noise");
        QCOMPARE(producer.type(), mlt_service_producer_type);

        // Taken as a service, the identity is correct
        Mlt::Service *cutService = producer.cut(0, 1);
        QCOMPARE(cutService->type(), mlt_service_producer_type);

        // Promoted to a producer and the identity is correct
        Mlt::Producer cutProducer(*cutService);
        QCOMPARE(cutProducer.type(), mlt_service_producer_type);

        delete cutService;
    }

    void FractionalSpeedAdvances_data()
    {
        QTest::addColumn<double>("speed");
        QTest::addColumn<int>("start");
        QTest::addColumn<QList<int>>("positions");
        QTest::addColumn<bool>("previousNext");
        for (bool previousNext : {false, true}) {
            // Filters like the yadif deinterlacer make the service also fetch the previous and
            // next frames, which must not lose the fraction.
            const char *suffix = previousNext ? " with previous and next" : "";
            QTest::newRow(QByteArray("one and a half").append(suffix))
                << 1.5 << 0 << QList<int>{0, 1, 3, 4, 6} << previousNext;
            QTest::newRow(QByteArray("half").append(suffix))
                << 0.5 << 0 << QList<int>{0, 0, 1, 1, 2} << previousNext;
            QTest::newRow(QByteArray("double").append(suffix))
                << 2.0 << 0 << QList<int>{0, 2, 4, 6, 8} << previousNext;
            QTest::newRow(QByteArray("minus one and a half").append(suffix))
                << -1.5 << 10 << QList<int>{10, 8, 7, 5, 4} << previousNext;
        }
    }

    void FractionalSpeedAdvances()
    {
        QFETCH(double, speed);
        QFETCH(int, start);
        QFETCH(QList<int>, positions);
        QFETCH(bool, previousNext);
        Profile profile("dv_pal");
        Producer producer(profile, "noise");
        QVERIFY(producer.is_valid());
        producer.set("_need_previous_next", previousNext);
        producer.seek(start);
        producer.set_speed(speed);
        for (int expected : positions) {
            QCOMPARE(int(producer.position()), expected);
            std::unique_ptr<Frame> frame(producer.get_frame());
        }
    }

    void SeekClearsFractionalSpeed()
    {
        Profile profile("dv_pal");
        Producer producer(profile, "noise");
        QVERIFY(producer.is_valid());
        producer.set_speed(0.5);
        std::unique_ptr<Frame> frame(producer.get_frame());
        QCOMPARE(int(producer.position()), 0);
        // Seeking away and back must start the playback over, as a fresh 0.5x playback would.
        producer.seek(10);
        producer.seek(0);
        for (int expected : {0, 0, 1, 1, 2}) {
            QCOMPARE(int(producer.position()), expected);
            frame.reset(producer.get_frame());
        }
    }

    void ImageSequenceRejectsUnsafeFormatStrings()
    {
        Profile profile("dv_pal");
        QVERIFY(m_repo != nullptr);
        std::unique_ptr<Properties> producers(m_repo->producers());
        QVERIFY(producers != nullptr);

        const QByteArray longExt = QByteArray("/.all.") + QByteArray(1100, 'A');
        const QList<QByteArray> unsafeResources = {
            "%n",
            "%n?begin=1234",
            "%s%s%s",
            "%1$d",
            "%*d",
            "%.*d",
            "%999999999d",
            "%.999999999d",
            "%#d",
            "%d_%d",
            "%ld",
            "100%%",
            "foo%",
            "begin=%d?foo",
            longExt,
        };

        int testedProducers = 0;
        for (const char *service : {"qimage", "pixbuf"}) {
            if (!producers->get_data(service))
                continue;
            testedProducers++;
            for (const QByteArray &resource : unsafeResources) {
                Producer producer(profile, service, resource.constData());
                QVERIFY2(!producer.is_valid(),
                         qPrintable(QString("%1 unexpectedly loaded %2")
                                        .arg(service, QString::fromLatin1(resource))));
            }
        }
        QVERIFY(testedProducers > 0);
    }

    void ImageSequenceLoadsValidPattern()
    {
        Profile profile("dv_pal");
        QVERIFY(m_repo != nullptr);
        std::unique_ptr<Properties> producers(m_repo->producers());
        QVERIFY(producers != nullptr);

        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QByteArray pgm("P2\n2 2\n255\n0 255 255 0\n");
        for (const char *name :
             {"frame_0001.pgm", "frame_0002.pgm", "100%_frame_0001.pgm", "100%_frame_0002.pgm"}) {
            QFile f(dir.filePath(name));
            QVERIFY(f.open(QIODevice::WriteOnly));
            QCOMPARE(f.write(pgm), pgm.size());
        }

        int testedProducers = 0;
        for (const char *service : {"qimage", "pixbuf"}) {
            if (!producers->get_data(service))
                continue;
            testedProducers++;

            QByteArray pattern = dir.filePath("frame_%04d.pgm?begin=1").toUtf8();
            Producer producer(profile, service, pattern.constData());
            QVERIFY(producer.is_valid());
            QCOMPARE(producer.get_int("ttl"), 1);
            producer.set("autolength", 1);
            producer.set("ttl", 1);
            QCOMPARE(producer.get_length(), 2);

            QByteArray escaped = dir.filePath("100%%_frame_%04d.pgm?begin=1").toUtf8();
            Producer escapedProducer(profile, service, escaped.constData());
            QVERIFY(escapedProducer.is_valid());
            QCOMPARE(escapedProducer.get_int("ttl"), 1);
            escapedProducer.set("autolength", 1);
            escapedProducer.set("ttl", 1);
            QCOMPARE(escapedProducer.get_length(), 2);
        }
        QVERIFY(testedProducers > 0);
    }
};

QTEST_APPLESS_MAIN(TestProducer)

#include "test_producer.moc"
