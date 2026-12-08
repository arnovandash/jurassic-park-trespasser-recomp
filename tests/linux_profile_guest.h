#ifndef LINUX_PROFILE_GUEST_H
#define LINUX_PROFILE_GUEST_H

#include <stdint.h>

/* In the "shapes/meshes" range of Build 116, so the group lookup has a real address to work on. */
#define PROFILE_SPIN 0x00488100u
#define PROFILE_OUTER 0x00488200u
#define PROFILE_CALLS_IMPORT 0x00488300u

void profile_spin(void);
void profile_outer(void);
void profile_calls_import(void);

extern uint32_t g_profile_import_thunk;

#endif
