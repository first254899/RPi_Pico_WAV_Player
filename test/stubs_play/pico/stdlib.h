// Host stub for the playback tests (test_playback): time is simulated.
// Thread-context waits (PlayAudio::waitSilent()) call stub_wait_hook(), which the test uses to run
// one I2S DMA interrupt, like the hardware would while core0 waits for an event.
#pragma once
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "pico.h"
#include "hardware/sync.h"

typedef uint64_t absolute_time_t;
typedef unsigned int uint;

inline uint64_t stub_now_us = 0;
inline void (*stub_wait_hook)() = nullptr;

static inline absolute_time_t get_absolute_time() { return stub_now_us; }
static inline uint32_t to_ms_since_boot(absolute_time_t t) { return static_cast<uint32_t>(t / 1000); }
static inline uint64_t to_us_since_boot(absolute_time_t t) { return t; }
static inline absolute_time_t make_timeout_time_ms(uint32_t ms) { return stub_now_us + static_cast<uint64_t>(ms) * 1000; }
static inline bool time_reached(absolute_time_t t) { return stub_now_us >= t; }
static inline bool best_effort_wfe_or_timeout(absolute_time_t /*until*/)
{
    if (stub_wait_hook) { stub_wait_hook(); }
    stub_now_us += 1000;
    return false;
}
static inline void sleep_ms(uint32_t ms) { stub_now_us += static_cast<uint64_t>(ms) * 1000; }
// real sleep: used while core1 (a thread) is reading
static inline void sleep_us(uint64_t us) { std::this_thread::sleep_for(std::chrono::microseconds(us)); stub_now_us += us; }
