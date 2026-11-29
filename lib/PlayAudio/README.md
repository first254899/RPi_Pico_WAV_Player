# PlayAudio: decode pipeline

```
 SD card ──core1──> ReadBuffer ──decode IRQ──> PcmRing ──I2S DMA IRQ──> I2S buffers ──DMA/PIO──> DAC
          (FatFs)   (4.6 KB +    AudioDecoder   (3 x 1152    i2sFill(): volume,
                     8 x 3.4 KB)  ::decode()     frames,     fades, level meter
                                                  S32 L/R)
```

| context | what runs | may use |
|---|---|---|
| core1 | `ReadBuffer::fillLoop()`: reads the bound file | FatFs while it owns it (`lib/fatfs_owner`) |
| core0 thread (UI) | `play()`, `pause()`, `stop()`, `seek()`, getters; `AudioDecoder::open/seek/close` | FatFs when core0 owns it; decoder, ReadBuffer and ring only while `decodeEnabled` is false |
| core0 decode IRQ (lowest priority, a core-local software IRQ) | `PlayAudio::decodePump()` → `AudioDecoder::decode()` | decoder, ReadBuffer (consumer), ring (producer). No FatFs, no printf, no allocation |
| core0 I2S DMA IRQ (default priority, preempts the decode IRQ) | `PlayAudio::i2sFill()` | ring (consumer), fader, level meter. Decodes nothing |

* The I2S DMA IRQ requests the decode IRQ (`irq_set_pending`) whenever the ring has a free chunk.
  The decode IRQ fills every free chunk and returns. A slow decoder therefore delays the UI (the decode
  IRQ preempts it, as the decoder in the I2S IRQ did before) but never the I2S DMA.
* `play()` primes the ring (decodes 3 chunks) before playing starts, so the track starts without an
  underrun.
* Mute conditions, in the I2S IRQ: stopped, paused, seeking, or the ring is low (fewer than 2 I2S
  buffers left and not at the end of the track). The fader fades out using what is in the ring, and fades
  in again once the ring is full (hysteresis, like the former ReadBuffer instant mute). The decoder stops
  consuming while ReadBuffer is near empty (`isNearEmpty()`), until it is filled again (`isFilled()`),
  so ReadBuffer never has to insert zeros.
* Positions: each chunk carries the stream position it was decoded from and the bytes per frame
  (`AudioDecoder::bytesPerFrame()`, 0 for frame-based codecs). The I2S IRQ updates `samplesPlayed` and the
  played position together, so `getCurrentPosition()` (resume) reports the frame being played, not the
  position of the decoder, which is up to 78 ms ahead.

## AudioDecoder

`AudioDecoder.h`: `open(fp, fpos, format, stream)` (thread: parse headers and choose the range
`[startPos, eodPos)` that core1 streams), `decode(input, out, maxFrames, &frames)` (decode context: up
to `maxFrames` stereo S32 frames, `DEC_OK` / `DEC_END` / `DEC_ERROR`), `seek(ms, &pos, &samples)`
(thread, file unbound), `close()`, `totalMillis()`, `bytesPerFrame()`. The input is a `DecoderInput`
(ReadBuffer on the target, memory in host tests): `data()`, `left()`, `consume()`, `eof()`, `low()`,
`tell()`.

A codec is a `PlayAudio` subclass that owns a decoder (`PlayWav` = `PlayAudio` + `WavDecoder`).

### Adding MP3 (Set D)

* `Mp3Decoder : AudioDecoder` with libhelix-mp3: `open()` skips ID3v2, reads the first frame header (and
  Xing/VBRI for the length and seek table); `decode()` returns 0 frames with `DEC_OK` until
  `left() >= MAINBUF_SIZE` (or `eof()`), then decodes one frame (1152 frames, `MAX_FRAMES_PER_DECODE`)
  into a 16-bit buffer and widens it to S32 (`<< 16`); `bytesPerFrame()` returns 0; `seek()` maps time
  to a byte position (TOC or CBR bitrate) and resyncs on the next `decode()`.
* `PlayMp3 : PlayAudio` owning it, `AUDIO_CODEC_MP3` in `audio_codec.cpp`, `.mp3` in `UIMode::isAudioFile()`.
* The decode IRQ runs on the main stack: Helix needs about 1-2 KB of it and 24 KB of heap (allocate in
  `open()`, never in `decode()`).
* Nothing else in the pipeline changes. See `bench/helix_mp3` on `exp/helix-bench` for the cost per frame.
