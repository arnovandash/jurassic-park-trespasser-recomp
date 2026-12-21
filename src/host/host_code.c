#include "host_code.h"

#include <string.h>

static struct {
    uint32_t va;
    recomp_func_t fn;
} s_code[JPT_HOST_CODE_MAX];
static unsigned s_count;

uint32_t guest_host_code_register(recomp_func_t fn) {
    uint32_t va;
    if (!fn) return 0;
    for (unsigned i = 0; i < s_count; i++)
        if (s_code[i].fn == fn) return s_code[i].va;
    if (s_count == JPT_HOST_CODE_MAX) return 0;
    va = JPT_HOST_CODE_BASE + s_count * 16u;
    s_code[s_count].va = va;
    s_code[s_count++].fn = fn;
    return va;
}

recomp_func_t guest_host_code_find(uint32_t va) {
    if (va < JPT_HOST_CODE_BASE || va >= JPT_HOST_CODE_BASE + JPT_HOST_CODE_MAX * 16u) return NULL;
    for (unsigned i = 0; i < s_count; i++)
        if (s_code[i].va == va) return s_code[i].fn;
    return NULL;
}

void guest_host_code_reset(void) {
    memset(s_code, 0, sizeof s_code);
    s_count = 0;
}
