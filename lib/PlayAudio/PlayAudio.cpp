/*------------------------------------------------------/
/ Copyright (c) 2021, Elehobica
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#include "PlayAudio.h"

#include <algorithm>
#include <cstdio>

#include "pico/stdlib.h"
#include "hardware/irq.h"

#include "audio_codec.h"
#include "fatfs_owner.h"
#include "ReadBuffer.h"

//#define DEBUG_PLAYAUDIO

spin_lock_t* PlayAudio::spin_lock = nullptr;
audio_buffer_pool_t* PlayAudio::ap = nullptr;
uint8_t PlayAudio::volume = 65;
volatile uint32_t PlayAudio::rdbufUnderrunCount = 0;
volatile uint32_t PlayAudio::ringUnderrunCount = 0;
int PlayAudio::decodeIrq = -1;
PlayAudio::ring_t* PlayAudio::ring = nullptr;

namespace {

// ReadBuffer as DecoderInput (decode context only)
class RdbufInput : public DecoderInput
{
public:
    explicit RdbufInput(ReadBuffer* rb) : rb(rb) {}
    const uint8_t* data() override { return rb->buf(); }
    size_t left() override { return rb->getLeft(); }
    void consume(size_t bytes) override { rb->shift(bytes); }
    bool eof() override { return rb->isEof(); }
    bool low() override { return rb->isNearEmpty(); }
    size_t tell() override { return rb->tell(); }
private:
    ReadBuffer* rb;
};

// the ring (27 KB) is shared by all codecs: only one of them is bound at a time
PlayAudio::ring_t g_ring;

}  // namespace

const int32_t PlayAudio::vol_table[101] = {
    0, 4, 8, 12, 16, 20, 24, 27, 29, 31,
    34, 37, 40, 44, 48, 52, 57, 61, 67, 73,
    79, 86, 94, 102, 111, 120, 131, 142, 155, 168,
    183, 199, 217, 236, 256, 279, 303, 330, 359, 390, // vol_table[34] = 256
    424, 462, 502, 546, 594, 646, 703, 764, 831, 904,
    983, 1069, 1163, 1265, 1376, 1496, 1627, 1770, 1925, 2094,
    2277, 2476, 2693, 2929, 3186, 3465, 3769, 4099, 4458, 4849,
    5274, 5736, 6239, 6785, 7380, 8026, 8730, 9495, 10327, 11232,
    12216, 13286, 14450, 15716, 17093, 18591, 20220, 21992, 23919, 26015,
    28294, 30773, 33470, 36403, 39592, 43061, 46835, 50938, 55402, 60256,
    65536
};

void PlayAudio::initialize()
{
    spin_lock = spin_lock_init(spin_lock_claim_unused(true));
    ring = &g_ring;
    i2s_setup(44100, ap);  // default 44.1 KHz
}

void PlayAudio::finalize()
{
    spin_lock_unclaim(spin_lock_get_num(spin_lock));
    ap = nullptr;  // i2sFill() must not use the pool after deinit
    i2s_audio_deinit();
}

void PlayAudio::setDecodeIrq(int irqNum)
{
    decodeIrq = irqNum;
}

void PlayAudio::volumeUp()
{
    if (volume < 100) { volume++; }
}

void PlayAudio::volumeDown()
{
    if (volume > 0) { volume--; }
}

void PlayAudio::setVolume(uint8_t value)
{
    volume = (value <= 100) ? value : 100;
}

uint8_t PlayAudio::getVolume()
{
    return volume;
}

uint32_t PlayAudio::getRdbufUnderrunCount()
{
    return rdbufUnderrunCount;
}

uint32_t PlayAudio::getRingUnderrunCount()
{
    return ringUnderrunCount;
}

PlayAudio::PlayAudio() : decoder(nullptr), eodPos(0), bound(false), decodeEnabled(false), playing(false), paused(false),
    seeking(false), ringWarning(false), inputWait(false),
    playGen(0), isrSilent(true), isrPlayGen(0), accum{0, 0}, accumCount(0),
    channels(2), sampFreq(0), bitRateKbps(44100*16*2/1000), bitsPerSample(16),
    samplesPlayed(0), playedPos(0), reinitI2s(false), levelL(0.0), levelR(0.0)
{
    rdbuf = ReadBuffer::getInstance();
}

PlayAudio::~PlayAudio()
{
}

bool PlayAudio::play(const char* filename, size_t fpos, uint32_t samplesPlayed)
{
    stop();  // release previous file if the track has finished by itself
    if (decoder == nullptr) { return false; }
    FRESULT fr;
    FATFS_ASSERT_OWNER();  // core0 owns FatFs until reqBind() (see fatfs_owner.h)
    fr = f_open(&fil, (TCHAR *) filename, FA_READ);
    if (fr != FR_OK) {
        printf("ERROR: f_open %s failed (fr = %d)\r\n", filename, static_cast<int>(fr));
        return false;
    }
    setSamplesPlayed(samplesPlayed);
    // parse on core0 before binding so that core1 only reads the range to be played
    AudioDecoder::format_t fmt;
    AudioDecoder::stream_t st;
    if (!decoder->open(&fil, fpos, fmt, st)) {
        f_close(&fil);
        return false;
    }
    if (!st.resumed) { setSamplesPlayed(0); }
    channels = fmt.channels;
    bitRateKbps = fmt.bitRateKbps;
    bitsPerSample = fmt.bitsPerSample;
    if (sampFreq != fmt.sampFreq) { reinitI2s = true; }  // stays requested even if this play() fails later
    sampFreq = fmt.sampFreq;
    eodPos = st.eodPos;

    rdbuf->reqBind(&fil, st.startPos, st.eodPos);
    ring->reset(st.startPos);
    inputWait = false;
    ringWarning = false;
    accum[0] = 0;
    accum[1] = 0;
    accumCount = 0;
    { uint32_t save = spin_lock_blocking(spin_lock); playedPos = st.startPos; spin_unlock(spin_lock, save); }
    prime();  // decode ahead before the I2S IRQ starts reading the ring
    bound = true;
    decodeEnabled = true;
    if (rdbuf->isError() && rdbuf->getLeft() == 0 && ring->level() == 0) {  // failed at the beginning
        stop();
        return false;
    }

    if (reinitI2s) {
        audio_codec_dac_enable(false);
        i2s_setup(sampFreq, ap);
        reinitI2s = false;
        sleep_ms(100);
        audio_codec_dac_enable(true);
    }

    playGen = playGen + 1;  // i2sFill() fades the new track in from silence
    playing = true;
    paused = false;
    return true;
}

void PlayAudio::pause(bool flg)
{
    paused = flg;
}

// not to be called from the IRQs because it waits for them and core1
void PlayAudio::stop()
{
    // stop playing at first, i2sFill() fades out with the data already in the ring
    playing = false;
    paused = false;

    if (bound) {
        waitSilent();
        // the IRQs run on this core, so they are never in the middle of a call here:
        // the decode IRQ doesn't touch decoder/rdbuf/ring any more once decodeEnabled is false,
        // the I2S IRQ doesn't read the ring once bound is false
        decodeEnabled = false;
        bound = false;
        // it takes some time to stop ReadBuffer due to secondary buffer
        rdbuf->reqUnbind();  // core1 hands FatFs back to core0 at the latest here
        FATFS_ASSERT_OWNER();
        decoder->close();
        f_close(&fil);
    }
}

bool PlayAudio::seek(uint32_t ms)
{
    if (!bound || decoder == nullptr) { return false; }
    seeking = true;  // fade out like pause
    waitSilent();
    decodeEnabled = false;
    bound = false;  // i2sFill() outputs silence and restarts the fader: fades in after the seek
    rdbuf->reqUnbind();
    FATFS_ASSERT_OWNER();
    size_t pos;
    uint32_t samples;
    bool ok = decoder->seek(ms, &pos, &samples);
    if (!ok) {  // stay where we are
        uint32_t save = spin_lock_blocking(spin_lock);
        pos = playedPos;
        samples = samplesPlayed;
        spin_unlock(spin_lock, save);
    }
    rdbuf->reqBind(&fil, pos, eodPos);
    ring->reset(pos);
    inputWait = false;
    ringWarning = false;
    {
        uint32_t save = spin_lock_blocking(spin_lock);
        playedPos = pos;
        samplesPlayed = samples;
        spin_unlock(spin_lock, save);
    }
    prime();
    bound = true;
    decodeEnabled = true;
    seeking = false;
    return ok;
}

// length of fades: about 3 ms, at least 64 frames, at most one I2S buffer
uint32_t PlayAudio::rampFrames() const
{
    uint32_t frames = sampFreq * 3 / 1000;
    if (frames < 64) { frames = 64; }
    if (frames > static_cast<uint32_t>(SAMPLES_PER_BUFFER)) { frames = SAMPLES_PER_BUFFER; }
    return frames;
}

// thread context: wait until i2sFill() has faded out (the fade is produced within the next i2sFill() call)
// bounded: two I2S buffer periods + 10 ms, in case i2sFill() isn't called (e.g. another codec is selected)
void PlayAudio::waitSilent()
{
    uint32_t periodMs = (sampFreq > 0) ? SAMPLES_PER_BUFFER * 1000 / sampFreq + 1 : 100;
    absolute_time_t until = make_timeout_time_ms(periodMs * 2 + 10);
    while (!isrSilent && !time_reached(until)) {
        best_effort_wfe_or_timeout(until);  // woken by the I2S DMA interrupt
    }
}

// called from i2sFill() (ISR) at the end of stream instead of stop()
// resources are released by stop() or next play() from thread context
void PlayAudio::finish()
{
    playing = false;
    paused = false;
}

bool PlayAudio::isPlaying()
{
    return playing;
}

bool PlayAudio::isPaused()
{
    return paused;
}

uint32_t PlayAudio::totalMillis()
{
    if (decoder == nullptr) { return 1; }
    return std::max(decoder->totalMillis(), elapsedMillis());
}

uint16_t PlayAudio::getU16LE(const char* ptr)
{
    return ((uint16_t) ptr[1] << 8) + ((uint16_t) ptr[0]);
}

uint32_t PlayAudio::getU32LE(const char* ptr)
{
    return ((uint32_t) ptr[3] << 24) + ((uint32_t) ptr[2] << 16) + ((uint32_t) ptr[1] << 8) + ((uint32_t) ptr[0]);
}

uint32_t PlayAudio::getU28BE(const char* ptr)
{
    return (((uint32_t) ptr[0] & 0x7f) << 21) + (((uint32_t) ptr[1] & 0x7f) << 14) + (((uint32_t) ptr[2] & 0x7f) << 7) + (((uint32_t) ptr[3] & 0x7f));
}

float PlayAudio::convLevelCurve(uint32_t levelInt) // assume 0 <= level <= 32768
{
    int i;
    for (i = 0; i < 101; i++) {
        if (levelInt*2 < static_cast<uint32_t>(vol_table[i])) { break; }
    }
    return (float) i / 100.0;
}

void PlayAudio::setSamplesPlayed(uint32_t value)
{
    uint32_t save = spin_lock_blocking(spin_lock);
    samplesPlayed = value;
    spin_unlock(spin_lock, save);
}

uint32_t PlayAudio::getSamplesPlayed()
{
    uint32_t save = spin_lock_blocking(spin_lock);
    uint32_t value = samplesPlayed;
    spin_unlock(spin_lock, save);
    return value;
}

void PlayAudio::setLevelInt(uint32_t levelIntL, uint32_t levelIntR)
{
    uint32_t save;
    // Level conversion with slow level down
    const float MaxLevelDown = 0.02;

    float levelL_nxt = convLevelCurve(levelIntL);
    save = spin_lock_blocking(spin_lock);
    if (levelL - MaxLevelDown > levelL_nxt) {
        levelL -= MaxLevelDown;
    } else {
        levelL = levelL_nxt;
    }
    spin_unlock(spin_lock, save);

    float levelR_nxt = convLevelCurve(levelIntR);
    save = spin_lock_blocking(spin_lock);
    if (levelR - MaxLevelDown > levelR_nxt) {
        levelR -= MaxLevelDown;
    } else {
        levelR = levelR_nxt;
    }
    spin_unlock(spin_lock, save);
}

// one full I2S buffer of silence
void PlayAudio::outputSilence()
{
    if (ap == nullptr) { return; }

    audio_buffer_t* buffer;
    if ((buffer = take_audio_buffer(ap, false)) == nullptr) { return; }

    int32_t* samples = (int32_t *) buffer->buffer->bytes;
    buffer->sample_count = buffer->max_sample_count;
    for (uint32_t i = 0; i < buffer->sample_count; i++) {
        samples[i*2+0] = DAC_ZERO;
        samples[i*2+1] = DAC_ZERO;
    }
    give_audio_buffer(ap, buffer);
    levelL = 0.0;
    levelR = 0.0;
    isrSilent = true;
}

// I2S IRQ: mute while stopped, paused, seeking or while the ring runs low (decoder or SD card too slow)
bool PlayAudio::isMuteCondition()
{
    if (!playing || paused || seeking) { return true; }
    if (!ringWarning && !ring->isEnd() && ring->level() < RING_LOW_FRAMES) {
        ringWarning = true;  // fade out with what is left in the ring
        // no printf here: this is the I2S DMA IRQ. The main loop logs the count
        ringUnderrunCount = ringUnderrunCount + 1;
    } else if (ringWarning && (ring->isEnd() || ring->full())) {  // fade in again once the ring is full
        ringWarning = false;
    }
    return ringWarning;
}

// I2S DMA IRQ: next I2S buffer from the ring (no decoding here)
void PlayAudio::i2sFill()
{
    if (ap == nullptr) { return; }

    // the ring may only be read while bound (stop() clears it after the fade-out)
    if (!bound) {
        fader.restart();
        outputSilence();
        return;
    }
    if (isrPlayGen != playGen) {  // new play(): fade in from silence
        isrPlayGen = playGen;
        fader.restart();
    }

    const bool active = !isMuteCondition();  // playing, not paused, ring not low
    const uint32_t level = ring->level();
    const bool end = ring->isEnd();  // level is all that is left of the track
    const uint32_t avail = std::min(level, static_cast<uint32_t>(SAMPLES_PER_BUFFER));
    if (!fader.begin(active, vol_table[volume], avail, end, level, rampFrames())) {
        outputSilence();  // muted, paused, stopped or at the end: consume nothing
        requestDecode();
        return;
    }

    audio_buffer_t* buffer;
    if ((buffer = take_audio_buffer(ap, false)) == nullptr) { return; }

    int32_t* samples = reinterpret_cast<int32_t*>(buffer->buffer->bytes);
    ring_t::Reader rd = ring->reader();
    const uint32_t maxCount = std::min(avail, buffer->max_sample_count);
    uint32_t n;  // frames consumed
    int32_t gain;
    for (n = 0; n < maxCount && fader.next(n, gain); n++) {
        const int32_t* frame = rd.next();
        for (int j = 0; j < 2; j++) {
            const int32_t s = frame[j];
            // gain is vol_table[volume] except during a fade: unchanged result (bit-perfect at volume 100)
            // + DAC_ZERO wraps INT32_MAX to INT32_MIN like it always did (two's complement, no UB)
            samples[n*2+j] = static_cast<int32_t>(static_cast<uint32_t>(GainRamp::apply(s, gain)) + DAC_ZERO);
            accum[j] += (s/65536) * (s/65536) / 32768 * 44100 / sampFreq;  // normalized to 44100 Hz's level
        }
        accumCount++;
    }
    buffer->sample_count = n;
    if (fader.padToFull()) {  // faded out within this buffer: silence for the rest
        for (uint32_t i = n; i < buffer->max_sample_count; i++) {
            samples[i*2+0] = DAC_ZERO;
            samples[i*2+1] = DAC_ZERO;
        }
        buffer->sample_count = buffer->max_sample_count;
    }
    give_audio_buffer(ap, buffer);
    isrSilent = fader.silent();
    ring->consume(n);
    {
        uint32_t save = spin_lock_blocking(spin_lock);
        samplesPlayed += n;
        playedPos = ring->position();
        spin_unlock(spin_lock, save);
    }
    if (n > 0 && accumCount >= 576 * sampFreq / 44100) {  // normalized to 44100 Hz's timing
        setLevelInt(accum[0] / n, accum[1] / n);
        accum[0] = 0;
        accum[1] = 0;
        accumCount = 0;
    }
    if (end && ring->level() == 0) { finish(); }  // not stop(): this is in ISR
    requestDecode();
}

// I2S IRQ: let the decode context refill the ring
void PlayAudio::requestDecode()
{
    if (decodeEnabled && decodeIrq >= 0 && !ring->isEnd() && ring->freeChunks() > 0) {
        irq_set_pending(static_cast<uint>(decodeIrq));
    }
}

// one decode() into the ring; false: nothing more to do now (ring full, waiting for input, end)
bool PlayAudio::decodeStep(bool inIrq)
{
    if (ring->isEnd()) { return false; }
    ring_t::Chunk* c = ring->writable();
    if (c == nullptr) { return false; }
    if (inputWait) {
        if (!rdbuf->isFilled()) { return false; }  // same hysteresis as the former instant mute
        inputWait = false;
    }
    RdbufInput in(rdbuf);
    const size_t pos = in.tell();
    uint32_t frames = 0;
    AudioDecoder::result_t r = decoder->decode(in, c->pcm, RING_CHUNK_FRAMES, &frames);
    if (frames > 0) {
        c->frames = frames;
        c->posStep = decoder->bytesPerFrame();
        c->srcPos = pos;
        c->srcEnd = in.tell();
        ring->commit();
    }
    if (r != AudioDecoder::DEC_OK) {
        ring->setEnd();  // decode error: like the end of the stream
        return false;
    }
    if (frames == 0) {
        if (in.low()) {
            inputWait = true;
            // no printf in the IRQ: the main loop logs the count. Priming (thread) waits silently
            if (inIrq) { rdbufUnderrunCount = rdbufUnderrunCount + 1; }
        }
        return false;
    }
    return true;
}

// decode context (low priority IRQ): fill the ring
void PlayAudio::decodePump()
{
    if (!decodeEnabled) { return; }
    for (uint32_t i = 0; i < RING_CHUNKS; i++) {
        if (!decodeStep(true)) { break; }
    }
}

// thread context, decodeEnabled == false: fill the ring before playing (waits for core1 if needed)
void PlayAudio::prime()
{
    absolute_time_t until = make_timeout_time_ms(500);
    while (!ring->isEnd() && ring->freeChunks() > 0 && !time_reached(until)) {
        if (!decodeStep(false)) {
            if (!inputWait) { break; }
            sleep_us(100);  // core1 is reading: the decode IRQ will continue if this times out
        }
    }
}

uint32_t PlayAudio::elapsedMillis()
{
    return static_cast<uint32_t>((static_cast<uint64_t>(getSamplesPlayed()) * 1000 / sampFreq));
}

void PlayAudio::getCurrentPosition(size_t* fpos, uint32_t* samplesPlayed)
{
    if (playing) {
        uint32_t save = spin_lock_blocking(spin_lock);
        *fpos = playedPos;
        *samplesPlayed = this->samplesPlayed;
        spin_unlock(spin_lock, save);
    } else {
        *fpos = 0;
        *samplesPlayed = 0;
    }
}

void PlayAudio::getLevel(float* levelL, float* levelR)
{
    uint32_t save = spin_lock_blocking(spin_lock);
    *levelL = this->levelL;
    *levelR = this->levelR;
    spin_unlock(spin_lock, save);
}

uint32_t PlayAudio::getSampFreq()
{
    return sampFreq;
}

uint16_t PlayAudio::getBitsPerSample()
{
    return bitsPerSample;
}
