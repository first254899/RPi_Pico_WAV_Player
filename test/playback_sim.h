/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

// Simulation of the target around lib/PlayAudio for host tests (include in one source per test):
// pico_audio buffer pool, I2S setup, WAV files in memory, simulated I2S DMA and decode interrupts.
#pragma once

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

#include "pico/stdlib.h"
#include "hardware/irq.h"

#include "audio_codec.h"
#include "PlayAudio.h"
#include "ReadBuffer.h"

// ---- I2S / audio pool stubs ----
static constexpr uint32_t SPB = PICO_AUDIO_I2S_BUFFER_SAMPLE_LENGTH;
static audio_buffer_pool_t g_pool;
static int32_t g_bytes[SPB * 2];
static mem_buffer_t g_mem = {reinterpret_cast<uint8_t*>(g_bytes), sizeof(g_bytes)};
static audio_buffer_t g_buf = {&g_mem, 0, SPB};
static uint32_t g_nextMax = SPB;
static bool g_taken = false;

static FILE* g_dump = nullptr;  // PLAYBACK_DUMP=<file/scenario>: write that output (debug)
static std::vector<int32_t>* g_capture = nullptr;  // collects the output (L, R) if set

struct Out {
    uint64_t hash = 1469598103934665603ULL;  // FNV-1a 64
    uint64_t frames = 0;
    uint32_t buffers = 0;
    void add(const int32_t* s, uint32_t n)
    {
        if (g_capture) { g_capture->insert(g_capture->end(), s, s + 2 * n); }
        if (g_dump) { fprintf(g_dump, "B %u\n", n); for (uint32_t i = 0; i < n; i++) { fprintf(g_dump, "%d %d\n", s[2*i], s[2*i+1]); } }
        const uint8_t* p = reinterpret_cast<const uint8_t*>(s);
        for (size_t i = 0; i < n * 8; i++) { hash = (hash ^ p[i]) * 1099511628211ULL; }
        frames += n;
        buffers++;
    }
};
static Out g_out;

audio_buffer_t* take_audio_buffer(audio_buffer_pool_t*, bool)
{
    if (g_taken) { printf("  FAIL: buffer taken twice\n"); exit(1); }
    g_taken = true;
    g_buf.max_sample_count = g_nextMax;
    g_buf.sample_count = 0;
    for (auto& v : g_bytes) { v = 0x7eadbeef; }
    return &g_buf;
}

void give_audio_buffer(audio_buffer_pool_t*, audio_buffer_t* b)
{
    g_taken = false;
    if (b->sample_count > b->max_sample_count) { printf("  FAIL: sample_count > max\n"); exit(1); }
    g_out.add(reinterpret_cast<int32_t*>(b->buffer->bytes), b->sample_count);
}

void i2s_setup(uint32_t, audio_buffer_pool_t*& ap) { ap = &g_pool; }
void i2s_audio_init(uint32_t) {}
void i2s_audio_deinit() {}
uint32_t i2s_lib_msgs_dropped() { return 0; }

// ---- WAV files ----
static inline void put16(std::vector<uint8_t>& v, uint32_t x) { v.push_back(x & 0xff); v.push_back((x >> 8) & 0xff); }
static void put32(std::vector<uint8_t>& v, uint32_t x) { put16(v, x & 0xffff); put16(v, x >> 16); }

static uint32_t g_rng = 12345;
static uint32_t rnd() { g_rng = g_rng * 1664525u + 1013904223u; return g_rng; }

struct WavSpec { const char* name; uint16_t fmt; uint16_t ch; uint32_t rate; uint16_t bits; uint32_t frames; bool trailer; };

static std::vector<uint8_t> makeWav(const WavSpec& s)
{
    std::vector<uint8_t> v;
    const uint16_t block = static_cast<uint16_t>(s.ch * s.bits / 8);
    const uint32_t dataSize = s.frames * block;
    v.insert(v.end(), {'R', 'I', 'F', 'F'}); put32(v, 0);
    v.insert(v.end(), {'W', 'A', 'V', 'E'});
    v.insert(v.end(), {'f', 'm', 't', ' '}); put32(v, 16);
    put16(v, s.fmt); put16(v, s.ch); put32(v, s.rate); put32(v, s.rate * block); put16(v, block); put16(v, s.bits);
    v.insert(v.end(), {'d', 'a', 't', 'a'}); put32(v, dataSize);
    const double w = 2 * M_PI * 997.0 / s.rate;
    for (uint32_t n = 0; n < s.frames; n++) {
        for (uint16_t c = 0; c < s.ch; c++) {
            // a loud tone plus noise, and some full-scale / special values
            double x = 0.6 * sin(w * n + c) + 0.3 * (static_cast<int32_t>(rnd()) / 2147483648.0);
            if (n % 1013 == 7) { x = (c == 0) ? 1.0 : -1.0; }
            if (s.fmt == 3) {
                float f = static_cast<float>(x * 1.1);  // some |f| > 1: saturation
                uint32_t bits;
                memcpy(&bits, &f, 4);
                if (n % 4099 == 11) { bits = 0x7fc00001; }  // NaN
                put32(v, bits);
            } else {
                int64_t q = static_cast<int64_t>(llround(x * 2147483647.0));
                if (q > INT32_MAX) { q = INT32_MAX; }
                if (q < INT32_MIN) { q = INT32_MIN; }
                uint32_t u = static_cast<uint32_t>(static_cast<int32_t>(q)) ^ (rnd() & 0xff);  // dirty low bits
                for (int b = 4 - s.bits / 8; b < 4; b++) { v.push_back((u >> (8 * b)) & 0xff); }
            }
        }
    }
    if (dataSize & 1) { v.push_back(0); }
    if (s.trailer) {  // chunk after the data: must not be played
        v.insert(v.end(), {'L', 'I', 'S', 'T'}); put32(v, 4000);
        for (int i = 0; i < 4000; i++) { v.push_back(static_cast<uint8_t>(rnd())); }
    }
    uint32_t riff = static_cast<uint32_t>(v.size() - 8);
    memcpy(&v[4], &riff, 4);
    return v;
}

// ---- simulation ----
static PlayAudio* g_codec = nullptr;
static bool g_bound = false;  // a file is bound (waits for core1 make sense)
static std::atomic<const char*> g_stage{"init"};

static bool g_waitFilled = true;  // false: real-time card (underruns possible)

static void waitFilled()
{
    if (!g_bound || !g_waitFilled) { return; }
    ReadBuffer* rb = ReadBuffer::getInstance();
    for (int i = 0; i < 200000 && !rb->isFilled(); i++) { std::this_thread::sleep_for(std::chrono::microseconds(10)); }
}

// one I2S DMA interrupt, then the decode interrupt if it was requested (lower priority: runs after)
static void tick(uint32_t maxFrames = SPB)
{
    waitFilled();
    g_nextMax = maxFrames;
    i2s_callback_func();
    g_nextMax = SPB;
    waitFilled();
    stub_irq_run_pending();
}

static void waitHook() { tick(); }

