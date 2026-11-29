/*------------------------------------------------------/
/ Copyright (c) 2026, first254899
/ Released under the BSD-2-Clause
/ refer to https://opensource.org/licenses/BSD-2-Clause
/------------------------------------------------------*/

#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

//=================================
// PcmRing: decoded PCM between the decode context (producer) and the I2S DMA IRQ (consumer)
//=================================
// Single producer, single consumer, lock free. Holds NUM_CHUNKS chunks of up to CHUNK_FRAMES stereo
// S32 frames; each chunk is one decode() output and carries the stream positions it came from,
// so the consumer knows the position of the frame being played (resume) without asking the decoder.
// reset() only while neither side uses the ring.
template <uint32_t CHUNK_FRAMES, uint32_t NUM_CHUNKS>
class PcmRing
{
public:
    struct Chunk {
        uint32_t frames;    // valid frames in pcm
        uint32_t posStep;   // stream bytes per frame (0: only srcPos/srcEnd are exact)
        size_t srcPos;      // stream position of the first frame
        size_t srcEnd;      // stream position after the last frame
        int32_t pcm[CHUNK_FRAMES * 2];
    };
    static constexpr uint32_t CAPACITY_FRAMES = CHUNK_FRAMES * NUM_CHUNKS;

    void reset(size_t pos)
    {
        wr.store(0, std::memory_order_relaxed);
        rd.store(0, std::memory_order_relaxed);
        rdOff = 0;
        lastPos = pos;
        committed.store(0, std::memory_order_relaxed);
        consumed = 0;
        end.store(false, std::memory_order_release);
    }

    // ---- producer ----
    // chunk to decode into, nullptr if the ring is full
    Chunk* writable()
    {
        const uint32_t w = wr.load(std::memory_order_relaxed);
        if (w - rd.load(std::memory_order_acquire) >= NUM_CHUNKS) { return nullptr; }
        return &chunk[w % NUM_CHUNKS];
    }
    // publish the chunk returned by writable() (frames > 0)
    void commit()
    {
        const uint32_t w = wr.load(std::memory_order_relaxed);
        Chunk& c = chunk[w % NUM_CHUNKS];
        // chunk first, then the frame count: the consumer never sees more frames than it can read
        wr.store(w + 1, std::memory_order_release);
        committed.store(committed.load(std::memory_order_relaxed) + c.frames, std::memory_order_release);
    }
    // no more chunks will be committed (end of stream or decode error)
    void setEnd() { end.store(true, std::memory_order_release); }
    uint32_t freeChunks() const { return NUM_CHUNKS - (wr.load(std::memory_order_relaxed) - rd.load(std::memory_order_acquire)); }

    // ---- consumer ----
    bool isEnd() const { return end.load(std::memory_order_acquire); }
    // frames that can be read now
    uint32_t level() const { return committed.load(std::memory_order_acquire) - consumed; }
    bool full() const { return wr.load(std::memory_order_acquire) - rd.load(std::memory_order_relaxed) >= NUM_CHUNKS; }
    // sequential reader over the readable frames (does not consume)
    class Reader {
    public:
        explicit Reader(PcmRing& r) : ring(r), c(r.rd.load(std::memory_order_relaxed)), off(r.rdOff) {}
        // next frame (L, R); only as many as level() said
        const int32_t* next()
        {
            Chunk* ch = &ring.chunk[c % NUM_CHUNKS];
            while (off >= ch->frames) { c++; off = 0; ch = &ring.chunk[c % NUM_CHUNKS]; }
            return &ch->pcm[2 * off++];
        }
    private:
        PcmRing& ring;
        uint32_t c;
        uint32_t off;
    };
    Reader reader() { return Reader(*this); }
    // frames <= level()
    void consume(uint32_t frames)
    {
        uint32_t r = rd.load(std::memory_order_relaxed);
        consumed += frames;
        while (frames > 0) {
            const Chunk& ch = chunk[r % NUM_CHUNKS];
            uint32_t n = ch.frames - rdOff;
            if (n > frames) { n = frames; }
            rdOff += n;
            frames -= n;
            if (rdOff >= ch.frames) {
                lastPos = ch.srcEnd;
                rdOff = 0;
                r++;
                rd.store(r, std::memory_order_release);  // chunk is free for the producer
            } else {
                lastPos = (ch.posStep != 0) ? ch.srcPos + static_cast<size_t>(rdOff) * ch.posStep : ch.srcPos;
            }
        }
    }
    // stream position of the next frame to be played (exact if posStep != 0, else start of its chunk)
    size_t position() const { return lastPos; }

private:
    Chunk chunk[NUM_CHUNKS];
    std::atomic<uint32_t> wr{0};   // chunks committed (producer)
    std::atomic<uint32_t> rd{0};   // chunks fully consumed (consumer)
    // frame counters, each written by one side only (plain loads/stores: no read-modify-write
    // atomics, which armv6-m (RP2040) doesn't have)
    std::atomic<uint32_t> committed{0};  // frames committed (producer)
    std::atomic<bool> end{false};
    uint32_t consumed = 0;         // frames consumed (consumer only)
    uint32_t rdOff = 0;            // consumer only
    size_t lastPos = 0;            // consumer only
};
