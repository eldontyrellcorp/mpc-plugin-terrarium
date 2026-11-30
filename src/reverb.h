// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Stephane Schmitz
//
// Terrarium's reverb (SPACE) and small DSP helpers, from Rack-95's blocks.h (same author): an 8-line feedback
// delay network with a Householder matrix, damping in each line, two modulated lines, early reflections.
#pragma once

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

namespace rack {
constexpr float kPi = 3.14159265358979f;
constexpr float kTwoPi = 6.28318530717959f;

inline float clampf(float x, float lo, float hi) { return x < lo ? lo : (x > hi ? hi : x); }
inline float wrap01(float p) { return p - std::floor(p); }
// sine of phase in [0,1): parabola with one correction (error < 0.1 %)
inline float sin01(float ph)
{
    float x = 1.0f - 2.0f * wrap01(ph);                 // 1..-1
    float y = 4.0f * x * (1.0f - std::fabs(x));
    return 0.225f * (y * std::fabs(y) - y) + y;
}
inline float tri01(float ph) { const float p = wrap01(ph); return p < 0.5f ? 4.0f * p - 1.0f : 3.0f - 4.0f * p; }
inline float onePoleCoef(float hz, float sr) { return 1.0f - std::exp(-kTwoPi * clampf(hz, 1.0f, 0.45f * sr) / sr); }
inline float softclip(float x) { x = clampf(x, -3.0f, 3.0f); return x * (27.0f + x * x) / (27.0f + 9.0f * x * x); }

// A delay buffer, a power of two long. write() then read(d): d samples ago (fractional: linear interpolation).
class Line
{
public:
    void allocate(int minLen)
    {
        int n = 1;
        while (n < minLen + 4) n <<= 1;
        buf_.assign((size_t)n, 0.0f);
        mask_ = n - 1;
        pos_ = 0;
    }
    void clear() { std::fill(buf_.begin(), buf_.end(), 0.0f); }
    int size() const { return mask_ + 1; }
    void write(float x) { pos_ = (pos_ + 1) & mask_; buf_[(size_t)pos_] = x; }
    float tap(int d) const { return buf_[(size_t)((pos_ - d) & mask_)]; }
    float read(float d) const
    {
        d = clampf(d, 0.0f, (float)(mask_ - 2));
        const int i = (int)d;
        const float f = d - (float)i;
        const float a = buf_[(size_t)((pos_ - i) & mask_)], b = buf_[(size_t)((pos_ - i - 1) & mask_)];
        return a + (b - a) * f;
    }

private:
    std::vector<float> buf_;
    int mask_ = 0, pos_ = 0;
};

struct OnePole
{
    float z = 0.0f;
    float lp(float x, float a) { z += a * (x - z); return z; }
    float hp(float x, float a) { z += a * (x - z); return x - z; }
};

// A Schroeder allpass on its own line.
struct Allpass
{
    Line line;
    int d = 1;
    float process(float x, float g)
    {
        const float v = line.tap(d - 1);
        const float w = x + g * v;
        line.write(w);
        return v - g * w;
    }
};

// ------------------------------------------------------------------------------------------- reverb
// Five types: Concert Hall, Real Room, Ambience, Plate (dense diffusion, no early reflections) and Reverse
// (a rising cloud of taps that stops: the sound swells and cuts). An 8-line feedback delay network with a
// Householder matrix, a low-pass in each line (HF damping), two lines slowly modulated, early reflections
// from the pre-delay line.
class Reverb
{
public:
    enum Type { Hall = 0, Room, Ambience, Plate, Reverse };
    struct Params { int type; float preMs, decayS, size, diffusion, dampHz, loCutHz, hiCutHz; };

    void prepare(float sr)
    {
        sr_ = sr;
        pre_.allocate((int)(sr * 1.8f));                // pre-delay (250 ms) + the reverse cloud (1.5 s)
        for (int i = 0; i < 8; ++i) fdn_[i].allocate((int)(kBase[i] * 1.6f * sr / 44100.0f) + 64);
        for (int i = 0; i < 4; ++i) { inAp_[i].line.allocate((int)(kAp[i] * 1.6f * sr / 44100.0f) + 4); }
        for (int i = 0; i < 2; ++i) { outAp_[i].line.allocate((int)(kOutAp[i] * 1.6f * sr / 44100.0f) + 4); }
        reset();
    }
    void reset()
    {
        pre_.clear();
        for (auto& l : fdn_) l.clear();
        for (auto& a : inAp_) a.line.clear();
        for (auto& a : outAp_) a.line.clear();
        for (auto& f : damp_) f.z = 0.0f;
        lo_.z = hi_.z = 0.0f;
        lfo_ = 0.0f;
    }

    void setup(const Params& p)
    {
        p_ = p;
        // the type's room: line lengths' scale, early reflections, diffusion
        static const float kScale[5] = {1.25f, 0.62f, 0.34f, 0.85f, 0.5f};
        static const float kEr[5] = {0.35f, 0.75f, 0.9f, 0.0f, 0.0f};
        const float scale = kScale[p.type] * (0.55f + 0.9f * clampf(p.size, 0.0f, 1.0f)) * sr_ / 44100.0f;
        erLevel_ = kEr[p.type];
        for (int i = 0; i < 8; ++i)
        {
            len_[i] = clampf(kBase[i] * scale, 16.0f, (float)fdn_[i].size() - 40.0f);
            gain_[i] = std::pow(10.0f, -3.0f * len_[i] / (clampf(p.decayS, 0.1f, 30.0f) * sr_));
        }
        const float apScale = (p.type == Plate ? 1.0f : 0.7f) * sr_ / 44100.0f;
        for (int i = 0; i < 4; ++i) inAp_[i].d = (int)clampf(kAp[i] * apScale, 2.0f, (float)inAp_[i].line.size() - 4);
        for (int i = 0; i < 2; ++i) outAp_[i].d = (int)clampf(kOutAp[i] * apScale, 2.0f, (float)outAp_[i].line.size() - 4);
        apG_ = clampf(p.diffusion, 0.0f, 1.0f) * (p.type == Plate ? 0.78f : 0.7f);
        dampA_ = onePoleCoef(p.dampHz, sr_);
        loA_ = onePoleCoef(p.loCutHz, sr_);
        hiA_ = onePoleCoef(p.hiCutHz, sr_);
        preD_ = clampf(p.preMs, 0.0f, 250.0f) * 0.001f * sr_ + 1.0f;
        lfoInc_ = 0.7f / sr_;
        modDepth_ = (p.type == Plate ? 6.0f : 12.0f) * sr_ / 44100.0f;
        // the reverse cloud: 24 taps from the pre-delay over the length "decay" (0.1..1.5 s), louder and louder
        revLen_ = clampf(p.decayS, 0.1f, 1.5f) * sr_;
        for (int k = 0; k < kRevTaps; ++k)
        {
            const float t = (k + 0.5f) / kRevTaps;
            revD_[k] = preD_ + revLen_ * (1.0f - t) * (0.96f + 0.08f * kJit[k % 8]);
            revG_[k] = (0.15f + 0.85f * t * t) * 0.32f * ((k & 1) ? 1.0f : -1.0f);
        }
    }

    // mono in, stereo wet out
    void process(float in, float& outL, float& outR)
    {
        float x = hi_.lp(in, hiA_);
        x = lo_.hp(x, loA_);
        pre_.write(x);
        if (p_.type == Reverse)
        {
            float l = 0.0f, r = 0.0f;
            for (int k = 0; k < kRevTaps; k += 2) { l += revG_[k] * pre_.read(revD_[k]); r += revG_[k + 1] * pre_.read(revD_[k + 1]); }
            l = inAp_[0].process(l, apG_ * 0.8f);
            r = inAp_[1].process(r, apG_ * 0.8f);
            outL = l;
            outR = r;
            return;
        }
        const float d = pre_.read(preD_);
        // early reflections: eight taps after the pre-delay, panned
        float erL = 0.0f, erR = 0.0f;
        if (erLevel_ > 0.0f)
        {
            const float sc = len_[0] / kBase[0];
            for (int k = 0; k < 8; ++k)
            {
                const float v = pre_.read(preD_ + kErT[k] * sc) * kErG[k];
                if (k & 1) erR += v; else erL += v;
            }
            erL *= erLevel_;
            erR *= erLevel_;
        }
        // input diffusion
        float s = d;
        for (int i = 0; i < 4; ++i) s = inAp_[i].process(s, apG_);
        // the network
        lfo_ += lfoInc_;
        if (lfo_ >= 1.0f) lfo_ -= 1.0f;
        float y[8];
        y[0] = fdn_[0].read(len_[0] + modDepth_ * (1.0f + sin01(lfo_)));
        y[1] = fdn_[1].read(len_[1] + modDepth_ * (1.0f + sin01(lfo_ + 0.33f)));
        for (int i = 2; i < 8; ++i) y[i] = fdn_[i].tap((int)len_[i]);
        float sum = 0.0f;
        for (int i = 0; i < 8; ++i) { y[i] = damp_[i].lp(y[i], dampA_) * gain_[i]; sum += y[i]; }
        sum *= 0.25f;                                        // Householder: y - 2/N sum
        for (int i = 0; i < 8; ++i) fdn_[i].write(y[i] - sum + s * kInG[i]);
        float l = (y[0] - y[2] + y[4] - y[6] + 0.6f * (y[1] + y[5])) * 0.5f;
        float r = (y[1] - y[3] + y[5] - y[7] + 0.6f * (y[2] + y[6])) * 0.5f;
        l = outAp_[0].process(l, 0.5f);
        r = outAp_[1].process(r, 0.5f);
        outL = l + erL;
        outR = r + erR;
    }

private:
    static constexpr float kBase[8] = {1557, 1617, 1491, 1422, 1277, 1356, 1188, 1116};   // Freeverb's combs
    static constexpr float kAp[4] = {142, 107, 379, 277};
    static constexpr float kOutAp[2] = {556, 441};
    static constexpr float kInG[8] = {0.5f, -0.5f, 0.5f, 0.5f, -0.5f, 0.5f, -0.5f, -0.5f};
    static constexpr float kErT[8] = {190, 360, 520, 760, 950, 1190, 1440, 1730};
    static constexpr float kErG[8] = {0.84f, 0.75f, 0.66f, 0.58f, 0.5f, 0.42f, 0.35f, 0.28f};
    static constexpr float kJit[8] = {0.1f, 0.9f, 0.4f, 0.7f, 0.2f, 1.0f, 0.5f, 0.0f};
    static constexpr int kRevTaps = 24;

    Params p_{};
    float sr_ = 44100.0f;
    Line pre_, fdn_[8];
    Allpass inAp_[4], outAp_[2];
    OnePole damp_[8], lo_, hi_;
    float len_[8]{}, gain_[8]{}, apG_ = 0.6f, dampA_ = 1.0f, loA_ = 0.0f, hiA_ = 1.0f, preD_ = 1.0f, erLevel_ = 0.0f;
    float lfo_ = 0.0f, lfoInc_ = 0.0f, modDepth_ = 0.0f, revLen_ = 1.0f;
    float revD_[kRevTaps]{}, revG_[kRevTaps]{};
};

// ------------------------------------------------------------------------------------------- delay
// Mono, stereo, ping-pong and three-tap. Times glide to their new value (no clicks while turning). Feedback

}  // namespace rack
