/* Windowed-mode sizing, ported from the author's dragons-crown-pro-pc src/dcp_window_fit.h. */
#ifndef JPT_WINDOW_FIT_H
#define JPT_WINDOW_FIT_H

#define JPT_ESTIMATED_TITLE_BAR_HEIGHT 40

typedef struct {
    int top, left, bottom, right;
} jpt_window_borders_t;

typedef struct {
    int width, height; /* client size */
    int x, y;          /* client origin that centres the decorated window in the area */
} jpt_window_fit_t;

/* Used when the window system cannot report real borders. */
static inline jpt_window_borders_t jpt_estimated_borders(float display_scale) {
    const float scale = display_scale > 0.0f ? display_scale : 1.0f;
    jpt_window_borders_t b = { 0, 0, 0, 0 };
    b.top = (int)(JPT_ESTIMATED_TITLE_BAR_HEIGHT * scale + 0.5f);
    return b;
}

/* Keeps the client size when the decorated window fits the area; otherwise shrinks it by one common factor. Only the
 * vertical borders limit the fit: Windows reports invisible side frames that may overhang the screen edge. */
static inline jpt_window_fit_t jpt_fit_window_to_area(int width, int height, jpt_window_borders_t borders, int area_x,
                                                      int area_y, int area_w, int area_h) {
    const int extra_w = borders.left + borders.right, extra_h = borders.top + borders.bottom;
    double scale = 1.0;
    jpt_window_fit_t fit;
    if (width > 0 && height > 0 && area_w > 0 && area_h > 0) {
        const double room_h = area_h - extra_h > 1 ? (double)(area_h - extra_h) : 1.0;
        const double by_w = (double)area_w / width, by_h = room_h / height;
        if (by_w < scale) scale = by_w;
        if (by_h < scale) scale = by_h;
    }
    fit.width = scale < 1.0 ? (int)(width * scale + 0.5) : width;
    fit.height = scale < 1.0 ? (int)(height * scale + 0.5) : height;
    if (fit.width < 1) fit.width = 1;
    if (fit.height < 1) fit.height = 1;
    fit.x = area_x + (area_w - (fit.width + extra_w)) / 2 + borders.left;
    fit.y = area_y + (area_h - (fit.height + extra_h)) / 2 + borders.top;
    return fit;
}

#endif
