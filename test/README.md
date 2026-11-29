# Host-side unit tests

Runs on the development PC (no Pico SDK, no hardware).

```
cmake -S test -B build-test
cmake --build build-test
ctest --test-dir build-test --output-on-failure
```

* `test_wav_parser`: RIFF/WAVE header parser (`lib/PlayAudio/WavParser.*`) against synthetic files
  (PCM 16/24/32, WAVE_FORMAT_EXTENSIBLE PCM/float, IEEE float, odd-sized and large chunks before `data`,
  `data` size 0 / 0xFFFFFFFF, wrapping chunk sizes, truncated and broken headers, I/O errors)
  and the float to S32 conversion used by the decoder.
* `test_read_buffer`: core0/core1 streaming protocol of `lib/PlayAudio/ReadBuffer.*`, built unmodified against
  `test/stubs` (pico queue, multicore as `std::thread`, FatFs subset with fault injection).
  Short files, data ending before EOF, resume near the end, read/seek errors, random stop/restart, seek, slow card.
  Core1 must sleep (`__wfe`) while idle: the stub's `__sev`/`__wfe` emulate the event register without timeout,
  so a lost wakeup hangs, and idle CPU time is measured.
  A watchdog turns a hang into a failure.
  FatFs ownership (`lib/fatfs_owner`): `FATFS_ASSERT_OWNER()` is on and a violation aborts
  (`test/fatfs_owner_stub.c`, `get_core_num()` is 1 on the core1 thread); the test checks that core1 holds FatFs
  while it streams, gives it back before core0 sees the end of data and on unbind.
  Zero insertion on underrun is counted (`getZeroFillCount()`) instead of printed from the ISR.

* `test_lcd_text`: UTF-8 file names and tags to LCD font text (`lib/LcdElementBox/lcd_text.*`): Thai with
  vowel/tone marks, CJK, emoji, combining/zero-width characters, invalid UTF-8, CP932 bytes, bounded output, fuzz.

* `test_gain_ramp`: fades (`lib/PlayAudio/GainRamp.h`): ramp math (exact length/end value, monotonic, linear,
  unity bit-exact) and a model of the fader in `PlayAudio::i2sFill()` (formerly `PlayWav::decode()`) buffer by buffer: play start, pause/unpause, stop, track end
  (gain 0 on the last frame, no read past the end), underrun entry/recovery, volume changes, random sequences.

* `test_tag_read`: `src/TagRead.*` against the FatFs stub: ID3v2.2/2.3/2.4 tags, every error exit of the frame
  parser (short header/data reads, 0xFF frame id, unsupported flags), RIFF `id3 ` and `LIST INFO` chunks, a WAV
  shorter than an ID3v1 block, 200 reloads. LeakSanitizer fails the run on any leak.

* `test_file_menu`: `lib/file_menu/file_menu_FatFs.c` (built as C, unmodified) against an in-memory directory tree
  (`test/stubs_c`): UTF-8 names and their order, bounded name copies, extension match, `f_opendir` failure in
  `file_menu_ch_dir()`, `f_readdir` errors (counting and lookup), out of memory in each allocation, leaks.

* `test_playback`: WAV playback end to end: `lib/PlayAudio` (PlayAudio, PlayWav/WavDecoder, ReadBuffer with core1 as a
  thread, audio_codec with the decode IRQ) with simulated I2S DMA and decode interrupts (`test/playback_sim.h`,
  `test/stubs_play`), 10 files (PCM 16/24/32 bit, float, mono/stereo, 8 to 192 kHz, trailing chunks, 3 and 300
  frame files) x 9 scenarios (play at volume 100 and 65, pause/resume, stop, resume from the reported position,
  bad resume position, volume change, track change, pause then stop). Everything the I2S DMA would play is hashed.
  The same test source builds against the code before the decode refactor (`test/make_playback_golden.sh <commit>`)
  to make the goldens in `test/golden`:
  * `playback_wav_rdbuf8.txt`: the old code with an 8x larger ReadBuffer. Must match in all 90 scenarios, bit for bit
    (including fades, silence, samples played and resume positions): same algorithm.
  * `playback_wav.txt`: the old code as it was. Matches in 71 of 90; the 19 in `playback_wav_expected_diffs.txt`
    differ (and nothing else may) because the old decoder only saw ReadBuffer's 4.6 KB (at most 576 frames of
    32-bit stereo, and at the end of a track sometimes only the last 59 frames) when a fade started, so it made the
    fade shorter, or it started the end fade in the last buffer and didn't pad that buffer with silence. With the
    PCM ring the data is always there: end-of-track and pause/stop fades have their full length (about 3 ms) and
    the last buffer of a track is padded to a full buffer of silence. Up to that fade the outputs are identical,
    and the 8x run shows that the buffer size is the only cause.
  To keep the result independent of thread timing the test waits for core1 to fill ReadBuffer before each simulated
  interrupt, and it ends events (pause, stop, ...) exactly at a frame position by limiting the I2S buffer size.
  `PLAYBACK_DUMP=<file>/<scenario>` writes that output to `playback_dump.txt`.
* `test_decoder`: `PcmRing` (order, level, wrap-around, positions), `WavDecoder::convert()` for every format against
  a reference conversion, `WavDecoder` open/resume/seek/decode on a memory `DecoderInput` (stops when the input is
  low, drops a partial last frame), `PlayAudio::seek()` (position, samples, fade in, paused), a slow card in real
  time (the ring runs low: every entry into silence and exit from it is a fade, ReadBuffer never inserts zeros,
  every frame is played once in order) and `PlayNone`.

`test_tag_read` and `test_file_menu` also run with the FatFs owner check on (single thread: core0).

All are built with AddressSanitizer and UndefinedBehaviorSanitizer.
