/* Guest functions for linux_profile_tests, written with the lifter's macros: one that runs for a set time, one that calls
 * it, one that calls an import. */
#define RECOMP_GENERATED_CODE
#include "recomp_types.h"

#include "linux_profile_guest.h"

int64_t jpt_rq_now_ns(void);

uint32_t g_profile_import_thunk;

#define GUEST_BEGIN(va)                                                                                               \
    int _fpu_cmp = 0;                                                                                                 \
    uint32_t _cf = 0;                                                                                                 \
    int _df = 1;                                                                                                      \
    uint32_t _flag_k = FK_NONE;                                                                                       \
    uint32_t _flag_a = 0, _flag_b = 0;                                                                                \
    uint32_t _itail_tgt = 0;                                                                                          \
    RECOMP_REGS_LOCALS                                                                                                \
    RECOMP_ENTER(va);
#define GUEST_RET(popped)                                                                                             \
    esp += 4 + (popped);                                                                                              \
    RECOMP_FLAGS_OUT();                                                                                               \
    {                                                                                                                 \
        RECOMP_REGS_OUT();                                                                                            \
        return;                                                                                                       \
    }

void profile_spin(void) {
    GUEST_BEGIN(PROFILE_SPIN)
    {
        int64_t end = jpt_rq_now_ns() + (int64_t)MEM32(esp + 4) * 1000000;
        volatile uint32_t work = 0;
        /* Between clock reads, so that the instruction pointer is in this function and not in the clock. */
        while (jpt_rq_now_ns() < end)
            for (int i = 0; i < 20000; i++) work++;
        eax = work;
    }
    GUEST_RET(4)
}

void profile_outer(void) {
    GUEST_BEGIN(PROFILE_OUTER)
    PUSH32(esp, MEM32(esp + 4));
    RECOMP_CALL(profile_spin);
    GUEST_RET(4)
}

void profile_calls_import(void) {
    GUEST_BEGIN(PROFILE_CALLS_IMPORT)
    PUSH32(esp, MEM32(esp + 4));
    RECOMP_ICALL(g_profile_import_thunk);
    GUEST_RET(4)
}
