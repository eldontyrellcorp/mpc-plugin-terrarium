// SPDX-License-Identifier: GPL-3.0-only
// Copyright (C) 2026 Stephane Schmitz
//
// A trace of what the MPC and the plugin say to each other, for checking the pages on a device.
// Off unless a file named trace.on is in the plugin's folder (the one with plugin.json). Then
// each instance appends to trace.txt there: every parameter write (H: from the host, m: the plugin's
// own mirroring; A: on the audio thread), every notice sent to the host, program changes.
// The audio thread only writes into a ring; a thread of the trace writes the file every 200 ms.
#pragma once

#include "mpc_resources.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

namespace mttrace {

enum Kind : char { HostSet = 'H', OwnSet = 'm', Automate = 'N', Update = 'U', Program = 'P', Note = 'K' };

class Trace
{
public:
    // names(i): the name of parameter i (called on the trace's thread)
    template <class Names>
    void start(Names names)
    {
        const std::string dir = mpc::pluginFolder().empty() ? std::string(".") : mpc::pluginFolder();
        if (FILE* f = std::fopen((dir + "/trace.on").c_str(), "r")) std::fclose(f);
        else return;
        path_ = dir + "/trace.txt";
        t0_ = std::chrono::steady_clock::now();
        on_.store(true);
        thread_ = std::thread([this, names] { run(names); });
    }

    void stop()
    {
        if (!on_.exchange(false)) return;
        quit_.store(true);
        if (thread_.joinable()) thread_.join();
    }

    void add(Kind k, int index, float value, bool audio)
    {
        if (!on_.load(std::memory_order_relaxed)) return;
        const uint32_t n = head_.fetch_add(1, std::memory_order_relaxed);
        Ev& e = ring_[n & (kSize - 1)];
        e.ms = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0_).count();
        e.kind = k;
        e.audio = audio;
        e.index = index;
        e.value = value;
        e.seq.store(n + 1, std::memory_order_release);
    }

private:
    static constexpr uint32_t kSize = 8192;
    struct Ev { std::atomic<uint32_t> seq{0}; uint32_t ms; char kind; bool audio; int index; float value; };

    template <class Names>
    void run(Names names)
    {
        uint32_t tail = 0;
        const unsigned id = (unsigned)((uintptr_t)this >> 4) & 0xfff;
        if (FILE* f = std::fopen(path_.c_str(), "a")) { std::fprintf(f, "--- instance %03x opened\n", id); std::fclose(f); }
        while (true)
        {
            const bool last = quit_.load();
            const uint32_t head = head_.load(std::memory_order_acquire);
            if (head != tail)
            {
                FILE* f = std::fopen(path_.c_str(), "a");
                if (head - tail > kSize) { if (f) std::fprintf(f, "%03x (%u events lost)\n", id, head - tail - kSize); tail = head - kSize; }
                for (; tail != head; ++tail)
                {
                    Ev& e = ring_[tail & (kSize - 1)];
                    if (e.seq.load(std::memory_order_acquire) != tail + 1) break;    // still being written
                    if (f == nullptr) continue;
                    std::string name = e.index >= 0 ? names(e.index) : std::string();
                    std::fprintf(f, "%03x %8u %c%c %4d %-14s %.5f\n", id, e.ms, e.kind, e.audio ? 'A' : '.', e.index, name.c_str(), e.value);
                }
                if (f) std::fclose(f);
            }
            if (last) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }
    }

    Ev ring_[kSize];
    std::atomic<uint32_t> head_{0};
    std::atomic<bool> on_{false}, quit_{false};
    std::chrono::steady_clock::time_point t0_;
    std::string path_;
    std::thread thread_;
};

}  // namespace mttrace
