#include "linux_fake_text.h"

#include <string.h>

#include "guest_abi.h"
#include "guest_memory.h"
#include "guest_ptr.h"
#include "guest_thunks.h"
#include "linux_gdi32.h"
#include "linux_hle.h"
#include "linux_spine.h"
#include "overlay_text.h"
#include "tutorial_prompts.h"

#define OVERLAY_PTR GVA(0x0066F03C)
#define RASTER_PTR GVA(0x0073DC40)
#define GAME_SECONDS GVA(0x0073F350)
#define LAYOUT_VA GVA(0x0050E8C0)
#define OVERLAY_ADD_VA GVA(0x00468710)
#define OVERLAY_FIND_VA GVA(0x00468980)

#define FONT_AT 0x400u
#define RASTER_AT 0x900u
#define OVERLAY_AT 0xA00u
#define HEAD_AT 0xB00u
#define CALL_AT 0x2000u
#define BASE_TALLEST 18
#define BASE_HEIGHT 480
#define NODE_SIZE 0x40u
#define NODE_BLOB 0x0Cu
#define NODE_CATEGORY 0x24u
#define NODE_END 0x30u
#define BOTTOM_FLAG 0x10u
#define MARGIN 8
#define MAX_LINES 32

static uint32_t s_region, s_font, s_raster, s_head, s_surface, s_surface_size, s_tallest;
static fake_draw_t s_draw;
static uint32_t s_dc;
static lx_entry_t s_entries[3];

static uint32_t gdi(const char* name, int argc, const uint32_t* args) {
    const uint32_t thunk = hle_resolve("gdi32.dll", name, 0, NULL);
    uint32_t esp = s_region + CALL_AT + 0x800u - 4u * (uint32_t)(argc + 1), eax = 0, edx = 0;
    gp_write_u32(esp, 0x00401000u);
    for (int i = 0; i < argc; i++) gp_write_u32(esp + 4 + 4u * (uint32_t)i, args[i]);
    return thunk && ht_invoke(thunk, &esp, &eax, &edx) ? eax : 0;
}

static void statics(uint32_t va) {
    if (!gm_ptr_checked(va, 4, 1)) gm_alloc_pages(va & ~0xFFFFu, 0x10000, "fake text statics");
}

static int line_width(uint32_t font, const char* s, int n) {
    int w = 0;
    for (int i = 0; i < n; i++) w += (int)MEM32(font + 0x10u + 4u * (uint32_t)(int8_t)s[i]);
    return w;
}

/* Word wraps into {size, lines, {x, y, count, chars, 0}...}; the blob's size. */
static uint32_t lay_out(uint32_t font, const char* text, uint32_t blob, uint32_t flags) {
    const int width = (int)MEM32(s_raster + 8), height = (int)MEM32(s_raster + 0x0C), n = (int)strlen(text);
    int starts[MAX_LINES], lengths[MAX_LINES], count = 0;
    uint32_t at = blob + 8;
    for (int i = 0; i < n && count < MAX_LINES;) {
        int end = i, space = -1;
        while (end < n && line_width(font, text + i, end - i + 1) <= width - 2 * MARGIN) {
            if (text[end] == ' ') space = end;
            end++;
        }
        if (end < n && space > i) end = space;
        if (end == i) end = i + 1;
        starts[count] = i;
        lengths[count++] = end - i;
        i = end < n && text[end] == ' ' ? end + 1 : end;
    }
    for (int i = 0; i < count; i++) {
        const int w = line_width(font, text + starts[i], lengths[i]);
        MEM32(at) = (uint32_t)((width - w) / 2);
        MEM32(at + 4) = (uint32_t)(flags & BOTTOM_FLAG ? height - MARGIN - (count - i) * (int)s_tallest : MARGIN + i * (int)s_tallest);
        MEM32(at + 8) = (uint32_t)lengths[i];
        memcpy((void*)ADDR(at + 12), text + starts[i], (size_t)lengths[i]);
        MEM8(at + 12 + (uint32_t)lengths[i]) = 0;
        at += 13 + (uint32_t)lengths[i];
    }
    MEM32(blob) = at - blob;
    MEM32(blob + 4) = (uint32_t)count;
    return at - blob;
}

static void fake_layout(void) {
    const uint32_t font = g_ecx, text = GUEST_ARG(0), out = GUEST_ARG(1), flags = GUEST_ARG(2);
    g_eax = out + lay_out(font, (const char*)ADDR(text), out, flags);
    GUEST_RETURN_STDCALL(3);
}

static uint32_t node_of(uint32_t category) {
    for (uint32_t node = MEM32(s_head); node && node != s_head; node = MEM32(node))
        if (MEM32(node + NODE_CATEGORY) == category) return node;
    return 0;
}

static uint32_t add_entry(const char* text, float seconds, uint32_t category) {
    const uint32_t node = gm_heap_alloc(NODE_SIZE, 1), blob = gm_heap_alloc(OVERLAY_BLOB_MAX, 1);
    if (!node || !blob) return 0;
    lay_out(s_font, text, blob, 0);
    MEM32(node + NODE_BLOB) = blob;
    MEM32(node + NODE_CATEGORY) = category;
    *(float*)ADDR(node + NODE_END) = *(float*)ADDR(GAME_SECONDS) + seconds;
    MEM32(node) = MEM32(s_head);
    MEM32(s_head) = node;
    return node;
}

static void fake_add(void) {
    float seconds;
    const uint32_t bits = GUEST_ARG(1);
    memcpy(&seconds, &bits, sizeof seconds);
    g_eax = add_entry((const char*)ADDR(GUEST_ARG(0)), seconds, GUEST_ARG(5));
    GUEST_RETURN_STDCALL(6);
}

static void fake_find(void) {
    const uint32_t node = node_of(GUEST_ARG(0));
    g_eax = node ? node + NODE_END : 0;
    GUEST_RETURN_STDCALL(1);
}

static void draw_lifted(void) {
    overlay_line_t lines[MAX_LINES];
    const int count = overlay_blob_lines(GUEST_ARG(0), lines, MAX_LINES);
    s_draw.lines = count;
    s_draw.min_x = s_draw.min_y = 1 << 30;
    s_draw.max_x = s_draw.max_y = -(1 << 30);
    for (int i = 0; i < count; i++) {
        uint32_t args[5] = { s_dc, (uint32_t)(lines[i].x + 1), (uint32_t)(lines[i].y + 1), lines[i].text, (uint32_t)lines[i].count };
        lx_gdi_set_text_color(s_dc, 0);
        gdi("TextOutA", 5, args);
        args[1]--, args[2]--;
        lx_gdi_set_text_color(s_dc, 0x00FFFFFFu);
        gdi("TextOutA", 5, args);
        s_draw.text_calls += 2;
        if (lines[i].x < s_draw.min_x) s_draw.min_x = lines[i].x;
        if (lines[i].x > s_draw.max_x) s_draw.max_x = lines[i].x;
        if (lines[i].y < s_draw.min_y) s_draw.min_y = lines[i].y;
        if (lines[i].y > s_draw.max_y) s_draw.max_y = lines[i].y;
    }
}

/* The game's font grows with the screen (jpt_ui_text_height), so its glyph widths are measured again. */
static void make_font(int height) {
    const uint32_t tallest = (uint32_t)(height > BASE_HEIGHT ? BASE_TALLEST * height / BASE_HEIGHT : BASE_TALLEST);
    uint32_t args[14] = { (uint32_t)(2 - (int)tallest), 0, 0, 0, 700, 0, 0, 0, 0, 0, 0, 3, 0, 0 };
    if (MEM32(s_font)) lx_gdi_delete_object(MEM32(s_font));
    s_tallest = tallest;
    MEM32(s_font) = gdi("CreateFontA", 14, args);
    MEM32(s_font + 0x0C) = tallest;
    for (int ch = 0x20; ch < 0xFF; ch++) MEM32(s_font + 0x10u + 4u * (uint32_t)ch) = (uint32_t)lx_gdi_font_char_width(MEM32(s_font), (unsigned char)ch);
}

void fake_text_raster(int width, int height) {
    MEM32(s_raster + 8) = (uint32_t)width;
    MEM32(s_raster + 0x0C) = (uint32_t)height;
    make_font(height);
}

int fake_text_start(int width, int height) {
    lx_table_t table;
    statics(OVERLAY_PTR);
    statics(RASTER_PTR);
    statics(GAME_SECONDS);
    s_region = gm_alloc_pages(0, 0x10000, "fake text");
    if (!s_region) return 0;
    s_font = s_region + FONT_AT;
    s_raster = s_region + RASTER_AT;
    s_head = s_region + HEAD_AT;
    s_surface = s_surface_size = 0;
    MEM32(s_font) = 0;
    fake_text_raster(width, height);
    MEM32(s_head) = s_head;
    MEM32(s_region + OVERLAY_AT + 0x54) = s_head;
    MEM32(OVERLAY_PTR) = s_region + OVERLAY_AT;
    MEM32(RASTER_PTR) = s_raster;
    *(float*)ADDR(GAME_SECONDS) = 100.0f;
    s_entries[0] = (lx_entry_t){ OVERLAY_ADD_VA, fake_add };
    s_entries[1] = (lx_entry_t){ OVERLAY_FIND_VA, fake_find };
    s_entries[2] = (lx_entry_t){ LAYOUT_VA, fake_layout };
    table.entries = s_entries;
    table.count = 3;
    lx_spine_add_table(table);
    return MEM32(s_font) != 0;
}

void fake_text_tick(float seconds) {
    uint32_t previous = s_head, node;
    *(float*)ADDR(GAME_SECONDS) += seconds;
    while ((node = MEM32(previous)) != s_head) {
        if (*(float*)ADDR(node + NODE_END) <= *(float*)ADDR(GAME_SECONDS)) MEM32(previous) = MEM32(node);
        else previous = node;
    }
}

uint32_t fake_text_add(const char* text, uint32_t category) { return add_entry(text, 10.0f, category); }

int fake_text_count(uint32_t category) {
    int n = 0;
    for (uint32_t node = MEM32(s_head); node && node != s_head; node = MEM32(node)) n += MEM32(node + NODE_CATEGORY) == category;
    return n;
}

const uint32_t* fake_text_draw(uint32_t category, fake_draw_t* out) {
    const uint32_t node = node_of(category), width = MEM32(s_raster + 8), height = MEM32(s_raster + 0x0C), size = width * height * 4u;
    uint32_t mode[2];
    if (!node) return NULL;
    if (s_surface_size < size) {
        if (s_surface) gm_heap_free(s_surface);
        s_surface = gm_heap_alloc(size, 0);
        s_surface_size = s_surface ? size : 0;
    }
    if (!s_surface) return NULL;
    memset((void*)ADDR(s_surface), 0, size);
    s_dc = lx_gdi_surface_dc(s_surface, (int)width, (int)height, (int)width * 4, 32, 0);
    if (!s_dc) return NULL;
    mode[0] = s_dc, mode[1] = 1;
    gdi("SetBkMode", 2, mode);
    lx_gdi_select_font(s_dc, MEM32(s_font));
    memset(&s_draw, 0, sizeof s_draw);
    PUSH32(g_esp, MEM32(node + NODE_BLOB));
    PUSH32(g_esp, RECOMP_RETADDR);
    g_ecx = s_font;
    if (!tutorial_prompts_draw(draw_lifted)) draw_lifted();
    g_esp += 8;
    lx_gdi_release_surface_dc(s_dc);
    if (out) *out = s_draw;
    return (const uint32_t*)ADDR(s_surface);
}

void fake_text_stop(void) {
    if (!s_region) return;
    MEM32(OVERLAY_PTR) = 0;
    MEM32(RASTER_PTR) = 0;
    s_region = 0;
}
