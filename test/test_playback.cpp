/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

// WAV playback end to end on the host: UI calls (play/pause/stop/volume/resume/track change) drive
// lib/PlayAudio as on the target, the I2S DMA interrupt is simulated (one i2s_callback_func() per
// "tick", then any pending decode interrupt), core1 (ReadBuffer) is a real thread on in-memory files.
// Everything the I2S DMA would play is hashed per scenario.
//
// The same source builds against the pre-refactor PlayAudio (decoding in the I2S IRQ) to make the
// golden file test/golden/playback_wav.txt (tools/make_playback_golden.sh); the test compares the
// current code with it, i.e. the output is bit-identical to the old code, sample for sample,
// including fades, silence, resume positions and samples played.
//
// Determinism: before every simulated interrupt the test waits until core1 has filled ReadBuffer's
// queue (a fast card), so the result doesn't depend on thread timing.
//
// Events happen at exact frame positions in both versions: the test limits the size of the I2S
// buffers it hands out so that playback reaches the position at a buffer boundary.
//
// usage: test_playback <golden file> [<expected diffs>]   compare; with a list of scenarios that are
//                                                       expected to differ (and nothing else may)
//        test_playback --print                          print the results (golden format)
//
// Goldens (test/golden):
//   playback_wav_rdbuf8.txt  old code with an 8x ReadBuffer: must match in every scenario. This is the
//                            old algorithm without the artefacts of its small buffer.
//   playback_wav.txt         old code as it was: differs only in the scenarios listed in
//                            playback_wav_expected_diffs.txt, where the old decoder had less data
//                            buffered than a fade needed (shorter fade at the end of the track, or
//                            at a pause/stop of 24/32-bit or high rate files), see test/README.md

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <thread>
#include <vector>

#include "fatfs_owner.h"
#include "playback_sim.h"

static const WavSpec g_specs[] = {
    {"s16_44k.wav",  1, 2, 44100, 16, 44100 * 2 + 123, true},
    {"m16_48k.wav",  1, 1, 48000, 16, 60001, false},
    {"s24_96k.wav",  1, 2, 96000, 24, 100003, true},
    {"m24_44k.wav",  1, 1, 44100, 24, 30011, false},
    {"s32_44k.wav",  1, 2, 44100, 32, 50000, false},
    {"s32_192k.wav", 1, 2, 192000, 32, 120001, false},
    {"f32_48k.wav",  3, 2, 48000, 32, 40007, true},
    {"s16_8k.wav",   1, 2, 8000, 16, 9001, false},
    {"short.wav",    1, 2, 44100, 16, 300, false},
    {"tiny.wav",     1, 2, 44100, 16, 3, false},
};
static constexpr int NUM_SPECS = sizeof(g_specs) / sizeof(g_specs[0]);

static uint32_t played()
{
    size_t fpos;
    uint32_t sp;
    g_codec->getCurrentPosition(&fpos, &sp);
    return sp;
}

static bool g_ok = true;
static void fail(const char* what) { printf("  FAIL: %s (%s)\n", what, g_stage.load()); g_ok = false; }

static void runTo(uint32_t x)
{
    for (int guard = 0; guard < 100000; guard++) {
        uint32_t p = played();
        if (p >= x || !g_codec->isPlaying()) { if (p != x) { fail("event position missed"); } return; }
        tick(std::min<uint32_t>(SPB, x - p));
    }
    fail("runTo hang");
}

static void runEnd()
{
    for (int guard = 0; guard < 200000 && g_codec->isPlaying(); guard++) { tick(); }
    if (g_codec->isPlaying()) { fail("track did not end"); }
    tick();
    tick();
}

static bool play(const char* name, size_t fpos = 0, uint32_t sp = 0)
{
    bool ok = g_codec->play(name, fpos, sp);
    g_bound = ok;
    return ok;
}

static void stop()
{
    g_codec->stop();
    g_bound = false;
}

struct Result { std::string key; uint64_t hash; uint64_t frames; uint32_t buffers; std::string extra; };

static Result scenario(const char* sc, int fi)
{
    const WavSpec& s = g_specs[fi];
    const WavSpec& s2 = g_specs[(fi + 1) % NUM_SPECS];
    g_out = Out();
    g_stage = sc;
    std::string extra;
    const uint32_t X = (s.frames > 3000) ? s.frames / 3 + 17 : s.frames / 2;
    char tmp[128];
    {
        const char* d = getenv("PLAYBACK_DUMP");
        char k[96];
        snprintf(k, sizeof(k), "%s/%s", s.name, sc);
        g_dump = (d && !strcmp(d, k)) ? fopen("playback_dump.txt", "w") : nullptr;
    }
    PlayAudio::setVolume(65);
    if (!strcmp(sc, "cont100")) {
        PlayAudio::setVolume(100);
        play(s.name); runEnd(); stop();
    } else if (!strcmp(sc, "cont65")) {
        play(s.name); runEnd(); stop();
    } else if (!strcmp(sc, "pause")) {
        play(s.name); runTo(X); g_codec->pause(true);
        for (int i = 0; i < 8; i++) { tick(); }
        snprintf(tmp, sizeof(tmp), "paused_at=%u", played()); extra = tmp;
        g_codec->pause(false); runEnd(); stop();
    } else if (!strcmp(sc, "stop")) {
        play(s.name); runTo(X); stop(); tick(); tick(); tick();
    } else if (!strcmp(sc, "resume")) {
        play(s.name); runTo(X);
        size_t fpos; uint32_t sp;
        g_codec->getCurrentPosition(&fpos, &sp);
        snprintf(tmp, sizeof(tmp), "fpos=%zu sp=%u", fpos, sp); extra = tmp;
        stop(); tick();
        play(s.name, fpos, sp); runEnd(); stop();
    } else if (!strcmp(sc, "resumebad")) {
        bool ok1 = play(s.name, 10, 12345);  // inside the header: from the beginning, samples reset
        snprintf(tmp, sizeof(tmp), "ok=%d sp=%u", ok1, played()); extra = tmp;
        runEnd(); stop();
    } else if (!strcmp(sc, "vol")) {
        PlayAudio::setVolume(30);
        play(s.name); runTo(X); PlayAudio::setVolume(90); runEnd(); stop();
    } else if (!strcmp(sc, "change")) {
        play(s.name); runTo(X); play(s2.name); runEnd(); stop();
    } else if (!strcmp(sc, "pausestop")) {
        play(s.name); runTo(X); g_codec->pause(true);
        for (int i = 0; i < 4; i++) { tick(); }
        stop(); tick(); tick();
    }
    if (g_dump) { fclose(g_dump); g_dump = nullptr; }
    char key[96];
    snprintf(key, sizeof(key), "%s/%s", s.name, sc);
    return {key, g_out.hash, g_out.frames, g_out.buffers, extra};
}

static void watchdog()
{
    const char* last = nullptr;
    auto since = std::chrono::steady_clock::now();
    while (true) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        const char* cur = g_stage.load();
        if (cur != last) { last = cur; since = std::chrono::steady_clock::now(); continue; }
        if (std::chrono::steady_clock::now() - since > std::chrono::seconds(60)) {
            printf("  FAIL: HANG in stage '%s'\n", cur);
            fflush(stdout);
            std::_Exit(2);
        }
    }
}

int main(int argc, char** argv)
{
    const bool print = (argc > 1 && !strcmp(argv[1], "--print"));
    if (argc < 2) { printf("usage: %s <golden> | --print\n", argv[0]); return 2; }
    std::thread(watchdog).detach();
    for (const auto& s : g_specs) { stub_files()[s.name] = makeWav(s); }
    stub_wait_hook = waitHook;
    audio_codec_init();
    g_codec = set_audio_codec(PlayAudio::AUDIO_CODEC_WAV);
    tick(); tick();  // idle: silence

    const char* scenarios[] = {"cont100", "cont65", "pause", "stop", "resume", "resumebad", "vol", "change", "pausestop"};
    std::vector<Result> results;
    for (int fi = 0; fi < NUM_SPECS; fi++) {
        for (const char* sc : scenarios) { results.push_back(scenario(sc, fi)); }
    }
    if (print) {
        for (auto& r : results) {
            printf("%s %016llx %llu %u %s\n", r.key.c_str(), static_cast<unsigned long long>(r.hash),
                   static_cast<unsigned long long>(r.frames), r.buffers, r.extra.c_str());
        }
        return g_ok ? 0 : 1;
    }
    // compare with the golden file (frames and buffers too, but the hash decides)
    std::map<std::string, std::string> golden;
    FILE* f = fopen(argv[1], "r");
    if (!f) { printf("  FAIL: cannot open %s\n", argv[1]); return 1; }
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        std::string l(line);
        if (line[0] == '#' || l.find('/') == std::string::npos || l.find('/') > l.find(' ')) { continue; }  // comments, decoder messages
        while (!l.empty() && (l.back() == '\n' || l.back() == ' ')) { l.pop_back(); }
        golden[l.substr(0, l.find(' '))] = l;
    }
    fclose(f);
    std::map<std::string, bool> expected;  // scenario -> seen
    if (argc > 2) {
        FILE* e = fopen(argv[2], "r");
        if (!e) { printf("  FAIL: cannot open %s\n", argv[2]); return 1; }
        while (fgets(line, sizeof(line), e)) {
            std::string l(line);
            while (!l.empty() && (l.back() == '\n' || l.back() == ' ')) { l.pop_back(); }
            if (!l.empty() && l[0] != '#') { expected[l] = false; }
        }
        fclose(e);
    }
    int same = 0, diff = 0, unexpected = 0;
    for (auto& r : results) {
        char buf[512];
        snprintf(buf, sizeof(buf), "%s %016llx %llu %u %s", r.key.c_str(), static_cast<unsigned long long>(r.hash),
                 static_cast<unsigned long long>(r.frames), r.buffers, r.extra.c_str());
        std::string mine(buf);
        while (!mine.empty() && mine.back() == ' ') { mine.pop_back(); }
        auto it = golden.find(r.key);
        // the hash, frame count and extras (positions) must match; the number of I2S buffers may differ
        auto strip = [](const std::string& x) {
            // drop the 4th field (buffers)
            size_t a = x.find(' '), b = x.find(' ', a + 1), c = x.find(' ', b + 1), d = x.find(' ', c + 1);
            return x.substr(0, c) + (d == std::string::npos ? "" : x.substr(d));
        };
        const bool exp = expected.count(r.key) != 0;
        if (it == golden.end() || strip(it->second) != strip(mine)) {
            diff++;
            if (exp) {
                expected[r.key] = true;
            } else {
                unexpected++;
                printf("  DIFF %s\n    golden: %s\n    now:    %s\n", r.key.c_str(), it == golden.end() ? "(none)" : it->second.c_str(), mine.c_str());
            }
        } else {
            same++;
            if (exp) { printf("  FAIL: %s was expected to differ but is identical (update the list)\n", r.key.c_str()); g_ok = false; }
        }
    }
    if (golden.size() != results.size()) { printf("  FAIL: golden has %zu entries, test %zu\n", golden.size(), results.size()); g_ok = false; }
    const bool pass = unexpected == 0 && g_ok;
    printf("%s playback vs %s: %d of %zu scenarios identical, %d differ (%d listed as expected)\n", pass ? "[ OK ]" : "[FAIL]",
           argv[1], same, results.size(), diff, diff - unexpected);
    return pass ? 0 : 1;
}
