/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

// Decoder interface and decode pipeline (no golden needed):
//   - PcmRing: chunks, wrap-around, level, reader across chunks, positions, end
//   - WavDecoder: conversion of every format against a straightforward reference, input handling
//     (stops when the input is low, drops a partial last frame, END)
//   - PlayAudio::seek(): position, samples, fade in after the seek
//   - slow SD card in real time: PCM ring underruns fade out and in, ReadBuffer never inserts
//     zeros, every frame of the track is played exactly once

#include <algorithm>
#include <map>

#include "fatfs_owner.h"
#include "playback_sim.h"
#include "PcmRing.h"
#include "WavDecoder.h"

static int g_failed = 0;
static int g_checks = 0;
#define CHECK(cond) do { \
    g_checks++; \
    if (!(cond)) { g_failed++; printf("  FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, #cond, g_stage.load()); } \
} while (0)

static int g_sectionFailed = 0;
static void section(const char* name)
{
    printf("%s %s\n", (g_failed == g_sectionFailed) ? "[ OK ]" : "[FAIL]", name);
    g_sectionFailed = g_failed;
}

// ---- PcmRing ----
static void testRing()
{
    g_stage = "ring";
    typedef PcmRing<8, 3> R;
    static R r;
    r.reset(1000);
    CHECK(r.level() == 0 && !r.full() && r.freeChunks() == 3 && !r.isEnd() && r.position() == 1000);
    int32_t next = 0;   // value of the next frame written
    int32_t expect = 0; // value of the next frame read
    size_t pos = 1000;  // stream position of the next frame written (4 bytes per frame)
    uint32_t lcg = 1;
    uint32_t written = 0, read = 0;
    for (int iter = 0; iter < 2000; iter++) {
        lcg = lcg * 1103515245u + 12345u;
        // producer: up to 2 chunks of 1..8 frames
        for (int k = 0; k < static_cast<int>(lcg >> 30); k++) {
            R::Chunk* c = r.writable();
            if (!c) { CHECK(r.full()); break; }
            uint32_t n = 1 + (lcg >> 8) % 8;
            for (uint32_t i = 0; i < n; i++) { c->pcm[2*i] = next; c->pcm[2*i+1] = -next; next++; }
            c->frames = n;
            c->posStep = (iter % 7 == 0) ? 0 : 4;
            c->srcPos = pos;
            c->srcEnd = pos + n * 4;
            pos += n * 4;
            r.commit();
            written += n;
        }
        CHECK(r.level() == written - read);
        // consumer: a few frames
        uint32_t want = std::min<uint32_t>(r.level(), (lcg >> 4) % 13);
        R::Reader rd = r.reader();
        for (uint32_t i = 0; i < want; i++) {
            const int32_t* f = rd.next();
            CHECK(f[0] == expect && f[1] == -expect);
            expect++;
        }
        r.consume(want);
        read += want;
        // position: exact for posStep 4, chunk start for posStep 0
        CHECK(r.position() <= 1000 + static_cast<size_t>(read) * 4);
        CHECK(r.position() + 8 * 4 >= 1000 + static_cast<size_t>(read) * 4);
    }
    // drain: exact position at chunk ends
    uint32_t lv = r.level();
    r.consume(lv);
    read += lv;
    CHECK(r.level() == 0 && r.position() == 1000 + static_cast<size_t>(read) * 4);
    r.setEnd();
    CHECK(r.isEnd());
    r.reset(5);
    CHECK(!r.isEnd() && r.level() == 0 && r.position() == 5);
    section("PcmRing: order, level, wrap-around, positions");
}

// ---- WavDecoder ----
class MemInput : public DecoderInput
{
public:
    MemInput(const std::vector<uint8_t>& d, size_t window) : d(d), window(window) {}
    const uint8_t* data() override { return d.data() + p; }
    size_t left() override { return std::min(window, d.size() - p); }
    void consume(size_t n) override { p += n; consumes++; }
    bool eof() override { return d.size() - p <= window; }
    bool low() override { return lowAfter != SIZE_MAX && p >= lowAfter; }
    size_t tell() override { return p; }
    const std::vector<uint8_t>& d;
    size_t window;
    size_t p = 0;
    size_t lowAfter = SIZE_MAX;
    int consumes = 0;
};

// the old PlayWav::decode() conversion, written out per sample (with unsigned shifts)
static int32_t refSample(const uint8_t* b, uint16_t fmt, uint16_t bits)
{
    uint32_t u;
    switch (bits) {
        case 16: u = (uint32_t(b[1]) << 24) | (uint32_t(b[0]) << 16); break;
        case 24: u = (uint32_t(b[2]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[0]) << 8); break;
        default: u = (uint32_t(b[3]) << 24) | (uint32_t(b[2]) << 16) | (uint32_t(b[1]) << 8) | b[0]; break;
    }
    if (fmt == 3) {
        uint32_t bitsF = (uint32_t(b[3]) << 24) | (uint32_t(b[2]) << 16) | (uint32_t(b[1]) << 8) | b[0];
        float f;
        memcpy(&f, &bitsF, 4);
        if (std::isnan(f)) { return 0; }
        double x = static_cast<double>(f) * 2147483648.0;
        if (x >= 2147483647.0) { return INT32_MAX; }
        if (x <= -2147483648.0) { return INT32_MIN; }
        return static_cast<int32_t>(x);  // truncation toward zero
    }
    return static_cast<int32_t>(u);
}

static void testWavConvert()
{
    g_stage = "convert";
    struct F { uint16_t fmt, bits, ch; } fmts[] = {{1,16,1},{1,16,2},{1,24,1},{1,24,2},{1,32,1},{1,32,2},{3,32,1},{3,32,2}};
    for (auto& f : fmts) {
        const uint16_t block = f.ch * f.bits / 8;
        const uint32_t frames = 5000;
        std::vector<uint8_t> buf(frames * block);
        for (auto& b : buf) { b = static_cast<uint8_t>(rnd()); }
        if (f.fmt == 3) {  // mostly sane floats, some special values
            for (uint32_t i = 0; i < frames * f.ch; i++) {
                float x = static_cast<float>((static_cast<int32_t>(rnd()) / 2147483648.0) * 1.3);
                uint32_t bits;
                memcpy(&bits, &x, 4);
                if (i % 97 == 3) { bits = rnd(); }  // anything, incl. NaN, Inf, denormals
                memcpy(&buf[i * 4], &bits, 4);
            }
        }
        std::vector<int32_t> out(frames * 2);
        WavDecoder::convert(buf.data(), frames, f.fmt, f.bits, f.ch, block, out.data());
        int bad = 0;
        for (uint32_t n = 0; n < frames; n++) {
            for (int j = 0; j < 2; j++) {
                const uint8_t* b = &buf[n * block + ((f.ch == 2) ? j * f.bits / 8 : 0)];
                if (out[n * 2 + j] != refSample(b, f.fmt, f.bits)) { bad++; }
            }
        }
        CHECK(bad == 0);
    }
    section("WavDecoder::convert: every format and channel count, bit for bit");
}

static void testWavDecodeInput()
{
    g_stage = "decode input";
    // open a real file through the FatFs stub to get a configured decoder
    WavSpec s = {"dec.wav", 1, 2, 44100, 16, 10000, false};
    stub_files()["dec.wav"] = makeWav(s);
    FIL fil;
    CHECK(f_open(&fil, "dec.wav", FA_READ) == FR_OK);
    WavDecoder dec;
    AudioDecoder::format_t fmt;
    AudioDecoder::stream_t st;
    CHECK(dec.open(&fil, 0, fmt, st));
    CHECK(fmt.sampFreq == 44100 && fmt.channels == 2 && fmt.bitsPerSample == 16 && fmt.bitRateKbps == 1411);
    CHECK(st.startPos == 44 && st.eodPos == 44 + 40000 && st.resumed);
    CHECK(dec.bytesPerFrame() == 4);
    CHECK(dec.totalMillis() == 226);  // 10000 / 44100 s
    // resume positions: aligned to a frame, out of range -> from the start
    CHECK(dec.open(&fil, 44 + 4 * 100 + 3, fmt, st) && st.startPos == 44 + 400 && st.resumed);
    CHECK(dec.open(&fil, 20, fmt, st) && st.startPos == 44 && !st.resumed);
    CHECK(dec.open(&fil, 44 + 40000, fmt, st) && st.startPos == 44 && !st.resumed);
    // seek
    size_t pos; uint32_t samples;
    CHECK(dec.seek(100, &pos, &samples) && samples == 4410 && pos == 44 + 4410 * 4);
    CHECK(dec.seek(100000, &pos, &samples) && samples == 9999);  // clamped to the last frame
    f_close(&fil);

    // decode() over the data with a small window (like ReadBuffer: refills after consume)
    std::vector<uint8_t> data(stub_files()["dec.wav"].begin() + 44, stub_files()["dec.wav"].end());
    data.push_back(0x55);  // a partial frame at the end: dropped
    MemInput in(data, 4608);
    std::vector<int32_t> out(AudioDecoder::MAX_FRAMES_PER_DECODE * 2);
    uint32_t total = 0, frames = 0;
    AudioDecoder::result_t r = AudioDecoder::DEC_OK;
    int calls = 0;
    while (r == AudioDecoder::DEC_OK && calls++ < 100) {
        r = dec.decode(in, out.data(), AudioDecoder::MAX_FRAMES_PER_DECODE, &frames);
        CHECK(frames <= AudioDecoder::MAX_FRAMES_PER_DECODE);
        for (uint32_t i = 0; i < frames; i++) {
            CHECK(out[2*i] == refSample(&data[(total + i) * 4], 1, 16));
        }
        total += frames;
    }
    CHECK(r == AudioDecoder::DEC_END && total == 10000);
    // low input: nothing is consumed
    MemInput in2(data, 4608);
    in2.lowAfter = 0;
    CHECK(dec.decode(in2, out.data(), 1152, &frames) == AudioDecoder::DEC_OK && frames == 0 && in2.p == 0);
    // low after the first window: stops there
    MemInput in3(data, 1000);
    in3.lowAfter = 1;
    CHECK(dec.decode(in3, out.data(), 1152, &frames) == AudioDecoder::DEC_OK && frames == 250 && in3.p == 1000);
    section("WavDecoder: open/resume/seek/decode on DecoderInput");
}

// ---- PlayAudio with simulated interrupts ----
static uint32_t playedFrames()
{
    size_t fpos; uint32_t sp;
    g_codec->getCurrentPosition(&fpos, &sp);
    return sp;
}

static void testSeek()
{
    g_stage = "seek";
    WavSpec s = {"seek.wav", 1, 2, 48000, 16, 48000 * 3, false};
    auto& file = stub_files()["seek.wav"] = makeWav(s);
    PlayAudio::setVolume(100);
    CHECK(g_codec->play("seek.wav"));
    g_bound = true;
    for (int i = 0; i < 40; i++) { tick(); }
    std::vector<int32_t> cap;
    g_capture = &cap;
    CHECK(g_codec->seek(2000));  // ticks while fading out (waitSilent)
    size_t fpos; uint32_t sp;
    g_codec->getCurrentPosition(&fpos, &sp);
    CHECK(sp == 96000 && fpos == 44 + 96000 * 4);
    cap.clear();
    for (int i = 0; i < 10; i++) { tick(); }
    g_capture = nullptr;
    // fade in from silence, then the samples from frame 96000 on at unity gain
    const uint32_t ramp = 48000 * 3 / 1000;
    CHECK(cap.size() == 10 * SPB * 2);
    int bad = 0;
    for (uint32_t i = ramp; i < 10 * SPB; i++) {
        const uint8_t* b = &file[44 + (96000 + i) * 4];
        int32_t l = static_cast<int32_t>((uint32_t(b[1]) << 24) | (uint32_t(b[0]) << 16));
        if (cap[2*i] != static_cast<int32_t>(static_cast<uint32_t>(l) + 1)) { bad++; }
    }
    CHECK(bad == 0);
    CHECK(std::abs(cap[0] - 1) <= INT32_MAX / static_cast<int32_t>(ramp) + 1);  // first frame of the fade in
    CHECK(playedFrames() == 96000 + 10 * SPB);
    // seek while paused stays paused (silent), fades in on resume
    g_codec->pause(true);
    tick(); tick();
    CHECK(g_codec->seek(500));
    g_codec->getCurrentPosition(&fpos, &sp);
    CHECK(sp == 24000 && g_codec->isPaused());
    tick();
    CHECK(playedFrames() == 24000);
    g_codec->pause(false);
    tick();
    CHECK(playedFrames() == 24000 + SPB);
    g_codec->stop();
    g_bound = false;
    section("PlayAudio::seek: position, samples, fades, paused");
}

static void testSlowCard()
{
    g_stage = "slow card";
    WavSpec s = {"slow.wav", 1, 2, 44100, 16, 44100 * 2, false};
    stub_files()["slow.wav"] = makeWav(s);
    PlayAudio::setVolume(100);
    const uint32_t zeroFill0 = ReadBuffer::getZeroFillCount();
    const uint32_t ringUnder0 = PlayAudio::getRingUnderrunCount();
    const uint32_t rdbufUnder0 = PlayAudio::getRdbufUnderrunCount();
    stub_open_read_delay_us = 30000;  // 30 ms per f_read of up to 27 KB: slower than the ticks below
    g_waitFilled = false;
    std::vector<int32_t> cap;
    g_capture = &cap;
    CHECK(g_codec->play("slow.wav"));
    g_bound = true;
    int ticks = 0;
    while (g_codec->isPlaying() && ticks++ < 20000) {
        tick();
        std::this_thread::sleep_for(std::chrono::microseconds(1500));  // ~9x faster than real time
    }
    g_capture = nullptr;
    CHECK(!g_codec->isPlaying());
    CHECK(playedFrames() == 0);  // not playing any more: reported as 0
    size_t fpos; uint32_t sp;
    (void) fpos; (void) sp;
    CHECK(ReadBuffer::getZeroFillCount() == zeroFill0);         // never played inserted zeros
    CHECK(PlayAudio::getRingUnderrunCount() > ringUnder0);       // the ring ran low (and recovered)
    CHECK(PlayAudio::getRdbufUnderrunCount() > rdbufUnder0);     // the decoder waited for core1
    // every entry into and exit from silence is a fade: the frame next to silence is quiet
    const int32_t quiet = INT32_MAX / 64;  // ramp >= 64 frames: first/last fade gain <= 1/64
    int hard = 0, transitions = 0;
    const size_t n = cap.size() / 2;
    auto silent = [&](size_t i) { return cap[2*i] == 1 && cap[2*i+1] == 1; };
    for (size_t i = 1; i < n; i++) {
        if (silent(i) != silent(i - 1)) {
            transitions++;
            size_t loud = silent(i) ? i - 1 : i;
            if (std::abs(static_cast<int64_t>(cap[2*loud]) - 1) > quiet) { hard++; }
        }
    }
    CHECK(transitions >= 4);
    CHECK(hard == 0);
    // every frame of the track is played once, in order: outside fades the output is the file at
    // unity gain. Greedy alignment; the last frame of a fade out has gain 0 and looks silent.
    const auto& file = stub_files()["slow.wav"];
    auto fileL = [&](size_t k) {
        const uint8_t* b = &file[44 + k * 4];
        return static_cast<int32_t>(((uint32_t(b[1]) << 24) | (uint32_t(b[0]) << 16)) + 1);
    };
    size_t k = 0, matched = 0;
    for (size_t i = 0; i < n && k < s.frames; i++) {
        if (silent(i)) { continue; }
        if (cap[2*i] == fileL(k)) { matched++; k++; }
        else if (k + 1 < s.frames && cap[2*i] == fileL(k + 1)) { matched++; k += 2; }
        else { k++; }  // a fade frame
    }
    const size_t ramp = 44100 * 3 / 1000;
    CHECK(k + 1 >= s.frames && k <= s.frames);  // the very last frame (gain 0) is silent
    CHECK(matched + (ramp + 1) * static_cast<size_t>(transitions + 1) >= s.frames);  // + the fade in at the start
    printf("  slow card: %d ticks, %u ring underruns, %u decoder waits, %d fade transitions, %zu of %u frames at unity gain\n",
           ticks, PlayAudio::getRingUnderrunCount() - ringUnder0, PlayAudio::getRdbufUnderrunCount() - rdbufUnder0,
           transitions, matched, s.frames);
    g_codec->stop();
    g_bound = false;
    stub_open_read_delay_us = 0;
    g_waitFilled = true;
    section("slow card: ring underruns fade, no zeros, every frame once");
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

int main()
{
    std::thread(watchdog).detach();
    testRing();
    testWavConvert();
    stub_wait_hook = waitHook;
    audio_codec_init();
    g_codec = set_audio_codec(PlayAudio::AUDIO_CODEC_WAV);
    testWavDecodeInput();
    testSeek();
    testSlowCard();
    // PlayNone: no decoder, play() fails, silence
    {
        g_stage = "none";
        PlayAudio* none = set_audio_codec(PlayAudio::AUDIO_CODEC_NONE);
        CHECK(!none->play("seek.wav"));
        CHECK(!none->isPlaying());
        std::vector<int32_t> cap;
        g_capture = &cap;
        tick();
        g_capture = nullptr;
        CHECK(cap.size() == SPB * 2 && std::all_of(cap.begin(), cap.end(), [](int32_t v) { return v == 1; }));
        set_audio_codec(PlayAudio::AUDIO_CODEC_WAV);
        section("PlayNone: no decoder, silence");
    }
    audio_codec_deinit();
    printf("%d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
