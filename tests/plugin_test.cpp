// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Stephane Schmitz
//
// Terrarium through the VST2 interface the MPC uses:
//   plugin_test build/native/terrarium.so [--wav-dir DIR]
// every program with a phrase of plucked notes (finite, no clipping, it does something, its loudness, its tail),
// the micro loops' octaves, PATTERN's taps on the tempo, FILTER, BYPASS (with and without trails), HOLD, the
// phrase looper (record, play, overdub, undo, stop, erase, quantize), TAP, the selector, the keys springing back,
// a project's state, 48 kHz, the cost.
#include "mpc_vst2_abi.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <string>
#include <vector>

typedef AEffect* (*Entry)(audioMasterCallback);
static Entry entry;
static int fails = 0;
static double hostRate = 44100;
static std::vector<int> automated;

static VstIntPtr host(AEffect*, VstInt32 op, VstInt32 index, VstIntPtr, void*, float)
{
    static VstTimeInfo ti;
    if (op == audioMasterVersion) return 2400;
    if (op == audioMasterAutomate) automated.push_back(index);
    if (op == audioMasterGetTime)
    {
        std::memset(&ti, 0, sizeof ti);
        ti.sampleRate = hostRate;
        ti.tempo = 120;
        ti.flags = kVstTempoValid;
        return (VstIntPtr)&ti;
    }
    return 0;
}
static void check(bool ok, const std::string& what)
{
    std::printf("%s  %s\n", ok ? "PASS" : "FAIL", what.c_str());
    if (!ok) fails++;
}

struct Plug
{
    AEffect* e = nullptr;
    explicit Plug(double rate = 44100)
    {
        hostRate = rate;
        e = entry(host);
        e->dispatcher(e, effOpen, 0, 0, nullptr, 0);
        e->dispatcher(e, effSetSampleRate, 0, 0, nullptr, (float)rate);
        e->dispatcher(e, effSetBlockSize, 0, 256, nullptr, 0);
        e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0);
    }
    ~Plug()
    {
        e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0);
        e->dispatcher(e, effClose, 0, 0, nullptr, 0);
    }
    void restart() { e->dispatcher(e, effMainsChanged, 0, 0, nullptr, 0); e->dispatcher(e, effMainsChanged, 0, 1, nullptr, 0); }
    std::string name(int i) const { char b[128] = {0}; e->dispatcher(e, effGetParamName, i, 0, b, 0); return b; }
    std::string disp(int i) const { char b[128] = {0}; e->dispatcher(e, effGetParamDisplay, i, 0, b, 0); return b; }
    int find(const char* n) const
    {
        for (int i = 0; i < e->numParams; i++) if (name(i) == n) return i;
        std::printf("FAIL  no parameter %s\n", n);
        fails++;
        return 0;
    }
    float get(int i) const { return e->getParameter(e, i); }
    void set(int i, float v) { e->setParameter(e, i, v); }
    void set(const char* n, float v) { set(find(n), v); }
    // a choice k of its n
    void choose(const char* n, int k, int count) { set(find(n), ((float)k + 0.5f) / (float)count); }
    void press(const char* n) { set(find(n), 1.0f); }
    void program(int i) { e->dispatcher(e, effSetProgram, 0, i, nullptr, 0); }
    std::string programName(int i) const { char b[64] = {0}; e->dispatcher(e, effGetProgramNameIndexed, i, 0, b, 0); return b; }
    // process in place, as the MPC does (stereo, blocks of 256)
    void run(std::vector<float>& l, std::vector<float>& r, double* seconds = nullptr)
    {
        float L[256], R[256];
        float* io[2] = {L, R};
        const auto t0 = std::chrono::steady_clock::now();
        for (size_t pos = 0; pos < l.size(); pos += 256)
        {
            const size_t n = std::min<size_t>(256, l.size() - pos);
            std::memcpy(L, &l[pos], n * 4);
            std::memcpy(R, &r[pos], n * 4);
            e->processReplacing(e, io, io, (VstInt32)n);
            std::memcpy(&l[pos], L, n * 4);
            std::memcpy(&r[pos], R, n * 4);
        }
        if (seconds) *seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    }
    void silence(double s) { std::vector<float> l((size_t)(s * hostRate)), r(l.size()); run(l, r); }
};

static double rms(const std::vector<float>& v, size_t from = 0, size_t to = ~(size_t)0)
{
    double s = 0;
    to = std::min(to, v.size());
    for (size_t i = from; i < to; ++i) s += (double)v[i] * v[i];
    return std::sqrt(s / (double)(to > from ? to - from : 1));
}
static double peak(const std::vector<float>& v, size_t from = 0, size_t to = ~(size_t)0)
{
    double p = 0;
    to = std::min(to, v.size());
    for (size_t i = from; i < to; ++i) p = std::fmax(p, std::fabs(v[i]));
    return p;
}
static bool finite(const std::vector<float>& v) { for (float x : v) if (!std::isfinite(x)) return false; return true; }
static double dB(double x) { return 20 * std::log10(x + 1e-12); }
// the level at frequency f (a single DFT bin over the stretch)
static double level(const std::vector<float>& v, size_t from, size_t to, double f, double sr)
{
    double re = 0, im = 0;
    for (size_t i = from; i < to; ++i)
    {
        const double w = 0.5 - 0.5 * std::cos(2 * M_PI * (double)(i - from) / (double)(to - from));
        re += v[i] * w * std::cos(2 * M_PI * f * (double)i / sr);
        im += v[i] * w * std::sin(2 * M_PI * f * (double)i / sr);
    }
    return std::sqrt(re * re + im * im) / (double)(to - from);
}

// the test music: plucked notes (a bright decaying saw-ish tone), one each half second for `play` seconds, then
// silence until `total`
static void music(std::vector<float>& l, std::vector<float>& r, double sr, double play, double total)
{
    static const int kNotes[12] = {57, 64, 60, 67, 62, 69, 65, 72, 59, 64, 55, 62};
    l.assign((size_t)(total * sr), 0.0f);
    r.assign(l.size(), 0.0f);
    const size_t gap = (size_t)(0.5 * sr);
    for (size_t k = 0; k * gap < (size_t)(play * sr); ++k)
    {
        const double f = 440.0 * std::pow(2.0, (kNotes[k % 12] - 69) / 12.0);
        double ph = 0.0, lp = 0.0;
        for (size_t i = 0; i < (size_t)(0.45 * sr) && k * gap + i < l.size(); ++i)
        {
            ph += f / sr;
            ph -= std::floor(ph);
            const double saw = 2.0 * ph - 1.0;
            lp += 0.25 * (saw - lp);
            const double env = std::exp(-(double)i / (0.12 * sr)) * std::fmin(1.0, (double)i / (0.002 * sr));
            const float x = (float)(0.35 * lp * env);
            l[k * gap + i] += x;
            r[k * gap + i] += x;
        }
    }
}

static void writeWav(const std::string& path, const std::vector<float>& l, const std::vector<float>& r, int sr)
{
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    const uint32_t n = (uint32_t)l.size(), bytes = n * 4;
    auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
    auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
    std::fwrite("RIFF", 1, 4, f); u32(36 + bytes); std::fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32((uint32_t)sr); u32((uint32_t)sr * 4); u16(4); u16(16);
    std::fwrite("data", 1, 4, f); u32(bytes);
    for (size_t i = 0; i < l.size(); ++i)
        for (float x : {l[i], r[i]}) { int16_t s = (int16_t)std::lround(std::fmax(-1.0, std::fmin(1.0, (double)x)) * 32767); std::fwrite(&s, 2, 1, f); }
    std::fclose(f);
}

int main(int argc, char** argv)
{
    if (argc < 2) { std::fprintf(stderr, "plugin_test plugin.so [--wav-dir DIR]\n"); return 2; }
    std::string wavDir;
    for (int a = 2; a + 1 < argc; ++a) if (std::string(argv[a]) == "--wav-dir") wavDir = argv[a + 1];
    void* lib = dlopen(argv[1], RTLD_NOW);
    if (!lib) { std::fprintf(stderr, "%s\n", dlerror()); return 1; }
    entry = (Entry)dlsym(lib, "VSTPluginMain");
    const double sr = 44100;

    // ---------------------------------------------------------------- the interface
    {
        Plug p;
        check(p.e->numParams == 38, "38 parameters (" + std::to_string(p.e->numParams) + ")");
        check(p.e->numPrograms == 44, "44 programs (" + std::to_string(p.e->numPrograms) + ")");
        check(p.programName(0) == "MOSAIC A" && p.programName(43) == "WARP D" && p.programName(17) == "TUNNEL B",
              "programs: MOSAIC A .. WARP D (" + p.programName(0) + ", " + p.programName(17) + ", " + p.programName(43) + ")");
        check((p.e->flags & effFlagsIsSynth) == 0 && p.e->numInputs == 2 && p.e->numOutputs == 2, "a stereo effect");
    }

    // ---------------------------------------------------------------- every program
    std::vector<float> ml, mr;
    music(ml, mr, sr, 6.0, 12.0);
    const double inRms = rms(ml, 0, (size_t)(6 * sr));
    double worst = 0.0, total = 0.0;
    for (int prog = 0; prog < 44; ++prog)
    {
        Plug p;
        p.program(prog);
        const std::string nm = p.programName(prog);
        std::vector<float> l = ml, r = mr;
        double secs = 0;
        p.run(l, r, &secs);
        total += secs;
        worst = std::fmax(worst, secs / 12.0);
        // the effect alone: the output less the dry part (mix)
        const float mix = p.get(p.find("Mix"));
        std::vector<float> wet(l.size());
        for (size_t i = 0; i < l.size(); ++i) wet[i] = l[i] - (1.0f - mix) * ml[i];
        const double out = rms(l, 0, (size_t)(8 * sr)), w = rms(wet, (size_t)(0.5 * sr), (size_t)(8 * sr));
        const double pk = std::fmax(peak(l), peak(r));
        char b[200];
        std::snprintf(b, sizeof b, "%-12s finite, peak %.1f dBFS, level %+.1f dB to the input, effect %+.1f dB, %.1f%% of real time",
                      nm.c_str(), dB(pk), dB(out / inRms), dB(w / inRms), 100.0 * secs / 12.0);
        check(finite(l) && finite(r) && pk < 1.0 && dB(out / inRms) > -9.0 && dB(out / inRms) < 7.0 && dB(w / inRms) > -24.0, b);
        if (!wavDir.empty()) writeWav(wavDir + "/" + std::to_string(prog + 1) + "_" + nm + ".wav", l, r, (int)sr);
        // the tail dies away (40 s more of silence)
        if (prog % 4 == 0)
        {
            p.silence(40.0);
            std::vector<float> tl((size_t)sr), tr(tl.size());
            p.run(tl, tr);
            check(dB(rms(tl)) < -70.0, nm + ": its tail dies away (" + std::to_string((int)dB(rms(tl))) + " dB after 52 s)");
        }
    }
    {
        char b[120];
        std::snprintf(b, sizeof b, "the cost: at most %.1f%% of real time, %.2f%% on average (this computer)", 100.0 * worst, 100.0 * total / (44 * 12.0));
        check(worst < 0.08, b);
    }

    // ---------------------------------------------------------------- the knobs at their ends: nothing runs away
    {
        double most = 0.0;
        std::string where;
        bool ok = true;
        for (int prog = 0; prog < 44; ++prog)
            for (int pass = 0; pass < 2; ++pass)
            {
                Plug p;
                p.program(prog);
                for (const char* n : {"Activity", "Repeats", "Mix", "Space", "Mod Depth", "Resonance", "Effect Volume"}) p.set(n, 1.0f);
                p.set("Filter", pass ? 0.55f : 1.0f);
                p.choose("Time", pass ? 5 : 0, 6);
                p.choose("Fwd/Rev", pass, 2);
                p.choose("Reverb Time", 3, 4);
                std::vector<float> l = ml, r = mr;
                l.resize((size_t)(10 * sr)); r.resize(l.size());
                p.run(l, r);
                const double pk = std::fmax(peak(l), peak(r));
                ok = ok && finite(l) && finite(r);
                if (pk > most) { most = pk; where = p.programName(prog) + (pass ? " (8X, reverse, filter 55%)" : " (1/4)"); }
            }
        char b[200];
        std::snprintf(b, sizeof b, "every knob at its end, every effect: finite, the loudest %.1f dBFS (%s)", dB(most), where.c_str());
        check(ok && most < 4.0, b);
    }

    // ---------------------------------------------------------------- micro loops' octaves
    auto sine = [&](double f, double secs, std::vector<float>& l, std::vector<float>& r) {
        l.assign((size_t)(secs * sr), 0.0f);
        for (size_t i = 0; i < l.size(); ++i) l[i] = (float)(0.3 * std::sin(2 * M_PI * f * (double)i / sr));
        r = l;
    };
    {
        Plug p;
        p.program(2);                                                  // MOSAIC C: everything twice as fast
        p.set("Mix", 1.0f);
        p.set("Repeats", 0.0f);
        p.set("Space", 0.0f);
        p.set("Filter", 1.0f);
        std::vector<float> l, r;
        sine(220.0, 4.0, l, r);
        p.run(l, r);
        const double up = level(l, (size_t)(2 * sr), (size_t)(4 * sr), 440.0, sr), base = level(l, (size_t)(2 * sr), (size_t)(4 * sr), 220.0, sr);
        check(up > 4.0 * base, "MOSAIC C: a 220 Hz tone comes out at 440 Hz (" + std::to_string(dB(up / base)) + " dB over 220)");
        Plug q;
        q.program(1);                                                  // MOSAIC B: an octave down too
        q.set("Mix", 1.0f);
        q.set("Repeats", 0.0f);
        q.set("Space", 0.0f);
        q.set("Filter", 1.0f);
        q.set("Activity", 0.4f);                                       // two layers: normal and half speed
        sine(220.0, 4.0, l, r);
        q.run(l, r);
        // (the loops repeat every quarter second: the octave below is a comb of lines 4 Hz apart around 110 Hz)
        double down = 0;
        for (double f = 100.0; f <= 120.0; f += 1.0) down = std::fmax(down, level(l, (size_t)(2 * sr), (size_t)(4 * sr), f, sr));
        const double at = level(l, (size_t)(2 * sr), (size_t)(4 * sr), 220.0, sr);
        check(down > 0.2 * at && at > 0.0, "MOSAIC B: an octave below as well (" + std::to_string(dB(down / at)) + " dB to 220)");
    }

    // ---------------------------------------------------------------- PATTERN: taps on the tempo
    {
        Plug p;
        p.program(36);                                                 // PATTERN A
        p.set("Mix", 1.0f);
        p.set("Repeats", 0.0f);
        p.set("Space", 0.0f);
        p.set("Filter", 1.0f);
        p.set("Activity", 0.0f);                                       // one tap
        p.set("Mod Depth", 0.0f);
        p.choose("Time", 3, 6);                                        // 2X: an eighth at 120 BPM, 11025 frames
        std::vector<float> l((size_t)sr), r(l.size());
        l[1000] = r[1000] = 1.0f;
        p.run(l, r);
        size_t at = 0;
        for (size_t i = 0; i < l.size(); ++i) if (std::fabs(l[i]) > std::fabs(l[at])) at = i;
        check(at >= 1000 + 11020 && at <= 1000 + 11030, "PATTERN A, one tap at 2X: the echo an eighth later (" + std::to_string((long)at - 1000) + " frames)");
        p.set("Activity", 0.2f);                                       // two taps
        std::vector<float> l2((size_t)(1.5 * sr)), r2(l2.size());
        l2[1000] = r2[1000] = 1.0f;
        p.run(l2, r2);
        check(peak(l2, 1000 + 22050 - 20, 1000 + 22050 + 20) > 0.1, "PATTERN A, two taps: a second echo a quarter later");
    }

    // ---------------------------------------------------------------- FILTER, BYPASS
    {
        Plug p;
        p.program(12);                                                 // HAZE A
        p.set("Mix", 1.0f);
        p.set("Filter", 0.0f);
        std::vector<float> l = ml, r = mr;
        p.run(l, r);
        check(dB(rms(l, (size_t)sr, (size_t)(6 * sr))) < -80.0, "FILTER fully down: no effect (mix 100%)");
        Plug q;
        q.program(12);
        q.press("Bypass");
        l = ml; r = mr;
        q.run(l, r);
        double diff = 0;
        for (size_t i = (size_t)(0.2 * sr); i < l.size(); ++i) diff = std::fmax(diff, std::fabs(l[i] - ml[i]));
        check(diff < 1e-6, "BYPASS: the input as it is");
        // trails: the effect goes on after the bypass
        Plug t;
        t.program(16);                                                 // TUNNEL A
        t.choose("Bypass Style", 1, 2);
        l = ml; r = mr;
        l.resize((size_t)(4 * sr)); r.resize(l.size());
        t.run(l, r);
        t.press("Bypass");
        std::vector<float> sl((size_t)(2 * sr)), srr(sl.size());
        t.run(sl, srr);
        check(dB(rms(sl, (size_t)(0.2 * sr))) > -50.0, "BYPASS with TRAILS: the drone goes on (" + std::to_string((int)dB(rms(sl, (size_t)(0.2 * sr)))) + " dB)");
        Plug u;
        u.program(16);
        l = ml; r = mr;
        l.resize((size_t)(4 * sr)); r.resize(l.size());
        u.run(l, r);
        u.press("Bypass");
        std::fill(sl.begin(), sl.end(), 0.0f);
        std::fill(srr.begin(), srr.end(), 0.0f);
        u.run(sl, srr);
        check(dB(rms(sl, (size_t)(0.2 * sr))) < -90.0, "BYPASS without trails: silence after the input stops");
    }

    // ---------------------------------------------------------------- HOLD
    {
        Plug p;
        p.program(0);
        p.set("Mix", 1.0f);
        std::vector<float> l = ml, r = mr;
        l.resize((size_t)(3 * sr)); r.resize(l.size());
        p.run(l, r);
        p.press("Hold/Stop");                                          // the right footswitch, the looper off: HOLD
        std::vector<float> sl((size_t)(6 * sr)), srr(sl.size());
        p.run(sl, srr);
        check(p.disp(p.find("Hold")) == "On" && p.get(p.find("Hold/Stop")) < 0.5f, "the right footswitch turns HOLD on and springs back");
        check(dB(rms(sl, (size_t)(4 * sr))) > -40.0, "HOLD: the held stretch goes on after the input stops (" + std::to_string((int)dB(rms(sl, (size_t)(4 * sr)))) + " dB)");
        p.press("Hold/Stop");
        p.run(sl, srr);
        std::fill(sl.begin(), sl.end(), 0.0f);
        std::fill(srr.begin(), srr.end(), 0.0f);
        p.run(sl, srr);
        check(p.disp(p.find("Hold")) == "Off", "the right footswitch again: HOLD off");
    }

    // ---------------------------------------------------------------- the phrase looper
    {
        Plug p;
        p.program(0);
        p.set("Mix", 0.0f);                                            // the dry signal only: the loop is clear
        p.press("Looper");
        auto noiseBurst = [&](double secs) {
            std::vector<float> l((size_t)(secs * sr)), r(l.size());
            uint32_t s = 1;
            for (size_t i = 0; i < l.size(); ++i) { s = s * 1664525u + 1013904223u; l[i] = r[i] = ((float)(s >> 9) / 4194304.0f - 1.0f) * 0.3f; }
            return std::make_pair(l, r);
        };
        p.press("Tap/Rec");                                            // record
        auto nb = noiseBurst(1.0);
        p.run(nb.first, nb.second);
        check(p.disp(p.find("Loop State")) == "Recording", "the left footswitch with the looper on: recording");
        p.press("Tap/Rec");                                            // play
        std::vector<float> l((size_t)(2.5 * sr)), r(l.size());
        p.run(l, r);
        check(p.disp(p.find("Loop State")) == "Playing", "again: playing");
        // the loop is 1 s long: the output repeats each second
        double err = 0, lev = 0;
        for (size_t i = (size_t)(0.2 * sr); i < (size_t)(1.2 * sr); ++i) { err += std::fabs(l[i] - l[i + (size_t)sr]); lev += std::fabs(l[i]); }
        check(lev > 100 && err / lev < 0.01, "the loop plays again and again, 1 s long");
        check(dB(rms(l) / 0.3 * std::sqrt(3.0)) > -3.0, "at LOOP LEVEL 80%");
        p.press("Tap/Rec");                                            // overdub
        nb = noiseBurst(1.0);
        p.run(nb.first, nb.second);
        check(p.disp(p.find("Loop State")) == "Overdub", "again: overdub");
        p.press("Tap/Rec");
        std::vector<float> a((size_t)sr), b(a.size());
        auto quiet = [&]() { std::fill(a.begin(), a.end(), 0.0f); std::fill(b.begin(), b.end(), 0.0f); p.run(a, b); };
        quiet();
        const double dubbed = rms(a);
        p.press("Undo");
        quiet();
        const double undone = rms(a);
        check(dubbed > undone * 1.2, "UNDO takes the overdub away (" + std::to_string(dB(dubbed / undone)) + " dB)");
        p.press("Hold/Stop");                                          // stop
        quiet();
        quiet();
        check(p.disp(p.find("Loop State")) == "Stopped" && dB(rms(a)) < -100, "the right footswitch with the looper on: stopped, silent");
        p.press("Tap/Rec");
        quiet();
        check(p.disp(p.find("Loop State")) == "Playing" && dB(rms(a)) > -30, "the left one again: it plays from the start");
        p.press("Erase");
        quiet();
        quiet();
        check(p.disp(p.find("Loop State")) == "Empty" && dB(rms(a)) < -100, "ERASE: empty, silent");
        // quantize: 1.1 s at 120 BPM rounds to 1.0 s (two beats)
        p.press("Quantize");
        p.press("Rec/Play/Dub");
        nb = noiseBurst(1.1);
        p.run(nb.first, nb.second);
        p.press("Rec/Play/Dub");
        std::vector<float> q((size_t)(2.5 * sr)), q2(q.size());
        p.run(q, q2);
        err = 0; lev = 0;
        for (size_t i = (size_t)(0.2 * sr); i < (size_t)(1.2 * sr); ++i) { err += std::fabs(q[i] - q[i + (size_t)sr]); lev += std::fabs(q[i]); }
        check(lev > 100 && err / lev < 0.01, "QUANTIZE: 1.1 s becomes two beats (1 s at 120 BPM)");
        check(p.get(p.find("Tap/Rec")) < 0.5f && p.get(p.find("Rec/Play/Dub")) < 0.5f && p.get(p.find("Undo")) < 0.5f, "the keys spring back");
    }

    // ---------------------------------------------------------------- TAP, the selector, the host
    {
        Plug p;
        automated.clear();
        std::vector<float> l((size_t)(0.5 * sr)), r(l.size());
        p.press("Tap/Rec");
        p.run(l, r);
        p.press("Tap/Rec");
        p.run(l, r);
        p.press("Tap/Rec");
        std::vector<float> s1(256), s2(256);
        p.run(s1, s2);
        const std::string t = p.disp(p.find("Time"));
        check(p.disp(p.find("Time Mode")) == "Tempo" && (t == "120 BPM" || t == "119 BPM" || t == "121 BPM"), "TAP every half second: TEMPO mode at 120 BPM (" + t + ")");
        p.choose("Selector", 21, 44);                                 // STRUM B
        p.run(s1, s2);
        check(p.disp(p.find("Effect")) == "Strum" && p.disp(p.find("Variation")) == "B", "the selector: STRUM B sets the effect and its variation");
        p.choose("Effect", 9, 11);                                    // PATTERN
        p.run(s1, s2);
        check(p.disp(p.find("Selector")) == "PATTERN B", "the effect: the selector follows (" + p.disp(p.find("Selector")) + ")");
        bool told = false;
        for (int i : automated) told |= i == p.find("Selector");
        check(told, "the host is told of the selector");
        p.choose("Time Mode", 0, 2);
        p.choose("Time", 5, 6);
        check(p.disp(p.find("Time")) == "8X", "TIME in SUBDIV mode: 8X");
        p.choose("Loop Speed", 0, 5);
        check(p.disp(p.find("Loop Speed")) == "1/4X", "LOOP SPEED: 1/4X");
    }

    // ---------------------------------------------------------------- the state, a program's echo
    {
        Plug p;
        p.program(30);
        p.set("Activity", 0.77f);
        p.choose("Shape", 1, 4);
        void* chunk = nullptr;
        const VstIntPtr n = p.e->dispatcher(p.e, effGetChunk, 0, 0, &chunk, 0);
        std::vector<char> saved((const char*)chunk, (const char*)chunk + n);
        Plug q;
        q.e->dispatcher(q.e, effSetChunk, 0, (VstIntPtr)saved.size(), saved.data(), 0);
        q.program(30);                                                // the host's echo of the project's program
        check(std::fabs(q.get(q.find("Activity")) - 0.77f) < 1e-4 && q.disp(q.find("Shape")) == "Swell" &&
              q.disp(q.find("Selector")) == "INTERRUPT C", "a project's state comes back, the program's echo changes nothing");
    }

    // ---------------------------------------------------------------- 48 kHz
    {
        Plug p(48000);
        p.program(41);
        std::vector<float> l, r;
        music(l, r, 48000, 4.0, 6.0);
        p.run(l, r);
        check(finite(l) && peak(l) < 1.0 && rms(l) > 0.01, "48 kHz: WARP B plays");
    }

    std::printf(fails ? "%d FAILED\n" : "ALL PASSED (0 failures)\n", fails);
    return fails ? 1 : 0;
}
