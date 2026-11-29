/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#include "WavDecoder.h"

#include <algorithm>
#include <cstdio>

#include "fatfs_owner.h"

namespace {

// WavSource on FatFs (core0 only, while the file is not bound to ReadBuffer)
class FatFsWavSource : public WavSource
{
public:
    explicit FatFsWavSource(FIL* fp) : fp(fp) {}
    uint64_t size() override { return static_cast<uint64_t>(f_size(fp)); }
    bool readAt(uint64_t pos, void* buf, size_t len) override
    {
        FATFS_ASSERT_OWNER();
        if (f_lseek(fp, static_cast<FSIZE_t>(pos)) != FR_OK) { return false; }
        UINT br;
        if (f_read(fp, buf, static_cast<UINT>(len), &br) != FR_OK) { return false; }
        return br == len;
    }
private:
    FIL* fp;
};

inline uint32_t u8(const uint8_t* p, int i) { return static_cast<uint32_t>(p[i]); }

}  // namespace

bool WavDecoder::open(FIL* fp, size_t fpos, format_t& fmt, stream_t& st)
{
    FatFsWavSource src(fp);
    WavParser::info_t info;
    WavParser::result_t result = WavParser::parse(src, info);
    if (result != WavParser::RESULT_OK) {
        printf("WAV: skip, %s\r\n", WavParser::resultStr(result));
        return false;
    }
    format        = info.format;
    channels      = info.channels;
    bitsPerSample = info.bitsPerSample;
    blockBytes    = info.blockAlign;
    sampFreq      = info.sampFreq;
    dataPos       = info.dataPos;
    dataSize      = info.dataSize;

    fmt.sampFreq      = info.sampFreq;
    fmt.channels      = info.channels;
    fmt.bitsPerSample = info.bitsPerSample;
    fmt.bitRateKbps   = static_cast<uint16_t>(info.bytesPerSec * 8 / 1000);

    st.startPos = info.dataPos;
    st.eodPos = info.dataPos + info.dataSize;
    st.resumed = true;
    if (fpos != 0) {  // resume
        if (fpos >= st.startPos && fpos < st.eodPos) {
            st.startPos = fpos - (fpos - info.dataPos) % blockBytes;  // align to frame
        } else {
            printf("WAV: resume position out of data, play from the beginning\r\n");
            st.resumed = false;
        }
    }
    return true;
}

// the same conversion as the former PlayWav::decode() (bit for bit), one format per loop
void WavDecoder::convert(const uint8_t* buf, uint32_t frames, uint16_t format, uint16_t bitsPerSample,
                         uint16_t channels, uint16_t blockBytes, int32_t* out)
{
    const int step = (channels == 2) ? bitsPerSample / 8 : 0;  // byte offset of the right channel
    switch ((format << 8) | bitsPerSample) {
        case ((WavParser::FMT_PCM << 8) | 16):
            for (uint32_t n = 0; n < frames; n++, buf += blockBytes) {
                for (int j = 0; j < 2; j++) {
                    const uint8_t* b = buf + j * step;
                    *out++ = static_cast<int32_t>((u8(b, 1) << 24) | (u8(b, 0) << 16));
                }
            }
            break;
        case ((WavParser::FMT_PCM << 8) | 24):
            for (uint32_t n = 0; n < frames; n++, buf += blockBytes) {
                for (int j = 0; j < 2; j++) {
                    const uint8_t* b = buf + j * step;
                    *out++ = static_cast<int32_t>((u8(b, 2) << 24) | (u8(b, 1) << 16) | (u8(b, 0) << 8));
                }
            }
            break;
        case ((WavParser::FMT_PCM << 8) | 32):
            for (uint32_t n = 0; n < frames; n++, buf += blockBytes) {
                for (int j = 0; j < 2; j++) {
                    const uint8_t* b = buf + j * step;
                    *out++ = static_cast<int32_t>((u8(b, 3) << 24) | (u8(b, 2) << 16) | (u8(b, 1) << 8) | u8(b, 0));
                }
            }
            break;
        case ((WavParser::FMT_FLOAT << 8) | 32):
            for (uint32_t n = 0; n < frames; n++, buf += blockBytes) {
                for (int j = 0; j < 2; j++) {
                    const uint8_t* b = buf + j * step;
                    *out++ = wavFloatToS32((u8(b, 3) << 24) | (u8(b, 2) << 16) | (u8(b, 1) << 8) | u8(b, 0));
                }
            }
            break;
        default:  // not reached: refused by WavParser
            for (uint32_t n = 0; n < frames * 2; n++) { *out++ = 0; }
            break;
    }
}

AudioDecoder::result_t WavDecoder::decode(DecoderInput& in, int32_t* out, uint32_t maxFrames, uint32_t* frames)
{
    uint32_t n = 0;
    while (n < maxFrames) {
        const uint32_t avail = static_cast<uint32_t>(in.left() / blockBytes);
        if (avail == 0) { break; }   // end of stream (a partial last frame is dropped) or waiting for input
        if (in.low()) { break; }     // ReadBuffer would insert zeros: wait for core1
        const uint32_t k = std::min(avail, maxFrames - n);
        convert(in.data(), k, format, bitsPerSample, channels, blockBytes, out + 2 * n);
        in.consume(static_cast<size_t>(k) * blockBytes);
        n += k;
    }
    *frames = n;
    return (in.eof() && in.left() < blockBytes) ? DEC_END : DEC_OK;
}

bool WavDecoder::seek(uint32_t ms, size_t* pos, uint32_t* samples)
{
    const uint32_t totalFrames = dataSize / blockBytes;
    uint64_t frame = static_cast<uint64_t>(ms) * sampFreq / 1000;
    if (totalFrames == 0) { return false; }
    if (frame >= totalFrames) { frame = totalFrames - 1; }
    *pos = dataPos + static_cast<size_t>(frame) * blockBytes;
    *samples = static_cast<uint32_t>(frame);
    return true;
}

uint32_t WavDecoder::totalMillis()
{
    return static_cast<uint32_t>(static_cast<uint64_t>(dataSize) * 1000 / (sampFreq * channels * bitsPerSample / 8));
}
