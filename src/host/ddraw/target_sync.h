#ifndef TRESPASSER_TARGET_SYNC_H
#define TRESPASSER_TARGET_SYNC_H

/*
 * Where the picture of a Direct3D render target is: on the GPU colour target, in the CPU copy the
 * game Locks, or both. The CPU copy is otherwise a capture buffer: pixels that differ from the
 * reference taken when the capture began are what the CPU wrote, and only those reach the GPU.
 * Pure logic, no device, so tests run it headless; the renderer performs the returned actions.
 */

#include <stddef.h>
#include <stdint.h>

#include "d3d_translate.h"

enum { TSYNC_CPU = 1u, TSYNC_GPU = 2u };

/* Performed by the renderer in this bit order. */
enum {
    TSYNC_COMPOSITE = 1u << 0,   /* changed CPU pixels drawn over the GPU target; reference := CPU copy */
    TSYNC_UPLOAD = 1u << 1,      /* the CPU copy is the whole picture: drawn opaque; reference := CPU copy */
    TSYNC_READBACK = 1u << 2,    /* GPU picture -> CPU copy and reference */
    TSYNC_COPY_FRONT = 1u << 3,  /* the front buffer holds the GPU picture: copied to CPU copy and reference */
    TSYNC_SYNTHESIZE = 1u << 4,  /* CPU copy and reference := the clear colour the GPU target holds */
    TSYNC_CAPTURE = 1u << 5,     /* CPU copy and reference := TSYNC_UNWRITTEN in the accessed region */
    TSYNC_CAPTURE_ALL = 1u << 6  /* the same over the whole surface */
};

/* Marks "not written by the CPU" in a capture; a write of exactly this value is not seen. */
#define TSYNC_UNWRITTEN 0xF81Fu

typedef enum { TSYNC_ACCESS_READ, TSYNC_ACCESS_NO_READ } tsync_access_t;

typedef struct {
    unsigned valid;      /* TSYNC_CPU / TSYNC_GPU: where the picture is complete, pending CPU writes aside */
    int pending;         /* the CPU copy holds writes the GPU target lacks */
    int uniform;         /* the GPU target holds one clear colour */
    uint16_t color;
    int stale_reference; /* the reference does not match the CPU copy (new device, Flip, clear) */
    int exact;           /* the reference equals the GPU picture, so what CPU writes cover is known */
    int front_mirror;    /* the front buffer's pixels are the GPU picture (last frame came from the CPU copy) */
} tsync_t;

/* A device on an existing surface: its pixels are the picture. */
void tsync_attach(tsync_t* t);
/* Before Lock, GetDC or Blt: what makes the CPU copy usable without losing pending writes. */
unsigned tsync_cpu_access(tsync_t* t, tsync_access_t access);
/* The part of tsync_cpu_access that cannot wait: pending CPU writes reach the GPU target. */
unsigned tsync_cpu_flush(tsync_t* t);

/* A Lock whose pixels are made usable only when the game first touches them. A Lock the game never
 * touches (a wait for the GPU) then costs nothing and changes nothing. */
typedef struct {
    unsigned acts;     /* waiting for the first touch */
    tsync_t untouched; /* the state if no touch comes */
} tsync_deferred_t;

/* Returns what to perform now; d->acts is what the first touch performs, 0 when nothing waits. */
unsigned tsync_lock_deferred(tsync_t* t, tsync_access_t access, tsync_deferred_t* d);
unsigned tsync_lock_touched(tsync_deferred_t* d);
/* Unlock with no touch: the access did not happen, so there is no CPU write to record. */
void tsync_lock_untouched(tsync_t* t, tsync_deferred_t* d);
/* Unlock, ReleaseDC, a Blt into the surface. */
void tsync_cpu_wrote(tsync_t* t);
/* Before a draw or a partial clear of the GPU target. */
unsigned tsync_gpu_draw(tsync_t* t);
/* A clear of the whole GPU target: writes the CPU had not composited are covered by it. */
void tsync_gpu_clear(tsync_t* t, uint16_t color);
/* Before Flip; then tsync_presents_gpu says which picture to show. */
unsigned tsync_present(tsync_t* t);
int tsync_presents_gpu(const tsync_t* t);
/* After a GPU-presented Flip exchanged the CPU buffers. */
void tsync_flipped(tsync_t* t);
/* The front buffer changed since the Flip: it no longer mirrors the GPU picture. */
void tsync_front_changed(tsync_t* t);
/* Before the GPU target is released while its picture can still be read (resize, device release). */
unsigned tsync_gpu_release(tsync_t* t);
/* The GPU target was lost without a chance to read it. */
void tsync_gpu_gone(tsync_t* t);
const char* tsync_location_name(unsigned valid);

/* black: changed pixels the CPU made black (the reference had another value there). */
typedef struct {
    unsigned long changed, black;
} tsync_counts_t;

/* CPU copy rows of `width` RGB565 pixels at `pitch` bytes; the reference is packed (`width` per row). */
void tsync_fill(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r, uint16_t value);
/* Bounding box of the pixels that differ inside region; 0 when none. */
int tsync_changed_box(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                      const d3dt_rect_t* region, d3dt_rect_t* box);
/* Overlay texels for box (changed pixels opaque, the rest transparent), counted; then reference := copy. */
void tsync_overlay_box(const uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* box,
                       uint32_t* out, tsync_counts_t* counts);

/* Pixels nobody wrote since the capture (CPU copy equal to the reference) take the GPU picture; written ones stay. */
void tsync_fill_unwritten(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r,
                          const uint16_t* gpu, size_t gpu_pitch_pixels);

/* Where a software polygon sits in depth, so its pixels can be tested against the scene's depth when the GPU takes them:
 * its outline and the plane through its vertices' depths (the Direct3D depth, nearer is greater). count 0: every pixel
 * of box passes (text, a polygon without depth). */
#define TSYNC_SHAPE_VERTICES 16u
#define TSYNC_DEPTH_PASS 0xFFFFu
typedef struct {
    d3dt_rect_t box;
    unsigned count;
    float x[TSYNC_SHAPE_VERTICES], y[TSYNC_SHAPE_VERTICES];
    float plane[3], low, high; /* plane: at (0, 0), per pixel x, per row */
} tsync_shape_t;

/* 1 when the shape has depth; otherwise (no vertices, too many, a depth not above 0) it is a box that always passes. */
int tsync_shape_make(tsync_shape_t* s, const d3dt_rect_t* box, const float* x, const float* y, const float* depth, unsigned count);
/* A depth in 16 bits: 1 to 0xFFFE, rounded to the nearer; TSYNC_DEPTH_PASS is the nearest depth there is. The shaders
 * decode it as tsync_depth_decode does. */
uint16_t tsync_depth_code(float depth);
float tsync_depth_decode(uint16_t code);
/* The code of every pixel of box (packed rows), the last shape over a pixel giving it; TSYNC_DEPTH_PASS outside all. */
void tsync_shape_codes(uint16_t* codes, const d3dt_rect_t* box, const tsync_shape_t* shapes, unsigned count);
/* Overlay texels (tsync_overlay_box) to code << 16 | RGB565, 0 where the CPU wrote nothing, and back. */
void tsync_depth_pack(uint32_t* texels, const uint16_t* codes, size_t count);
void tsync_depth_unpack(uint32_t* texels, size_t count);

/* The parts of a Lock already captured for CPU polygons, in tiles, so a later polygon of the same Lock captures only
 * what no earlier one may have written. */
#define TSYNC_TILE 32
#define TSYNC_MAX_TILES_X 256
#define TSYNC_MAX_TILES_Y 256
typedef struct {
    unsigned width, height, tiles_x, tiles_y;
    d3dt_rect_t bounds; /* covers every claimed tile */
    uint8_t claimed[TSYNC_MAX_TILES_X * TSYNC_MAX_TILES_Y / 8];
} tsync_tiles_t;

typedef void (*tsync_rect_fn)(void* context, const d3dt_rect_t* r);

/* 0 when the surface has more tiles than the map holds. */
int tsync_tiles_reset(tsync_tiles_t* m, unsigned width, unsigned height);
int tsync_tile_claimed(const tsync_tiles_t* m, unsigned tx, unsigned ty);
void tsync_tiles_claim_all(tsync_tiles_t* m);
/* Calls fn for each run of unclaimed tiles box touches (clipped to the surface), then claims them. */
void tsync_tiles_claim(tsync_tiles_t* m, const d3dt_rect_t* box, tsync_rect_fn fn, void* context);

/* region narrowed to the claimed tiles' bounds: nothing outside them is compared in a lazy capture. */
d3dt_rect_t tsync_tiles_clip(const tsync_tiles_t* m, const d3dt_rect_t* region);

/* The same over the tiles claimed in fresh only: elsewhere the reference is not kept (a capture after a Flip claims
 * tiles as CPU writes reach them), so those pixels are neither compared nor uploaded (transparent texels). */
int tsync_changed_box_in(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                         const d3dt_rect_t* region, const tsync_tiles_t* fresh, d3dt_rect_t* box);
void tsync_overlay_box_in(const uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* box,
                          const tsync_tiles_t* fresh, uint32_t* out, tsync_counts_t* counts);

/* Tiles of one pixel array (a CPU copy or a reference) known to hold TSYNC_UNWRITTEN in every pixel, so a capture there
 * changes nothing. Only a capture that covers a tile marks it; any other write that may reach a tile must forget it. */
typedef struct {
    unsigned width, height, tiles_x, tiles_y;
    int usable; /* 0: more tiles than the map holds, nothing is ever marked */
    uint8_t marked[TSYNC_MAX_TILES_X * TSYNC_MAX_TILES_Y / 8];
} tsync_marks_t;

void tsync_marks_reset(tsync_marks_t* m, unsigned width, unsigned height);
int tsync_marked(const tsync_marks_t* m, unsigned tx, unsigned ty);
/* Tiles r touches (clipped; NULL: all) are no longer known. */
void tsync_marks_forget(tsync_marks_t* m, const d3dt_rect_t* r);
/* A capture over r: TSYNC_UNWRITTEN into the copy and the reference except in the tiles each already holds it in, then
 * the tiles r covers are marked in both. written[0] and [1]: the pixels set in the copy and in the reference. */
void tsync_capture_fill(uint8_t* copy, long pitch, uint16_t* reference, unsigned width, const d3dt_rect_t* r,
                        tsync_marks_t* copy_marks, tsync_marks_t* reference_marks, uint64_t written[2]);
/* r's rows in at most n bands whose edges fall on tile rows: no two bands fill the same pixels or touch the same bytes of
 * a mark map, so they may be captured on different threads. Returns the count (0: r is empty or above the surface). */
unsigned tsync_tile_bands(const d3dt_rect_t* r, unsigned n, d3dt_rect_t* bands);
/* tsync_changed_box_in, comparing the copy with TSYNC_UNWRITTEN where the reference is marked (the same answer from
 * half the reads). */
int tsync_changed_box_marked(const uint8_t* copy, long pitch, const uint16_t* reference, unsigned width,
                             const d3dt_rect_t* region, const tsync_tiles_t* fresh, const tsync_marks_t* reference_marks,
                             d3dt_rect_t* box);
/* After a composite compared region (in fresh's tiles only, when given) and synced the reference over apron (NULL: no
 * change was found): where the copy now equals the reference, a mark of either holds for both. */
void tsync_marks_compared(tsync_marks_t* copy_marks, tsync_marks_t* reference_marks, const d3dt_rect_t* region,
                          const tsync_tiles_t* fresh, const d3dt_rect_t* apron);

#endif
