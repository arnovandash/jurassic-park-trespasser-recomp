/* Sampling profile of the guest's main thread on the 64-bit host. A host thread reads, every 5 ms, which lifted function the
 * guest runs (g_cur_func, kept by the lifted code), the import it is in and who holds the machine; nothing is charged to the
 * guest thread for it. On Windows the thread is also held for a moment (SuspendThread) to read its native instruction pointer
 * and stack: host functions inside imports, and the lifted functions on the stack (inclusive). JPT_GUEST_PROFILE picks how
 * often: off, light (the default: one held sample in ten, fewer while holds run long) or detailed (every sample).
 * Logged every 10 s and, for gameplay and the session, when the run ends. */
#ifndef JPT_LINUX_GUEST_PROFILE_H
#define JPT_LINUX_GUEST_PROFILE_H

#include <stddef.h>
#include <stdint.h>

#define LX_PROFILE_TICK_MS 5
#define LX_PROFILE_LIGHT_EVERY 10u
#define LX_PROFILE_EVERY_MAX 200u
#define LX_PROFILE_LONG_HOLD_NS 1000000.0
#define LX_PROFILE_FAST_HOLD_NS 200000.0
#define LX_PROFILE_FAST_STREAK 50u
#define LX_PROFILE_FAIL_LIMIT 16u
#define LX_PROFILE_SLOW_FRAME_NS 25000000LL

typedef enum { LX_PROFILE_OFF, LX_PROFILE_LIGHT, LX_PROFILE_DETAILED } lx_profile_mode_t;
/* off/0, light/1, detailed/full/2 in any case; unset or empty: light; -1 for anything else. */
int lx_profile_mode_parse(const char* value);
/* The mode the next lx_profile_start uses instead of JPT_GUEST_PROFILE; -1 reads the variable again. */
void lx_profile_force_mode(int mode);

/* How often the thread is held: one tick in `every`; a hold of LX_PROFILE_LONG_HOLD_NS or more doubles it (at most
 * LX_PROFILE_EVERY_MAX), LX_PROFILE_FAST_STREAK short holds in a row halve it back towards the base, and
 * LX_PROFILE_FAIL_LIMIT failed reads in a row stop holding (every 0). */
typedef struct {
    unsigned every, base, tick, fast, fails, backoffs;
} lx_profile_pace_t;
void lx_profile_pace_init(lx_profile_pace_t* p, unsigned base);
int lx_profile_pace_due(lx_profile_pace_t* p);
/* Returns 1 when the hold backed the pace off. */
int lx_profile_pace_note(lx_profile_pace_t* p, int read, double hold_ns);
/* The hold distribution's bucket: under 10, 25, 50, 100, 250 us, 1 ms, 5 ms, and above. */
#define LX_PROFILE_HOLD_BUCKETS 8
unsigned lx_profile_hold_bucket(double hold_ns);

/* On the thread that is about to run the guest's entry, holding the machine. */
void lx_profile_start(void);
/* On the same thread, after the run: stops the sampler and logs the summaries. */
void lx_profile_stop(void);
/* Once per presented frame: whether it counted as gameplay (fm_last_frame_gameplay). */
void lx_profile_frame(int gameplay);

/* Bounded hit tables, exposed for the tests. */
typedef struct {
    uint32_t a, b, hits;
} lx_profile_slot_t;
/* Adds n hits to the pair (a, b) in a table of cap slots (a power of two); 0 when the table is full. */
int lx_profile_add(lx_profile_slot_t* table, unsigned cap, uint32_t a, uint32_t b, uint32_t n);
/* The n largest entries (most hits first, then the smaller key); returns how many were written. */
unsigned lx_profile_top_slots(const lx_profile_slot_t* table, unsigned cap, lx_profile_slot_t* top, unsigned n);
/* The n largest of hits[0..count) as (index, 0, hits). */
unsigned lx_profile_top_array(const uint32_t* hits, unsigned count, lx_profile_slot_t* top, unsigned n);
/* The work group of a Build 116 guest address (guest_subsystems.h). */
const char* lx_profile_group(uint32_t va);

/* The session of the last run, kept after lx_profile_stop until the next start: samples (state: lifted code, host
 * imports, other guest threads, machine released), the counts of the function at va and the hottest import's thunk, the
 * holds tried and failed, and the frames of 25 ms or more. */
typedef struct {
    int mode;
    unsigned samples, native_samples, state[4];
    unsigned self, native, inclusive;
    uint32_t top_import;
    unsigned native_attempts, native_failed;
    uint64_t frames, slow_frames;
} lx_profile_counts_t;
int lx_profile_last(uint32_t va, lx_profile_counts_t* out);

#endif
