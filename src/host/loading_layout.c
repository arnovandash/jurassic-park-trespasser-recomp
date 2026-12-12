#include "loading_layout.h"

#include <math.h>
#include <string.h>

const ld_art_t ld_retail_table[LD_TABLE_ROWS] = {
    { "as.scn", "menu\\li_a1" },  { "as2.scn", "menu\\li_a2" }, { "be.scn", "menu\\li_be" },   { "ij.scn", "menu\\li_ij" },
    { "it.scn", "menu\\li_it" },  { "jr.scn", "menu\\li_jr" },  { "lab.scn", "menu\\li_lab" }, { "pv.scn", "menu\\li_pv" },
    { "sum.scn", "menu\\li_sum" }, { "", "menu\\li_other" },
};

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c; }

static int same_name(const char* a, const char* b) {
    for (; *a && *b; a++, b++)
        if (lower((unsigned char)*a) != lower((unsigned char)*b)) return 0;
    return *a == *b;
}

int ld_select(const char* scene, const char* const* scenes, int count) {
    if (count <= 0) return -1;
    for (int i = 0; i < count; i++)
        if (scenes[i] && same_name(scene ? scene : "", scenes[i])) return i;
    return count - 1;
}

int ld_slot_name(const char* image, char* out, int cap) {
    const char* name = image;
    int n = 0;
    if (!image || !out || cap <= 0) return 0;
    for (const char* c = image; *c; c++)
        if (*c == '\\' || *c == '/') name = c + 1;
    for (; name[n]; n++) {
        char c = name[n];
        if (n + 1 >= cap || !((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_')) {
            out[0] = 0;
            return 0;
        }
        out[n] = c;
    }
    out[n] = 0;
    return n > 0;
}

void ld_layout_make(ld_layout_t* l, int screen_w, int screen_h) {
    memset(l, 0, sizeof *l);
    l->view = fe_view_make(screen_w, screen_h);
    l->art = fe_rect(0, 0, FE_CANVAS_W, FE_CANVAS_H);
    l->message = fe_rect(160, 214, 480, 266);
}

void ld_layout_scene(ld_layout_t* l, const ld_scene_t* s) { ld_layout_make(l, s->screen_w, s->screen_h); }

fe_rect_t ld_gauge_pixels(const ld_layout_t* l, const ld_gauge_t* g) {
    return fe_rect_intersect(fe_view_rect(&l->view, g->bar), fe_rect(0, 0, l->view.screen_w, l->view.screen_h));
}

int ld_fill_right(const ld_layout_t* l, const ld_gauge_t* g, float fraction) {
    fe_rect_t bar = fe_view_rect(&l->view, g->bar);
    if (!(fraction > 0.0f)) fraction = 0.0f;
    if (fraction > 1.0f) fraction = 1.0f;
    return bar.left + (int)floor((double)(bar.right - bar.left) * fraction + 0.5);
}

static int same_text(const ld_text_t* a, const ld_text_t* b) {
    return fe_rect_equal(a->rect, b->rect) && a->points == b->points && a->weight == b->weight && a->flags == b->flags &&
           a->shadow_offset == b->shadow_offset && a->shadow_color == b->shadow_color;
}

static int same_gauge(const ld_gauge_t* a, const ld_gauge_t* b) {
    return a->color == b->color && a->text_color == b->text_color && !strcmp(a->caption, b->caption) &&
           fe_rect_equal(a->bar, b->bar) && same_text(&a->text, &b->text) && fe_rect_equal(a->frame, b->frame) &&
           a->frame_bits == b->frame_bits && a->frame_hash == b->frame_hash && a->frame_keyed == b->frame_keyed;
}

int ld_scene_diff(const ld_scene_t* before, const ld_scene_t* now, const ld_layout_t* l, fe_rect_t* dirty) {
    *dirty = fe_rect(0, 0, 0, 0);
    if (!before || before->kind != now->kind || before->screen_w != now->screen_w || before->screen_h != now->screen_h ||
        before->art_key != now->art_key || before->art_w != now->art_w || before->art_h != now->art_h ||
        before->fullscreen != now->fullscreen || before->gauge_count != now->gauge_count ||
        before->note_count != now->note_count || before->picture_count != now->picture_count ||
        strcmp(before->message, now->message))
        return LD_DIFF_ALL;
    for (int i = 0; i < now->picture_count; i++) {
        const ld_picture_t *a = &before->pictures[i], *b = &now->pictures[i];
        if (a->bits != b->bits || a->hash != b->hash || a->keyed != b->keyed || a->w != b->w || a->h != b->h ||
            !fe_rect_equal(a->rect, b->rect))
            return LD_DIFF_ALL;
    }
    for (int i = 0; i < now->note_count; i++)
        if (before->note_colors[i] != now->note_colors[i] || strcmp(before->notes[i], now->notes[i]) ||
            !same_text(&before->note_text[i], &now->note_text[i]))
            return LD_DIFF_ALL;
    for (int i = 0; i < now->gauge_count; i++) {
        const ld_gauge_t *a = &before->gauges[i], *b = &now->gauges[i];
        if (!same_gauge(a, b)) return LD_DIFF_ALL;
        if (ld_fill_right(l, a, a->fraction) != ld_fill_right(l, b, b->fraction))
            *dirty = fe_rect_union(*dirty, ld_gauge_pixels(l, b));
    }
    return fe_rect_empty(*dirty) ? LD_DIFF_SAME : LD_DIFF_GAUGES;
}
