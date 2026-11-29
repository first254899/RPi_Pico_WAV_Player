// Host stub of the pico_audio buffer pool: the test provides take/give and collects the output
#pragma once
#include <cstdint>

#define PICO_AUDIO_I2S_BUFFER_SAMPLE_LENGTH 576u

typedef struct { uint8_t* bytes; uint32_t size; } mem_buffer_t;
typedef struct audio_buffer {
    mem_buffer_t* buffer;
    uint32_t sample_count;
    uint32_t max_sample_count;
} audio_buffer_t;
typedef struct audio_buffer_pool { int dummy; } audio_buffer_pool_t;

audio_buffer_t* take_audio_buffer(audio_buffer_pool_t* ap, bool block);
void give_audio_buffer(audio_buffer_pool_t* ap, audio_buffer_t* buffer);
