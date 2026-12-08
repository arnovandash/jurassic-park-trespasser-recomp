#include "polygon_sort.h"

#include <stdlib.h>
#include <string.h>

/* The quicksort's own stack: four registers, then per level of recursion (at most 27 below 2^30 pointers, the smaller
 * side being the one it recurses into) four arguments, the return address and four registers. */
#define STACK_SPAN 0x800u

recomp_func_t polygon_sort_lifted, polygon_insertion_sort_lifted, polygon_unguarded_insertion_lifted;

/* With ptr set the quicksort reads and moves the array's pointers and keys here, the guest's array written back at the
 * end; only taken when nothing the sort writes overlaps a key or the array. */
typedef struct {
    uint8_t* m;
    uint32_t eax, ecx, edx, ebx, esp, ebp, esi, edi;
    uint32_t flag_a, flag_b, flag_k, flag_cf, backedges;
    uint32_t *ptr, *keys, first;
} machine_t;

static struct {
    uint32_t cap;
    uint32_t *ptr, *keys;
} H;

static polygon_sort_stats_t g_stats;

void polygon_sort_stats(polygon_sort_stats_t* out) { *out = g_stats; }

static inline uint32_t rd(const machine_t* x, uint32_t va) {
    uint32_t v;
    memcpy(&v, x->m + va, 4);
    return v;
}
static inline void wr(machine_t* x, uint32_t va, uint32_t v) { memcpy(x->m + va, &v, 4); }
static inline uint32_t key(const machine_t* x, uint32_t polygon) { return rd(x, polygon + 0x60u); }
static inline void push(machine_t* x, uint32_t v) {
    x->esp -= 4u;
    wr(x, x->esp, v);
}
static inline uint32_t pop(machine_t* x) {
    const uint32_t v = rd(x, x->esp);
    x->esp += 4u;
    return v;
}
static inline void cmp(machine_t* x, uint32_t a, uint32_t b) { x->flag_a = a, x->flag_b = b, x->flag_cf = a < b, x->flag_k = FK_CMP; }
static inline uint32_t slot(const machine_t* x, uint32_t va) { return x->ptr ? x->ptr[(va - x->first) >> 2] : rd(x, va); }
static inline uint32_t slot_key(const machine_t* x, uint32_t va) {
    return x->ptr ? x->keys[(va - x->first) >> 2] : key(x, rd(x, va));
}

static int overlaps(uint32_t a, uint64_t a_len, uint32_t b, uint64_t b_len) { return a < b + b_len && b < a + a_len; }

/* The partition loop on the host arrays: returns where the scans crossed, with the pointer the right scan stopped on. */
static uint32_t host_partition(machine_t* x, uint32_t i, uint32_t j, uint32_t pivot, uint32_t* stopped) {
    uint32_t* const p = x->ptr;
    uint32_t* const k = x->keys;
    for (;;) {
        while (k[i] < pivot) i++, x->backedges++;
        j--;
        while (pivot < k[j]) j--, x->backedges++;
        if (i >= j) {
            *stopped = p[j];
            return i;
        }
        {
            const uint32_t tp = p[i], tk = k[i];
            p[i] = p[j], k[i] = k[j];
            p[j] = tp, k[j] = tk;
        }
        i++;
        x->backedges++;
    }
}

static void quick(machine_t* x);

static void call_quick(machine_t* x, uint32_t* r, uint32_t first, uint32_t last) {
    push(x, rd(x, x->esp + 0x20u));
    push(x, 0u);
    push(x, last);
    push(x, first);
    x->eax = r[0], x->ecx = r[1], x->edx = r[2], x->ebx = r[3], x->ebp = r[4], x->esi = r[5], x->edi = r[6];
    push(x, RECOMP_RETADDR);
    quick(x);
    r[0] = x->eax, r[1] = x->ecx, r[2] = x->edx, r[3] = x->ebx, r[4] = x->ebp, r[5] = x->esi, r[6] = x->edi;
    x->esp += 0x10u;
}

/* 0x0052B250, entered with esp on the return address. */
static void quick(machine_t* x) {
    enum { EAX, ECX, EDX, EBX, EBP, ESI, EDI };
    uint32_t r[7];
    r[EAX] = rd(x, x->esp + 8u);
    push(x, x->ebp);
    r[EBP] = rd(x, x->esp + 8u);
    r[EAX] -= r[EBP];
    r[ECX] = r[EAX] & ~3u;
    cmp(x, r[ECX], 0x40u);
    if ((int32_t)r[ECX] <= 0x40) {
        x->eax = r[EAX], x->ecx = r[ECX];
        x->ebp = pop(x);
        x->esp += 4u;
        return;
    }
    push(x, x->ebx), push(x, x->esi), push(x, x->edi);
    r[EDX] = x->edx, r[EBX] = x->ebx, r[ESI] = x->esi, r[EDI] = x->edi;
    for (;;) {
        uint32_t eax, ecx, edx, ebx, esi, edi, half, pivot;
        const uint32_t ebp = r[EBP];
        half = (uint32_t)((int32_t)r[EAX] >> 2);
        half -= (int32_t)half < 0 ? 0xFFFFFFFFu : 0u;
        half = (uint32_t)((int32_t)half >> 1);
        edi = rd(x, x->esp + 0x18u) - 4u;
        esi = slot(x, ebp), edx = slot(x, ebp + half * 4u);
        eax = slot_key(x, ebp), ecx = slot_key(x, ebp + half * 4u), ebx = slot_key(x, edi);
        edi = slot(x, edi);
        pivot = ecx;
        if (eax < ecx) {
            if (!(ecx < ebx)) edx = eax < ebx ? edi : esi, pivot = eax < ebx ? ebx : eax;
        } else if (eax < ebx) {
            edx = esi, pivot = eax;
        } else if (ecx < ebx) {
            edx = edi, pivot = ebx;
        }
        edi = rd(x, x->esp + 0x18u);
        eax = edi;
        esi = ebp;
        if (x->ptr) {
            esi = x->first + 4u * host_partition(x, (ebp - x->first) >> 2, (edi - x->first) >> 2, pivot, &ebx);
        }
        while (!x->ptr) {
            ecx = key(x, edx);
            ebx = rd(x, esi);
            while (key(x, ebx) < ecx) {
                ebx = rd(x, esi + 4u);
                esi += 4u;
                x->backedges++;
            }
            ebx = rd(x, eax - 4u);
            eax -= 4u;
            while (ecx < key(x, ebx)) {
                ebx = rd(x, eax - 4u);
                eax -= 4u;
                x->backedges++;
            }
            if (esi >= eax) break;
            ecx = rd(x, esi);
            ebx = rd(x, eax);
            wr(x, esi, ebx);
            wr(x, eax, ecx);
            esi += 4u;
            x->backedges++;
        }
        r[EBX] = ebx, r[ESI] = esi, r[EDI] = edi;
        r[ECX] = (edi - esi) & ~3u;
        r[EDX] = (esi - ebp) & ~3u;
        if ((int32_t)r[EDX] >= (int32_t)r[ECX]) {
            r[EAX] = rd(x, x->esp + 0x20u);
            call_quick(x, r, r[ESI], r[EDI]);
            wr(x, x->esp + 0x18u, r[ESI]);
            r[EDI] = r[ESI];
        } else {
            r[ECX] = rd(x, x->esp + 0x20u);
            call_quick(x, r, r[EBP], r[ESI]);
            r[EBP] = r[ESI];
        }
        r[EAX] = r[EDI] - r[EBP];
        r[EDX] = r[EAX] & ~3u;
        x->backedges++;
        if ((int32_t)r[EDX] <= 0x40) break;
    }
    cmp(x, r[EDX], 0x40u);
    x->eax = r[EAX], x->ecx = r[ECX], x->edx = r[EDX];
    x->edi = pop(x), x->esi = pop(x), x->ebx = pop(x), x->ebp = pop(x);
    x->esp += 4u;
}

/* 0x0052B340 */
static void insertion(machine_t* x) {
    uint32_t eax = x->eax, ecx = rd(x, x->esp + 8u), edx = x->edx, ebp, esi;
    push(x, x->ebp);
    ebp = rd(x, x->esp + 8u);
    cmp(x, ebp, ecx);
    push(x, x->esi);
    esi = ebp + 4u;
    if (ebp != ecx) cmp(x, esi, ecx);
    if (ebp != ecx && esi != ecx) {
        push(x, x->ebx), push(x, x->edi);
        do {
            const uint32_t edi = rd(x, esi);
            uint32_t ebx = key(x, edi);
            if (ebx < key(x, rd(x, ebp))) {
                eax = esi;
                while (eax != ebp) {
                    edx = rd(x, eax - 4u);
                    eax -= 4u;
                    wr(x, eax + 4u, edx);
                    x->backedges++;
                }
                wr(x, ebp, edi);
            } else {
                ecx = rd(x, esi - 4u);
                eax = esi - 4u;
                edx = esi;
                while (ebx < key(x, ecx)) {
                    wr(x, edx, ecx);
                    ecx = rd(x, eax - 4u);
                    ebx = key(x, edi);
                    edx = eax;
                    eax -= 4u;
                    x->backedges++;
                }
                ecx = rd(x, x->esp + 0x18u);
                wr(x, edx, edi);
            }
            esi += 4u;
            x->backedges++;
        } while (esi != ecx);
        cmp(x, esi, ecx);
        x->edi = pop(x), x->ebx = pop(x);
    }
    x->eax = eax, x->ecx = ecx, x->edx = edx;
    x->esi = pop(x), x->ebp = pop(x);
    x->esp += 4u;
}

/* 0x0052B3B0 */
static void unguarded(machine_t* x) {
    uint32_t eax = x->eax, ecx = x->ecx, edx = x->edx, ebx, edi;
    push(x, x->ebx);
    ebx = rd(x, x->esp + 0xCu);
    push(x, x->edi);
    edi = rd(x, x->esp + 0xCu);
    cmp(x, edi, ebx);
    if (edi != ebx) {
        push(x, x->ebp), push(x, x->esi);
        do {
            const uint32_t esi = rd(x, edi);
            uint32_t ebp;
            ecx = rd(x, edi - 4u);
            ebp = key(x, esi);
            eax = edi - 4u;
            edx = edi;
            while (ebp < key(x, ecx)) {
                wr(x, edx, ecx);
                ecx = rd(x, eax - 4u);
                ebp = key(x, esi);
                edx = eax;
                eax -= 4u;
                x->backedges++;
            }
            edi += 4u;
            wr(x, edx, esi);
            x->backedges++;
        } while (edi != ebx);
        cmp(x, edi, ebx);
        x->esi = pop(x), x->ebp = pop(x);
    }
    x->eax = eax, x->ecx = ecx, x->edx = edx;
    x->edi = pop(x), x->ebx = pop(x);
    x->esp += 4u;
}

/* With a yield hook the lifted body yields where it counts its backedges, which the host does not. */
static void run(void (*body)(machine_t*), recomp_func_t lifted, uint32_t va) {
    machine_t x;
    if (lifted && (g_alias_entry || recomp_yield_hook)) {
        g_stats.lifted++;
        lifted();
        return;
    }
    g_cur_func = va;
    x.m = (uint8_t*)ADDR(0);
    x.eax = g_eax, x.ecx = g_ecx, x.edx = g_edx, x.ebx = g_ebx;
    x.esp = g_esp, x.ebp = g_ebp, x.esi = g_esi, x.edi = g_edi;
    x.backedges = 0;
    x.ptr = x.keys = NULL;
    x.first = 0;
    body(&x);
    g_eax = x.eax, g_ecx = x.ecx, g_edx = x.edx, g_ebx = x.ebx;
    g_esp = x.esp, g_ebp = x.ebp, g_esi = x.esi, g_edi = x.edi;
    g_flag_a = x.flag_a, g_flag_b = x.flag_b, g_flag_k = x.flag_k, g_flag_cf = x.flag_cf;
    g_backedges += x.backedges;
}

/* The keys and pointers on the host when no word the sort writes (the array, its stack) holds a key or the array. */
static int gather(machine_t* x) {
    const uint32_t S = x->esp, first = rd(x, S + 4u), bytes = rd(x, S + 8u) - first;
    const uint32_t n = bytes >> 2, stack = S - STACK_SPAN;
    const uint64_t stack_len = STACK_SPAN + 0x14u;
    if ((int32_t)(bytes & ~3u) <= 0x40 || (bytes & 3u) || S < STACK_SPAN || S > 0xFFFFFF00u ||
        (uint64_t)first + bytes > 0x100000000ull || overlaps(first, bytes, stack, stack_len))
        return 0;
    if (n > H.cap) {
        uint32_t* const ptr = (uint32_t*)realloc(H.ptr, (size_t)n * 4u);
        uint32_t* keys;
        if (ptr) H.ptr = ptr;
        keys = ptr ? (uint32_t*)realloc(H.keys, (size_t)n * 4u) : NULL;
        if (!keys) return 0;
        H.keys = keys;
        H.cap = n;
    }
    for (uint32_t k = 0; k < n; k++) {
        const uint32_t p = rd(x, first + 4u * k), at = p + 0x60u;
        if (at > 0xFFFFFFFCu || overlaps(at, 4, first, bytes) || overlaps(at, 4, stack, stack_len)) return 0;
        H.ptr[k] = p;
        H.keys[k] = rd(x, at);
    }
    x->ptr = H.ptr, x->keys = H.keys, x->first = first;
    return 1;
}

static void quick_top(machine_t* x) {
    const uint32_t first = rd(x, x->esp + 4u), n = (rd(x, x->esp + 8u) - first) >> 2;
    const int host = gather(x);
    quick(x);
    g_stats.quick++;
    if (!host) return;
    g_stats.host++;
    g_stats.pointers += n;
    for (uint32_t k = 0; k < n; k++) wr(x, first + 4u * k, H.ptr[k]);
    x->ptr = NULL;
}

void polygon_sort(void) { run(quick_top, polygon_sort_lifted, POLYGON_SORT_VA); }
void polygon_insertion_sort(void) {
    g_stats.insertion++;
    run(insertion, polygon_insertion_sort_lifted, POLYGON_INSERTION_SORT_VA);
}

void polygon_unguarded_insertion(void) {
    g_stats.unguarded++;
    run(unguarded, polygon_unguarded_insertion_lifted, POLYGON_UNGUARDED_INSERTION_VA);
}
