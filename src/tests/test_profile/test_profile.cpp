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
 * License along with consumer library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 */

#include <QtTest>

#include <framework/mlt.h>

class TestProfile : public QObject
{
    Q_OBJECT

private Q_SLOTS:
    void LoadStringReadsEachLine()
    {
        mlt_profile profile = mlt_profile_load_string("description=Test 360p\n"
                                                      "colorspace=bt709\n"
                                                      "# comment\n"
                                                      "\n"
                                                      "width=640\n"
                                                      "height=360\n"
                                                      "frame_rate_num=30\n"
                                                      "frame_rate_den=1\n");
        QCOMPARE(QByteArray(profile->description), QByteArray("Test 360p"));
        QCOMPARE(profile->colorspace, mlt_colorspace_bt709);
        QCOMPARE(profile->width, 640);
        QCOMPARE(profile->height, 360);
        QCOMPARE(profile->frame_rate_num, 30);
        QCOMPARE(profile->frame_rate_den, 1);

        mlt_profile clone = mlt_profile_clone(profile);
        QCOMPARE(QByteArray(clone->description), QByteArray("Test 360p"));
        QVERIFY(clone->description != profile->description);
        mlt_profile_close(clone);
        mlt_profile_close(profile);
    }

    void LoadStringNullIsEmptyProfile()
    {
        mlt_profile profile = mlt_profile_load_string(nullptr);
        QVERIFY(profile != nullptr);
        QVERIFY(profile->description == nullptr);
        QCOMPARE(profile->width, 0);
        QCOMPARE(profile->height, 0);
        mlt_profile_close(profile);
    }

    void CloneWithoutDescription()
    {
        mlt_profile profile = mlt_profile_load_string("width=646\n"
                                                      "height=363\n"
                                                      "frame_rate_num=30\n"
                                                      "frame_rate_den=1\n");
        QVERIFY(profile->description == nullptr);
        mlt_profile clone = mlt_profile_clone(profile);
        QVERIFY(clone->description == nullptr);
        QCOMPARE(clone->width, 646);
        QCOMPARE(clone->height, 363);
        mlt_profile_close(clone);
        mlt_profile_close(profile);
    }
};

QTEST_APPLESS_MAIN(TestProfile)

#include "test_profile.moc"
