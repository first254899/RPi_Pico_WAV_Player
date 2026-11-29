/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#pragma once

#include "AudioDecoder.h"
#include "WavParser.h"

//=================================
// WavDecoder: PCM 16/24/32 bit and IEEE float 32 bit WAV on AudioDecoder
//=================================
class WavDecoder : public AudioDecoder
{
public:
    bool open(FIL* fp, size_t fpos, format_t& fmt, stream_t& st) override;
    result_t decode(DecoderInput& in, int32_t* out, uint32_t maxFrames, uint32_t* frames) override;
    uint32_t bytesPerFrame() const override { return blockBytes; }
    bool seek(uint32_t ms, size_t* pos, uint32_t* samples) override;
    void close() override {}
    uint32_t totalMillis() override;
    // frames of WAV samples (format, bits, channels as parsed) to S32 stereo; mono is duplicated
    static void convert(const uint8_t* buf, uint32_t frames, uint16_t format, uint16_t bitsPerSample,
                        uint16_t channels, uint16_t blockBytes, int32_t* out);
private:
    uint16_t format = WavParser::FMT_PCM;
    uint16_t channels = 2;
    uint16_t bitsPerSample = 16;
    uint16_t blockBytes = 4;
    uint32_t sampFreq = 44100;
    uint32_t dataPos = 0;
    uint32_t dataSize = 0;
};
