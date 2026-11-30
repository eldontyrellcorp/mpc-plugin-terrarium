// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Stephane Schmitz
//
// Terrarium's sound: eleven granular, micro-loop, glitch and multi-tap effects of four variations each, then pitch
// modulation, the SPACE reverb and a resonant low-pass; a hold sampler before them and a phrase looper around them.
//
//   input (+ the looper, PRE-FX) ──┬──────────────────────────────── dry ─────────────┐
//                                  └ HOLD ─> record ring ─> effect ─> MOD ─> SPACE ─> FILTER ─> VOLUME ─ wet ─ MIX ─> out (+ the looper)
//                                              ^ REPEATS: the effect fed back
//
// Everything is allocated in prepare(); render() allocates nothing and takes no lock.
//
// The record ring keeps the last 10.9 s (2^19 frames at 48 kHz) of what the effect hears. A grain ("voice") plays
// a piece of it, or of a drone's own copy, at a speed (negative: backwards), under an envelope, panned, with an
// optional filter and bit crusher. Each effect is a scheduler of voices on the tempo's unit (TIME) or of delay taps
// read straight from the ring. Positions are absolute frame counts, so a piece stays where it was recorded.
#pragma once

#include "reverb.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace terra {

using rack::clampf;
using rack::kPi;
using rack::kTwoPi;
using rack::sin01;
using rack::softclip;

enum Effect { Mosaic = 0, Seq, Glide, Haze, Tunnel, Strum, Blocks, Interrupt, Arp, Pattern, Warp, kEffects };
enum Shape { ShFlat = 0, ShSwell, ShArch, ShFade, kShapes };
enum LoopState { LsEmpty = 0, LsRec, LsPlay, LsDub, LsStop, kLoopStates };

struct Settings
{
    int effect = Mosaic, variation = 0, shape = ShArch, revMode = 0;
    float activity = 0.5f, repeats = 0.3f;     // 0..1
    float filter = 1.0f, resonance = 0.0f;      // 0..1 (filter 1: open)
    float mix = 0.5f, space = 0.2f;             // 0..1
    float modRate = 0.5f, modDepth = 0.0f;      // Hz, 0..1
    float effectGain = 1.0f;
    double unit = 22050.0;                      // the tempo's unit (TIME), in frames
    double beat = 22050.0;                      // a quarter note at the tempo, in frames
    bool reverse = false, hold = false, bypass = false, trails = false;
    // the looper
    bool looperOnly = false, preFx = false, loopReverse = false, quantize = false, burst = false, recDubPlay = false;
    float loopLevel = 0.8f, loopSpeed = 1.0f, fadeTime = 0.0f;
    int loopShape = 0;                          // 0 fade in and out, 1 in only, 2 out only
};

// ------------------------------------------------------------------------------------------------ helpers
struct Rng
{
    uint32_t s = 0x9E3779B9u;
    uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
    float uni() { return (float)(next() >> 8) * (1.0f / 16777216.0f); }     // 0..1
    float bi() { return uni() * 2.0f - 1.0f; }                               // -1..1
    int below(int n) { return n > 0 ? (int)(uni() * (float)n) % n : 0; }
    bool chance(float p) { return uni() < p; }
};

// a state-variable filter (Simper's trapezoidal), low-pass or band-pass
struct Svf
{
    float ic1 = 0.0f, ic2 = 0.0f;
    void reset() { ic1 = ic2 = 0.0f; }
    // g = tan(pi fc / sr), k = 1/Q
    inline void run(float x, float g, float k, float& lp, float& bp)
    {
        const float a1 = 1.0f / (1.0f + g * (g + k)), a2 = g * a1, a3 = g * a2;
        const float v3 = x - ic2, v1 = a1 * ic1 + a2 * v3, v2 = ic2 + a2 * ic1 + a3 * v3;
        ic1 = 2.0f * v1 - ic1;
        ic2 = 2.0f * v2 - ic2;
        lp = v2;
        bp = v1;
    }
};
inline float svfG(float hz, float sr) { return std::tan(kPi * clampf(hz, 10.0f, 0.45f * sr) / sr); }

// the envelope of a grain over its life t in 0..1; fade: the shortest fade at each end (a fraction of the life)
inline float envelope(int shape, float t, float fade)
{
    float e;
    switch (shape)
    {
        case ShFlat: e = 1.0f; break;
        case ShSwell: e = t * t * (3.0f - 2.0f * t) * 0.85f + 0.15f * t; break;       // rises through the grain
        case ShFade: { const float u = 1.0f - t; e = u * u; break; }                     // a hit that dies away
        default: e = 0.5f - 0.5f * std::cos(kTwoPi * t); break;                        // a smooth arch (Hann)
    }
    if (shape != ShArch)
    {
        if (t < fade) e *= t / fade;
        else if (t > 1.0f - fade) e *= (1.0f - t) / fade;
    }
    return e;
}

// ------------------------------------------------------------------------------------------------ the engine
class Engine
{
public:
    static constexpr int kVoices = 40;
    static constexpr int kPending = 96;
    static constexpr int kOnsets = 8;
    static constexpr int kDrones = 3;
    static constexpr int kTaps = 8;

    void prepare(float sr)
    {
        sr_ = sr;
        int n = 1;
        while (n < (int)(sr * 10.5f)) n <<= 1;
        ringL_.assign((size_t)n, 0.0f);
        ringR_.assign((size_t)n, 0.0f);
        mask_ = n - 1;
        histN_ = (int)(sr * 4.0f) + 8;                     // the hold sampler's source: the last 4 s heard
        histL_.assign((size_t)histN_, 0.0f);
        histR_.assign((size_t)histN_, 0.0f);
        holdL_.assign((size_t)histN_, 0.0f);
        holdR_.assign((size_t)histN_, 0.0f);
        droneN_ = (int)(sr * 0.7f) + 8;
        for (auto& d : drone_) { d.l.assign((size_t)droneN_, 0.0f); d.r.assign((size_t)droneN_, 0.0f); }
        loopMax_ = (int)(sr * 60.0f);
        baseL_.assign((size_t)loopMax_, 0.0f);
        baseR_.assign((size_t)loopMax_, 0.0f);
        dubL_.assign((size_t)loopMax_, 0.0f);
        dubR_.assign((size_t)loopMax_, 0.0f);
        modLineN_ = 1;
        while (modLineN_ < (int)(sr * 0.05f)) modLineN_ <<= 1;
        modL_.assign((size_t)modLineN_, 0.0f);
        modR_.assign((size_t)modLineN_, 0.0f);
        rev_.prepare(sr);
        revMode_ = -1;
        kFastA_ = rack::onePoleCoef(1.0f / (kTwoPi * 0.001f), sr);    // the attack follower: 1 ms up, 50 ms down
        kFastR_ = rack::onePoleCoef(1.0f / (kTwoPi * 0.05f), sr);
        kSlowA_ = rack::onePoleCoef(1.0f / (kTwoPi * 0.15f), sr);     // the level: 150 ms up, 600 ms down
        kSlowR_ = rack::onePoleCoef(1.0f / (kTwoPi * 0.6f), sr);
        reset();
    }

    void reset()
    {
        std::fill(ringL_.begin(), ringL_.end(), 0.0f);
        std::fill(ringR_.begin(), ringR_.end(), 0.0f);
        std::fill(histL_.begin(), histL_.end(), 0.0f);
        std::fill(histR_.begin(), histR_.end(), 0.0f);
        std::fill(modL_.begin(), modL_.end(), 0.0f);
        std::fill(modR_.begin(), modR_.end(), 0.0f);
        for (auto& v : voice_) v.on = false;
        npend_ = 0;
        for (auto& d : drone_) { d.on = false; d.gain = 0.0f; }
        for (auto& t : tap_) { t.f.reset(); t.g.reset(); t.env = 0.0f; t.ph = 0.0f; }
        wc_ = 0;
        histPos_ = 0;
        clock_ = 0.0;
        step_ = 0;
        stepClock_ = 0.0;
        hazeClock_ = 0.0;
        glidePh_ = 0.0f;
        nOnsets_ = 0;
        onsetHead_ = 0;
        envFast_ = envSlow_ = 0.0f;
        refractory_ = 0;
        lastOnsetAge_ = 1 << 30;
        chainGain_ = 0.0f;
        chainIdx_ = 0;
        interruptLeft_ = 0;
        liveGain_ = 1.0f;
        fbL_ = fbR_ = 0.0f;
        fbHpL_.z = fbHpR_.z = fbLpL_.z = fbLpR_.z = 0.0f;
        filtL_.reset();
        filtR_.reset();
        modPh_ = 0.0f;
        modW_ = 0;
        rev_.reset();
        holdOn_ = false;
        holdLen_ = 0;
        holdPos_ = 0;
        bypS_ = 0.0f;
        inS_ = 1.0f;
        effFade_ = 1.0f;
        lastEffect_ = -1;
        lastVar_ = -1;
        loopClear();
        loopState_ = LsEmpty;
    }

    // ---------------------------------------------------------------------------------------- the looper's keys
    // REC/PLAY/DUB (the left footswitch with the looper on)
    void loopRecPlayDub(const Settings& s)
    {
        switch (loopState_)
        {
            case LsEmpty:
                loopClear();
                loopState_ = LsRec;
                loopRecLen_ = 0;
                if (s.quantize) { clock_ = 0.0; stepClock_ = 0.0; step_ = 0; }       // the effect starts with the loop
                break;
            case LsRec:
                closeLoop(s);
                loopState_ = s.burst ? LsPlay : (s.recDubPlay ? LsDub : LsPlay);
                startPlay(s);
                break;
            case LsPlay:
                if (s.burst) { loopClear(); loopState_ = LsRec; loopRecLen_ = 0; }
                else loopState_ = LsDub;
                break;
            case LsDub: loopState_ = LsPlay; break;
            case LsStop:
                if (s.burst) { loopClear(); loopState_ = LsRec; loopRecLen_ = 0; }
                else { loopState_ = LsPlay; loopPos_ = s.loopReverse ? (double)loopLen_ - 1.0 : 0.0; startPlay(s); }
                break;
            default: break;
        }
    }
    // STOP (the right footswitch with the looper on)
    void loopStop(const Settings& s)
    {
        if (loopState_ == LsRec) { closeLoop(s); loopState_ = LsStop; return; }
        if (loopState_ == LsPlay || loopState_ == LsDub)
        {
            const bool fadeOut = s.loopShape != 1 && s.fadeTime > 0.01f;
            if (fadeOut) { stopping_ = true; fadeStep_ = -1.0f / (s.fadeTime * sr_); loopState_ = LsPlay; }
            else loopState_ = LsStop;
        }
    }
    void loopUndo() { std::fill(dubL_.begin(), dubL_.begin() + std::max(loopLen_, 0), 0.0f); std::fill(dubR_.begin(), dubR_.begin() + std::max(loopLen_, 0), 0.0f); if (loopState_ == LsDub) loopState_ = LsPlay; }
    void loopErase() { loopClear(); loopState_ = LsEmpty; }
    int loopState() const { return loopState_; }

    // HOLD: on, the last stretch heard (two units of TIME, 0.25..4 s) plays in a loop into the effect
    void setHold(bool on, const Settings& s)
    {
        if (on == holdOn_) return;
        holdOn_ = on;
        if (!on) return;
        holdLen_ = (int)clampf((float)(2.0 * s.unit), 0.25f * sr_, (float)histN_ - 8.0f);
        for (int i = 0; i < holdLen_; ++i)
        {
            int k = histPos_ - holdLen_ + i;
            while (k < 0) k += histN_;
            holdL_[(size_t)i] = histL_[(size_t)(k % histN_)];
            holdR_[(size_t)i] = histR_[(size_t)(k % histN_)];
        }
        holdPos_ = 0;
    }

    // ---------------------------------------------------------------------------------------- the audio
    // in place is fine: each frame's input is read before its output is written
    void render(const Settings& s, const float* inL, const float* inR, float* outL, float* outR, int n)
    {
        setupBlock(s);
        const float a = 1.0f - std::exp(-1.0f / (0.012f * sr_));
        const float bypT = s.bypass ? 1.0f : 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const float dl = inL ? inL[i] : 0.0f, dr = inR ? inR[i] : dl;
            // the looper's playback (before the effect with PRE-FX)
            float pl = 0.0f, pr = 0.0f;
            loopPlay(s, pl, pr);
            float xl = dl, xr = dr;
            if (s.preFx) { xl += pl; xr += pr; }
            bypS_ += a * (bypT - bypS_);
            if (std::fabs(bypT - bypS_) < 1e-4f) bypS_ = bypT;
            // what the effect hears: the input, or the held stretch; nothing while bypassed with trails
            histL_[(size_t)histPos_] = xl;
            histR_[(size_t)histPos_] = xr;
            if (++histPos_ >= histN_) histPos_ = 0;
            float el = xl, er = xr;
            if (holdOn_ && holdLen_ > 0) holdRead(el, er);
            const float inT = (s.bypass && s.trails) ? 0.0f : 1.0f;
            inS_ += a * (inT - inS_);
            if (std::fabs(inT - inS_) < 1e-4f) inS_ = inT;
            el *= inS_;
            er *= inS_;
            detect(el, er);
            // the effect: wet stereo
            float wl = 0.0f, wr = 0.0f;
            if (s.looperOnly) { wl = el; wr = er; }
            else effectFrame(s, el, er, wl, wr);
            wl *= effFade_;
            wr *= effFade_;
            if (effFade_ < 1.0f) effFade_ = std::fmin(1.0f, effFade_ + 1.0f / (0.03f * sr_));
            // modulation, space, filter, volume
            post(s, wl, wr);
            if (!std::isfinite(wl) || !std::isfinite(wr)) { wl = wr = 0.0f; blown_ = true; }
            // MIX; bypassed: the input as it is (with TRAILS, and what the effect still has to say)
            float yl = xl * (1.0f - s.mix) + wl * s.mix, yr = xr * (1.0f - s.mix) + wr * s.mix;
            yl = xl + (yl - xl) * (1.0f - bypS_);
            yr = xr + (yr - xr) * (1.0f - bypS_);
            if (s.trails) { yl += wl * s.mix * bypS_; yr += wr * s.mix * bypS_; }
            // the looper: records the output (or the input with PRE-FX), plays after
            loopRecord(s, s.preFx ? dl : yl, s.preFx ? dr : yr);
            if (!s.preFx) { yl += pl; yr += pr; }
            outL[i] = yl;
            if (outR) outR[i] = yr;
        }
        if (blown_) { clearEffect(); blown_ = false; }
    }

    int activeVoices() const { int c = 0; for (const auto& v : voice_) c += v.on ? 1 : 0; return c; }

private:
    // ---------------------------------------------------------------------------------------- voices
    struct Voice
    {
        bool on = false;
        int src = -1;                 // -1: the ring; 0..2: a drone's copy
        double pos = 0.0;             // where it reads (absolute frame, or a frame of the copy)
        double speed = 1.0;
        int glide = -1;               // follows the glide's speed (0 or 1) instead of its own
        int dir = 1;
        int len = 1, age = 0;
        int shape = ShArch;
        float fade = 0.05f;
        float gain = 1.0f, gl = 1.0f, gr = 1.0f;
        int filt = 0;                 // 0 none, 1 low-pass, 2 band-pass
        float g0 = 0.1f, g1 = 0.1f, k = 1.4f;   // the filter's g at the start and at the end (a sweep), 1/Q
        Svf fl, fr;
        int crush = 0;                // 0: off; else bits
        int hold = 1, holdCount = 0;
        float hl = 0.0f, hr = 0.0f;
        int drone = -1;               // a drone's voice (its gain follows the drone)
    };
    struct Pending { int64_t at; Voice v; };
    struct Drone
    {
        bool on = false;
        std::vector<float> l, r;
        int len = 0;                  // frames copied
        float gain = 0.0f;
        float f1 = 800.0f, f2 = 1600.0f;
        int64_t captureAt = 0;        // the copy is made when the ring has it
        int64_t from = 0;
        bool waiting = false;
        double clock = 0.0;
    };
    struct Tap { Svf f, g; float env = 0.0f, ph = 0.0f; };

    float sr_ = 44100.0f;
    std::vector<float> ringL_, ringR_;
    int mask_ = 0;
    int64_t wc_ = 0;                  // frames written to the ring
    Voice voice_[kVoices];
    Pending pend_[kPending];
    int npend_ = 0;
    Drone drone_[kDrones];
    int droneN_ = 0, droneNext_ = 0;
    Tap tap_[kTaps];
    Rng rng_;

    // the clock: the unit (TIME) and its steps
    double clock_ = 0.0, stepClock_ = 0.0, hazeClock_ = 0.0;
    int step_ = 0;
    float glidePh_ = 0.0f;
    // onsets (the attacks heard), newest first
    int64_t onset_[kOnsets]{};
    int nOnsets_ = 0, onsetHead_ = 0;
    float envFast_ = 0.0f, envSlow_ = 0.0f;
    float kFastA_ = 0.02f, kFastR_ = 0.0005f, kSlowA_ = 0.0002f, kSlowR_ = 0.00005f;
    int refractory_ = 0, lastOnsetAge_ = 1 << 30;
    float chainGain_ = 0.0f;
    int chainIdx_ = 0;
    // interrupt
    int interruptLeft_ = 0;
    float liveGain_ = 1.0f;
    // feedback (REPEATS)
    float fbL_ = 0.0f, fbR_ = 0.0f, fbAmt_ = 0.0f;
    rack::OnePole fbHpL_, fbHpR_, fbLpL_, fbLpR_;
    float fbHpA_ = 0.0f, fbLpA_ = 1.0f;
    // the block's values
    Settings s_{};
    double unit_ = 22050.0, stepLen_ = 11025.0;
    float glideSpeed_[2] = {1.0f, 1.0f};
    float droneDecay_ = 0.9999f;
    float tapD_[kTaps]{}, tapG_[kTaps]{};
    int nTaps_ = 1;
    float effFade_ = 1.0f;
    int lastEffect_ = -1, lastVar_ = -1;
    bool blown_ = false;

    // post: modulation, space, filter
    std::vector<float> modL_, modR_;
    int modLineN_ = 1, modW_ = 0;
    float modPh_ = 0.0f;
    rack::Reverb rev_;
    int revMode_ = -1;
    Svf filtL_, filtR_;
    float filtG_ = 1.0f, filtK_ = 1.4f, filtOpen_ = 1.0f, filtKill_ = 1.0f;
    float bypS_ = 0.0f, inS_ = 1.0f;

    // the hold sampler
    std::vector<float> histL_, histR_, holdL_, holdR_;
    int histN_ = 0, histPos_ = 0;
    bool holdOn_ = false;
    int holdLen_ = 0, holdPos_ = 0;

    // the looper: the first take (base) and the overdubs (dub), so UNDO can take the overdubs away
    std::vector<float> baseL_, baseR_, dubL_, dubR_;
    int loopMax_ = 0, loopLen_ = 0, loopRecLen_ = 0;
    int loopState_ = LsEmpty;
    double loopPos_ = 0.0;
    float loopGain_ = 0.0f, fadeStep_ = 0.0f;
    bool stopping_ = false;

    // ------------------------------------------------------------------ ring access
    inline void ringRead(double pos, float& l, float& r) const
    {
        const double f = std::floor(pos);
        const int64_t i = (int64_t)f;
        const float t = (float)(pos - f);
        const size_t a = (size_t)(i & mask_), b = (size_t)((i + 1) & mask_);
        l = ringL_[a] + (ringL_[b] - ringL_[a]) * t;
        r = ringR_[a] + (ringR_[b] - ringR_[a]) * t;
    }
    inline void copyRead(const Drone& d, double pos, float& l, float& r) const
    {
        const int n = std::max(d.len, 2);
        double p = std::fmod(pos, (double)n);
        if (p < 0.0) p += n;
        const int i = (int)p;
        const float t = (float)(p - i);
        const int j = (i + 1) % n;
        l = d.l[(size_t)i] + (d.l[(size_t)j] - d.l[(size_t)i]) * t;
        r = d.r[(size_t)i] + (d.r[(size_t)j] - d.r[(size_t)i]) * t;
    }
    // a delay tap: d frames ago
    inline void tapRead(float d, float& l, float& r) const { ringRead((double)(wc_ - 1) - (double)d, l, r); }

    // ------------------------------------------------------------------ voices
    Voice* freeVoice()
    {
        for (auto& v : voice_) if (!v.on) return &v;
        // all busy: the oldest (by its life's fraction)
        Voice* best = &voice_[0];
        float most = -1.0f;
        for (auto& v : voice_)
        {
            const float f = (float)v.age / (float)std::max(v.len, 1);
            if (f > most) { most = f; best = &v; }
        }
        return best;
    }
    // a grain of the ring: it starts `back` frames behind what is being written, lasts len frames (out), at speed
    // (the ring's frames per frame out); pan -1..1. REVERSE plays it from its end.
    Voice make(double back, int len, double speed, float gain, float pan, int shape)
    {
        Voice v;
        v.on = true;
        len = std::max(len, 16);
        const double span = (double)len * std::fabs(speed);
        // a forward grain faster than the writing must not catch up with it
        const double need = span - (double)len + 64.0;
        if (std::fabs(speed) > 1.0 && back < need) back = need;
        if (s_.reverse && back < span + 64.0) back = span + 64.0;          // backwards from its end: all of it heard
        if (back < 64.0) back = 64.0;
        if (back + span > (double)mask_ - 4096.0) back = (double)mask_ - 4096.0 - span;
        v.pos = (double)wc_ - back;
        v.speed = std::fabs(speed);
        v.dir = 1;
        if (s_.reverse) { v.pos += span; v.dir = -1; }
        v.len = len;
        v.shape = shape;
        v.fade = clampf(0.004f * sr_ / (float)len, 0.002f, 0.25f);
        v.gain = gain;
        pan = clampf(pan, -1.0f, 1.0f);
        v.gl = std::sqrt(0.5f * (1.0f - pan)) * 1.4142f;
        v.gr = std::sqrt(0.5f * (1.0f + pan)) * 1.4142f;
        return v;
    }
    // the same at an absolute position (an onset)
    Voice makeAt(int64_t at, int len, double speed, float gain, float pan, int shape)
    {
        Voice v = make(64.0, len, speed, gain, pan, shape);
        const double span = (double)v.len * v.speed;
        v.pos = s_.reverse ? std::min((double)at + span, (double)wc_ - 64.0) : (double)at;
        // still being written? (a fast grain of a fresh onset) start later in its life is not possible: slow it
        if (!s_.reverse && v.speed > 1.0 && (double)at + span > (double)wc_ + (double)v.len - 64.0)
            v.pos = (double)wc_ + (double)v.len - 64.0 - span;
        return v;
    }
    void filter(Voice& v, int kind, float hz0, float hz1, float q)
    {
        v.filt = kind;
        v.g0 = svfG(hz0, sr_);
        v.g1 = svfG(hz1, sr_);
        v.k = 1.0f / clampf(q, 0.3f, 30.0f);
    }
    void start(const Voice& v) { *freeVoice() = v; }
    void later(const Voice& v, double delay)
    {
        if (delay < 1.0) { start(v); return; }
        if (npend_ >= kPending) return;
        pend_[npend_].at = wc_ + (int64_t)delay;
        pend_[npend_].v = v;
        ++npend_;
    }
    void runPending()
    {
        for (int i = 0; i < npend_;)
        {
            if (pend_[i].at <= wc_)
            {
                Voice v = pend_[i].v;
                // a grain scheduled ahead reads from where it was meant to: keep its distance behind the writing
                v.pos += (double)(wc_ - (pend_[i].at));
                start(v);
                pend_[i] = pend_[--npend_];
            }
            else ++i;
        }
    }

    // one frame of every voice
    void voices(float& outL, float& outR)
    {
        for (auto& v : voice_)
        {
            if (!v.on) continue;
            float l, r;
            if (v.src < 0) ringRead(v.pos, l, r);
            else copyRead(drone_[v.src], v.pos, l, r);
            const float t = (float)v.age / (float)v.len;
            float e = envelope(v.shape, t, v.fade) * v.gain;
            if (v.drone >= 0) e *= drone_[v.drone].gain;
            if (v.filt)
            {
                const float g = v.g0 + (v.g1 - v.g0) * t;
                float lp, bp, lp2, bp2;
                v.fl.run(l, g, v.k, lp, bp);
                v.fr.run(r, g, v.k, lp2, bp2);
                if (v.filt == 1) { l = lp; r = lp2; }
                else { l = bp * v.k * 1.6f; r = bp2 * v.k * 1.6f; }
            }
            if (v.crush)
            {
                if (--v.holdCount <= 0)
                {
                    v.holdCount = v.hold;
                    const float q = (float)(1 << (v.crush - 1));
                    v.hl = std::round(l * q) / q;
                    v.hr = std::round(r * q) / q;
                }
                l = v.hl;
                r = v.hr;
            }
            outL += l * e * v.gl;
            outR += r * e * v.gr;
            const double sp = v.glide >= 0 ? (double)glideSpeed_[v.glide] : v.speed;
            v.pos += sp * (double)v.dir;
            if (++v.age >= v.len) v.on = false;
        }
    }

    // ------------------------------------------------------------------ onsets
    void detect(float l, float r)
    {
        const float x = std::fmax(std::fabs(l), std::fabs(r));
        envFast_ += (x > envFast_ ? kFastA_ : kFastR_) * (x - envFast_);
        envSlow_ += (x > envSlow_ ? kSlowA_ : kSlowR_) * (x - envSlow_);
        ++lastOnsetAge_;
        if (refractory_ > 0) { --refractory_; return; }
        if (envFast_ > 0.012f && envFast_ > 2.0f * envSlow_ + 0.002f)
        {
            onsetHead_ = (onsetHead_ + kOnsets - 1) % kOnsets;
            onset_[onsetHead_] = wc_ - (int64_t)(0.004f * sr_);
            if (nOnsets_ < kOnsets) ++nOnsets_;
            refractory_ = (int)(0.09f * sr_);
            lastOnsetAge_ = 0;
            onsetEvent();
        }
    }
    int64_t onsetAt(int k) const { return onset_[(onsetHead_ + k) % kOnsets]; }   // k = 0: the newest
    bool heard() const { return envSlow_ > 0.002f || lastOnsetAge_ < (int)(4.0 * unit_); }

    // ------------------------------------------------------------------ the block
    void setupBlock(const Settings& s)
    {
        const bool changed = s.effect != lastEffect_ || s.variation != lastVar_;
        s_ = s;
        if (changed)
        {
            // a new effect starts clean: its voices stop (a short fade in), the ring and the feedback go on
            for (auto& v : voice_) v.on = false;
            npend_ = 0;
            for (auto& d : drone_) { d.on = false; d.waiting = false; }
            interruptLeft_ = 0;
            chainGain_ = 0.0f;
            effFade_ = 0.0f;
            lastEffect_ = s.effect;
            lastVar_ = s.variation;
        }
        unit_ = std::max(s.unit, (double)(0.02f * sr_));
        stepLen_ = unit_ * 0.5;
        // REPEATS: the effect fed back into the ring (the drones, chains and interruptions use it otherwise)
        const float rp = s.repeats;
        switch (s.effect)
        {
            case Mosaic: case Seq: case Glide: fbAmt_ = 0.86f * rp; break;
            case Haze: fbAmt_ = 0.92f * rp; break;
            case Blocks: fbAmt_ = 0.6f * rp; break;
            case Pattern: case Warp: fbAmt_ = 0.95f * rp; break;
            default: fbAmt_ = 0.0f; break;
        }
        fbHpA_ = rack::onePoleCoef(70.0f, sr_);
        fbLpA_ = rack::onePoleCoef(9000.0f, sr_);
        droneDecay_ = std::pow(0.001f, 1.0f / (0.4f * std::pow(2.0f, rp * 5.8f) * sr_));     // 0.4 .. 22 s
        // GLIDE's two speeds
        // the taps of PATTERN and WARP
        static const float kPat[4][kTaps] = {
            {1, 2, 3, 4, 5, 6, 7, 8},
            {0.75f, 1.5f, 2.25f, 3, 3.75f, 4.5f, 5.25f, 6},
            {0.5f, 1, 1.75f, 2, 2.5f, 3.5f, 3.75f, 4},
            {0.25f, 0.75f, 1, 1.5f, 2.25f, 2.5f, 3, 3.75f}};
        nTaps_ = 1 + std::min(kTaps - 1, (int)(s.activity * 7.99f));
        float far = 0.0f;
        for (int k = 0; k < kTaps; ++k)
        {
            const float u = s.effect == Warp ? 0.5f * (float)(k + 1) : kPat[s.variation & 3][k];
            tapD_[k] = u * (float)unit_;
            far = std::fmax(far, tapD_[k]);
        }
        const float most = (float)mask_ - 2.0f * sr_;
        if (far > most) for (auto& d : tapD_) d *= most / far;
        float sum = 0.0f;
        for (int k = 0; k < nTaps_; ++k) { tapG_[k] = std::pow(0.8f, (float)k); sum += tapG_[k] * tapG_[k]; }
        for (int k = 0; k < nTaps_; ++k) tapG_[k] /= std::sqrt(std::fmax(sum, 1.0f)) * 0.9f;
        // post
        if (s.revMode != revMode_)
        {
            static const rack::Reverb::Params kRev[4] = {
                {rack::Reverb::Room, 4.0f, 0.9f, 0.45f, 0.75f, 12000.0f, 80.0f, 16000.0f},     // A bright room
                {rack::Reverb::Room, 12.0f, 1.8f, 0.7f, 0.8f, 2600.0f, 60.0f, 7000.0f},      // B dark, medium
                {rack::Reverb::Hall, 20.0f, 3.6f, 0.9f, 0.8f, 6500.0f, 50.0f, 12000.0f},     // C large hall
                {rack::Reverb::Hall, 30.0f, 11.0f, 1.0f, 1.0f, 4500.0f, 60.0f, 9000.0f}};    // D ambient
            rev_.setup(kRev[std::max(0, std::min(3, s.revMode))]);
            revMode_ = s.revMode;
        }
        const float fhz = 30.0f * std::pow(2.0f, s.filter * 9.4f);
        filtG_ = svfG(std::fmin(fhz, 0.45f * sr_), sr_);
        filtK_ = 1.0f / (0.6f + s.resonance * s.resonance * 9.4f);          // Q 0.6 .. 10
        filtOpen_ = clampf((s.filter - 0.94f) / 0.06f, 0.0f, 1.0f);
        filtKill_ = clampf(s.filter * 25.0f, 0.0f, 1.0f);
    }

    // ------------------------------------------------------------------ one frame of the effect
    void effectFrame(const Settings& s, float el, float er, float& wl, float& wr)
    {
        // into the ring: what is heard, plus the effect fed back
        float fl = fbHpL_.hp(fbLpL_.lp(fbL_, fbLpA_), fbHpA_), fr = fbHpR_.hp(fbLpR_.lp(fbR_, fbLpA_), fbHpA_);
        const size_t w = (size_t)(wc_ & mask_);
        ringL_[w] = el + softclip(fl * fbAmt_);
        ringR_[w] = er + softclip(fr * fbAmt_);
        ++wc_;
        runPending();
        captureDrones();
        // the clock
        clock_ += 1.0;
        stepClock_ += 1.0;
        if (stepClock_ >= stepLen_ * 0.5)          // a quarter of the unit
        {
            stepClock_ -= stepLen_ * 0.5;
            tick(s, step_);
            step_ = (step_ + 1) & 0xffff;
        }
        if (s.effect == Haze) haze(s);
        if (s.effect == Glide) glide(s);
        if (s.effect == Tunnel) tunnelFrame(s);
        // the voices, the taps
        float l = 0.0f, r = 0.0f;
        voices(l, r);
        if (s.effect == Pattern || s.effect == Warp) taps(s, l, r);
        if (s.effect == Interrupt)
        {
            const float target = interruptLeft_ > 0 ? 0.0f : 1.0f;
            liveGain_ += (target - liveGain_) * (1.0f - std::exp(-1.0f / (0.004f * sr_)));
            if (interruptLeft_ > 0) --interruptLeft_;
            l += el * liveGain_;
            r += er * liveGain_;
        }
        wl = l;
        wr = r;
        if (s.effect == Pattern || s.effect == Warp) { fbL_ = lastTapL_; fbR_ = lastTapR_; }
        else if (s.effect == Interrupt) { fbL_ = fbR_ = 0.0f; }
        else { fbL_ = l; fbR_ = r; }
    }

    // every quarter of the unit; q: its number
    void tick(const Settings& s, int q)
    {
        const float a = s.activity;
        const int var = s.variation & 3;
        const double U = unit_, st = stepLen_;
        const bool on2 = (q & 1) == 0, on4 = (q & 3) == 0;
        const float pan = rng_.bi();
        switch (s.effect)
        {
            case Mosaic:
            {
                // layers of micro loops: each plays the stretch just heard, again and again, at its speed
                static const float kSp[4][4] = {{1, 2, 1, 2}, {1, 0.5f, 1, 0.5f}, {2, 2, 2, 2}, {0.5f, 1, 2, 4}};
                static const float kLen[4] = {1.0f, 0.5f, 0.75f, 2.0f};     // each layer's loop, in units
                static const float kPan[4] = {0.0f, -0.6f, 0.6f, 0.0f};
                const int layers = 1 + std::min(3, (int)(a * 3.99f));
                const float g = 0.95f / std::sqrt((float)layers);
                for (int k = 0; k < layers; ++k)
                {
                    const int every = std::max(1, (int)std::lround(kLen[k] * 4.0f));      // in quarters
                    if (q % every != (k * 3) % every) continue;
                    const double len = kLen[k] * U;
                    const double sp = kSp[var][k];
                    const double xf = 0.01 * sr_;
                    Voice v = make(sp * len + xf, (int)(len + xf), sp, g * (sp >= 2.0 ? 0.8f : 1.0f), kPan[k], s.shape);
                    v.fade = clampf((float)(xf / (len + xf)), 0.002f, 0.2f);
                    start(v);
                }
                break;
            }
            case Seq:
            {
                if (!on2) break;
                if (rng_.chance(0.18f)) break;                                           // a rest
                int layers = 1;
                if (var == 2) layers = 1 + std::min(3, (int)(a * 3.99f));
                if (var == 3) layers = 1 + std::min(2, (int)(a * 2.99f));
                for (int k = 0; k < layers; ++k)
                {
                    const double back = st * (1.0 + (double)rng_.below(6));
                    double sp = 1.0;
                    if (var == 1) sp = rng_.chance(a) ? 0.5 : 1.0;
                    const int len = (int)(st * (rng_.chance(0.3f) ? 2.0 : 1.0));
                    Voice v = make(back, len, sp, 0.9f / std::sqrt((float)layers), pan * 0.6f, s.shape);
                    if (var == 0 && rng_.chance(a)) filter(v, rng_.chance(0.5f) ? 1 : 2, 250.0f * std::pow(2.0f, rng_.uni() * 4.5f), 0, 0);
                    if (var == 0 && v.filt) { v.g1 = v.g0; v.k = 1.0f / (0.8f + 3.0f * rng_.uni()); }
                    if (var == 2)
                    {
                        const float lo = 300.0f + 300.0f * rng_.uni(), hi = 3000.0f + 5000.0f * rng_.uni();
                        if (rng_.chance(0.5f)) filter(v, 1, lo, hi, 1.4f); else filter(v, 1, hi, lo, 1.4f);
                    }
                    if (var == 3) { v.crush = 5 + rng_.below(4); v.hold = 1 + rng_.below(4); }
                    start(v);
                }
                if (var == 1 && a > 0.92f && on4 && (q & 15) == 0)                     // the sustainer under it
                {
                    Voice v = make(2.0 * U, (int)(4.0 * U), 0.5, 0.45f, 0.0f, ShArch);
                    filter(v, 1, 1600.0f, 1600.0f, 0.7f);
                    start(v);
                }
                if (var == 3 && a > 0.92f && on4)                                       // crushed sub octave
                {
                    Voice v = make(U, (int)(2.0 * st), 0.5, 0.5f, -pan * 0.5f, s.shape);
                    v.crush = 4;
                    v.hold = 3;
                    start(v);
                }
                break;
            }
            case Glide:
            {
                // grains of half a unit, overlapping by half; their speed follows the glide (glide())
                const double len = clampf((float)(0.5 * U), 0.04f * sr_, 0.6f * sr_);
                const int hops = std::max(1, (int)std::lround(len / (0.25 * U)));
                if (q % std::max(1, hops / 2) != 0) break;
                const int fam = var == 3 ? 2 : 1;
                for (int f = 0; f < fam; ++f)
                {
                    // room for the fastest it will go (2x)
                    Voice v = make(len * 2.0 + 0.01 * sr_, (int)len, 2.0, 0.75f / std::sqrt((float)fam), fam == 2 ? (f ? 0.5f : -0.5f) : pan * 0.3f, ShArch);
                    v.glide = f;
                    start(v);
                }
                break;
            }
            case Tunnel:
                if (on4 && heard() && lastOnsetAge_ > (int)(4.0 * U) && droneQuiet()) capture(wc_ - (int64_t)(0.25f * sr_));
                break;
            case Strum:
            {
                const int per = std::max(1, 4 / (1 + std::min(3, (int)(a * 3.99f))));   // quarters a step
                if (q % per != 0 || nOnsets_ == 0 || chainGain_ < 0.01f) break;
                const int len = (int)std::min(st * 1.6, (double)(0.6f * sr_));
                if (var == 0 || var == 1)
                {
                    const int copies = var == 1 ? 4 : 1;
                    static const float kOff[4] = {0.0f, 0.007f, 0.013f, 0.021f};
                    for (int c = 0; c < copies; ++c)
                    {
                        Voice v = makeAt(onsetAt(0), len, 1.0 + 0.0025 * c * (c & 1 ? 1 : -1), chainGain_ * (var == 1 ? 0.55f : 0.9f), (c - 1.5f) * 0.4f, s.shape);
                        later(v, kOff[c] * sr_);
                    }
                }
                else
                {
                    const int k = chainIdx_ % std::max(1, nOnsets_);
                    Voice v = makeAt(onsetAt(k), len, 1.0, chainGain_ * 0.9f, (k & 1) ? 0.5f : -0.5f, s.shape);
                    start(v);
                    if (var == 3 && (chainIdx_ & 1))
                    {
                        Voice w = makeAt(onsetAt(k), len / 2, 2.0, chainGain_ * 0.6f, -pan, ShArch);
                        later(w, st * 0.25);
                    }
                    ++chainIdx_;
                }
                chainGain_ *= 0.3f + 0.69f * s.repeats;
                break;
            }
            case Blocks:
            {
                if (!on2 || !heard()) break;
                if (!rng_.chance(0.3f + 0.6f * a)) break;
                const double back = st * (1.0 + (double)rng_.below(4));
                if (var == 0)
                {
                    if (rng_.chance(0.35f + 0.5f * a) && nOnsets_ > 1)
                    {
                        // a burst: the recent notes, fast, in a run
                        const int n = 3 + rng_.below(4);
                        for (int k = 0; k < n; ++k)
                        {
                            Voice v = makeAt(onsetAt(k % nOnsets_), (int)(st * 0.25), 1.0, 0.8f, rng_.bi() * 0.7f, ShFade);
                            later(v, st * 0.25 * k);
                        }
                    }
                    else start(make(back, (int)st, 1.0, 0.9f, pan * 0.5f, s.shape));
                }
                else if (var == 1 || var == 3)
                {
                    static const double kSp[6] = {0.5, 0.75, 1.0, 1.5, 2.0, 1.335};
                    const double sp = rng_.chance(0.3f + 0.7f * a) ? kSp[rng_.below(6)] : 1.0;
                    const int pieces = 1 + (rng_.chance(a) ? rng_.below(3) : 0);
                    for (int k = 0; k < pieces; ++k)
                    {
                        Voice v = make(back + st * 0.25 * k, (int)(st / pieces), sp, 0.85f, pan * 0.6f, s.shape);
                        if (var == 3) { v.crush = 4 + rng_.below(4); v.hold = 1 + rng_.below(6); }
                        later(v, st / pieces * k);
                    }
                }
                else
                {
                    Voice v = make(back, (int)(2.0 * st), 1.0, 0.75f, pan * 0.7f, ShArch);
                    const float f = 500.0f * std::pow(2.0f, rng_.uni() * 3.0f);
                    filter(v, 1, f, f * (0.5f + rng_.uni()), 0.9f);
                    start(v);
                }
                break;
            }
            case Interrupt:
            {
                if (!on2 || interruptLeft_ > 0 || !heard()) break;
                if (!rng_.chance(0.05f + 0.6f * s.repeats)) break;
                const int steps = 1 + rng_.below(3);
                interruptLeft_ = (int)(st * steps);
                const int pieces = steps * (1 + (rng_.chance(a) ? 1 : 0));
                const double plen = st * steps / pieces;
                for (int k = 0; k < pieces; ++k)
                {
                    const double back = st * (1.0 + (double)rng_.below(4)) + plen * k;
                    double sp = 1.0;
                    if (var == 1 && rng_.chance(0.4f + 0.6f * a)) { static const double kS[4] = {0.5, 2.0, 1.5, 0.75}; sp = kS[rng_.below(4)]; }
                    if (var == 3) { static const double kS[5] = {0.25, 0.5, 2.0, 4.0, 1.0}; sp = rng_.chance(0.3f + 0.7f * a) ? kS[rng_.below(5)] : 1.0; }
                    Voice v = make(back, (int)(plen + 0.004 * sr_), sp, 0.95f, rng_.bi() * 0.3f * (0.3f + a), ShFlat);
                    if (var == 2) filter(v, 1, 7000.0f, 300.0f + 600.0f * (1.0f - a), 1.2f + 2.0f * a);
                    if (var == 3) { v.crush = 4 + rng_.below(3); v.hold = 1 + rng_.below(8); if (rng_.chance(0.3f * a)) { v.pos += (double)v.len * v.speed; v.dir = -v.dir; } }
                    later(v, plen * k);
                    if (var == 2)                                            // echoes of it
                        for (int e = 1; e <= 2; ++e)
                        {
                            Voice w = v;
                            w.gain *= std::pow(0.5f, (float)e);
                            later(w, plen * k + st * 0.5 * e);
                        }
                }
                break;
            }
            case Arp:
            {
                if (!on2 || nOnsets_ == 0 || chainGain_ < 0.01f) break;
                const int steps = 2 + std::min(6, (int)(a * 6.99f));
                const int have = std::min(nOnsets_, steps);
                const int i = chainIdx_ % steps;
                const int k = (have - 1) - (i % have);                  // oldest to newest: an arpeggio up the notes
                static const double kSp[8] = {1.0, 2.0, 1.5, 1.0, 0.5, 2.0, 1.335, 1.0};
                const double sp = var == 1 ? kSp[i % 8] : 1.0;
                Voice v = makeAt(onsetAt(k), (int)(st * 1.1), sp, chainGain_ * 0.9f, (i & 1) ? 0.45f : -0.45f, s.shape);
                if (var == 2) { const float f = 400.0f * std::pow(2.0f, rng_.uni() * 3.6f); filter(v, rng_.chance(0.5f) ? 1 : 2, f, f, 1.5f + 3.0f * rng_.uni()); }
                if (var == 3) { v.crush = 4 + rng_.below(4); v.hold = 1 + rng_.below(5); }
                start(v);
                ++chainIdx_;
                if (i == steps - 1) chainGain_ *= 0.35f + 0.64f * s.repeats;
                break;
            }
            default: break;
        }
    }

    // a new attack heard
    void onsetEvent()
    {
        chainGain_ = 1.0f;
        if (s_.effect == Strum) chainIdx_ = 0;
        if (s_.effect == Tunnel) capture(onset_[onsetHead_] + (int64_t)(0.05f * sr_));
        if (s_.effect == Tunnel && (s_.variation & 3) == 3) tunnelHit_ = 1.0f;
    }

    // ------------------------------------------------------------------ HAZE
    void haze(const Settings& s)
    {
        const float a = s.activity;
        const int var = s.variation & 3;
        const float dens = (var == 1 ? 14.0f + a * 90.0f : (var == 0 ? 5.0f + a * 18.0f : 8.0f + a * 45.0f));   // grains a second
        hazeClock_ += 1.0;
        if (hazeClock_ < sr_ / dens) return;
        hazeClock_ -= sr_ / dens * (0.6 + 0.8 * rng_.uni());
        float len = (var == 0 ? 0.12f + 0.25f * rng_.uni() : 0.04f + 0.2f * rng_.uni() * (1.1f - 0.6f * a)) * sr_;
        const float spread = (0.05f + a * 1.6f) * sr_;
        double sp = 1.0;
        if (var == 2 && rng_.chance(0.5f)) sp = 2.0;
        if (var == 3 && rng_.chance(0.5f)) sp = 0.5;
        sp *= 1.0 + 0.004 * rng_.bi();
        double back = 0.02 * sr_ + rng_.uni() * spread;
        if (var == 0) back = 0.05 * sr_ + (0.5 + 0.5 * sin01(hazeLfo_)) * (0.25 + 1.2 * a) * sr_ + rng_.uni() * 0.03 * sr_;
        hazeLfo_ += 1.0f / (dens * 6.0f);
        const float overlap = std::fmax(1.0f, dens * len / sr_);
        start(make(back + len * sp, (int)len, sp, 1.25f / std::sqrt(overlap), rng_.bi() * (var == 1 ? 0.95f : 0.7f), s.shape));
    }
    float hazeLfo_ = 0.0f;

    // ------------------------------------------------------------------ GLIDE
    void glide(const Settings& s)
    {
        const float a = s.activity;
        const int var = s.variation & 3;
        const float period = (float)unit_ * std::pow(2.0f, 3.0f - 5.0f * a);     // 8 units .. a quarter of one
        glidePh_ += 1.0f / std::fmax(period, 32.0f);
        if (glidePh_ >= 1.0f) glidePh_ -= 1.0f;
        const float p = glidePh_;
        float g;
        switch (s.shape)
        {
            case ShFlat: g = p < 0.5f ? 0.0f : 1.0f; break;                 // jumps
            case ShSwell: g = p; break;                                      // rises, falls back
            case ShFade: g = 1.0f - p; break;                                // falls, jumps back
            default: g = p < 0.5f ? 2.0f * p : 2.0f - 2.0f * p; break;       // up and down
        }
        static const float kFrom[4] = {0.5f, 2.0f, 1.0f, 0.5f}, kTo[4] = {1.0f, 0.5f, 2.0f, 2.0f};
        const float a0 = kFrom[var], a1 = kTo[var];
        glideSpeed_[0] = a0 * std::pow(a1 / a0, g);
        glideSpeed_[1] = a0 * std::pow(a1 / a0, 1.0f - g);
    }

    // ------------------------------------------------------------------ TUNNEL
    // A drone: a short piece copied at an attack, played in a loop by overlapping grains, dying away (REPEATS).
    float droneLoop() const { return clampf((float)(unit_ * 0.25), 0.03f * sr_, 0.25f * sr_); }
    bool droneQuiet() const { for (const auto& d : drone_) if (d.on && d.gain > 0.05f) return false; return true; }
    void capture(int64_t from)
    {
        Drone& d = drone_[droneNext_];
        droneNext_ = (droneNext_ + 1) % kDrones;
        d.waiting = true;
        d.on = false;
        d.from = from;
        d.len = std::min(droneN_ - 4, (int)clampf(2.2f * droneLoop(), 0.08f * sr_, 0.6f * sr_));
        d.captureAt = from + d.len;
        d.f1 = 300.0f * std::pow(2.0f, rng_.uni() * 3.0f);
        d.f2 = d.f1 * (1.5f + rng_.uni());
        // the voices of the drone it replaces stop with a short fade
        const int idx = (int)(&d - drone_);
        for (auto& v : voice_) if (v.on && v.drone == idx) v.on = false;
    }
    void captureDrones()
    {
        for (auto& d : drone_)
        {
            if (!d.waiting || wc_ < d.captureAt) continue;
            for (int i = 0; i < d.len; ++i)
            {
                const size_t k = (size_t)((d.from + i) & mask_);
                d.l[(size_t)i] = ringL_[k];
                d.r[(size_t)i] = ringR_[k];
            }
            d.waiting = false;
            d.on = true;
            d.gain = 1.0f;
            d.clock = 0.0;
        }
    }
    float tunnelHit_ = 0.0f, tunnelPh_ = 0.0f;
    void tunnelFrame(const Settings& s)
    {
        const float a = s.activity;
        const int var = s.variation & 3;
        tunnelHit_ *= 1.0f - 1.0f / (0.6f * sr_);
        tunnelPh_ += 1.0f / (float)(4.0 * unit_);
        if (tunnelPh_ >= 1.0f) tunnelPh_ -= 1.0f;
        for (int k = 0; k < kDrones; ++k)
        {
            Drone& d = drone_[k];
            if (!d.on) continue;
            d.gain *= droneDecay_;
            if (d.gain < 0.0005f) { d.on = false; continue; }
            // the loop's length: compressed and lengthened (A), by the attacks (D)
            float ls = droneLoop();
            if (var == 0) ls *= 1.0f + 0.75f * a * sin01(tunnelPh_);
            if (var == 3) ls *= 1.0f - 0.8f * a * tunnelHit_;
            ls = clampf(ls, 0.008f * sr_, (float)d.len / (2.05f * (var == 1 ? 0.5f : 1.0f)));
            d.clock += 1.0;
            if (d.clock < ls) continue;
            d.clock = 0.0;
            const double sp = var == 1 ? 0.5 : 1.0;
            const int layers = var == 2 ? 2 : 1;
            for (int j = 0; j < layers; ++j)
            {
                Voice v;
                v.on = true;
                v.src = k;
                v.drone = k;
                v.pos = 0.0 + (s_.reverse ? ls * 2.0 * sp : 0.0);
                v.dir = s_.reverse ? -1 : 1;
                v.speed = sp;
                v.len = (int)(2.0f * ls);
                v.shape = ShArch;
                v.gain = 0.62f;
                v.gl = v.gr = 1.0f;
                if (var == 1)
                {
                    const float f = 180.0f * std::pow(2.0f, a * 5.0f * (0.5f + 0.5f * sin01(tunnelPh_ * 2.0f)));
                    filter(v, 1, f, f, 1.2f);
                }
                if (var == 2)
                {
                    const float f = j ? d.f2 : d.f1;
                    filter(v, 2, f, f, 2.0f + 10.0f * a);
                    v.gain = 0.75f;
                    v.gl = j ? 0.6f : 1.3f;
                    v.gr = j ? 1.3f : 0.6f;
                }
                start(v);
            }
        }
    }

    // ------------------------------------------------------------------ PATTERN and WARP: taps of the ring
    float lastTapL_ = 0.0f, lastTapR_ = 0.0f;
    void taps(const Settings& s, float& outL, float& outR)
    {
        const int var = s.variation & 3;
        const bool warp = s.effect == Warp;
        float l = 0.0f, r = 0.0f;
        for (int k = 0; k < nTaps_; ++k)
        {
            Tap& t = tap_[k];
            float tl, tr;
            const float d = tapD_[k];
            if (s_.reverse)
            {
                // backwards: two heads sweeping back through a window of the tap's length, crossfaded
                t.ph += 1.0f / std::fmax(d, 64.0f);
                if (t.ph >= 1.0f) t.ph -= 1.0f;
                float al, ar, bl, br;
                const float p2 = t.ph + 0.5f >= 1.0f ? t.ph - 0.5f : t.ph + 0.5f;
                tapRead(d + 2.0f * d * t.ph, al, ar);
                tapRead(d + 2.0f * d * p2, bl, br);
                const float wa = std::sin(kPi * t.ph), wb = std::sin(kPi * p2);
                tl = al * wa + bl * wb;
                tr = ar * wa + br * wb;
            }
            else if (warp && (var == 2 || var == 3))
            {
                // pitch shifted taps: two heads gliding through a 60 ms window
                static const float kRatio[kTaps] = {2.0f, 1.4983f, 0.5f, 2.0f, 1.3348f, 0.749f, 2.0f, 0.5f};
                const float ratio = var == 2 ? kRatio[k] : 2.0f;
                const float win = 0.06f * sr_;
                t.ph += (1.0f - ratio) / win;
                t.ph -= std::floor(t.ph);
                const float p2 = t.ph + 0.5f >= 1.0f ? t.ph - 0.5f : t.ph + 0.5f;
                float al, ar, bl, br;
                tapRead(d + t.ph * win, al, ar);
                tapRead(d + p2 * win, bl, br);
                const float wa = std::sin(kPi * t.ph), wb = std::sin(kPi * p2);
                tl = al * wa + bl * wb;
                tr = ar * wa + br * wb;
                if (var == 3)
                {
                    // crossfading with the tap as it is
                    float nl, nr;
                    tapRead(d, nl, nr);
                    t.env += 1.0f / (float)(2.0 * unit_ * (1.0 + 0.3 * k));
                    if (t.env >= 1.0f) t.env -= 1.0f;
                    const float x = 0.5f + 0.5f * sin01(t.env);
                    tl = nl * (1.0f - x) + tl * x;
                    tr = nr * (1.0f - x) + tr * x;
                }
            }
            else tapRead(d, tl, tr);
            if (warp && var == 0)
            {
                // a low-pass that opens with the tap's own level
                const float lev = std::fmax(std::fabs(tl), std::fabs(tr));
                t.env += (lev > t.env ? 0.01f : 0.0004f) * (lev - t.env);
                const float g = svfG(250.0f * std::pow(2.0f, clampf(t.env * 14.0f, 0.0f, 5.5f)), sr_);
                float lp, bp, lp2, bp2;
                t.f.run(tl, g, 0.7f, lp, bp);
                t.g.run(tr, g, 0.7f, lp2, bp2);
                tl = lp;
                tr = lp2;
            }
            else if (warp && var == 1)
            {
                const float g = svfG(350.0f * std::pow(2.0f, 0.55f * (float)k), sr_);
                float lp, bp, lp2, bp2;
                t.f.run(tl, g, 1.0f / 6.0f, lp, bp);
                t.g.run(tr, g, 1.0f / 6.0f, lp2, bp2);
                tl = bp * (1.0f / 6.0f) * 2.0f;       // (the band's peak at unity, a little over)
                tr = bp2 * (1.0f / 6.0f) * 2.0f;
            }
            const float pan = nTaps_ == 1 ? 0.0f : ((k & 1) ? 0.55f : -0.55f);
            l += tl * tapG_[k] * (1.0f - pan);
            r += tr * tapG_[k] * (1.0f + pan);
            if (k == nTaps_ - 1) { lastTapL_ = tl; lastTapR_ = tr; }
        }
        outL += l;
        outR += r;
    }

    // ------------------------------------------------------------------ after the effect
    void post(const Settings& s, float& l, float& r)
    {
        // pitch modulation: a delay swung by a sine (stereo: a quarter turn apart)
        modL_[(size_t)modW_] = l;
        modR_[(size_t)modW_] = r;
        if (s.modDepth > 0.0005f)
        {
            modPh_ += s.modRate / sr_;
            if (modPh_ >= 1.0f) modPh_ -= 1.0f;
            const float base = 0.002f * sr_, depth = s.modDepth * s.modDepth * 0.009f * sr_;
            const float dl = base + depth * (1.0f + sin01(modPh_)), dr = base + depth * (1.0f + sin01(modPh_ + 0.25f));
            auto rd = [&](const std::vector<float>& b, float d) {
                const float p = (float)modW_ - d;
                const float f = std::floor(p);
                const int i = (int)f;
                const float t = p - f;
                const float x0 = b[(size_t)(i & (modLineN_ - 1))], x1 = b[(size_t)((i + 1) & (modLineN_ - 1))];
                return x0 + (x1 - x0) * t;
            };
            const float ml = rd(modL_, dl), mr = rd(modR_, dr);
            const float x = clampf(s.modDepth * 4.0f, 0.0f, 1.0f);           // the dry part goes as the depth comes
            l += (ml - l) * x;
            r += (mr - r) * x;
        }
        modW_ = (modW_ + 1) & (modLineN_ - 1);
        // SPACE: the reverb mixed in (all reverb at the end of the turn)
        if (s.space > 0.0005f)
        {
            float rl, rr;
            rev_.process(0.5f * (l + r), rl, rr);
            const float sp = s.space;
            l = l * std::sqrt(1.0f - sp) + rl * std::sqrt(sp) * 1.4f;
            r = r * std::sqrt(1.0f - sp) + rr * std::sqrt(sp) * 1.4f;
        }
        // FILTER: a resonant low-pass, open at the end of the turn, silent at its start
        if (filtOpen_ < 1.0f)
        {
            float lp, bp, lp2, bp2;
            filtL_.run(l, filtG_, filtK_, lp, bp);
            filtR_.run(r, filtG_, filtK_, lp2, bp2);
            const float x = filtOpen_;
            l = lp + (l - lp) * x;
            r = lp2 + (r - lp2) * x;
        }
        else { filtL_.reset(); filtR_.reset(); }
        l = limit(l * filtKill_ * s.effectGain);
        r = limit(r * filtKill_ * s.effectGain);
    }
    // linear up to 0.8, then a soft knee to 1.25 at most (resonance, repeats and volume all at their ends)
    static float limit(float x)
    {
        const float a = std::fabs(x);
        if (a <= 0.8f) return x;
        const float y = 0.8f + 0.45f * std::tanh((a - 0.8f) / 0.45f);
        return x < 0.0f ? -y : y;
    }

    void holdRead(float& l, float& r)
    {
        // the held stretch in a loop, its ends crossfaded over 20 ms
        const int xf = std::min((int)(0.02f * sr_), holdLen_ / 4);
        float a = holdL_[(size_t)holdPos_], b = holdR_[(size_t)holdPos_];
        if (holdPos_ >= holdLen_ - xf)
        {
            const float t = (float)(holdPos_ - (holdLen_ - xf)) / (float)xf;
            const int j = holdPos_ - (holdLen_ - xf);
            a = a * (1.0f - t) + holdL_[(size_t)j] * t;
            b = b * (1.0f - t) + holdR_[(size_t)j] * t;
        }
        l = a;
        r = b;
        if (++holdPos_ >= holdLen_) holdPos_ = xf;
    }

    void clearEffect()
    {
        std::fill(ringL_.begin(), ringL_.end(), 0.0f);
        std::fill(ringR_.begin(), ringR_.end(), 0.0f);
        for (auto& v : voice_) v.on = false;
        npend_ = 0;
        for (auto& d : drone_) d.on = false;
        fbL_ = fbR_ = 0.0f;
        filtL_.reset();
        filtR_.reset();
        rev_.reset();
        std::fill(modL_.begin(), modL_.end(), 0.0f);
        std::fill(modR_.begin(), modR_.end(), 0.0f);
    }

    // ------------------------------------------------------------------ the looper
    void loopClear()
    {
        if (loopLen_ > 0 || loopRecLen_ > 0)
        {
            const size_t n = (size_t)std::max(loopLen_, loopRecLen_);
            std::fill(baseL_.begin(), baseL_.begin() + n, 0.0f);
            std::fill(baseR_.begin(), baseR_.begin() + n, 0.0f);
            std::fill(dubL_.begin(), dubL_.begin() + n, 0.0f);
            std::fill(dubR_.begin(), dubR_.begin() + n, 0.0f);
        }
        loopLen_ = 0;
        loopRecLen_ = 0;
        loopPos_ = 0.0;
        loopGain_ = 0.0f;
        stopping_ = false;
    }
    void closeLoop(const Settings& s)
    {
        int len = loopRecLen_;
        if (s.quantize && s.beat > 1.0)
        {
            // to the nearest beat (at least one)
            const double beats = std::max(1.0, std::round((double)len / s.beat));
            len = (int)std::min((double)loopMax_, beats * s.beat);
        }
        loopLen_ = std::max(len, 64);
        // the seam: the last 5 ms fade into the first
        const int xf = std::min((int)(0.005f * sr_), loopLen_ / 4);
        for (int i = 0; i < xf; ++i)
        {
            const float t = (float)i / (float)xf;
            const size_t k = (size_t)(loopLen_ - xf + i);
            baseL_[k] *= 1.0f - t;
            baseR_[k] *= 1.0f - t;
        }
        loopPos_ = s.loopReverse ? (double)loopLen_ - 1.0 : 0.0;
    }
    void startPlay(const Settings& s)
    {
        stopping_ = false;
        const bool fadeIn = s.loopShape != 2 && s.fadeTime > 0.01f;
        loopGain_ = fadeIn ? 0.0f : 1.0f;
        fadeStep_ = fadeIn ? 1.0f / (s.fadeTime * sr_) : 0.0f;
    }
    void loopPlay(const Settings& s, float& l, float& r)
    {
        if ((loopState_ != LsPlay && loopState_ != LsDub) || loopLen_ <= 0) return;
        const double p = loopPos_;
        const int i = (int)p;
        const float t = (float)(p - i);
        const int j = (i + 1) % loopLen_;
        const float a = baseL_[(size_t)i] + dubL_[(size_t)i], b = baseL_[(size_t)j] + dubL_[(size_t)j];
        const float c = baseR_[(size_t)i] + dubR_[(size_t)i], d = baseR_[(size_t)j] + dubR_[(size_t)j];
        if (fadeStep_ != 0.0f)
        {
            loopGain_ += fadeStep_;
            if (loopGain_ >= 1.0f) { loopGain_ = 1.0f; fadeStep_ = 0.0f; }
            if (loopGain_ <= 0.0f) { loopGain_ = 0.0f; fadeStep_ = 0.0f; if (stopping_) { stopping_ = false; loopState_ = LsStop; } }
        }
        const float g = loopGain_ * s.loopLevel;
        l = (a + (b - a) * t) * g;
        r = (c + (d - c) * t) * g;
    }
    void loopRecord(const Settings& s, float l, float r)
    {
        if (loopState_ == LsRec)
        {
            if (loopRecLen_ >= loopMax_) { closeLoop(s); loopState_ = s.recDubPlay ? LsDub : LsPlay; startPlay(s); return; }
            baseL_[(size_t)loopRecLen_] = l;
            baseR_[(size_t)loopRecLen_] = r;
            ++loopRecLen_;
            return;
        }
        if (loopState_ != LsPlay && loopState_ != LsDub) return;
        if (loopState_ == LsDub && !stopping_)
        {
            const size_t k = (size_t)(int)loopPos_;
            dubL_[k] += l;
            dubR_[k] += r;
        }
        // on: forward or backwards, at its speed
        const double sp = (double)s.loopSpeed * (s.loopReverse ? -1.0 : 1.0);
        loopPos_ += sp;
        while (loopPos_ >= (double)loopLen_) loopPos_ -= (double)loopLen_;
        while (loopPos_ < 0.0) loopPos_ += (double)loopLen_;
    }
};

}  // namespace terra
