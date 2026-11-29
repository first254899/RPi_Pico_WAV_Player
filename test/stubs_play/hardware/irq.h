// Host stub: one software IRQ (the decode context). irq_set_pending() latches it,
// the test runs it with stub_irq_run_pending() after each simulated I2S DMA interrupt.
#pragma once
#include <cstdint>

typedef unsigned int uint;
typedef void (*irq_handler_t)();
#define PICO_LOWEST_IRQ_PRIORITY 0xff

inline irq_handler_t stub_irq_handler = nullptr;
inline bool stub_irq_enabled = false;
inline bool stub_irq_pending = false;
inline uint32_t stub_irq_runs = 0;

static inline int user_irq_claim_unused(bool) { return 26; }
static inline void user_irq_unclaim(uint) {}
static inline void irq_set_exclusive_handler(uint, irq_handler_t h) { stub_irq_handler = h; }
static inline void irq_remove_handler(uint, irq_handler_t) { stub_irq_handler = nullptr; }
static inline void irq_set_priority(uint, uint8_t) {}
static inline void irq_set_enabled(uint, bool en) { stub_irq_enabled = en; }
static inline void irq_set_pending(uint) { stub_irq_pending = true; }
static inline void stub_irq_run_pending()
{
    while (stub_irq_pending && stub_irq_enabled && stub_irq_handler) {
        stub_irq_pending = false;
        stub_irq_runs++;
        stub_irq_handler();
    }
}
