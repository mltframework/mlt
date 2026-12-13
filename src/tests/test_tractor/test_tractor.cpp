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

#include <cmath>
#include <QString>
#include <QtTest>

#include <framework/mlt.h>
#include <mlt++/Mlt.h>
using namespace Mlt;

static Producer makeColor(Profile &profile, const char *color)
{
    Producer p(profile, "color", color);
    p.set("length", 10);
    p.set_in_and_out(0, 9);
    return p;
}

static Producer makeFxCut(Profile &profile, Filter &filter)
{
    Producer fx = makeColor(profile, "0x00000000");
    fx.set("mlt_image_format", "rgba");
    fx.set("meta.fx_cut", 1);
    fx.attach(filter);
    return fx;
}

static bool sampleCenterRgb(Frame *frame, int &r, int &g, int &b)
{
    mlt_image_format fmt = mlt_image_rgb;
    int w = 0, h = 0;
    uint8_t *image = frame->get_image(fmt, w, h, 0);
    if (!image || w < 2 || h < 1)
        return false;
    int x = (w / 2) & ~1;
    int y = h / 2;
    if (fmt == mlt_image_rgb) {
        int i = (y * w + x) * 3;
        r = image[i];
        g = image[i + 1];
        b = image[i + 2];
    } else if (fmt == mlt_image_rgba) {
        int i = (y * w + x) * 4;
        r = image[i];
        g = image[i + 1];
        b = image[i + 2];
    } else if (fmt == mlt_image_yuv422) {
        int off = y * w * 2 + x * 2;
        int yy = image[off];
        int u = image[off + 1];
        int v = image[off + 3];
        r = qBound(0, (int) (1.164 * (yy - 16) + 1.596 * (v - 128)), 255);
        g = qBound(0, (int) (1.164 * (yy - 16) - 0.813 * (v - 128) - 0.391 * (u - 128)), 255);
        b = qBound(0, (int) (1.164 * (yy - 16) + 2.018 * (u - 128)), 255);
    } else {
        return false;
    }
    return true;
}

static bool sampleAudioPeak(Frame *frame, float &peak)
{
    mlt_audio_format fmt = mlt_audio_f32le;
    int frequency = 48000;
    int channels = 2;
    int samples = 0;
    const float *audio = (const float *) frame->get_audio(fmt, frequency, channels, samples);
    if (!audio || fmt != mlt_audio_f32le || samples <= 0 || channels <= 0)
        return false;
    peak = 0.0f;
    for (int i = 0; i < samples * channels; i++) {
        float v = std::fabs(audio[i]);
        if (v > peak)
            peak = v;
    }
    return true;
}

class TestTractor : public QObject
{
    Q_OBJECT
    Profile profile;

public:
    TestTractor()
        : profile("dv_pal")
    {
        Factory::init();
    }

private Q_SLOTS:

    void CreateSingleTrack()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p(profile, "noise");
        QVERIFY(p.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p, t.count());
        QCOMPARE(t.count(), 1);
    }

    void FailSameProducerNewTrack()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p(profile, "noise");
        QVERIFY(p.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p, t.count());
        QCOMPARE(t.count(), 1);
        int result = t.set_track(p, t.count());
        QCOMPARE(result, 3);
        QCOMPARE(t.count(), 1);
    }

    void CreateMultipleTracks()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);
    }

    void PlantTransitionWorks()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 1);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);
    }

    void InsertTrackBelowAdjustsTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 1);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);

        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.insert_track(p3, 0);
        QCOMPARE(t.count(), 3);
        QCOMPARE(trans.get_int("a_track"), 1);
        QCOMPARE(trans.get_int("b_track"), 2);
    }

    void InsertTrackMiddleAdjustsTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 1);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);

        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.insert_track(p3, 1);
        QCOMPARE(t.count(), 3);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 2);
    }

    void InsertTrackAboveDoesNotAffectTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 1);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);

        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.insert_track(p3, 2);
        QCOMPARE(t.count(), 3);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);
    }

    void RemoveTrackBelowAdjustsTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);
        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.set_track(p3, t.count());

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 1);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);

        t.remove_track(0);
        QCOMPARE(t.count(), 2);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 0);
        // This transition is a candidate for removal.
    }

    void RemoveMiddleTrackAdjustsTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);
        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.set_track(p3, t.count());

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 0, 2);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 2);

        t.remove_track(1);
        QCOMPARE(t.count(), 2);
        QCOMPARE(trans.get_int("a_track"), 0);
        QCOMPARE(trans.get_int("b_track"), 1);
    }

    void RemoveTrackAboveAdjustsTransition()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);
        Producer p3(profile, "noise");
        QVERIFY(p3.is_valid());
        t.set_track(p3, t.count());

        Transition trans(profile, "mix");
        QVERIFY(trans.is_valid());
        t.plant_transition(trans, 1, 2);
        QCOMPARE(trans.get_int("a_track"), 1);
        QCOMPARE(trans.get_int("b_track"), 2);

        t.remove_track(2);
        QCOMPARE(t.count(), 2);
        QCOMPARE(trans.get_int("a_track"), 1);
        QCOMPARE(trans.get_int("b_track"), 1);
        // This transition is a candidate for removal.
    }

    void PlantFilterWorks()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 0);
        QCOMPARE(filter.get_track(), 0);
    }

    void InsertTrackBelowAdjustsFilter()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 0);
        QCOMPARE(filter.get_track(), 0);

        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.insert_track(p2, 0);
        QCOMPARE(t.count(), 2);
        QCOMPARE(filter.get_track(), 1);
    }

    void InsertTrackAboveDoesNotAffectFilter()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 0);
        QCOMPARE(filter.get_track(), 0);

        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.insert_track(p2, 1);
        QCOMPARE(t.count(), 2);
        QCOMPARE(filter.get_track(), 0);
    }

    void RemoveTrackBelowAdjustsFilter()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 1);
        QCOMPARE(filter.get_track(), 1);

        t.remove_track(0);
        QCOMPARE(t.count(), 1);
        QCOMPARE(filter.get_track(), 0);
    }

    void RemoveFilteredTrackAdjustsFilter()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 1);
        QCOMPARE(filter.get_track(), 1);

        t.remove_track(1);
        QCOMPARE(t.count(), 1);
        QCOMPARE(filter.get_track(), 0);
        // This filter is a candidate for removal.
    }

    void RemoveTrackAboveDoesNotAffectFilter()
    {
        Tractor t(profile);
        QVERIFY(t.is_valid());
        Producer p1(profile, "noise");
        QVERIFY(p1.is_valid());
        QCOMPARE(t.count(), 0);
        t.set_track(p1, t.count());
        QCOMPARE(t.count(), 1);
        Producer p2(profile, "noise");
        QVERIFY(p2.is_valid());
        t.set_track(p2, t.count());
        QCOMPARE(t.count(), 2);

        Filter filter(profile, "crop");
        QVERIFY(filter.is_valid());
        t.plant_filter(filter, 0);
        QCOMPARE(filter.get_track(), 0);

        t.remove_track(1);
        QCOMPARE(t.count(), 1);
        QCOMPARE(filter.get_track(), 0);
    }

    void ConvertImagePropagatesThroughMultitrack()
    {
        // The tractor's mlt_frame_prepend_image_from_service path calls
        // mlt_frame_copy_convert_image to propagate converters from each track
        // frame onto the merged frame.
        Tractor t(profile);
        QVERIFY(t.is_valid());

        // Wrap the track producer in loader so that image converter filters
        // (avcolor_space, imageconvert) are attached and pushed onto track frames.
        Producer p1(profile, "loader", "noise");
        QVERIFY(p1.is_valid());
        t.set_track(p1, 0);

        mlt_frame merged = NULL;
        mlt_service_get_frame(MLT_PRODUCER_SERVICE(t.get_producer()), &merged, 0);
        QVERIFY(merged != NULL);

        // Calling get_image triggers the tractor's from-service image callback,
        // which pulls track frames through the loader filter chain (causing converters
        // to be pushed onto them), then copies them onto the merged frame via
        // mlt_frame_copy_convert_image.
        uint8_t *image = NULL;
        mlt_image_format fmt = mlt_image_rgb;
        int width = 0, height = 0;
        mlt_frame_get_image(merged, &image, &fmt, &width, &height, 0);

        QVERIFY(mlt_frame_has_convert_image(merged));

        mlt_frame_close(merged);
    }

    void FxCutAppliesToTrackBelow()
    {
        Transition blend(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        track0.append(red);
        track1.append(fx);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.plant_transition(blend, 0, 1);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        // brightness level=0 turns the lower red clip black.
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutAppliesToTrackBelowWithReversedTracks()
    {
        Transition blend(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        track0.append(red);
        track1.append(fx);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        // a_track > b_track: reverse_order must still wrap the lower clip.
        t.plant_transition(blend, 1, 0);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutAppliesToTrackBelowWithoutTransition()
    {
        Filter brightness(profile, "brightness");
        if (!brightness.is_valid())
            QSKIP("brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        track0.append(red);
        track1.append(fx);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        // Classic tractor stacking: fx_cut filters the lower track with no blend.
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutDoesNotAffectTrackAbove()
    {
        Transition blendFx(profile, "composite");
        Transition blendOverlay(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blendFx.is_valid() || !blendOverlay.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        Producer green = makeColor(profile, "0x00ff00ff");
        QVERIFY(green.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        Playlist track2(profile);
        track0.append(red);
        track1.append(fx);
        track2.append(green);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.set_track(track2, 2);
        // Same a_track layout as Shotcut: both overlays blend onto the bottom video.
        t.plant_transition(blendFx, 0, 1);
        t.plant_transition(blendOverlay, 0, 2);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        // Opaque green overlay must stay green (not darkened by the fx_cut).
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g > 200, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutAppliesToIntermediateTrackWithoutDirectTransition()
    {
        Transition blend(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer green = makeColor(profile, "0x00ff00ff");
        QVERIFY(green.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        Producer blue = makeColor(profile, "0x0000ffff");
        QVERIFY(blue.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        Playlist track2(profile);
        Playlist track3(profile);
        track0.append(red);
        track1.append(green);
        track2.append(fx);
        track3.append(blue);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.set_track(track2, 2);
        t.set_track(track3, 3);
        // Only 0→3: the cut must wrap the nearest visible lower track (green),
        // not only hunted A, so tractor stacking cannot bypass it.
        t.plant_transition(blend, 0, 3);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutDoesNotAffectTrackAboveWithoutFxTransition()
    {
        Transition blendOverlay(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blendOverlay.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        Producer green = makeColor(profile, "0x00ff00ff");
        QVERIFY(green.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        Playlist track2(profile);
        track0.append(red);
        track1.append(fx);
        track2.append(green);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.set_track(track2, 2);
        // Only a 0→2 composite: wrap the in-between fx_cut before blending so
        // tractor stacking cannot grade the overlay.
        t.plant_transition(blendOverlay, 0, 2);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g > 200, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutDoesNotAffectTrackAboveWithDisabledFxTransition()
    {
        Transition blendFx(profile, "composite");
        Transition blendOverlay(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blendFx.is_valid() || !blendOverlay.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);
        blendFx.set("disable", 1);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        Producer green = makeColor(profile, "0x00ff00ff");
        QVERIFY(green.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        Playlist track2(profile);
        track0.append(red);
        track1.append(fx);
        track2.append(green);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.set_track(track2, 2);
        t.plant_transition(blendFx, 0, 1);
        t.plant_transition(blendOverlay, 0, 2);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g > 200, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutDoesNotAffectTrackAboveWithReversedTracks()
    {
        Transition blendFx(profile, "composite");
        Transition blendOverlay(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blendFx.is_valid() || !blendOverlay.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        Producer green = makeColor(profile, "0x00ff00ff");
        QVERIFY(green.is_valid());

        Playlist track0(profile);
        Playlist track1(profile);
        Playlist track2(profile);
        track0.append(red);
        track1.append(fx);
        track2.append(green);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);
        t.set_track(track2, 2);
        // Reversed fx blend: wrap must still hide the fx_cut so stacking does
        // not grade the overlay.
        t.plant_transition(blendFx, 1, 0);
        t.plant_transition(blendOverlay, 0, 2);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g > 200, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutAloneDoesNotCrash()
    {
        Transition blend(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());

        Playlist track0(profile);
        track0.append(fx);

        Tractor t(profile);
        t.set_track(track0, 0);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        mlt_image_format fmt = mlt_image_rgb;
        int w = 0, h = 0;
        uint8_t *image = frame->get_image(fmt, w, h, 0);
        QVERIFY(image != NULL);
        delete frame;
    }

    void FxCutPassesProducerMetaToTractorFrame()
    {
        Filter brightness(profile, "brightness");
        if (!brightness.is_valid())
            QSKIP("brightness not available");

        Producer red = makeColor(profile, "0xff0000ff");
        QVERIFY(red.is_valid());
        Producer fx = makeFxCut(profile, brightness);
        QVERIFY(fx.is_valid());
        fx.set("meta.test.flag", 1);

        Playlist track0(profile);
        Playlist track1(profile);
        track0.append(red);
        track1.append(fx);

        Tractor t(profile);
        t.set_track(track0, 0);
        t.set_track(track1, 1);

        Frame *frame = t.get_frame();
        QVERIFY(frame != NULL);
        QCOMPARE(frame->get_int("meta.test.flag"), 1);
        delete frame;
    }

    void FxCutPassthroughFiltersLowerTrackAndNotUpperTrack()
    {
        Transition blend1(profile, "composite");
        Transition blend2(profile, "composite");
        Transition blend3(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend1.is_valid() || !blend2.is_valid() || !blend3.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer black = makeColor(profile, "0x000000ff");
        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeFxCut(profile, brightness);
        Producer green = makeColor(profile, "0x00ff00ff");

        Playlist p1_0(profile), p1_1(profile);
        p1_0.set("hide", 2);
        p1_1.set("hide", 2);
        p1_0.append(red);
        Tractor tr1(profile);
        tr1.set_track(p1_0, 0);
        tr1.set_track(p1_1, 1);
        tr1.set("fx_cut_passthrough", 1);

        Playlist p2_0(profile), p2_1(profile);
        p2_0.set("hide", 2);
        p2_1.set("hide", 2);
        p2_0.append(fx);
        Tractor tr2(profile);
        tr2.set_track(p2_0, 0);
        tr2.set_track(p2_1, 1);
        tr2.set("fx_cut_passthrough", 1);

        Playlist p3_0(profile), p3_1(profile);
        p3_0.set("hide", 2);
        p3_1.set("hide", 2);
        p3_0.append(green);
        Tractor tr3(profile);
        tr3.set_track(p3_0, 0);
        tr3.set_track(p3_1, 1);
        tr3.set("fx_cut_passthrough", 1);

        // First verify lower track is filtered when there is no opaque clip above.
        {
            Tractor outer(profile);
            outer.set_track(black, 0);
            outer.set_track(tr1, 1);
            outer.set_track(tr2, 2);
            outer.plant_transition(blend1, 0, 1);
            outer.plant_transition(blend2, 0, 2);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g < 40, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            delete frame;
        }

        // Now place an opaque green track above the adjustment track, it must stay green.
        {
            Transition b1(profile, "composite");
            Transition b2(profile, "composite");
            Transition b3(profile, "composite");
            Tractor outer(profile);
            outer.set_track(black, 0);
            outer.set_track(tr1, 1);
            outer.set_track(tr2, 2);
            outer.set_track(tr3, 3);
            outer.plant_transition(b1, 0, 1);
            outer.plant_transition(b2, 0, 2);
            outer.plant_transition(b3, 0, 3);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g > 200, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            delete frame;
        }
    }

    void FxCutPassthroughRequiresOptIn()
    {
        Transition blend1(profile, "composite");
        Transition blend2(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend1.is_valid() || !blend2.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer black = makeColor(profile, "0x000000ff");
        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeFxCut(profile, brightness);

        Playlist p1_0(profile), p1_1(profile);
        p1_0.set("hide", 2);
        p1_1.set("hide", 2);
        p1_0.append(red);
        Tractor tr1(profile);
        tr1.set_track(p1_0, 0);
        tr1.set_track(p1_1, 1);

        Playlist p2_0(profile), p2_1(profile);
        p2_0.set("hide", 2);
        p2_1.set("hide", 2);
        p2_0.append(fx);
        Tractor tr2(profile);
        tr2.set_track(p2_0, 0);
        tr2.set_track(p2_1, 1);
        // No fx_cut_passthrough on tr2, fx_cut must stay encapsulated.

        Tractor outer(profile);
        outer.set_track(black, 0);
        outer.set_track(tr1, 1);
        outer.set_track(tr2, 2);
        outer.plant_transition(blend1, 0, 1);
        outer.plant_transition(blend2, 0, 2);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r > 200, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutPassthroughFromSecondPlaylistAndWithTrackFilter()
    {
        Transition blend1(profile, "composite");
        Transition blend2(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend1.is_valid() || !blend2.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer black = makeColor(profile, "0x000000ff");
        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeColor(profile, "0x00000000");
        fx.set("mlt_image_format", "rgba");
        fx.set("meta.fx_cut", 1);

        Playlist p1_0(profile), p1_1(profile);
        p1_0.set("hide", 2);
        p1_1.set("hide", 2);
        p1_0.append(red);
        Tractor tr1(profile);
        tr1.set_track(p1_0, 0);
        tr1.set_track(p1_1, 1);
        tr1.set("fx_cut_passthrough", 1);

        Playlist p2_0(profile), p2_1(profile);
        p2_0.set("hide", 2);
        p2_1.set("hide", 2);
        p2_1.append(fx);
        Tractor tr2(profile);
        tr2.set_track(p2_0, 0);
        tr2.set_track(p2_1, 1);
        tr2.set("fx_cut_passthrough", 1);
        tr2.attach(brightness);

        Tractor outer(profile);
        outer.set_track(black, 0);
        outer.set_track(tr1, 1);
        outer.set_track(tr2, 2);
        outer.plant_transition(blend1, 0, 1);
        outer.plant_transition(blend2, 0, 2);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutPassthroughSkippedWhenTrackHidden()
    {
        Transition blend1(profile, "composite");
        Transition blend2(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend1.is_valid() || !blend2.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer black = makeColor(profile, "0x000000ff");
        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeFxCut(profile, brightness);

        Playlist p1_0(profile), p1_1(profile);
        p1_0.set("hide", 2);
        p1_1.set("hide", 2);
        p1_0.append(red);
        Tractor tr1(profile);
        tr1.set_track(p1_0, 0);
        tr1.set_track(p1_1, 1);
        tr1.set("fx_cut_passthrough", 1);

        Playlist p2_0(profile), p2_1(profile);
        p2_0.set("hide", 2);
        p2_1.set("hide", 2);
        p2_0.append(fx);
        Tractor tr2(profile);
        tr2.set_track(p2_0, 0);
        tr2.set_track(p2_1, 1);
        tr2.set("fx_cut_passthrough", 1);
        tr2.set("hide", 1);

        Tractor outer(profile);
        outer.set_track(black, 0);
        outer.set_track(tr1, 1);
        outer.set_track(tr2, 2);
        outer.plant_transition(blend1, 0, 1);
        outer.plant_transition(blend2, 0, 2);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r > 200, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutPassthroughIgnoredWhenInnerTrackHasVideo()
    {
        Transition blend1(profile, "composite");
        Transition blend2(profile, "composite");
        Filter brightness(profile, "brightness");
        if (!blend1.is_valid() || !blend2.is_valid() || !brightness.is_valid())
            QSKIP("composite or brightness not available");
        brightness.set("level", 0.0);

        Producer black = makeColor(profile, "0x000000ff");
        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeFxCut(profile, brightness);
        Producer green = makeColor(profile, "0x00ff00ff");

        Playlist p1_0(profile), p1_1(profile);
        p1_0.set("hide", 2);
        p1_1.set("hide", 2);
        p1_0.append(red);
        Tractor tr1(profile);
        tr1.set_track(p1_0, 0);
        tr1.set_track(p1_1, 1);
        tr1.set("fx_cut_passthrough", 1);

        Playlist p2_0(profile), p2_1(profile);
        p2_0.set("hide", 2);
        p2_1.set("hide", 2);
        p2_0.append(fx);
        p2_1.append(green);
        Tractor tr2(profile);
        tr2.set_track(p2_0, 0);
        tr2.set_track(p2_1, 1);
        tr2.set("fx_cut_passthrough", 1);

        Tractor outer(profile);
        outer.set_track(black, 0);
        outer.set_track(tr1, 1);
        outer.set_track(tr2, 2);
        outer.plant_transition(blend1, 0, 1);
        outer.plant_transition(blend2, 0, 2);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g > 200, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }

    void FxCutPassthroughPreservesRealAudio()
    {
        Filter brightness(profile, "brightness");
        Producer toneTest(profile, "tone");
        Transition compositeTest(profile, "composite");
        Transition mixTest(profile, "mix");
        if (!brightness.is_valid() || !toneTest.is_valid() || !compositeTest.is_valid()
            || !mixTest.is_valid())
            QSKIP("brightness, tone, composite, or mix not available");
        brightness.set("level", 0.0);

        auto makeTone = [&](double phase) {
            Producer tone(profile, "tone");
            tone.set("length", 10);
            tone.set_in_and_out(0, 9);
            tone.set("frequency", 1000.0);
            tone.set("level", -6.0);
            tone.set("phase", phase);
            return tone;
        };

        // Parent tractor has no lower audio, real audio from the passthrough
        // tractor's audio-only track must not be hidden.
        {
            Transition blend(profile, "composite");
            Producer red = makeColor(profile, "0xff0000ff");
            Producer fx = makeFxCut(profile, brightness);
            Producer tone = makeTone(0.0);

            Playlist p_fx(profile), p_audio(profile);
            p_fx.set("hide", 2);
            p_fx.append(fx);
            p_audio.set("hide", 1);
            p_audio.append(tone);

            Tractor tr(profile);
            tr.set_track(p_fx, 0);
            tr.set_track(p_audio, 1);
            tr.set("fx_cut_passthrough", 1);

            Tractor outer(profile);
            outer.set_track(red, 0);
            outer.set_track(tr, 1);
            outer.plant_transition(blend, 0, 1);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g < 40, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            QCOMPARE(frame->get_int("test_audio"), 0);
            float peak = 0.0f;
            QVERIFY(sampleAudioPeak(frame, peak));
            QVERIFY2(peak > 0.2f, qPrintable(QString("peak=%1").arg(peak)));
            delete frame;
        }

        // Audio mix transition without accepts_blanks (passthrough tractor as b_track),
        // out-of-phase tones must mix and cancel instead of skipping b_frame.
        {
            Transition blend(profile, "composite");
            Transition mix(profile, "mix");
            mix.set("sum", 1);
            mix.set("accepts_blanks", 0);

            Producer red = makeColor(profile, "0xff0000ff");
            Producer fx = makeFxCut(profile, brightness);
            Producer tone1 = makeTone(0.0);
            Producer tone2 = makeTone(180.0);

            Playlist p1(profile);
            p1.set("hide", 1);
            p1.append(tone1);

            Playlist p_fx(profile), p_audio(profile);
            p_fx.set("hide", 2);
            p_fx.append(fx);
            p_audio.set("hide", 1);
            p_audio.append(tone2);

            Tractor tr(profile);
            tr.set_track(p_fx, 0);
            tr.set_track(p_audio, 1);
            tr.set("fx_cut_passthrough", 1);

            Tractor outer(profile);
            outer.set_track(red, 0);
            outer.set_track(p1, 1);
            outer.set_track(tr, 2);
            outer.plant_transition(blend, 0, 2);
            outer.plant_transition(mix, 1, 2);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g < 40, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            QCOMPARE(frame->get_int("test_audio"), 0);
            float peak = 0.0f;
            QVERIFY(sampleAudioPeak(frame, peak));
            QVERIFY2(peak < 0.01f, qPrintable(QString("peak=%1").arg(peak)));
            delete frame;
        }

        // Audio mix transition without accepts_blanks (passthrough tractor as a_track),
        // a_frame hunting must select the passthrough tractor's real audio instead of skipping it.
        {
            Transition blend(profile, "composite");
            Transition mix(profile, "mix");
            mix.set("sum", 1);
            mix.set("accepts_blanks", 0);

            Producer red = makeColor(profile, "0xff0000ff");
            Producer fx = makeFxCut(profile, brightness);
            Producer tone1 = makeTone(0.0);
            Producer tone2 = makeTone(180.0);

            Playlist p_fx(profile), p_audio(profile);
            p_fx.set("hide", 2);
            p_fx.append(fx);
            p_audio.set("hide", 1);
            p_audio.append(tone2);

            Tractor tr(profile);
            tr.set_track(p_fx, 0);
            tr.set_track(p_audio, 1);
            tr.set("fx_cut_passthrough", 1);

            Playlist p2(profile);
            p2.set("hide", 1);
            p2.append(tone1);

            Tractor outer(profile);
            outer.set_track(red, 0);
            outer.set_track(tr, 1);
            outer.set_track(p2, 2);
            outer.plant_transition(blend, 0, 1);
            outer.plant_transition(mix, 1, 2);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g < 40, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            QCOMPARE(frame->get_int("test_audio"), 0);
            float peak = 0.0f;
            QVERIFY(sampleAudioPeak(frame, peak));
            QVERIFY2(peak < 0.01f, qPrintable(QString("peak=%1").arg(peak)));
            delete frame;
        }
    }

    void FxCutPassthroughAlonePreservesTestImageAndNoError()
    {
        Filter brightness(profile, "brightness");
        if (!brightness.is_valid())
            QSKIP("brightness not available");
        brightness.set("level", 0.0);

        // Standalone passthrough tractor with only fx_cut(s) and no base video,
        // test_image must remain 1 and fetching the image must not set get_image_error.
        {
            Producer fx = makeFxCut(profile, brightness);
            Playlist p0(profile), p1(profile);
            p0.set("hide", 2);
            p1.set("hide", 2);
            p0.append(fx);

            Tractor tr(profile);
            tr.set_track(p0, 0);
            tr.set_track(p1, 1);
            tr.set("fx_cut_passthrough", 1);

            Frame *frame = tr.get_frame();
            QVERIFY(frame != NULL);
            QCOMPARE(frame->get_int("fx_cut"), 1);
            QCOMPARE(frame->get_int("test_image"), 1);
            mlt_image_format fmt = mlt_image_rgb;
            int w = 0, h = 0;
            uint8_t *image = frame->get_image(fmt, w, h, 0);
            QVERIFY(image != NULL);
            QCOMPARE(frame->get_int("get_image_error"), 0);
            delete frame;
        }

        // Outer tractor with no transitions, the forwarded fx_cut must still wrap
        // and filter the lower video track.
        {
            Producer red = makeColor(profile, "0xff0000ff");
            Producer fx = makeFxCut(profile, brightness);
            Playlist p0(profile), p1(profile);
            p0.set("hide", 2);
            p1.set("hide", 2);
            p0.append(fx);

            Tractor tr(profile);
            tr.set_track(p0, 0);
            tr.set_track(p1, 1);
            tr.set("fx_cut_passthrough", 1);

            Tractor outer(profile);
            outer.set_track(red, 0);
            outer.set_track(tr, 1);

            Frame *frame = outer.get_frame();
            QVERIFY(frame != NULL);
            QCOMPARE(frame->get_int("test_image"), 0);
            int r = 0, g = 0, b = 0;
            QVERIFY(sampleCenterRgb(frame, r, g, b));
            QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
            QVERIFY2(r < 40, qPrintable(pixel));
            QVERIFY2(g < 40, qPrintable(pixel));
            QVERIFY2(b < 40, qPrintable(pixel));
            QCOMPARE(frame->get_int("get_image_error"), 0);
            delete frame;
        }
    }

    void FxCutPassthroughPreservesConvertAudioAcrossImageThenAudioFormatChange()
    {
        Transition blendTest(profile, "composite");
        Filter brightness(profile, "brightness");
        Producer toneTest(profile, "tone");
        if (!blendTest.is_valid() || !brightness.is_valid() || !toneTest.is_valid())
            QSKIP("composite, brightness, or tone not available");
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeFxCut(profile, brightness);
        Producer tone(profile, "tone");
        tone.set("length", 10);
        tone.set_in_and_out(0, 9);
        tone.set("frequency", 1000.0);
        tone.set("level", -6.0);

        Playlist p_fx(profile), p_audio(profile);
        p_fx.set("hide", 2);
        p_fx.append(fx);
        p_audio.set("hide", 1);
        p_audio.append(tone);

        Tractor tr(profile);
        tr.set_track(p_fx, 0);
        tr.set_track(p_audio, 1);
        tr.set("fx_cut_passthrough", 1);

        Transition blend(profile, "composite");
        Tractor outer(profile);
        outer.set_track(red, 0);
        outer.set_track(tr, 1);
        outer.plant_transition(blend, 0, 1);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);

        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r < 40, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));

        mlt_audio_format fmt1 = mlt_audio_f32le;
        int freq1 = 48000, ch1 = 2, samples1 = 0;
        void *buf1 = frame->get_audio(fmt1, freq1, ch1, samples1);
        QVERIFY(buf1 != NULL);
        QCOMPARE(fmt1, mlt_audio_f32le);
        QVERIFY(samples1 > 0);

        mlt_audio_format fmt2 = mlt_audio_s16;
        int freq2 = 48000, ch2 = 2, samples2 = 0;
        const int16_t *pcm = (const int16_t *) frame->get_audio(fmt2, freq2, ch2, samples2);
        QVERIFY(pcm != NULL);
        QCOMPARE(fmt2, mlt_audio_s16);
        QVERIFY(samples2 > 0);
        int peak = 0;
        for (int i = 0; i < samples2 * ch2; i++) {
            int v = std::abs((int) pcm[i]);
            if (v > peak)
                peak = v;
        }
        QVERIFY2(peak > 6000, qPrintable(QString("peak=%1").arg(peak)));
        delete frame;
    }

    void FxCutPassthroughSupportsMaskedTrackEffect()
    {
        Filter maskStart(profile, "mask_start", "brightness");
        Filter brightness(profile, "brightness");
        Filter maskApply(profile, "mask_apply", "composite");
        Transition blend(profile, "composite");
        if (!maskStart.is_valid() || !brightness.is_valid() || !maskApply.is_valid()
            || !blend.is_valid())
            QSKIP("mask_start, brightness, mask_apply, or composite not available");

        maskStart.set("filter.alpha", 0.0);
        brightness.set("level", 0.0);

        Producer red = makeColor(profile, "0xff0000ff");
        Producer fx = makeColor(profile, "0x00000000");
        fx.set("mlt_image_format", "rgba");
        fx.set("meta.fx_cut", 1);

        Playlist p0(profile), p1(profile);
        p0.set("hide", 2);
        p1.set("hide", 2);
        p0.append(fx);

        Tractor tr(profile);
        tr.set_track(p0, 0);
        tr.set_track(p1, 1);
        tr.set("fx_cut_passthrough", 1);
        tr.attach(maskStart);
        tr.attach(brightness);
        tr.attach(maskApply);

        Tractor outer(profile);
        outer.set_track(red, 0);
        outer.set_track(tr, 1);
        outer.plant_transition(blend, 0, 1);

        Frame *frame = outer.get_frame();
        QVERIFY(frame != NULL);
        int r = 0, g = 0, b = 0;
        QVERIFY(sampleCenterRgb(frame, r, g, b));
        QString pixel = QString("rgb=%1,%2,%3").arg(r).arg(g).arg(b);
        QVERIFY2(r > 200, qPrintable(pixel));
        QVERIFY2(g < 40, qPrintable(pixel));
        QVERIFY2(b < 40, qPrintable(pixel));
        delete frame;
    }
};

QTEST_APPLESS_MAIN(TestTractor)

#include "test_tractor.moc"
