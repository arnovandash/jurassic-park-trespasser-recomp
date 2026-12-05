#ifndef JPT_EXIT_POLICY_H
#define JPT_EXIT_POLICY_H

enum { JPT_EXIT_GAME_FAILED = 6, JPT_EXIT_GUEST_ERROR = 7 };

/* The process exit code for the guest's exit(code). The CRT startup passes WinMain's return to exit() from the entry function,
 * and WinMain returns 1 when the game ran and 0 when start-up did not complete; exit() from anywhere else is an error exit. */
static inline int jpt_exit_code_for_guest_exit(int code, int from_entry) {
    if (!from_entry) return JPT_EXIT_GUEST_ERROR;
    return code == 1 ? 0 : code == 0 ? JPT_EXIT_GAME_FAILED : JPT_EXIT_GUEST_ERROR;
}

#endif
