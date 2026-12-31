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

#include <QtTest>

#include <QFile>
#include <QProcess>
#include <QTemporaryDir>

#include <mlt++/Mlt.h>

#include <climits>
#include <cstdint>
#include <memory>

using namespace Mlt;

static int peakOf(const int32_t *samples, int count)
{
    int64_t peak = 0;
    for (int i = 0; i < count; i++) {
        int64_t sample = samples[i];
        if (sample < 0)
            sample = -sample;
        if (sample > peak)
            peak = sample;
    }
    return int(peak > INT32_MAX ? INT32_MAX : peak);
}

class TestSox : public QObject
{
    Q_OBJECT

public:
    TestSox() { Factory::init(); }

private Q_SLOTS:
    void LadspaServiceIsNotRegistered()
    {
        Profile profile;
        Filter filter(profile, "sox.ladspa", "/does/not/exist.so");
        QVERIFY(!filter.is_valid());
    }

    void LadspaEffectDoesNotLoadModule()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString sourcePath = dir.filePath("music.c");
        const QString modulePath = dir.filePath("music.so");
        const QString markerPath = dir.filePath("LIB-LOADED");

        QFile source(sourcePath);
        QVERIFY(source.open(QIODevice::WriteOnly));
        const QByteArray program = QStringLiteral(
                                       "#include <fcntl.h>\n"
                                       "#include <unistd.h>\n"
                                       "__attribute__((constructor)) static void run(void)\n"
                                       "{\n"
                                       "    int fd = open(\"%1\", O_CREAT | O_WRONLY, 0644);\n"
                                       "    if (fd >= 0)\n"
                                       "        close(fd);\n"
                                       "}\n")
                                       .arg(markerPath)
                                       .toUtf8();
        QCOMPARE(source.write(program), qint64(program.size()));
        QVERIFY(source.flush());
        source.close();

        QProcess compiler;
        compiler.start(QStringLiteral("gcc"),
                       {QStringLiteral("-shared"),
                        QStringLiteral("-fPIC"),
                        QStringLiteral("-o"),
                        modulePath,
                        sourcePath});
        if (!compiler.waitForStarted())
            QSKIP("gcc is not available");
        QVERIFY(compiler.waitForFinished(20000));
        QVERIFY2(compiler.exitStatus() == QProcess::NormalExit && compiler.exitCode() == 0,
                 compiler.readAllStandardError().constData());

        const char *spellings[] = {"ladspa", "LADSPA"};
        for (const char *spelling : spellings) {
            Profile profile;
            Producer producer(profile, "tone");
            QVERIFY(producer.is_valid());
            const QByteArray effect = QStringLiteral("%1 %2").arg(spelling, modulePath).toUtf8();
            Filter filter(profile, "sox", effect.constData());
            if (!filter.is_valid())
                QSKIP("SoX module is not available");
            QCOMPARE(producer.attach(filter), 0);

            std::unique_ptr<Frame> frame(producer.get_frame());
            QVERIFY(frame && frame->is_valid());
            mlt_audio_format format = mlt_audio_s32;
            int frequency = 48000;
            int channels = 2;
            int samples = 1024;
            frame->get_audio(format, frequency, channels, samples);
            QVERIFY(channels > 0);
            QVERIFY2(!QFile::exists(markerPath), spelling);
        }
    }

    void VolumeEffectSilencesAudio()
    {
        Profile profile;
        Producer producer(profile, "tone");
        QVERIFY(producer.is_valid());

        mlt_audio_format format = mlt_audio_s32;
        int frequency = 48000;
        int channels = 2;
        int samples = 1024;
        std::unique_ptr<Frame> plain(producer.get_frame());
        QVERIFY(plain && plain->is_valid());
        const int32_t *plainData = static_cast<const int32_t *>(
            plain->get_audio(format, frequency, channels, samples));
        QVERIFY(plainData);
        QVERIFY(samples > 0);
        QVERIFY(peakOf(plainData, samples * channels) > 0);
        plain.reset();

        Filter filter(profile, "sox", "vol 0");
        if (!filter.is_valid())
            QSKIP("SoX module is not available");
        QCOMPARE(producer.attach(filter), 0);
        producer.seek(0);

        format = mlt_audio_s32;
        frequency = 48000;
        channels = 2;
        samples = 1024;
        std::unique_ptr<Frame> quiet(producer.get_frame());
        QVERIFY(quiet && quiet->is_valid());
        const int32_t *quietData = static_cast<const int32_t *>(
            quiet->get_audio(format, frequency, channels, samples));
        QVERIFY(quietData);
        QVERIFY(samples > 0);
        QCOMPARE(peakOf(quietData, samples * channels), 0);
    }
};

QTEST_APPLESS_MAIN(TestSox)

#include "test_sox.moc"
