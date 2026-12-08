#define RECOMP_GENERATED_CODE
#include "recomp_types.h"

#define PLAIN_FLAG 0x00760100u

/* A guest wait loop as the lifter writes it: a flag in guest memory polled with only the back edge in the loop. */
void plain_memory_wait(void) {
    RECOMP_REGS_LOCALS
    while (MEM32(PLAIN_FLAG) == 0) RECOMP_BACKEDGE();
}
