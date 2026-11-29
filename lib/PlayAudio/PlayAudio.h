/*------------------------------------------------------/
/ Copyright (c) 2021, Elehobica
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#pragma once

#include "hardware/sync.h"

#include "ff.h"
#include "AudioDecoder.h"
#include "GainRamp.h"
#include "i2s_audio_init.h"
#include "PcmRing.h"

class ReadBuffer; // to avoid inter-lock

//=================================
// Interface of PlayAudio Class
//=================================
// Playback engine shared by all codecs; a codec is an AudioDecoder (PlayWav: WavDecoder).
//
// Contexts, all on core0 (core1 only reads files into ReadBuffer):
//   thread:  UI calls (play, pause, stop, seek, getters)
//   decode:  decodePump(), a low priority software interrupt (audio_codec.cpp) requested by the
//            I2S DMA IRQ whenever the PCM ring has room. Decodes ReadBuffer -> ring. No FatFs.
//   I2S:     i2sFill() in the I2S DMA IRQ (higher priority, preempts decode). Copies ring -> I2S
//            buffer with volume, fades and the level meter. Decodes nothing.
// The thread enables/disables the decode context with decodeEnabled and only touches the decoder,
// ReadBuffer and the ring while it is disabled (the decode IRQ can't be in the middle of a call
// then: it preempts the thread completely on the same core). The I2S IRQ reads the ring only while
// 'bound' is set.
class PlayAudio
{
public:
    typedef enum {
        AUDIO_CODEC_NONE = 0,
        AUDIO_CODEC_WAV
    } audio_codec_t;
    static constexpr int RDBUF_SIZE = SAMPLES_PER_BUFFER * 8;  // 4 (16bit), 6 (24bit), 8 (32bit)
    static constexpr int RDBUF_THRESHOLD = RDBUF_SIZE / 4;
    // PCM ring: 3 chunks of one MP3 frame (1152 frames), 78 ms at 44.1 kHz, 27 KB
    static constexpr uint32_t RING_CHUNK_FRAMES = AudioDecoder::MAX_FRAMES_PER_DECODE;
    static constexpr uint32_t RING_CHUNKS = 3;
    // below this (and not at the end of the stream) the I2S IRQ fades out: one buffer to play plus one to fade with
    static constexpr uint32_t RING_LOW_FRAMES = SAMPLES_PER_BUFFER * 2;
    typedef PcmRing<RING_CHUNK_FRAMES, RING_CHUNKS> ring_t;
    static void initialize();
    static void finalize();
    static void setDecodeIrq(int irqNum);  // software IRQ that runs decodePump() (-1: none)
    static void volumeUp();
    static void volumeDown();
    static void setVolume(uint8_t value);
    static uint8_t getVolume();
    static uint32_t getRdbufUnderrunCount();  // times the decoder had to wait for ReadBuffer (core1)
    static uint32_t getRingUnderrunCount();   // times the I2S IRQ faded out because the PCM ring ran low
    PlayAudio();
    virtual ~PlayAudio();
    virtual bool play(const char* filename, size_t fpos = 0, uint32_t samplesPlayed = 0);  // false: not playable (UI skips it)
    void pause(bool flg = true);
    void stop();
    bool seek(uint32_t ms);  // thread context: fade out, restart at ms, fade in (paused stays paused)
    bool isPlaying();
    bool isPaused();
    uint32_t elapsedMillis();
    virtual uint32_t totalMillis();
    virtual void getCurrentPosition(size_t* fpos, uint32_t* samplesPlayed);
    void getLevel(float* levelL, float* levelR);
    uint32_t getSampFreq();
    uint16_t getBitsPerSample();
    void i2sFill();      // I2S DMA IRQ
    void decodePump();   // decode context
protected:
    static spin_lock_t* spin_lock;
    static audio_buffer_pool_t* ap;
    static uint8_t volume;
    static const int32_t vol_table[101];
    static volatile uint32_t rdbufUnderrunCount;  // incremented in the decode context
    static volatile uint32_t ringUnderrunCount;   // incremented by isMuteCondition() (I2S IRQ)
    static int decodeIrq;
    static ring_t* ring;
    AudioDecoder* decoder;  // nullptr: no codec (PlayNone)
    FIL fil;
    size_t eodPos;
    volatile bool bound;  // fil is open, bound to rdbuf and the ring is valid; written in thread context, i2sFill() reads the ring only while set
    volatile bool decodeEnabled;  // decodePump() may use decoder, rdbuf and the ring (producer side)
    volatile bool playing;  // shared with i2sFill() in I2S DMA ISR
    volatile bool paused;
    volatile bool seeking;  // seek(): fade out like pause
    volatile bool ringWarning;  // i2sFill() only: muted because the ring ran low
    bool inputWait;  // decode context: waiting for ReadBuffer to be filled again
    volatile uint32_t playGen;  // incremented by play(): i2sFill() starts the new track from silence
    volatile bool isrSilent;  // i2sFill(): output is silent (gain 0, no fade in progress)
    uint32_t isrPlayGen;  // i2sFill() only
    Fader fader;  // i2sFill() only
    uint32_t accum[2];  // i2sFill() only: level meter
    uint32_t accumCount;
    uint16_t channels;
    uint32_t sampFreq;
    uint16_t bitRateKbps;
    uint16_t bitsPerSample;
    uint32_t samplesPlayed;  // spin_lock
    size_t playedPos;        // spin_lock: stream position of the next frame to play
    bool reinitI2s;
    float levelL;
    float levelR;
    ReadBuffer* rdbuf; // Read buffer for Audio codec stream
    void setDecoder(AudioDecoder* dec) { decoder = dec; }
    uint16_t getU16LE(const char* ptr);
    uint32_t getU32LE(const char* ptr);
    uint32_t getU28BE(const char* ptr);
    void setSamplesPlayed(uint32_t value);
    uint32_t getSamplesPlayed();
    void setLevelInt(uint32_t levelIntL, uint32_t levelIntR);
    void finish();
    uint32_t rampFrames() const;
    void waitSilent();
    void outputSilence();
    bool decodeStep(bool inIrq);
    void prime();
    void requestDecode();
    bool isMuteCondition();
private:
    float convLevelCurve(uint32_t levelInt);
};
