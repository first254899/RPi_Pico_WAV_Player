// Host stub: event register (test/stubs) plus spin locks. All core0 contexts (thread, decode IRQ,
// I2S IRQ) run on the test's main thread, so the spin locks don't need to lock.
#pragma once
#include "../../stubs/hardware/sync.h"

typedef struct { int num; } spin_lock_t;
static inline int spin_lock_claim_unused(bool) { return 0; }
static inline spin_lock_t* spin_lock_init(int num) { static spin_lock_t l; l.num = num; return &l; }
static inline void spin_lock_unclaim(int) {}
static inline int spin_lock_get_num(spin_lock_t* l) { return l->num; }
static inline uint32_t spin_lock_blocking(spin_lock_t*) { return 0; }
static inline void spin_unlock(spin_lock_t*, uint32_t) {}
