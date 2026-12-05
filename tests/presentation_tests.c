/*
 * Headless checks of the window presentation policy: the game's screen changes size (menu, gameplay, videos) while
 * the host window is resized only with the first frame of the new screen, and the picture is the largest rectangle of
 * the game's shape centered in it. No window, no device.
 * Build: CMake target presentation_tests.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "jpt_display.h"

#ifdef _WIN32
#define SOURCE_FILE(name) JPT_SOURCE_DIR "\\" name
#else
#define SOURCE_FILE(name) JPT_SOURCE_DIR "/" name
#endif

static int s_failures, s_checks;

#define CHECK(cond)                                                                                                    \
    do {                                                                                                               \
        s_checks++;                                                                                                    \
        if (!(cond)) {                                                                                                 \
            s_failures++;                                                                                              \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                                                     \
        }                                                                                                              \
    } while (0)

static int view_is(const jpt_presentation_t* p, int left, int top, int right, int bottom) {
    return p->view.left == left && p->view.top == top && p->view.right == right && p->view.bottom == bottom;
}

static jpt_presentation_t shown(int host_w, int host_h, int guest_w, int guest_h) {
    jpt_presentation_t p;
    jpt_presentation_init(&p, 0);
    jpt_presentation_set_host(&p, host_w, host_h);
    jpt_presentation_set_guest(&p, guest_w, guest_h);
    return p;
}

static void test_four_by_three_in_widescreen_hosts(void) {
    jpt_presentation_t a = shown(2560, 1440, 1024, 768);
    jpt_presentation_t b = shown(1920, 1080, 1024, 768);
    jpt_presentation_t c = shown(1280, 720, 1024, 768);
    jpt_presentation_t d = shown(2560, 1440, 640, 480);
    CHECK(view_is(&a, 320, 0, 2240, 1440));
    CHECK(view_is(&b, 240, 0, 1680, 1080));
    CHECK(view_is(&c, 160, 0, 1120, 720));
    CHECK(view_is(&d, 320, 0, 2240, 1440));
}

static void test_other_shapes(void) {
    jpt_presentation_t wide = shown(1920, 1080, 2560, 1440);
    jpt_presentation_t tall = shown(960, 720, 2560, 1440);
    jpt_presentation_t ultra = shown(3440, 1440, 640, 480);
    CHECK(view_is(&wide, 0, 0, 1920, 1080));
    CHECK(view_is(&tall, 0, 90, 960, 630));
    CHECK(view_is(&ultra, 760, 0, 2680, 1440));
}

static void test_stretch_fills_the_client(void) {
    jpt_presentation_t p;
    jpt_presentation_init(&p, 1);
    jpt_presentation_set_host(&p, 2560, 1440);
    jpt_presentation_set_guest(&p, 640, 480);
    CHECK(view_is(&p, 0, 0, 2560, 1440));
}

/* The same two sizes always give the same view whatever the order they arrived in. */
static void test_view_does_not_depend_on_order(void) {
    jpt_presentation_t a, b;
    jpt_presentation_init(&a, 0);
    jpt_presentation_set_host(&a, 1920, 1080);
    jpt_presentation_set_guest(&a, 1024, 768);
    jpt_presentation_init(&b, 0);
    jpt_presentation_set_guest(&b, 1024, 768);
    jpt_presentation_set_host(&b, 1920, 1080);
    CHECK(memcmp(&a, &b, sizeof a) == 0);
}

static void test_pillarbox_offsets(void) {
    int hosts[][2] = { { 2560, 1440 }, { 1920, 1080 }, { 1280, 720 }, { 3440, 1440 }, { 1280, 1024 }, { 1001, 563 } };
    for (size_t i = 0; i < sizeof hosts / sizeof hosts[0]; i++) {
        jpt_presentation_t p = shown(hosts[i][0], hosts[i][1], 1024, 768);
        int view_w = p.view.right - p.view.left, view_h = p.view.bottom - p.view.top;
        CHECK(p.view.left >= 0 && p.view.top >= 0 && p.view.right <= hosts[i][0] && p.view.bottom <= hosts[i][1]);
        CHECK(abs(p.view.left - (hosts[i][0] - p.view.right)) <= 1); /* centered */
        CHECK(abs(p.view.top - (hosts[i][1] - p.view.bottom)) <= 1);
        CHECK(abs(view_w * 768 - view_h * 1024) <= 1024); /* shape kept to a pixel */
        CHECK(view_w == hosts[i][0] || view_h == hosts[i][1]); /* touches two opposite sides */
    }
}

static void test_mouse_mapping(void) {
    jpt_presentation_t p = shown(2560, 1440, 1024, 768);
    int x, y;
    CHECK(jpt_presentation_to_guest(&p, 1280, 720, &x, &y) && x == 512 && y == 384);
    CHECK(jpt_presentation_to_guest(&p, 320, 0, &x, &y) && x == 0 && y == 0);
    CHECK(jpt_presentation_to_guest(&p, 2239, 1439, &x, &y) && x == 1023 && y == 767);
    CHECK(!jpt_presentation_to_guest(&p, 319, 720, &x, &y) && x < 0); /* in the pillarbox */
    CHECK(!jpt_presentation_to_guest(&p, 2240, 720, &x, &y) && x >= 1024);
    CHECK(!jpt_presentation_to_guest(&p, 1280, -1, &x, &y) && y < 0);
    for (int gx = 0; gx < 1024; gx += 7) {
        int cx = p.view.left + (int)(((long long)gx * 1920 + 1023) / 1024), back_x, back_y;
        CHECK(jpt_presentation_to_guest(&p, cx, p.view.top + 100, &back_x, &back_y) && back_x == gx);
    }
    p = shown(960, 720, 2560, 1440); /* letterbox: bars above and below */
    CHECK(jpt_presentation_to_guest(&p, 480, 360, &x, &y) && x == 1280 && y == 720);
    CHECK(!jpt_presentation_to_guest(&p, 480, 89, &x, &y) && y < 0);
    CHECK(jpt_presentation_to_guest(&p, 959, 629, &x, &y) && x == 2557 && y == 1437);
    jpt_presentation_init(&p, 1);
    jpt_presentation_set_host(&p, 2560, 1440);
    jpt_presentation_set_guest(&p, 640, 480);
    CHECK(jpt_presentation_to_guest(&p, 2559, 1439, &x, &y) && x == 639 && y == 479);
}

/* Physical pixels at 100%, 150% and 225%: the same logical window gives the same shape at every scale. */
static void test_dpi_independence(void) {
    static const int scale_percent[] = { 100, 150, 225 };
    for (size_t i = 0; i < sizeof scale_percent / sizeof scale_percent[0]; i++) {
        int w = 1280 * scale_percent[i] / 100, h = 720 * scale_percent[i] / 100;
        jpt_presentation_t p = shown(w, h, 1024, 768);
        int view_w = p.view.right - p.view.left;
        CHECK(p.view.top == 0 && p.view.bottom == h);
        CHECK(abs(view_w - h * 4 / 3) <= 1);
        CHECK(abs(p.view.left - (w - p.view.right)) <= 1);
    }
}

static void test_degenerate_sizes(void) {
    jpt_presentation_t p;
    int x = 7, y = 7;
    jpt_presentation_init(&p, 0);
    CHECK(!jpt_presentation_to_guest(&p, 0, 0, &x, &y)); /* nothing known yet: no division by zero */
    CHECK(!jpt_presentation_set_host(&p, 0, 0) && !jpt_presentation_set_host(&p, -5, 100));
    CHECK(!jpt_presentation_set_guest(&p, 0, 480) && !jpt_presentation_set_guest(&p, 640, -1));
    CHECK(p.host.width == 0 && p.guest.width == 0);
    jpt_presentation_set_host(&p, 800, 600);
    CHECK(view_is(&p, 0, 0, 800, 600)); /* guest unknown: the whole client */
    CHECK(!jpt_presentation_to_guest(&p, 10, 10, &x, &y));
    jpt_presentation_set_guest(&p, 640, 480);
    CHECK(jpt_presentation_set_host(&p, 1, 1));
    CHECK(view_is(&p, 0, 0, 1, 1) && jpt_presentation_to_guest(&p, 0, 0, &x, &y) && x == 0 && y == 0);
    CHECK(!jpt_presentation_set_guest(&p, 0, 0) && p.guest.width == 640 && p.guest.height == 480);
    CHECK(p.host.width == 1 && p.host.height == 1);
    jpt_presentation_set_host(&p, 4096, 1);
    jpt_presentation_set_guest(&p, 4096, 4096);
    CHECK(view_is(&p, 2047, 0, 2048, 1));
    CHECK(jpt_presentation_to_guest(&p, 2047, 0, &x, &y) && x == 0 && y == 0);
    CHECK(!jpt_presentation_to_guest(&p, 0, 0, &x, &y) && x < 0);
}

static char* read_file(const char* path) {
    FILE* f = fopen(path, "rb");
    char* text;
    long size;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, 0, SEEK_SET);
    text = (char*)malloc((size_t)size + 1);
    if (text && fread(text, 1, (size_t)size, f) != (size_t)size) {
        free(text);
        text = NULL;
    }
    if (text) text[size] = 0;
    fclose(f);
    return text;
}

/* A copy of the function's text, valid until the next call. */
static char* function_body(const char* source, const char* signature) {
    static char* kept;
    const char* start = strstr(source, signature);
    const char* end;
    free(kept);
    kept = NULL;
    if (!start) return NULL;
    end = strstr(start, "\n}");
    if (!end) return NULL;
    kept = (char*)malloc((size_t)(end - start) + 3);
    if (!kept) return NULL;
    memcpy(kept, start, (size_t)(end - start) + 2);
    kept[(end - start) + 2] = 0;
    return kept;
}

/* The transition code itself: the handler that receives the game's screen size resizes nothing. */
static void test_transition_code_does_not_resize_the_window(void) {
    char* source = read_file(SOURCE_FILE("src/host/window_host.c"));
    char* body;
    CHECK(source != NULL);
    if (!source) return;
    body = function_body(source, "void window_host_set_display(HWND window, int width, int height, unsigned generation) {");
    CHECK(body != NULL);
    if (body) {
        CHECK(strstr(body, "jpt_presentation_request_guest") != NULL);
        CHECK(strstr(body, "jpt_presentation_set_guest") == NULL && strstr(body, "jpt_presentation_commit") == NULL);
        CHECK(strstr(body, "SetWindowPos") == NULL && strstr(body, "MoveWindow") == NULL);
        CHECK(strstr(body, "AdjustWindowRect") == NULL && strstr(body, "SetWindowLong") == NULL);
        CHECK(strstr(body, "ShowWindow") == NULL && strstr(body, "SetWindowPlacement") == NULL);
        CHECK(strstr(body, "GetWindowRect") == NULL && strstr(body, "round_div") == NULL);
    }
    free(source);
    source = read_file(SOURCE_FILE("src/host/ddraw/dd_device.c"));
    CHECK(source != NULL);
    if (source) {
        body = function_body(source, "static void sync_window_display(dd_device_t* d) {");
        CHECK(body != NULL);
        if (body) CHECK(strstr(body, "SetWindowPos") == NULL && strstr(body, "MoveWindow") == NULL);
        free(source);
    }
}

/* A presenter as the host runs it: the frame's generation is offered to the presentation just before it is shown. */
static jpt_rect_t show_frame(jpt_presentation_t* p, unsigned generation) {
    jpt_presentation_commit(p, generation);
    return p->view;
}

static jpt_presentation_t menu_at_960x720(void) {
    jpt_presentation_t p;
    jpt_presentation_init(&p, 0);
    jpt_presentation_set_host(&p, 960, 720);
    jpt_presentation_request_guest(&p, 640, 480, 1);
    return p;
}

static void test_request_keeps_the_active_screen(void) {
    jpt_presentation_t p = menu_at_960x720();
    CHECK(p.guest.width == 640 && p.generation == 1 && !p.has_pending && view_is(&p, 0, 0, 960, 720));
    CHECK(!jpt_presentation_request_guest(&p, 2560, 1440, 2));
    CHECK(p.guest.width == 640 && p.guest.height == 480 && view_is(&p, 0, 0, 960, 720));
    CHECK(p.has_pending && p.pending_guest.width == 2560 && p.pending_guest.height == 1440 && p.pending_generation == 2);
}

static void test_first_frame_of_the_new_generation_commits(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(jpt_presentation_commit(&p, 2));
    CHECK(p.guest.width == 2560 && p.guest.height == 1440 && p.generation == 2 && !p.has_pending);
    CHECK(view_is(&p, 0, 90, 960, 630));
    CHECK(!jpt_presentation_commit(&p, 2)); /* later frames of it change nothing */
    CHECK(view_is(&p, 0, 90, 960, 630));
}

/* The reported bug: the menu is still on screen after SetDisplayMode, and showing it again must not squeeze it. */
static void test_old_frames_never_recompute_the_view(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_rect_t before = p.view, view;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    for (int i = 0; i < 5; i++) {
        view = show_frame(&p, 1);
        CHECK(memcmp(&view, &before, sizeof view) == 0 && p.guest.width == 640 && p.has_pending);
    }
    CHECK(!jpt_presentation_commit(&p, 0) && !jpt_presentation_commit(&p, 3) && p.guest.width == 640);
    view = show_frame(&p, 2);
    CHECK(view.left == 0 && view.top == 90 && view.right == 960 && view.bottom == 630);
    CHECK(p.guest.width == 2560 && !p.has_pending);
}

static void test_mouse_follows_the_active_screen(void) {
    jpt_presentation_t p = menu_at_960x720();
    int x, y;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(jpt_presentation_to_guest(&p, 480, 360, &x, &y) && x == 320 && y == 240); /* still the 640x480 menu */
    CHECK(jpt_presentation_to_guest(&p, 959, 719, &x, &y) && x == 639 && y == 479);
    CHECK(jpt_presentation_to_guest(&p, 480, 40, &x, &y) && y == 26); /* the old picture covers the top rows */
    jpt_presentation_commit(&p, 2);
    CHECK(jpt_presentation_to_guest(&p, 480, 360, &x, &y) && x == 1280 && y == 720);
    CHECK(!jpt_presentation_to_guest(&p, 480, 40, &x, &y) && y < 0); /* the new letterbox bar */
}

static void test_mouse_switches_with_the_commit(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_presentation_t before;
    int bx, by, ax, ay;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    before = p;
    jpt_presentation_commit(&p, 1); /* a stale frame: the transform is the one it was */
    CHECK(memcmp(&before, &p, sizeof p) == 0);
    jpt_presentation_to_guest(&p, 700, 300, &bx, &by);
    CHECK(jpt_presentation_commit(&p, 2));
    jpt_presentation_to_guest(&p, 700, 300, &ax, &ay);
    CHECK(bx == 466 && by == 200 && ax == 1866 && ay == 560);
    CHECK(p.view.top == 90); /* the view and the transform changed in the same step */
}

static void test_only_the_final_generation_commits(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    jpt_presentation_request_guest(&p, 1024, 576, 3);
    CHECK(p.has_pending && p.pending_guest.width == 1024 && p.pending_generation == 3);
    CHECK(!jpt_presentation_commit(&p, 2) && p.guest.width == 640);
    CHECK(jpt_presentation_commit(&p, 3));
    CHECK(p.guest.width == 1024 && p.guest.height == 576 && view_is(&p, 0, 90, 960, 630));
    CHECK(!jpt_presentation_commit(&p, 2) && p.guest.width == 1024);
}

static void test_returning_to_the_active_size_cancels(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(!jpt_presentation_request_guest(&p, 640, 480, 3));
    CHECK(!p.has_pending && !jpt_presentation_commit(&p, 2) && p.guest.width == 640 && view_is(&p, 0, 0, 960, 720));
}

static void test_gameplay_back_to_menu(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_rect_t view;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    show_frame(&p, 2);
    jpt_presentation_request_guest(&p, 640, 480, 3);
    view = show_frame(&p, 2); /* a gameplay frame after the request keeps the gameplay view */
    CHECK(view.top == 90 && view.bottom == 630 && p.guest.width == 2560);
    view = show_frame(&p, 3);
    CHECK(view.top == 0 && view.bottom == 720 && p.guest.width == 640 && p.generation == 3);
}

static void test_host_changes_stay_immediate(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(jpt_presentation_set_host(&p, 1600, 900)); /* manual resize, F11 or a DPI change */
    CHECK(view_is(&p, 200, 0, 1400, 900) && p.guest.width == 640 && p.has_pending);
    CHECK(jpt_presentation_set_host(&p, 2560, 1440)); /* full screen */
    CHECK(view_is(&p, 320, 0, 2240, 1440) && p.guest.width == 640 && p.has_pending);
    jpt_presentation_commit(&p, 2);
    CHECK(view_is(&p, 0, 0, 2560, 1440));
    CHECK(jpt_presentation_set_host(&p, 1920, 1080));
    CHECK(view_is(&p, 0, 0, 1920, 1080));
}

static void test_next_view_is_what_the_commit_gives(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_rect_t next = jpt_presentation_next_view(&p);
    CHECK(next.left == 0 && next.top == 0 && next.right == 960 && next.bottom == 720);
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    next = jpt_presentation_next_view(&p);
    CHECK(next.top == 90 && next.bottom == 630 && view_is(&p, 0, 0, 960, 720));
}

static void test_requests_with_nothing_shown_or_invalid(void) {
    jpt_presentation_t p, empty;
    jpt_presentation_init(&p, 0);
    CHECK(!jpt_presentation_request_guest(&p, 0, 480, 1) && !jpt_presentation_request_guest(&p, 640, -1, 1));
    CHECK(p.guest.width == 0 && !p.has_pending);
    jpt_presentation_set_host(&p, 800, 600);
    CHECK(jpt_presentation_request_guest(&p, 640, 480, 1)); /* nothing on screen to protect: active at once */
    CHECK(p.guest.width == 640 && !p.has_pending && p.generation == 1);
    CHECK(!jpt_presentation_request_guest(&p, 0, 0, 2) && !p.has_pending);
    CHECK(!jpt_presentation_commit(&p, 0));
    jpt_presentation_init(&empty, 0);
    CHECK(!jpt_presentation_commit(&empty, 0));
    CHECK(jpt_presentation_next_view(&empty).right == 0);
}

/* The presenters commit just before the swap chain's Present, and the DirectDraw layer stamps frames. */
static void test_presenters_commit_before_present(void) {
    char* present = read_file(SOURCE_FILE("src/host/ddraw/d3d11_present.c"));
    char* dd_surface = read_file(SOURCE_FILE("src/host/ddraw/dd_surface.c"));
    char* body;
    CHECK(present != NULL && dd_surface != NULL);
    if (present) {
        body = function_body(present, "int present_submit(int vsync, unsigned generation) {");
        CHECK(body != NULL);
        if (body) {
            char* commit = strstr(body, "window_host_frame_commit(generation)");
            char* swap = strstr(body, "IDXGISwapChain_Present");
            CHECK(commit && swap && commit < swap);
        }
        body = function_body(present, "void d3d11_present_frame(HWND window, const BYTE* bits, LONG pitch, const RECT* source, const DDPIXELFORMAT* format,");
        CHECK(body != NULL);
        if (body) {
            char* commit = strstr(body, "window_host_frame_commit(generation)");
            char* swap = strstr(body, "IDXGISwapChain_Present");
            CHECK(commit && swap && commit < swap);
        }
    }
    if (dd_surface) {
        CHECK(strstr(dd_surface, "front->display_generation") != NULL);
        CHECK(strstr(dd_surface, "s->display_generation = dd_display_generation()") != NULL);
    }
    free(present);
    free(dd_surface);
}

/* The host window as the window host drives it: Window size Auto follows the game's shape, a fixed size does not. */
#define FRAME_W 16
#define FRAME_H 39
#define WORK_W 1920
#define WORK_H 1040

static jpt_commit_t present_frame_of(jpt_presentation_t* p, unsigned generation, int follow) {
    return jpt_presentation_commit_frame(p, generation, follow, FRAME_W, FRAME_H, WORK_W, WORK_H);
}

static int host_is(const jpt_presentation_t* p, int w, int h) { return p->host.width == w && p->host.height == h; }

static void test_auto_window_waits_for_the_new_generation(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_commit_t c;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(host_is(&p, 960, 720) && view_is(&p, 0, 0, 960, 720)); /* A: the request alone changes nothing */
    c = present_frame_of(&p, 1, 1);
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 720)); /* C: an old frame cannot resize */
    c = present_frame_of(&p, 1, 1);
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 720) && view_is(&p, 0, 0, 960, 720));
    c = present_frame_of(&p, 2, 1); /* B: the first frame of the new generation */
    CHECK(c.committed && c.resize && c.client.width == 960 && c.client.height == 540);
    CHECK(host_is(&p, 960, 540) && view_is(&p, 0, 0, 960, 540) && p.guest.width == 2560);
    c = present_frame_of(&p, 2, 1);
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 540));
}

static void test_auto_window_returns_with_the_menu_frame(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_commit_t c;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    present_frame_of(&p, 2, 1);
    jpt_presentation_request_guest(&p, 640, 480, 3);
    c = present_frame_of(&p, 2, 1); /* D: gameplay frames keep the gameplay geometry */
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 540) && p.guest.width == 2560);
    c = present_frame_of(&p, 3, 1);
    CHECK(c.committed && c.resize && c.client.width == 960 && c.client.height == 720);
    CHECK(host_is(&p, 960, 720) && view_is(&p, 0, 0, 960, 720) && p.guest.width == 640);
}

static void test_fixed_window_never_resizes(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_commit_t c;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    c = present_frame_of(&p, 2, 0); /* E */
    CHECK(c.committed && !c.resize && host_is(&p, 960, 720) && view_is(&p, 0, 90, 960, 630));
    jpt_presentation_request_guest(&p, 640, 480, 3);
    c = present_frame_of(&p, 3, 0);
    CHECK(c.committed && !c.resize && host_is(&p, 960, 720) && view_is(&p, 0, 0, 960, 720));
}

static void test_mouse_changes_with_the_window(void) {
    jpt_presentation_t p = menu_at_960x720();
    int x, y;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(jpt_presentation_to_guest(&p, 700, 500, &x, &y) && x == 466 && y == 333); /* F: old window, old screen */
    present_frame_of(&p, 1, 1);
    CHECK(host_is(&p, 960, 720) && jpt_presentation_to_guest(&p, 700, 500, &x, &y) && x == 466 && y == 333);
    present_frame_of(&p, 2, 1);
    CHECK(host_is(&p, 960, 540) && jpt_presentation_to_guest(&p, 700, 500, &x, &y) && x == 1866 && y == 1333);
    CHECK(jpt_presentation_to_guest(&p, 480, 270, &x, &y) && x == 1280 && y == 720);
}

static void test_two_quick_generations_resize_once(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_commit_t c;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    jpt_presentation_request_guest(&p, 1024, 768, 3); /* G: the second request is 4:3 again */
    c = present_frame_of(&p, 2, 1);
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 720) && p.guest.width == 640);
    jpt_presentation_request_guest(&p, 1280, 720, 4);
    c = present_frame_of(&p, 3, 1);
    CHECK(!c.committed && !c.resize && host_is(&p, 960, 720));
    c = present_frame_of(&p, 4, 1);
    CHECK(c.committed && c.resize && host_is(&p, 960, 540) && p.guest.width == 1280);
}

static void test_full_screen_and_manual_sizes_are_immediate(void) {
    jpt_presentation_t p = menu_at_960x720();
    jpt_commit_t c;
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(jpt_presentation_set_host(&p, 1920, 1080)); /* I: F11 does not wait for any frame */
    CHECK(host_is(&p, 1920, 1080) && p.has_pending && p.guest.width == 640 && view_is(&p, 240, 0, 1680, 1080));
    c = present_frame_of(&p, 2, 0); /* full screen: the window is not resized to the game's shape */
    CHECK(c.committed && !c.resize && host_is(&p, 1920, 1080) && view_is(&p, 0, 0, 1920, 1080));
}

/* A fixed window sees every screen the game goes through and keeps its size. */
static void test_guest_screens_never_touch_a_fixed_host(void) {
    static const int steps[][2] = { { 640, 480 }, { 2560, 1440 }, { 640, 480 }, { 1024, 576 }, { 800, 600 },
                                    { 640, 480 }, { 2560, 1440 }, { 640, 480 } };
    jpt_presentation_t p;
    unsigned generation = 1;
    jpt_presentation_init(&p, 0);
    jpt_presentation_set_host(&p, 2560, 1440);
    for (size_t i = 0; i < sizeof steps / sizeof steps[0]; i++) {
        jpt_presentation_request_guest(&p, steps[i][0], steps[i][1], ++generation);
        present_frame_of(&p, generation, 0);
        CHECK(host_is(&p, 2560, 1440));
        CHECK(p.guest.width == steps[i][0] && p.guest.height == steps[i][1]);
    }
}

/* No frame of an old generation is ever shown in a window of the new one: every window change is made by the commit
 * of the generation being presented. */
static void test_old_frame_never_meets_the_new_window(void) {
    static const unsigned frames[] = { 1, 1, 1, 2, 2, 2, 2, 2, 3, 3, 3, 3, 5, 5, 3 };
    static const struct { size_t before_frame; int w, h; unsigned generation; } requests[] = {
        { 0, 2560, 1440, 2 }, { 6, 640, 480, 3 }, { 10, 1920, 1080, 5 }
    };
    jpt_presentation_t p = menu_at_960x720();
    for (size_t i = 0; i < sizeof frames / sizeof frames[0]; i++) {
        jpt_presentation_t before;
        jpt_commit_t c;
        for (size_t r = 0; r < sizeof requests / sizeof requests[0]; r++)
            if (requests[r].before_frame == i)
                jpt_presentation_request_guest(&p, requests[r].w, requests[r].h, requests[r].generation);
        before = p;
        c = present_frame_of(&p, frames[i], 1);
        if (!c.committed) {
            CHECK(host_is(&p, before.host.width, before.host.height) && memcmp(&p.view, &before.view, sizeof p.view) == 0);
            CHECK(p.generation == before.generation && !c.resize);
        } else {
            CHECK(p.generation == frames[i]); /* the window changed only for the generation shown */
        }
    }
    CHECK(host_is(&p, 960, 540) && p.guest.width == 1920 && p.generation == 5);
}

static void test_auto_client_fits_and_scales(void) {
    jpt_size_t big = { 1888, 1062 }, wide = { 960, 540 }, dpi150 = { 1440, 1080 };
    jpt_size_t guest43 = { 1024, 768 }, guest169 = { 2560, 1440 }, none = { 0, 0 };
    jpt_size_t r = jpt_auto_client(big, guest43, FRAME_W, FRAME_H, WORK_W, WORK_H);
    CHECK(r.height == WORK_H - FRAME_H && abs(r.width - 1335) <= 1); /* fits the work area, shape kept */
    r = jpt_auto_client(wide, guest43, FRAME_W, FRAME_H, WORK_W, WORK_H);
    CHECK(r.width == 960 && r.height == 720);
    r = jpt_auto_client(dpi150, guest169, 24, 59, 2880, 1560); /* 150%: the same shape rule */
    CHECK(r.width == 1440 && r.height == 810);
    r = jpt_auto_client(dpi150, guest169, 32, 88, 3840, 2080); /* 225% */
    CHECK(r.width == 1440 && r.height == 810);
    r = jpt_auto_client(wide, none, FRAME_W, FRAME_H, WORK_W, WORK_H);
    CHECK(r.width == 960 && r.height == 540);
    r = jpt_auto_client(none, guest43, FRAME_W, FRAME_H, WORK_W, WORK_H);
    CHECK(r.width == 0 && r.height == 0);
    r = jpt_auto_client(wide, guest169, FRAME_W, FRAME_H, 0, 0); /* an unknown work area never shrinks */
    CHECK(r.width == 960 && r.height == 540);
}

static void test_window_host_follows_only_in_auto(void) {
    char* source = read_file(SOURCE_FILE("src/host/window_host.c"));
    char* body;
    CHECK(source != NULL);
    if (!source) return;
    body = function_body(source, "static int window_follows_guest(void) {");
    CHECK(body != NULL);
    if (body) {
        CHECK(strstr(body, "fixed_window_size()") && strstr(body, "s.cfg.stretch") && strstr(body, "s.fullscreen") &&
              strstr(body, "IsZoomed") && strstr(body, "IsIconic"));
    }
    body = function_body(source, "void window_host_frame_commit(unsigned generation) {");
    CHECK(body != NULL);
    if (body) {
        char* commit = strstr(body, "jpt_presentation_commit_frame");
        char* resize = strstr(body, "SetWindowPos");
        char* layout = strstr(body, "layout_surface()");
        CHECK(commit && resize && layout && commit < resize && resize < layout);
    }
    free(source);
}

/* The presentation surface before, between and after swap chains: black or a presented frame, never white. */
static int surface_ok(const jpt_surface_t* s, int frame_ready, int frame_held) {
    return jpt_surface_source_allowed(jpt_surface_shown(s, frame_ready, frame_held));
}

static void test_surface_sources_allowed(void) {
    CHECK(!jpt_surface_source_allowed(JPT_SURFACE_UNINITIALIZED));
    CHECK(!jpt_surface_source_allowed(JPT_SURFACE_SYSTEM_DEFAULT));
    CHECK(jpt_surface_source_allowed(JPT_SURFACE_BLACK));
    CHECK(jpt_surface_source_allowed(JPT_SURFACE_LAST_FRAME));
    CHECK(jpt_surface_source_allowed(JPT_SURFACE_NEW_FRAME));
}

static void test_surface_never_white_in_any_state(void) {
    for (int window = 0; window < 2; window++)
        for (int target = 0; target < 2; target++)
            for (int presented = 0; presented < 2; presented++)
                for (int ready = 0; ready < 2; ready++)
                    for (int held = 0; held < 2; held++) {
                        jpt_surface_t s;
                        jpt_surface_source_t shown;
                        s.window = window;
                        s.target = target;
                        s.presented = presented;
                        shown = jpt_surface_shown(&s, ready, held);
                        CHECK(shown != JPT_SURFACE_UNINITIALIZED && shown != JPT_SURFACE_SYSTEM_DEFAULT);
                        CHECK(jpt_surface_source_allowed(shown));
                        if (!presented) CHECK(shown != JPT_SURFACE_LAST_FRAME);
                    }
}

static void test_surface_window_not_ready(void) {
    jpt_surface_t s;
    jpt_surface_init(&s);
    CHECK(!jpt_surface_paints_black(&s));
    jpt_surface_target_created(&s);
    jpt_surface_frame_presented(&s);
    CHECK(!s.target && !s.presented);
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_BLACK);
}

static void test_surface_target_not_ready(void) {
    jpt_surface_t s;
    jpt_surface_init(&s);
    jpt_surface_window_created(&s);
    CHECK(jpt_surface_paints_black(&s));
    /* The video overlay's present is not a frame of this surface. */
    jpt_surface_frame_presented(&s);
    CHECK(jpt_surface_paints_black(&s));
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_BLACK);
    CHECK(jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_BLACK);
}

static void test_surface_black_until_first_frame(void) {
    jpt_surface_t s;
    jpt_surface_window_created(&s);
    jpt_surface_target_created(&s);
    CHECK(jpt_surface_paints_black(&s));
    CHECK(jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_BLACK);
    /* A blank present held before anything was shown keeps the black, not an unpainted surface. */
    CHECK(jpt_surface_shown(&s, 1, 1) == JPT_SURFACE_BLACK);
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_NEW_FRAME);
    jpt_surface_frame_presented(&s);
    CHECK(!jpt_surface_paints_black(&s));
    CHECK(jpt_surface_shown(&s, 1, 1) == JPT_SURFACE_LAST_FRAME);
}

static void test_surface_fullscreen_transition(void) {
    jpt_surface_t s;
    jpt_presentation_t p;
    jpt_surface_window_created(&s);
    jpt_presentation_init(&p, 0);
    /* Windowed 960x720 at creation, borderless 1920x1080 at once, still before the first frame. */
    jpt_presentation_set_host(&p, 960, 720);
    CHECK(jpt_surface_paints_black(&s) && surface_ok(&s, 0, 0));
    jpt_presentation_set_host(&p, 1920, 1080);
    CHECK(view_is(&p, 0, 0, 1920, 1080));
    CHECK(jpt_surface_paints_black(&s) && jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_BLACK);
    jpt_surface_target_created(&s);
    jpt_surface_frame_presented(&s);
    /* F11 later: the compositor stretches the last frame until the next one; GDI stays off the flip surface. */
    jpt_presentation_set_host(&p, 960, 720);
    CHECK(!jpt_surface_paints_black(&s));
    CHECK(jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_LAST_FRAME);
}

static void test_surface_swapchain_recreation(void) {
    jpt_surface_t s;
    jpt_surface_window_created(&s);
    jpt_surface_target_created(&s);
    jpt_surface_frame_presented(&s);
    /* ResizeBuffers or a Vulkan swapchain made with the old one as predecessor keeps the frame on screen. */
    jpt_surface_target_created(&s);
    CHECK(s.presented && jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_LAST_FRAME);
    /* Device lost or the renderer released: the surface's own pixels show again, painted black. */
    jpt_surface_target_lost(&s);
    CHECK(jpt_surface_paints_black(&s));
    CHECK(jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_BLACK);
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_BLACK);
    jpt_surface_target_created(&s);
    CHECK(jpt_surface_paints_black(&s) && jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_NEW_FRAME);
    jpt_surface_frame_presented(&s);
    CHECK(!jpt_surface_paints_black(&s));
}

static void test_surface_resolution_transition(void) {
    jpt_surface_t s;
    jpt_presentation_t p;
    jpt_surface_window_created(&s);
    jpt_surface_target_created(&s);
    jpt_presentation_init(&p, 0);
    jpt_presentation_set_host(&p, 1920, 1080);
    jpt_presentation_request_guest(&p, 640, 480, 1);
    jpt_surface_frame_presented(&s);
    /* Menu -> level: SetDisplayMode 2560x1440 is pending, held blank presents keep the loading picture. */
    jpt_presentation_request_guest(&p, 2560, 1440, 2);
    CHECK(p.has_pending);
    CHECK(jpt_surface_shown(&s, 1, 1) == JPT_SURFACE_LAST_FRAME);
    CHECK(jpt_surface_shown(&s, 0, 0) == JPT_SURFACE_LAST_FRAME);
    CHECK(jpt_presentation_commit(&p, 2));
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_NEW_FRAME);
    CHECK(!jpt_surface_paints_black(&s));
}

enum { EV_WINDOW, EV_LAYOUT, EV_TARGET, EV_FRAME, EV_HOLD, EV_LOST, EV_RESIZE_TARGET, EV_END };

/* Event order of each presenter: D3D11 makes its swap chain inside the first present, Vulkan when its renderer is made
 * for the surface; a custom level session differs from the campaign only by the level it loads. */
static const int k_d3d11_session[] = { EV_WINDOW, EV_LAYOUT, EV_HOLD, EV_TARGET, EV_FRAME, EV_HOLD, EV_FRAME,
                                       EV_RESIZE_TARGET, EV_HOLD, EV_FRAME, EV_END };
static const int k_vulkan_session[] = { EV_WINDOW, EV_LAYOUT, EV_HOLD, EV_TARGET, EV_FRAME, EV_HOLD, EV_RESIZE_TARGET,
                                        EV_FRAME, EV_LOST, EV_LAYOUT, EV_TARGET, EV_HOLD, EV_FRAME, EV_END };

static int run_session(const int* events, int custom_level) {
    jpt_surface_t s;
    int bad = 0;
    (void)custom_level;
    jpt_surface_init(&s);
    for (const int* e = events; *e != EV_END; e++) {
        switch (*e) {
        case EV_WINDOW: jpt_surface_window_created(&s); break;
        case EV_TARGET: jpt_surface_target_created(&s); break;
        case EV_RESIZE_TARGET: jpt_surface_target_created(&s); break;
        case EV_FRAME:
            if (jpt_surface_shown(&s, 1, 0) != JPT_SURFACE_NEW_FRAME) bad++;
            jpt_surface_frame_presented(&s);
            break;
        case EV_LOST: jpt_surface_target_lost(&s); break;
        default: break;
        }
        if (!surface_ok(&s, 0, 0) || !surface_ok(&s, 1, 1)) bad++;
        if (*e != EV_FRAME && !s.presented && !jpt_surface_paints_black(&s)) bad++;
        if (s.presented && jpt_surface_shown(&s, 1, 1) != JPT_SURFACE_LAST_FRAME) bad++;
    }
    return bad;
}

static void test_surface_sessions_and_presenters(void) {
    CHECK(run_session(k_d3d11_session, 0) == 0);
    CHECK(run_session(k_d3d11_session, 1) == 0);
    CHECK(run_session(k_vulkan_session, 0) == 0);
    CHECK(run_session(k_vulkan_session, 1) == 0);
}

static int ordered(const char* body, const char* a, const char* b) {
    const char* x = strstr(body, a);
    const char* y = strstr(body, b);
    return x && y && x < y;
}

static void test_window_host_surface_is_black(void) {
    char* source = read_file(SOURCE_FILE("src/host/window_host.c"));
    char* body;
    CHECK(source != NULL);
    if (!source) return;
    body = function_body(source, "static HWND create_surface(HWND parent) {");
    CHECK(body && strstr(body, "wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH)"));
    body = function_body(source, "static LRESULT CALLBACK surface_proc(HWND window, UINT msg, WPARAM wparam, LPARAM lparam) {");
    CHECK(body && strstr(body, "WM_ERASEBKGND") && strstr(body, "WM_PAINT") && strstr(body, "BLACK_BRUSH") &&
          strstr(body, "jpt_surface_paints_black"));
    body = function_body(source, "void shim_CreateWindowExA(void) {");
    CHECK(body && strstr(body, "style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;") && !strstr(body, "WS_VISIBLE") &&
          strstr(body, "show_main_window(window)"));
    body = function_body(source, "static void show_main_window(HWND window) {");
    CHECK(body && ordered(body, "cloak_window(window, TRUE)", "ShowWindow(window, SW_SHOW)") &&
          ordered(body, "ShowWindow(window, SW_SHOW)", "attach(window)") &&
          ordered(body, "attach(window)", "paint_surface_black()") &&
          ordered(body, "paint_surface_black()", "cloak_window(window, FALSE)"));
    body = function_body(source, "static void layout_surface(void) {");
    CHECK(body && ordered(body, "SetWindowPos(s.surface", "paint_surface_black()"));
    body = function_body(source, "void window_host_frame_presented(void) {");
    CHECK(body && strstr(body, "jpt_surface_frame_presented(&s.surf)"));
    body = function_body(source, "void window_host_presentation_target(int ready) {");
    CHECK(body && ordered(body, "jpt_surface_target_lost(&s.surf)", "paint_surface_black()"));
    free(source);
}

static void test_presenters_report_targets_and_clear(void) {
    char* present = read_file(SOURCE_FILE("src/host/ddraw/d3d11_present.c"));
    char* vk_win = read_file(SOURCE_FILE("src/host/ddraw/vk_win_renderer.c"));
    char* vk_swapchain = read_file(SOURCE_FILE("src/vulkan/vk_swapchain.c"));
    char* vk_renderer = read_file(SOURCE_FILE("src/vulkan/vk_renderer.c"));
    char* body;
    CHECK(present && vk_win && vk_swapchain && vk_renderer);
    if (present) {
        body = function_body(present, "static int create_swapchain(HWND window, UINT width, UINT height) {");
        CHECK(body && strstr(body, "window_host_presentation_target(1)"));
        body = function_body(present, "void d3d11_present_release(void) {");
        CHECK(body && ordered(body, "IDXGISwapChain_Release", "window_host_presentation_target(0)"));
        body = function_body(present, "ID3D11RenderTargetView* present_target(HWND window, UINT width, UINT height) {");
        CHECK(body && ordered(body, "CreateRenderTargetView", "ClearRenderTargetView(s_p.context, s_p.back_rtv, k_black)"));
        CHECK(strstr(present, "k_black[4] = { 0.0f, 0.0f, 0.0f, 1.0f }") != NULL);
    }
    if (vk_win) {
        body = function_body(vk_win, "static void release_vk_instance(void) {");
        CHECK(body && ordered(body, "jpt_vk_renderer_destroy(V.vk)", "window_host_presentation_target(0)"));
        body = function_body(vk_win, "static int ensure_vk_renderer(HWND game_window, uint32_t legacy_w, uint32_t legacy_h) {");
        CHECK(body && ordered(body, "jpt_vk_renderer_create", "window_host_presentation_target(1)"));
    }
    if (vk_swapchain) {
        body = function_body(vk_swapchain, "static int ensure_present_render_pass(");
        CHECK(body && strstr(body, "color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR") &&
              strstr(body, "color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED"));
    }
    if (vk_renderer) {
        const char* pass = strstr(vk_renderer, "rpbi.renderPass = r->sc.present_pass;");
        CHECK(pass && strstr(pass, "rpbi.pClearValues = &clear_black;"));
        CHECK(strstr(vk_renderer, "memset(&clear_black, 0, sizeof clear_black);\r\n    clear_black.color.float32[3] = 1.0f;") ||
              strstr(vk_renderer, "memset(&clear_black, 0, sizeof clear_black);\n    clear_black.color.float32[3] = 1.0f;"));
    }
    free(present);
    free(vk_win);
    free(vk_swapchain);
    free(vk_renderer);
}

static void test_frontend_release_forgets_the_layer(void) {
    char* source = read_file(SOURCE_FILE("src/host/ddraw/d3d11_renderer.c"));
    char* body;
    CHECK(source != NULL);
    if (!source) return;
    body = function_body(source, "static void d3d11_be_frontend_release(void) {");
    /* The caller frees the layer right after this call: a present that is not held must not upload from it again. */
    CHECK(body && strstr(body, "R.fe.pixels = NULL") && strstr(body, "R.fe.pointer = NULL") &&
          strstr(body, "R.fe.w = R.fe.h = 0") && strstr(body, "R.fe.pointer_size = 0"));
    free(source);
}

static void test_client_size_for_dpi(void) {
    static const struct {
        unsigned dpi;
        int w, h;
    } k[] = { { 96, 640, 480 },   { 120, 800, 600 },   { 144, 960, 720 },
              { 192, 1280, 960 }, { 216, 1440, 1080 }, { 288, 1920, 1440 } };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        jpt_size_t content = { 640, 480 };
        jpt_size_t client = jpt_client_size_for_dpi(content, k[i].dpi);
        CHECK(client.width == k[i].w && client.height == k[i].h);
    }
    jpt_size_t empty = { 0, 480 }, content = { 640, 480 };
    CHECK(jpt_client_size_for_dpi(empty, 288).width == 0);
    CHECK(jpt_client_size_for_dpi(content, 0).width == 640); /* no DPI: 100% */
}

static void test_menu_press_on_the_canvas(void) {
    jpt_presentation_t widescreen = shown(1920, 1080, 1920, 1080); /* 16:9 game screen, 4:3 canvas 240..1680 */
    jpt_presentation_t window300 = shown(1920, 1440, 1920, 1080);  /* a 300% Auto window of that screen */
    jpt_presentation_t small = shown(800, 600, 800, 600);          /* software renderer's compatibility menu */
    CHECK(jpt_ui_canvas_accepts_press(&widescreen, 240, 540));
    CHECK(jpt_ui_canvas_accepts_press(&widescreen, 1679, 1079));
    CHECK(!jpt_ui_canvas_accepts_press(&widescreen, 239, 540));  /* pillarbox */
    CHECK(!jpt_ui_canvas_accepts_press(&widescreen, 1680, 540));
    CHECK(jpt_ui_canvas_accepts_press(&window300, 960, 720));
    CHECK(jpt_ui_canvas_accepts_press(&window300, 240, 180)); /* canvas top-left in the window */
    CHECK(!jpt_ui_canvas_accepts_press(&window300, 239, 720));
    CHECK(!jpt_ui_canvas_accepts_press(&window300, 960, 179)); /* letterbox above the picture */
    CHECK(jpt_ui_canvas_accepts_press(&small, 0, 0) && jpt_ui_canvas_accepts_press(&small, 799, 599));
    /* A press waits for the canvas the game drew: with nothing shown there is no screen to accept it. */
    CHECK(!jpt_ui_canvas_accepts_press(&small, -1, 0));
    CHECK(!jpt_ui_canvas_accepts_press(NULL, 0, 0));
    /* Monitors are physical pixels; the client-relative transform is the same wherever the window sits. */
    {
        int origin_x = -1920, origin_y = 0; /* a second monitor left of the primary */
        int screen_x = origin_x + 960, screen_y = origin_y + 720;
        int x, y;
        CHECK(jpt_presentation_to_guest(&window300, screen_x - origin_x, screen_y - origin_y, &x, &y) && x == 960 &&
              y == 540);
    }
}

static void test_guest_raster_bounds(void) {
    CHECK(jpt_raster_565_valid(640, 480, 16, 640, 16384));
    CHECK(jpt_raster_565_valid(16384, 16384, 16, 16384, 16384)); /* the largest product still fits 32 bits */
    CHECK(jpt_raster_565_valid(320, 240, 16, 512, 4096));        /* padded rows are fine */
    CHECK(!jpt_raster_565_valid(640, 480, 32, 640, 16384));      /* not RGB565 */
    CHECK(!jpt_raster_565_valid(0, 480, 16, 640, 16384));
    CHECK(!jpt_raster_565_valid(640, 0, 16, 640, 16384));
    CHECK(!jpt_raster_565_valid(640, 480, 16, 639, 16384));      /* a pitch narrower than the row */
    CHECK(!jpt_raster_565_valid(640, 480, 16, 0xFFFFFFF0u, 16384)); /* a pitch whose rows would wrap */
    CHECK(!jpt_raster_565_valid(16385, 480, 16, 16385, 16384));
    CHECK(!jpt_raster_565_valid(8192, 480, 16, 8192, 4096)); /* a side beyond the caller's limit */
}

static void test_present_retry_backoff(void) {
    jpt_present_failure_t f;
    memset(&f, 0, sizeof f);
    CHECK(jpt_present_retry_due(&f, 1, 1920, 1080, 1, 1000)); /* never failed */
    jpt_present_failed(&f, 1, 1920, 1080, 1, 1000);
    CHECK(!jpt_present_retry_due(&f, 1, 1920, 1080, 1, 1499)); /* one attempt: 500 ms */
    CHECK(jpt_present_retry_due(&f, 1, 1920, 1080, 1, 1500));
    jpt_present_failed(&f, 1, 1920, 1080, 1, 1500);
    CHECK(!jpt_present_retry_due(&f, 1, 1920, 1080, 1, 2499)); /* two attempts: 1000 ms */
    CHECK(jpt_present_retry_due(&f, 1, 1920, 1080, 1, 2500));
    CHECK(jpt_present_retry_due(&f, 2, 1920, 1080, 1, 2500)); /* another window */
    CHECK(jpt_present_retry_due(&f, 1, 1920, 1440, 1, 2500)); /* another size */
    CHECK(jpt_present_retry_due(&f, 1, 1920, 1080, 2, 2500)); /* a new device */
    CHECK(jpt_present_retry_delay_ms(1) == 500 && jpt_present_retry_delay_ms(2) == 1000 &&
          jpt_present_retry_delay_ms(3) == 2000 && jpt_present_retry_delay_ms(4) == 4000 &&
          jpt_present_retry_delay_ms(5) == 8000 && jpt_present_retry_delay_ms(9) == 8000);
    jpt_present_succeeded(&f);
    CHECK(f.window == 0 && f.attempts == 0 && jpt_present_retry_due(&f, 1, 1920, 1080, 1, 2500));
}

/* The menu held outside the UI frame, as when the game draws and flips from its window procedure: the picture froze. */
static void test_menu_hold_gives_up_outside_the_ui_frame(void) {
    jpt_present_hold_t h;
    unsigned long long now = 1000;
    unsigned held = 0;
    memset(&h, 0, sizeof h);
    for (int i = 0; i < 300; i++, now += 16)
        if (jpt_present_hold_step(&h, 1, 0, now)) held++;
    CHECK(held == 32); /* 500 ms of 16 ms presents */
    CHECK(h.released);
    CHECK(!jpt_present_hold_step(&h, 1, 0, now));
    CHECK(!h.released_now);
}

static void test_menu_hold_survives_the_blank_flips_of_a_modal(void) {
    jpt_present_hold_t h;
    memset(&h, 0, sizeof h);
    for (unsigned i = 0; i < 3; i++) CHECK(jpt_present_hold_step(&h, 1, 0, 1000 + i));
    CHECK(!h.released);
    CHECK(!jpt_present_hold_step(&h, 1, 1, 1100)); /* the UI frame presents */
    for (unsigned i = 0; i < 3; i++) CHECK(jpt_present_hold_step(&h, 1, 0, 1200 + i));
}

static void test_menu_hold_needs_both_the_count_and_the_time(void) {
    jpt_present_hold_t h;
    memset(&h, 0, sizeof h);
    for (unsigned i = 0; i < JPT_PRESENT_HOLD_MAX_PRESENTS + 8u; i++) CHECK(jpt_present_hold_step(&h, 1, 0, 5000 + i));
    CHECK(!h.released);
    memset(&h, 0, sizeof h);
    CHECK(jpt_present_hold_step(&h, 1, 0, 5000));
    CHECK(jpt_present_hold_step(&h, 1, 0, 5000 + 10 * JPT_PRESENT_HOLD_MAX_MS));
    CHECK(!h.released);
}

static void test_menu_hold_starts_over_after_a_ui_frame_or_another_present(void) {
    jpt_present_hold_t h;
    unsigned long long now = 0;
    memset(&h, 0, sizeof h);
    for (int i = 0; i < 200; i++, now += 16) jpt_present_hold_step(&h, 1, 0, now);
    CHECK(h.released);
    CHECK(!jpt_present_hold_step(&h, 1, 1, now)); /* a UI frame */
    CHECK(!h.released);
    CHECK(jpt_present_hold_step(&h, 1, 0, now + 16));
    for (int i = 0; i < 200; i++, now += 16) jpt_present_hold_step(&h, 1, 0, now);
    CHECK(h.released);
    CHECK(!jpt_present_hold_step(&h, 0, 0, now)); /* a video or loading present the rule never holds */
    CHECK(!h.released);
    CHECK(!jpt_present_hold_step(NULL, 1, 0, now));
}

/* What the window shows while the hold runs and after it gives up: the last frame, then a new one, never black. */
static void test_menu_hold_shows_the_last_frame_then_a_new_one_never_black(void) {
    jpt_surface_t s;
    jpt_present_hold_t h;
    unsigned long long now = 0;
    int released_at = -1;
    memset(&h, 0, sizeof h);
    jpt_surface_window_created(&s);
    jpt_surface_target_created(&s);
    jpt_surface_frame_presented(&s);
    for (int i = 0; i < 100; i++, now += 16) {
        int held = jpt_present_hold_step(&h, 1, 0, now);
        jpt_surface_source_t shown = jpt_surface_shown(&s, 1, held);
        CHECK(shown != JPT_SURFACE_BLACK && jpt_surface_source_allowed(shown));
        CHECK(held ? shown == JPT_SURFACE_LAST_FRAME : shown == JPT_SURFACE_NEW_FRAME);
        if (!held && released_at < 0) released_at = i;
        if (!held) jpt_surface_frame_presented(&s);
        CHECK(!jpt_surface_paints_black(&s));
    }
    CHECK(released_at == 32);
}

/* A device recreation drops the target: nothing stale is shown for it, and the new device is not held. */
static void test_menu_hold_does_not_carry_a_stale_frame_over_a_device_recreation(void) {
    jpt_surface_t s;
    jpt_present_hold_t h;
    memset(&h, 0, sizeof h);
    jpt_surface_window_created(&s);
    jpt_surface_target_created(&s);
    jpt_surface_frame_presented(&s);
    for (int i = 0; i < 5; i++) CHECK(jpt_present_hold_step(&h, 1, 0, 100 + i));
    jpt_surface_target_lost(&s);
    CHECK(jpt_surface_shown(&s, 1, 1) == JPT_SURFACE_BLACK);
    jpt_surface_target_created(&s);
    CHECK(!jpt_present_hold_step(&h, 1, 1, 200)); /* the first UI frame on the new device */
    CHECK(jpt_surface_shown(&s, 1, 0) == JPT_SURFACE_NEW_FRAME);
}

/* Menu, video, loading screen, menu: the video and the loading window are never held, and each menu starts the count over. */
static void test_menu_hold_restarts_across_video_and_loading(void) {
    jpt_present_hold_t h;
    unsigned long long now = 0;
    memset(&h, 0, sizeof h);
    for (int i = 0; i < 40; i++, now += 16) jpt_present_hold_step(&h, 1, 0, now);
    CHECK(h.released);
    for (int i = 0; i < 60; i++, now += 16) CHECK(!jpt_present_hold_step(&h, 0, 0, now)); /* the video */
    CHECK(!h.released);
    for (int i = 0; i < 60; i++, now += 16) CHECK(!jpt_present_hold_step(&h, 0, 0, now)); /* the loading window */
    for (int i = 0; i < 3; i++, now += 16) CHECK(jpt_present_hold_step(&h, 1, 0, now));   /* the next DoModal flips */
    CHECK(!jpt_present_hold_step(&h, 1, 1, now));
}

/* The hold looks at presents, never at sizes: 4K at 300% DPI with a window of another shape holds and releases alike. */
static void test_menu_hold_is_independent_of_the_sizes(void) {
    jpt_presentation_t p;
    jpt_present_hold_t h;
    unsigned long long now = 0;
    unsigned held = 0;
    memset(&h, 0, sizeof h);
    jpt_presentation_init(&p, 0);
    jpt_presentation_set_host(&p, 1920, 1440);
    jpt_presentation_request_guest(&p, 3840, 2160, 1);
    for (int i = 0; i < 80; i++, now += 16) held += (unsigned)jpt_present_hold_step(&h, 1, 0, now);
    CHECK(held == 32 && h.released);
}

static int shape_matches(jpt_size_t a, jpt_size_t b) {
    const double x = (double)a.width / a.height, y = (double)b.width / b.height;
    return x > y * 0.98 && x < y * 1.02;
}

/* The picture is never stretched: the 3D target has the guest screen's shape, or is the box that shape stands in for. */
static void test_display_plan_never_stretches(void) {
    static const int presets[] = { 1, 2, 3, 4 };
    static const int monitors[][2] = { { 1920, 1080 }, { 2560, 1440 }, { 3840, 2160 }, { 3440, 1440 }, { 1366, 768 } };
    for (int aspect = 0; aspect < JPT_ASPECT_COUNT; aspect++) {
        const jpt_size_t compat = { jpt_aspects[aspect].compat_w, jpt_aspects[aspect].compat_h };
        for (size_t p = 0; p < sizeof presets / sizeof presets[0]; p++) {
            jpt_size_t box = jpt_display_box(presets[p], 0, 0, aspect, 0, 0);
            jpt_display_plan_t plan = jpt_display_plan(box, aspect, 0);
            CHECK(box.width > 0 && box.height > 0);
            CHECK(plan.gameplay.width == compat.width && plan.gameplay.height == compat.height);
            CHECK(plan.target.width == box.width && plan.target.height == box.height);
            CHECK(shape_matches(plan.target, plan.gameplay));
        }
        for (size_t m = 0; m < sizeof monitors / sizeof monitors[0]; m++) {
            jpt_size_t box = jpt_display_box(JPT_RENDER_NATIVE, 0, 0, aspect, monitors[m][0], monitors[m][1]);
            jpt_display_plan_t plan = jpt_display_plan(box, aspect, 0);
            CHECK(box.width <= monitors[m][0] && box.height <= monitors[m][1]);
            CHECK(box.width == monitors[m][0] || box.height == monitors[m][1]);
            CHECK(shape_matches(box, plan.gameplay) && shape_matches(plan.target, plan.gameplay));
            CHECK(plan.target.width <= box.width && plan.target.height <= box.height);
        }
    }
}

static void test_display_plan_original_and_custom(void) {
    jpt_size_t none = jpt_display_box(JPT_RENDER_ORIGINAL, 0, 0, JPT_ASPECT_16_9, 1920, 1080);
    jpt_display_plan_t plan = jpt_display_plan(none, JPT_ASPECT_16_9, 0);
    jpt_size_t custom = jpt_display_box(-1, 2048, 1152, JPT_ASPECT_16_9, 3840, 2160);
    CHECK(none.width == 0 && none.height == 0);
    CHECK(plan.gameplay.width == 1024 && plan.gameplay.height == 576 && plan.target.width == 1024 && plan.target.height == 576);
    CHECK(custom.width == 2048 && custom.height == 1152);
    plan = jpt_display_plan(custom, JPT_ASPECT_16_9, 0);
    CHECK(plan.target.width == 2048 && plan.gameplay.width == 1024);
    plan = jpt_display_plan(jpt_display_box(2, 0, 0, JPT_ASPECT_4_3, 0, 0), JPT_ASPECT_4_3, 0);
    CHECK(plan.gameplay.width == 800 && plan.gameplay.height == 600 && plan.target.width == 1920 && plan.target.height == 1440);
}

/* The Windows x86 Direct3D 11 path plays at the box itself, inside the gameplay budget. */
static void test_display_plan_native_gameplay_is_the_x86_one(void) {
    jpt_size_t box = jpt_display_box(2, 0, 0, JPT_ASPECT_16_9, 0, 0);
    jpt_display_plan_t plan = jpt_display_plan(box, JPT_ASPECT_16_9, 1);
    jpt_size_t eight_k = { 7680, 4320 };
    CHECK(plan.gameplay.width == 1920 && plan.gameplay.height == 1080 && plan.software.width == 1024);
    CHECK(plan.target.width == 1920 && plan.target.height == 1080);
    plan = jpt_display_plan(eight_k, JPT_ASPECT_16_9, 1);
    CHECK((long long)plan.gameplay.width * plan.gameplay.height <= JPT_GAMEPLAY_MAX_PIXELS && shape_matches(plan.gameplay, eight_k));
    CHECK(plan.gameplay.width % 8 == 0 && plan.gameplay.height % 8 == 0);
}

/* Hor+: the vertical view of the 4:3 original, widened by the shape of the gameplay screen. */
static void test_display_plan_hor_plus(void) {
    for (int aspect = 0; aspect < JPT_ASPECT_COUNT; aspect++) {
        const jpt_display_plan_t plan = jpt_display_plan(jpt_display_box(1, 0, 0, aspect, 0, 0), aspect, 0);
        const double expected = ((double)jpt_aspects[aspect].num / jpt_aspects[aspect].den) / (4.0 / 3.0);
        const double scale = jpt_hor_plus_scale(plan.gameplay.width, plan.gameplay.height);
        CHECK(scale > expected * 0.99 && scale < expected * 1.01);
    }
}

/* The game's options list holds 20 sizes, unchecked: the mode list never exceeds it, whatever the monitor and aspect. */
static void test_display_mode_list_fits_the_games_table(void) {
    static const int screens[][2] = { { 0, 0 }, { 1366, 768 }, { 1920, 1080 }, { 3840, 2160 }, { 7680, 4320 } };
    for (int aspect = 0; aspect < JPT_ASPECT_COUNT; aspect++) {
        const jpt_size_t gameplay = { jpt_aspects[aspect].compat_w, jpt_aspects[aspect].compat_h };
        for (size_t s = 0; s < sizeof screens / sizeof screens[0]; s++) {
            jpt_size_t modes[JPT_DISPLAY_MODE_LIMIT + 4];
            const int count = jpt_display_modes(gameplay, gameplay, screens[s][0], screens[s][1], modes, JPT_DISPLAY_MODE_LIMIT + 4);
            int found = 0;
            CHECK(count > 0 && count <= JPT_DISPLAY_MODE_LIMIT);
            for (int i = 0; i < count; i++) {
                found += modes[i].width == gameplay.width && modes[i].height == gameplay.height;
                CHECK(jpt_display_mode_listed(gameplay, gameplay, screens[s][0], screens[s][1], modes[i].width, modes[i].height));
                for (int j = i + 1; j < count; j++) CHECK(modes[i].width != modes[j].width || modes[i].height != modes[j].height);
                if (screens[s][0] > 0 && !(modes[i].width == gameplay.width && modes[i].height == gameplay.height))
                    CHECK(modes[i].width <= screens[s][0] && modes[i].height <= screens[s][1]);
            }
            CHECK(found == 1);
            CHECK(jpt_display_mode_listed(gameplay, gameplay, screens[s][0], screens[s][1], gameplay.width, gameplay.height));
            CHECK(!jpt_display_mode_listed(gameplay, gameplay, screens[s][0], screens[s][1], 641, 480));
            CHECK(!jpt_display_mode_listed(gameplay, gameplay, screens[s][0], screens[s][1], 3840, 2160));
        }
    }
}

static void test_display_mode_list_with_two_gameplay_modes(void) {
    const jpt_size_t hardware = { 2560, 1440 }, software = { 1024, 576 };
    jpt_size_t modes[JPT_DISPLAY_MODE_LIMIT];
    int count = jpt_display_modes(hardware, software, 1920, 1080, modes, JPT_DISPLAY_MODE_LIMIT), seen = 0;
    CHECK(count == 9 + 2);
    for (int i = 0; i < count; i++)
        seen += (modes[i].width == 2560 && modes[i].height == 1440) || (modes[i].width == 1024 && modes[i].height == 576);
    CHECK(seen == 2);
    CHECK(jpt_display_mode_listed(hardware, software, 1920, 1080, 2560, 1440));
}

/* The 64-bit host takes the same steps as the x86 one, and declares the DPI awareness the x86 host sets at start. */
static void test_host64_display_wiring(void) {
    char* features = read_file(SOURCE_FILE("src/linux/linux_features.c"));
    char* ddraw = read_file(SOURCE_FILE("src/linux/linux_ddraw.c"));
    char* advapi = read_file(SOURCE_FILE("src/linux/linux_advapi32.c"));
    char* vulkan = read_file(SOURCE_FILE("src/linux/linux_vulkan.c"));
    char* manifest = read_file(SOURCE_FILE("src/compat/win64/host64.manifest"));
    char* hotkeys = read_file(SOURCE_FILE("src/linux/linux_hostkeys.c"));
    CHECK(features && strstr(features, "widescreen_install_modes()") && strstr(features, "widescreen_install_camera(cfg->aspect)") &&
          strstr(features, "lx_display_configure(cfg, wide)") && strstr(features, "terrain_quality_set_render_height"));
    CHECK(ddraw && strstr(ddraw, "lx_display_modes(") && strstr(ddraw, "lx_display_mode_listed(") && !strstr(ddraw, "k_modes"));
    CHECK(advapi && strstr(advapi, "lx_display_registry_value(name, &value)"));
    CHECK(vulkan && strstr(vulkan, "lx_display_box(&g_vk.cfg"));
    CHECK(manifest && strstr(manifest, "PerMonitorV2") && strstr(manifest, "<dpiAware"));
    CHECK(hotkeys && strstr(hotkeys, "lx_features_display_mode_changed("));
    free(hotkeys);
    free(features);
    free(ddraw);
    free(advapi);
    free(vulkan);
    free(manifest);
}

int main(void) {
    test_four_by_three_in_widescreen_hosts();
    test_display_plan_never_stretches();
    test_display_plan_original_and_custom();
    test_display_plan_native_gameplay_is_the_x86_one();
    test_display_plan_hor_plus();
    test_display_mode_list_fits_the_games_table();
    test_display_mode_list_with_two_gameplay_modes();
    test_host64_display_wiring();
    test_other_shapes();
    test_stretch_fills_the_client();
    test_view_does_not_depend_on_order();
    test_pillarbox_offsets();
    test_mouse_mapping();
    test_dpi_independence();
    test_degenerate_sizes();
    test_transition_code_does_not_resize_the_window();
    test_request_keeps_the_active_screen();
    test_first_frame_of_the_new_generation_commits();
    test_old_frames_never_recompute_the_view();
    test_mouse_follows_the_active_screen();
    test_mouse_switches_with_the_commit();
    test_only_the_final_generation_commits();
    test_returning_to_the_active_size_cancels();
    test_gameplay_back_to_menu();
    test_host_changes_stay_immediate();
    test_next_view_is_what_the_commit_gives();
    test_requests_with_nothing_shown_or_invalid();
    test_presenters_commit_before_present();
    test_auto_window_waits_for_the_new_generation();
    test_auto_window_returns_with_the_menu_frame();
    test_fixed_window_never_resizes();
    test_mouse_changes_with_the_window();
    test_two_quick_generations_resize_once();
    test_full_screen_and_manual_sizes_are_immediate();
    test_guest_screens_never_touch_a_fixed_host();
    test_old_frame_never_meets_the_new_window();
    test_auto_client_fits_and_scales();
    test_window_host_follows_only_in_auto();
    test_surface_sources_allowed();
    test_surface_never_white_in_any_state();
    test_surface_window_not_ready();
    test_surface_target_not_ready();
    test_surface_black_until_first_frame();
    test_surface_fullscreen_transition();
    test_surface_swapchain_recreation();
    test_surface_resolution_transition();
    test_surface_sessions_and_presenters();
    test_window_host_surface_is_black();
    test_presenters_report_targets_and_clear();
    test_frontend_release_forgets_the_layer();
    test_client_size_for_dpi();
    test_guest_raster_bounds();
    test_menu_press_on_the_canvas();
    test_present_retry_backoff();
    test_menu_hold_gives_up_outside_the_ui_frame();
    test_menu_hold_survives_the_blank_flips_of_a_modal();
    test_menu_hold_needs_both_the_count_and_the_time();
    test_menu_hold_starts_over_after_a_ui_frame_or_another_present();
    test_menu_hold_shows_the_last_frame_then_a_new_one_never_black();
    test_menu_hold_does_not_carry_a_stale_frame_over_a_device_recreation();
    test_menu_hold_restarts_across_video_and_loading();
    test_menu_hold_is_independent_of_the_sizes();
    printf("presentation_tests: %d checks, %d failures\n", s_checks, s_failures);
    return s_failures ? 1 : 0;
}
