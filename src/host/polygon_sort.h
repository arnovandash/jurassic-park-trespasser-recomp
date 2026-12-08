#ifndef TRESPASSER_POLYGON_SORT_H
#define TRESPASSER_POLYGON_SORT_H

#include "guest_va.h"
#include "recomp_types.h"

#define POLYGON_SORT_VA GVA(0x0052B250)
#define POLYGON_INSERTION_SORT_VA GVA(0x0052B340)
#define POLYGON_UNGUARDED_INSERTION_VA GVA(0x0052B3B0)

/* Host equivalents of the engine's std::sort of render polygon pointers by the unsigned key at +0x60 (cdecl): the
 * median-of-three quicksort loop (first, last, 0, x), the insertion sort (first, last, x) and the unguarded insertion
 * sort (first, last, 0, x). Every guest read, write, push and pop happens in the lifted order, so the registers, the
 * flags, the backedge count and memory end as the lifted bodies leave them, aliasing included. Hand the call to the
 * lifted body with a yield hook installed or on an alias entry. */
void polygon_sort(void);
void polygon_insertion_sort(void);
void polygon_unguarded_insertion(void);

extern recomp_func_t polygon_sort_lifted, polygon_insertion_sort_lifted, polygon_unguarded_insertion_lifted;

/* Quicksort calls, those sorted on the host arrays, the pointers they held, and calls of the insertion sorts. */
typedef struct {
    unsigned long long quick, host, pointers, insertion, unguarded, lifted;
} polygon_sort_stats_t;

void polygon_sort_stats(polygon_sort_stats_t* out);

#endif
