// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Stephane Schmitz
//
// Terrarium - a granular micro-loop effect pedal for the MPC (an insert effect).
//
// Eleven effects in four families, four variations each (engine.h):
//   MICRO LOOP  Mosaic, Seq, Glide        GRANULES    Haze, Tunnel, Strum
//   GLITCH      Blocks, Interrupt, Arp    MULTIDELAY  Pattern, Warp
// ACTIVITY and REPEATS are each effect's two macros (more or less of what it does; how long it goes on). SHAPE is
// the grains' envelope, TIME the tempo's unit (a subdivision of the MPC's tempo, or a tempo of its own), FILTER a
// resonant low-pass at the end, MIX the dry and the effect, SPACE the reverb. With SHIFT (the second page): pitch
// modulation's rate and depth, the filter's resonance, the effect's volume, the reverb's time (four reverbs), the
// looper's fade time and speed. HOLD freezes what was just heard into the effect; the phrase looper records up to
// 60 s, with overdubs and undo.
//
// The pedal's three footswitches are keys of the panel: TAP (tap tempo) or, with the looper on, REC/PLAY/DUB;
// BYPASS; HOLD or, with the looper on, STOP. A key's parameter springs back after it acted.
//
// The MPC delivers knob and touch changes on the audio thread; what the plugin changes in answer is told to the
// host from process(). Never a display update (see Rack-95).

#include "mpc_plugin.h"

#include "engine.h"
#include "trace.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace terra;

// ------------------------------------------------------------------------------------- parameters
// The order is permanent (projects keep parameter numbers): new parameters go at the end.
enum P
{
    kActivity = 0, kShape, kFilter, kMix, kTime, kRepeats, kSpace, kLoopLevel,
    kModFreq, kModDepth, kResonance, kEffectVolume, kReverbTime, kFadeTime, kLoopSpeed,
    kTimeMode, kEffect, kVariation, kReverse, kHold, kBypass,
    kLooper, kLoopReverse, kPreFx, kLooperOnly, kBurst, kQuantize,
    kLeftSwitch, kRightSwitch, kLoopRec, kLoopStop, kLoopUndo, kLoopErase,
    kSelector, kBypassStyle, kLoopShape, kLoopOrder, kLoopStateView,
    kNumParams
};

const char* const kEffectNames[kEffects] = {"Mosaic", "Seq", "Glide", "Haze", "Tunnel", "Strum", "Blocks", "Interrupt", "Arp", "Pattern", "Warp"};
const char* const kSubdivNames[6] = {"1/4", "1/2", "TAP", "2X", "4X", "8X"};
const float kSubdivMult[6] = {0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f};
const char* const kLoopSpeedNames[5] = {"1/4X", "1/2X", "1X", "2X", "4X"};
const float kLoopSpeedSteps[5] = {0.25f, 0.5f, 1.0f, 2.0f, 4.0f};

inline float tempoOf(float time) { return 40.0f * std::pow(6.0f, time); }                 // TEMPO mode: 40..240 BPM
inline float timeOfTempo(float bpm) { return std::log(bpm / 40.0f) / std::log(6.0f); }
inline int zone(float v, int n) { return mpc::clamp((int)(v * (float)n), 0, n - 1); }

// ------------------------------------------------------------------------------------- factory programs
// One per effect and variation, in the selector's order: what the knobs are set to (plain values).
struct ProgramDef
{
    int effect, variation;
    float activity, repeats;
    int shape;
    float filter, mix;
    int subdiv;
    float space;
    int reverb;
    float modDepth, modFreq, resonance;
};
const ProgramDef kPrograms[] = {
    {Mosaic, 0, 55, 40, ShFlat, 85, 50, 2, 30, 2, 0, 0.5f, 0},
    {Mosaic, 1, 50, 45, ShFlat, 75, 50, 2, 35, 1, 0, 0.5f, 0},
    {Mosaic, 2, 40, 30, ShSwell, 90, 45, 3, 30, 0, 0, 0.5f, 0},
    {Mosaic, 3, 75, 50, ShArch, 80, 55, 2, 45, 3, 15, 0.3f, 0},
    {Seq, 0, 60, 25, ShFade, 90, 55, 3, 20, 0, 0, 0.5f, 10},
    {Seq, 1, 60, 30, ShFlat, 85, 55, 3, 25, 1, 0, 0.5f, 0},
    {Seq, 2, 70, 35, ShArch, 95, 60, 3, 35, 2, 0, 0.5f, 15},
    {Seq, 3, 65, 30, ShFade, 90, 55, 3, 20, 0, 0, 0.5f, 0},
    {Glide, 0, 40, 40, ShArch, 85, 50, 2, 40, 2, 0, 0.5f, 0},
    {Glide, 1, 50, 35, ShSwell, 85, 50, 2, 40, 2, 0, 0.5f, 0},
    {Glide, 2, 35, 40, ShArch, 80, 50, 2, 45, 3, 0, 0.5f, 0},
    {Glide, 3, 30, 50, ShArch, 80, 55, 2, 50, 3, 10, 0.4f, 0},
    {Haze, 0, 50, 45, ShArch, 80, 60, 2, 50, 3, 15, 0.2f, 0},
    {Haze, 1, 70, 50, ShArch, 75, 60, 2, 55, 3, 0, 0.5f, 0},
    {Haze, 2, 55, 45, ShArch, 85, 55, 2, 50, 2, 0, 0.5f, 0},
    {Haze, 3, 55, 50, ShArch, 70, 60, 2, 55, 3, 0, 0.5f, 0},
    {Tunnel, 0, 50, 60, ShArch, 80, 60, 2, 45, 3, 0, 0.5f, 0},
    {Tunnel, 1, 60, 65, ShArch, 85, 60, 2, 45, 2, 0, 0.5f, 0},
    {Tunnel, 2, 55, 60, ShArch, 90, 60, 2, 50, 3, 0, 0.5f, 0},
    {Tunnel, 3, 60, 55, ShArch, 85, 60, 2, 40, 1, 0, 0.5f, 0},
    {Strum, 0, 40, 55, ShFade, 85, 50, 3, 30, 1, 0, 0.5f, 0},
    {Strum, 1, 45, 60, ShFade, 85, 50, 3, 35, 2, 0, 0.5f, 0},
    {Strum, 2, 55, 60, ShFade, 90, 55, 3, 35, 2, 0, 0.5f, 0},
    {Strum, 3, 60, 55, ShFade, 90, 55, 3, 30, 2, 0, 0.5f, 0},
    {Blocks, 0, 55, 25, ShFlat, 95, 55, 3, 15, 0, 0, 0.5f, 0},
    {Blocks, 1, 60, 25, ShFlat, 90, 55, 3, 15, 0, 0, 0.5f, 0},
    {Blocks, 2, 50, 30, ShArch, 75, 55, 3, 30, 1, 0, 0.5f, 0},
    {Blocks, 3, 65, 25, ShFlat, 85, 55, 3, 15, 0, 0, 0.5f, 0},
    {Interrupt, 0, 50, 40, ShFlat, 100, 70, 3, 10, 0, 0, 0.5f, 0},
    {Interrupt, 1, 60, 40, ShFlat, 100, 70, 3, 10, 0, 0, 0.5f, 0},
    {Interrupt, 2, 55, 40, ShFlat, 95, 70, 3, 20, 1, 0, 0.5f, 0},
    {Interrupt, 3, 65, 45, ShFlat, 100, 70, 3, 10, 0, 0, 0.5f, 0},
    {Arp, 0, 50, 55, ShFade, 90, 55, 3, 25, 1, 0, 0.5f, 0},
    {Arp, 1, 55, 55, ShFade, 90, 55, 3, 30, 1, 0, 0.5f, 0},
    {Arp, 2, 55, 60, ShArch, 90, 55, 3, 30, 2, 0, 0.5f, 0},
    {Arp, 3, 60, 55, ShFade, 85, 55, 3, 25, 0, 0, 0.5f, 0},
    {Pattern, 0, 30, 40, ShArch, 85, 40, 3, 20, 1, 0, 0.5f, 0},
    {Pattern, 1, 45, 40, ShArch, 85, 40, 3, 20, 1, 0, 0.5f, 0},
    {Pattern, 2, 55, 35, ShArch, 85, 40, 3, 25, 1, 0, 0.5f, 0},
    {Pattern, 3, 60, 35, ShArch, 85, 40, 3, 25, 2, 0, 0.5f, 0},
    {Warp, 0, 40, 45, ShArch, 90, 45, 3, 30, 2, 0, 0.5f, 0},
    {Warp, 1, 45, 40, ShArch, 90, 45, 3, 35, 2, 0, 0.5f, 0},
    {Warp, 2, 40, 40, ShArch, 85, 45, 3, 40, 3, 0, 0.5f, 0},
    {Warp, 3, 40, 45, ShArch, 85, 45, 2, 45, 3, 0, 0.5f, 0},
};
constexpr int kNumPrograms = (int)(sizeof(kPrograms) / sizeof(kPrograms[0]));
static_assert(kNumPrograms == kEffects * 4, "one program per effect and variation");

std::string upper(std::string s) { for (char& c : s) c = (char)std::toupper((unsigned char)c); return s; }
std::string selectorName(int i) { return upper(kEffectNames[i / 4]) + " " + (char)('A' + i % 4); }

// ------------------------------------------------------------------------------------- the plugin
class Terrarium : public mpc::Plugin
{
public:
    Terrarium() : mpc::Plugin(makeInfo())
    {
        std::vector<std::string> effects, selector;
        for (const char* n : kEffectNames) effects.push_back(n);
        for (int i = 0; i < kNumPrograms; ++i) selector.push_back(selectorName(i));

        auto add = [this](mpc::Param p, int expect) {
            units_[(size_t)expect] = p.unit;
            p.unit.clear();
            const int i = addParam(p);
            if (i != expect) std::fprintf(stderr, "Terrarium: parameter %s at %d, not %d\n", p.id.c_str(), i, expect);
        };
        auto plugOnly = [](mpc::Param p) { p.automatable = false; return p; };

        add(mpc::floatParam("activity", "Activity", 0.0f, 100.0f, 50.0f, "%", 0), kActivity);
        add(mpc::choiceParam("shape", "Shape", {"Flat", "Swell", "Arch", "Fade"}, ShArch), kShape);
        add(mpc::floatParam("filter", "Filter", 0.0f, 100.0f, 100.0f, "%", 0), kFilter);
        add(mpc::floatParam("mix", "Mix", 0.0f, 100.0f, 50.0f, "%", 0), kMix);
        add(mpc::floatParam("time", "Time", 0.0f, 1.0f, 2.5f / 6.0f, "", 3), kTime);
        add(mpc::floatParam("repeats", "Repeats", 0.0f, 100.0f, 30.0f, "%", 0), kRepeats);
        add(mpc::floatParam("space", "Space", 0.0f, 100.0f, 20.0f, "%", 0), kSpace);
        add(mpc::floatParam("loop_level", "Loop Level", 0.0f, 100.0f, 80.0f, "%", 0), kLoopLevel);
        add(mpc::logParam("mod_freq", "Mod Freq", 0.05f, 10.0f, 0.5f, "Hz", 2), kModFreq);
        add(mpc::floatParam("mod_depth", "Mod Depth", 0.0f, 100.0f, 0.0f, "%", 0), kModDepth);
        add(mpc::floatParam("resonance", "Resonance", 0.0f, 100.0f, 0.0f, "%", 0), kResonance);
        add(mpc::floatParam("effect_volume", "Effect Volume", -24.0f, 6.0f, 0.0f, "dB", 1), kEffectVolume);
        add(mpc::choiceParam("reverb_time", "Reverb Time", {"A Bright Room", "B Dark Medium", "C Large Hall", "D Ambient"}, 0), kReverbTime);
        add(mpc::floatParam("fade_time", "Fade Time", 0.0f, 10.0f, 0.0f, "s", 1), kFadeTime);
        add(mpc::floatParam("loop_speed", "Loop Speed", 0.0f, 1.0f, 0.5f, "", 3), kLoopSpeed);
        add(mpc::choiceParam("time_mode", "Time Mode", {"Subdiv", "Tempo"}, 0), kTimeMode);
        add(mpc::choiceParam("effect", "Effect", effects, Mosaic), kEffect);
        add(mpc::choiceParam("variation", "Variation", {"A", "B", "C", "D"}, 0), kVariation);
        add(mpc::choiceParam("reverse", "Fwd/Rev", {"Fwd", "Rev"}, 0), kReverse);
        add(mpc::boolParam("hold", "Hold", false), kHold);
        add(mpc::boolParam("bypass", "Bypass", false), kBypass);
        add(mpc::boolParam("looper", "Looper", false), kLooper);
        add(mpc::choiceParam("loop_reverse", "Loop Reverse", {"Fwd", "Rev"}, 0), kLoopReverse);
        add(mpc::boolParam("pre_fx", "Pre-FX", false), kPreFx);
        add(mpc::boolParam("looper_only", "Looper Only", false), kLooperOnly);
        add(mpc::boolParam("burst", "Burst", false), kBurst);
        add(mpc::boolParam("quantize", "Quantize", false), kQuantize);
        // the keys: they act, then spring back
        add(plugOnly(mpc::boolParam("left_switch", "Tap/Rec", false)), kLeftSwitch);
        add(plugOnly(mpc::boolParam("right_switch", "Hold/Stop", false)), kRightSwitch);
        add(plugOnly(mpc::boolParam("loop_rec", "Rec/Play/Dub", false)), kLoopRec);
        add(plugOnly(mpc::boolParam("loop_stop", "Stop", false)), kLoopStop);
        add(plugOnly(mpc::boolParam("loop_undo", "Undo", false)), kLoopUndo);
        add(plugOnly(mpc::boolParam("loop_erase", "Erase", false)), kLoopErase);
        // the preset selector: an effect and its variation in one turn
        add(plugOnly(mpc::choiceParam("selector", "Selector", selector, 0)), kSelector);
        add(mpc::choiceParam("bypass_style", "Bypass Style", {"No Trails", "Trails"}, 0), kBypassStyle);
        add(mpc::choiceParam("loop_shape", "Loop Shape", {"Fade In/Out", "Fade In", "Fade Out"}, 0), kLoopShape);
        add(mpc::choiceParam("loop_order", "Loop Order", {"Rec>Play>Dub", "Rec>Dub>Play"}, 0), kLoopOrder);
        add(plugOnly(mpc::choiceParam("loop_state", "Loop State", {"Empty", "Recording", "Playing", "Overdub", "Stopped"}, 0)), kLoopStateView);

        for (int i = 0; i < kNumParams; ++i) defaults_[(size_t)i] = param(i).def;
        for (int p = 0; p < kNumPrograms; ++p) addProgram(selectorName(p).c_str(), {});
        applyProgram(0, false);
        built_ = true;
        trace_.start([this](int i) { return i >= 0 && i < numParams() ? param(i).name : std::string(); });
    }
    ~Terrarium() override { trace_.stop(); }

    void prepare(double sampleRate, int) override
    {
        sr_ = (float)sampleRate;
        engine_.prepare(sr_);
    }
    void reset() override { engine_.reset(); }

    void process(mpc::ProcessContext& ctx) override
    {
        inAudio_ = true;
        tellHost();
        const int n = ctx.numFrames;
        if (ctx.numOutputs < 1 || ctx.outputs[0] == nullptr) { inAudio_ = false; return; }
        hostBpm_ = ctx.transport.tempoValid && ctx.transport.bpm > 1.0 ? ctx.transport.bpm : 120.0;
        Settings s = settings();
        keys(s);
        s = settings();                                   // (a key may have changed TIME or HOLD)
        engine_.setHold(getBool(kHold), s);
        float* outL = ctx.outputs[0];
        float* outR = ctx.numOutputs > 1 ? ctx.outputs[1] : nullptr;
        const float* inL = (ctx.inputs != nullptr && ctx.numInputs > 0) ? ctx.inputs[0] : nullptr;
        const float* inR = (ctx.inputs != nullptr && ctx.numInputs > 1) ? ctx.inputs[1] : inL;
        engine_.render(s, inL, inR, outL, outR, n);
        frames_ += n;
        // the looper's state, for the lights
        const int ls = engine_.loopState();
        if (ls != getInt(kLoopStateView))
        {
            mirroring_.fetch_add(1, std::memory_order_relaxed);
            mirror(kLoopStateView, (float)ls / (float)(kLoopStates - 1), true);
            mirroring_.fetch_sub(1, std::memory_order_relaxed);
        }
        tellHost();
        inAudio_ = false;
    }

    bool formatValue(int index, float plain, std::string& out) override
    {
        char b[32];
        if (index == kTime)
        {
            if (getInt(kTimeMode) == 1) std::snprintf(b, sizeof b, "%.0f BPM", tempoOf(plain));
            else std::snprintf(b, sizeof b, "%s", kSubdivNames[zone(plain, 6)]);
            out = b;
            return true;
        }
        if (index == kLoopSpeed)
        {
            if (getInt(kTimeMode) == 1) std::snprintf(b, sizeof b, "%.2fX", loopSpeedOf(plain, 1));
            else std::snprintf(b, sizeof b, "%s", kLoopSpeedNames[zone(plain, 5)]);
            out = b;
            return true;
        }
        const mpc::Param& p = param(index);
        const std::string& u = units_[(size_t)index];
        if (u.empty() || p.kind == mpc::Param::Kind::Choice || p.kind == mpc::Param::Kind::Bool) return false;
        if (u == "%") { out = p.display(plain) + "%"; return true; }
        if (u == "dB" && plain > 0.0f) { out = "+" + p.display(plain) + " dB"; return true; }
        out = p.display(plain) + " " + u;
        return true;
    }

    // What the host changes, the plugin answers: a choice to its part of the knob's turn; the selector and the
    // effect and variation follow each other; a key acts (in process()) and springs back.
    void parameterChanged(int index, float /*plain*/) override
    {
        if (!built_ || index < 0 || index >= kNumParams || index == kLoopStateView) return;
        const bool own = mirroring_.load(std::memory_order_relaxed) > 0;
        trace_.add(own ? mttrace::OwnSet : mttrace::HostSet, index, getNormalised(index), inAudio_);
        if (own) return;
        mirroring_.fetch_add(1, std::memory_order_relaxed);
        const int steps = stepsOf(index);
        int k = -1;
        if (steps >= 2)
        {
            k = zone(getNormalised(index), steps);
            mirror(index, (float)k / (float)(steps - 1), false);
        }
        if (isKey(index))
        {
            if (k == 1) { keys_.fetch_or(1u << (index - kLeftSwitch), std::memory_order_relaxed); mirror(index, 0.0f, true); }
        }
        else if (index == kSelector)
        {
            mirror(kEffect, (float)(k / 4) / (float)(kEffects - 1), true);
            mirror(kVariation, (float)(k % 4) / 3.0f, true);
        }
        else if (index == kEffect || index == kVariation) followSelector(true);
        else if (index == kLooper && k == 1 && getBool(kHold)) mirror(kHold, 0.0f, true);   // the looper takes the hold away
        else if (index == kTimeMode) { notifyLater(kTime); notifyLater(kLoopSpeed); }    // (their texts change)
        mirroring_.fetch_sub(1, std::memory_order_relaxed);
    }

    // ------------------------------------------------------------------ used by the dispatcher below
    void selectProgram(int i)
    {
        if (i < 0 || i >= kNumPrograms) return;
        const bool skip = skipSameProgram_ && i == program_;          // the host's echo of a project's program
        skipSameProgram_ = false;
        if (skip) return;
        mirroring_.fetch_add(1, std::memory_order_relaxed);
        applyProgram(i, true);
        mirroring_.fetch_sub(1, std::memory_order_relaxed);
        trace_.add(mttrace::Program, -1, (float)i, inAudio_);
    }
    int programIndex() const { return program_; }
    std::string programNameOf(int i) const { return i >= 0 && i < kNumPrograms ? selectorName(i) : std::string(); }
    void beginLoad() { mirroring_.fetch_add(1, std::memory_order_relaxed); }
    void endLoad()
    {
        // the keys up, the selector where the effect is, the looper's state as it is
        for (int i = kLeftSwitch; i <= kLoopErase; ++i) mirror(i, 0.0f, false);
        mirror(kLoopStateView, (float)engine_.loopState() / (float)(kLoopStates - 1), false);
        followSelector(false);
        program_ = mpc::clamp(getInt(kEffect) * 4 + getInt(kVariation), 0, kNumPrograms - 1);
        mirroring_.fetch_sub(1, std::memory_order_relaxed);
        skipSameProgram_ = true;
    }

private:
    static mpc::PluginInfo makeInfo()
    {
        mpc::PluginInfo info;
        info.name = "Terrarium";
        info.vendor = "Stephane Schmitz";                  // = plugin.json "manufacturer"
        info.uniqueId = MPC_FOURCC('S', 'k', 'T', 'M');    // = plugin.json "uid"
        info.version = 1000;
        info.isInstrument = false;
        info.numInputs = 2;
        info.numOutputs = 2;
        info.tailSamples = 44100 * 20;                     // the ambient reverb, a drone
        return info;
    }

    static bool isKey(int i) { return i >= kLeftSwitch && i <= kLoopErase; }
    int stepsOf(int t) const
    {
        const mpc::Param& p = param(t);
        if (p.kind == mpc::Param::Kind::Choice) return (int)p.choices.size();
        if (p.kind == mpc::Param::Kind::Bool) return 2;
        return 0;
    }
    float loopSpeedOf(float v, int mode) const
    {
        return mode == 1 ? 0.25f * std::pow(16.0f, v) : kLoopSpeedSteps[zone(v, 5)];
    }

    Settings settings() const
    {
        Settings s;
        s.effect = mpc::clamp(getInt(kEffect), 0, kEffects - 1);
        s.variation = mpc::clamp(getInt(kVariation), 0, 3);
        s.shape = mpc::clamp(getInt(kShape), 0, kShapes - 1);
        s.revMode = mpc::clamp(getInt(kReverbTime), 0, 3);
        s.activity = get(kActivity) * 0.01f;
        s.repeats = get(kRepeats) * 0.01f;
        s.filter = get(kFilter) * 0.01f;
        s.resonance = get(kResonance) * 0.01f;
        s.mix = get(kMix) * 0.01f;
        s.space = get(kSpace) * 0.01f;
        s.modRate = get(kModFreq);
        s.modDepth = get(kModDepth) * 0.01f;
        s.effectGain = std::pow(10.0f, get(kEffectVolume) / 20.0f);
        const int mode = getInt(kTimeMode);
        double bpm = hostBpm_, mult = 1.0;
        if (mode == 1) bpm = tempoOf(get(kTime));
        else mult = kSubdivMult[zone(get(kTime), 6)];
        s.beat = 60.0 / bpm * sr_;
        s.unit = s.beat / mult;
        s.reverse = getInt(kReverse) == 1;
        s.hold = getBool(kHold);
        s.bypass = getBool(kBypass);
        s.trails = getInt(kBypassStyle) == 1;
        s.looperOnly = getBool(kLooperOnly);
        s.preFx = getBool(kPreFx);
        s.loopReverse = getInt(kLoopReverse) == 1;
        s.quantize = getBool(kQuantize);
        s.burst = getBool(kBurst);
        s.recDubPlay = getInt(kLoopOrder) == 1;
        s.loopLevel = get(kLoopLevel) * 0.01f;
        s.loopSpeed = loopSpeedOf(get(kLoopSpeed), mode);
        s.fadeTime = get(kFadeTime);
        s.loopShape = getInt(kLoopShape);
        return s;
    }

    // the keys pressed since the last block
    void keys(const Settings& s)
    {
        const uint32_t k = keys_.exchange(0, std::memory_order_relaxed);
        if (k == 0) return;
        mirroring_.fetch_add(1, std::memory_order_relaxed);
        const bool looper = getBool(kLooper);
        auto pressed = [k](int p) { return (k & (1u << (p - kLeftSwitch))) != 0; };
        if (pressed(kLeftSwitch))
        {
            if (looper) engine_.loopRecPlayDub(s);
            else tap();
        }
        if (pressed(kRightSwitch))
        {
            if (looper) engine_.loopStop(s);
            else mirror(kHold, getBool(kHold) ? 0.0f : 1.0f, true);
        }
        if (pressed(kLoopRec)) engine_.loopRecPlayDub(s);
        if (pressed(kLoopStop)) engine_.loopStop(s);
        if (pressed(kLoopUndo)) engine_.loopUndo();
        if (pressed(kLoopErase)) engine_.loopErase();
        mirroring_.fetch_sub(1, std::memory_order_relaxed);
    }

    // TAP: two taps or more set a tempo of its own (TIME's TEMPO mode), the average of the last three gaps
    void tap()
    {
        const int64_t now = frames_;
        const double gap = (double)(now - lastTap_) / sr_;
        lastTap_ = now;
        if (gap > 2.0 || gap < 0.15) { nGaps_ = 0; return; }
        gaps_[nGaps_ % 3] = gap;
        ++nGaps_;
        double sum = 0.0;
        const int m = std::min(nGaps_, 3);
        for (int i = 0; i < m; ++i) sum += gaps_[i];
        const float bpm = mpc::clamp((float)(60.0 * m / sum), 40.0f, 240.0f);
        mirror(kTimeMode, 1.0f, true);
        mirror(kTime, timeOfTempo(bpm), true);
    }

    void followSelector(bool tell)
    {
        const int i = mpc::clamp(getInt(kEffect) * 4 + getInt(kVariation), 0, kNumPrograms - 1);
        mirror(kSelector, (float)i / (float)(kNumPrograms - 1), tell);
    }

    // program k: the effect, its variation and the knobs (not the looper, the keys, the bypass, the set-up)
    void applyProgram(int k, bool tell)
    {
        const ProgramDef& d = kPrograms[k];
        auto setp = [&](int i, float plain) { mirror(i, param(i).toNormalised(plain), tell); };
        for (int i : {kModFreq, kModDepth, kResonance, kEffectVolume, kReverbTime}) setp(i, defaults_[(size_t)i]);
        setp(kEffect, (float)d.effect);
        setp(kVariation, (float)d.variation);
        setp(kActivity, d.activity);
        setp(kRepeats, d.repeats);
        setp(kShape, (float)d.shape);
        setp(kFilter, d.filter);
        setp(kMix, d.mix);
        setp(kTimeMode, 0.0f);
        setp(kTime, ((float)d.subdiv + 0.5f) / 6.0f);
        setp(kSpace, d.space);
        setp(kReverbTime, (float)d.reverb);
        setp(kModDepth, d.modDepth);
        setp(kModFreq, d.modFreq);
        setp(kResonance, d.resonance);
        setp(kReverse, 0.0f);
        followSelector(tell);
        program_ = k;
    }

    void mirror(int i, float n, bool tell)
    {
        if (std::fabs(getNormalised(i) - n) < 1e-6f) return;
        setNormalised(i, n);
        if (tell) notifyLater(i);
    }
    void notifyLater(int i) { notify_[(size_t)(i >> 5)].fetch_or(1u << (i & 31), std::memory_order_relaxed); }
    void tellHost()
    {
        for (int w = 0; w < (int)notify_.size(); ++w)
            for (uint32_t bits = notify_[(size_t)w].exchange(0, std::memory_order_relaxed); bits != 0; bits &= bits - 1)
            {
                const int i = w * 32 + __builtin_ctz(bits);
                trace_.add(mttrace::Automate, i, getNormalised(i), true);
                notifyHostParameterChanged(i);
            }
    }

    float sr_ = 44100.0f;
    double hostBpm_ = 120.0;
    Engine engine_;
    int64_t frames_ = 0, lastTap_ = -1000000;
    double gaps_[3]{};
    int nGaps_ = 0;
    int program_ = 0;
    std::array<float, kNumParams> defaults_{};
    std::array<std::string, kNumParams> units_{};
    bool built_ = false, skipSameProgram_ = false, inAudio_ = false;
    std::atomic<int> mirroring_{0};
    std::atomic<uint32_t> keys_{0};
    std::array<std::atomic<uint32_t>, (kNumParams + 31) / 32> notify_{};
    mttrace::Trace trace_;
};

}  // namespace

// ---------------------------------------------------------------------------------------------
// Entry point. A program is a factory program: the effect, its variation and the knobs (told to the host); a
// project's state loads with nothing following until it is all in.
// ---------------------------------------------------------------------------------------------
static VstIntPtr terrariumDispatcher(AEffect* e, VstInt32 opcode, VstInt32 index, VstIntPtr value, void* ptr, float opt)
{
    Terrarium* p = static_cast<Terrarium*>(static_cast<mpc::Plugin*>(e->object));
    if (p != nullptr)
    {
        switch (opcode)
        {
            case effSetProgram:
                p->selectProgram((int)value);
                return 0;
            case effGetProgram:
                return p->programIndex();
            case effGetProgramName:
                mpc::copyString(static_cast<char*>(ptr), kVstMaxProgNameLen + 1, p->programNameOf(p->programIndex()).c_str());
                return 0;
            case effSetChunk:
            {
                p->beginLoad();
                const VstIntPtr r = mpc::detail::dispatcher(e, opcode, index, value, ptr, opt);
                p->endLoad();
                return r;
            }
            default:
                break;
        }
    }
    return mpc::detail::dispatcher(e, opcode, index, value, ptr, opt);
}

extern "C" MPC_EXPORT AEffect* VSTPluginMain(audioMasterCallback host)
{
    if (host != nullptr && host(nullptr, audioMasterVersion, 0, 0, nullptr, 0.0f) == 0) return nullptr;
    AEffect* e = mpc::detail::createEffect(new Terrarium(), host);
    if (e != nullptr) e->dispatcher = &terrariumDispatcher;
    return e;
}
