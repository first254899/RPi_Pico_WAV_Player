/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#pragma once

#include <cstddef>
#include <cstdint>

#include "ff.h"

//=================================
// DecoderInput: the bound stream as seen by a decoder
//=================================
// On the target this is ReadBuffer (filled by core1). Only the decode context consumes it.
class DecoderInput
{
public:
    virtual ~DecoderInput() {}
    virtual const uint8_t* data() = 0;        // next unconsumed bytes, left() of them are valid
    virtual size_t left() = 0;
    virtual void consume(size_t bytes) = 0;   // bytes <= left(); data() and left() may change (refill)
    virtual bool eof() = 0;                   // everything till the end of the stream is in data()
    virtual bool low() = 0;                   // about to run dry: don't consume more now (it would be zero filled)
    virtual size_t tell() = 0;                // stream (file) position of data()
};

//=================================
// AudioDecoder: neutral decoder interface (WAV now, MP3 next)
//=================================
// Contexts (see PlayAudio.h):
//   open(), seek(), close(): thread context on core0 while core0 owns FatFs (file not bound to ReadBuffer)
//   decode(): decode context (low priority IRQ on core0, or thread context while decoding is disabled);
//             never calls FatFs, never prints, never allocates
// Output: interleaved stereo S32 frames (L, R; mono is duplicated) before volume/fades,
// which PlayAudio applies while copying to I2S.
class AudioDecoder
{
public:
    typedef enum {
        DEC_OK = 0,   // frames (possibly 0: needs more input, try later)
        DEC_END,      // end of stream (the frames of this call are the last ones)
        DEC_ERROR     // stream is broken: treated as the end of stream
    } result_t;
    typedef struct {
        uint32_t sampFreq;
        uint16_t channels;
        uint16_t bitsPerSample;   // shown on the LCD (16 for compressed formats)
        uint16_t bitRateKbps;
    } format_t;
    typedef struct {
        size_t startPos;  // stream range to bind to ReadBuffer: [startPos, eodPos)
        size_t eodPos;
        bool resumed;     // false: fpos was not usable, playing from the start (samplesPlayed = 0)
    } stream_t;
    // largest number of frames decode() ever needs to produce in one call (one MPEG-1 Layer III frame)
    static constexpr uint32_t MAX_FRAMES_PER_DECODE = 1152;

    virtual ~AudioDecoder() {}
    // parse the headers of fp and decide the range to bind.
    // fpos != 0: resume at that stream position (a value reported by PlayAudio::getCurrentPosition())
    // false: not playable (UI skips the file)
    virtual bool open(FIL* fp, size_t fpos, format_t& fmt, stream_t& st) = 0;
    // up to maxFrames (>= MAX_FRAMES_PER_DECODE) frames into out; *frames: frames produced
    virtual result_t decode(DecoderInput& in, int32_t* out, uint32_t maxFrames, uint32_t* frames) = 0;
    // input bytes per output frame when it is constant (PCM): positions inside one decode() output are exact.
    // 0: positions are only exact at the start of a decode() output (frame based codecs)
    virtual uint32_t bytesPerFrame() const = 0;
    // position to restart at for time ms (the file is unbound, decoding stopped, core0 owns FatFs).
    // *pos: stream position in [startPos, eodPos), *samples: sample number at pos.
    // The decoder treats the next decode() as a discontinuity (e.g. MP3 drops its bit reservoir)
    virtual bool seek(uint32_t ms, size_t* pos, uint32_t* samples) = 0;
    // after the file has been unbound, before f_close()
    virtual void close() = 0;
    // length of the stream (0 if unknown)
    virtual uint32_t totalMillis() = 0;
};
