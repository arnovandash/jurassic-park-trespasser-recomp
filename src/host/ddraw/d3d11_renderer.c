/*
 * Direct3D 6 rendering on the D3D11 device the presenter owns. A device's render target surface
 * gets a GPU colour target (at the internal resolution, optionally multisampled) and a depth
 * buffer; the surface's own pixels stay the CPU copy the game Locks. target_sync.c decides where
 * the picture is: the GPU target once Direct3D draws, the CPU copy only after a readback, a
 * clear recreated on the CPU or a copy of a CPU-made frame. Only pixels the CPU really changed
 * are composited over the GPU target, so untouched pixels keep the internal resolution and a
 * stale CPU copy never replaces the GPU picture. Everything runs on the guest thread, which owns
 * the immediate context.
 */
#define COBJMACROS
#include "guest_va.h"
#include "ao_policy.h"
#include "assao_host.h"
#include "ce_effects.h"
#include "d3d_legacy.h"
#include "d3d11_render_thread.h"
#include "d3d11_shaders.h"
#include "frame_metrics.h"
#include "render_host.h"
#include "jpt_config.h"
#include "jpt_display.h"
#include "jpt_level_session.h"
#include "jpt_present_policy.h"
#include "jpt_lit.h"
#include "jpt_geometry_bridge.h"
#include "jpt_texhw.h"
#include "loading_hd.h"
#include "page_arena.h"
#include "page_guard.h"
#include "perf_sections.h"
#include "renderer_backend.h"
#ifdef JPT_HOST64
#include "../abi/static_assert.h"
#include "d3d11_seam.h"
#include "video_gpu.h"
#endif
#include <stdarg.h>
#include "perf_stat.h"
#include "target_sync.h"
#include "text_layer.h"
#include "texture_gpu_policy.h"
#include "resource_workers.h"
#include "vertex_shade.h"
#include "jpt_blob_cache.h"

#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdio.h>

#define VB_INITIAL (4u << 20)
#define IB_INITIAL (2u << 20)
#define SUMMARY_INTERVAL 60.0
#define PERF_INTERVAL 5.0
#define MAX_BIAS_STEPS 17
#define MAX_STATE_CLASSES 48
#define FX_WAVE_TEXTURES 4
#define MAX_READBACK_CALLERS 24
#define MAX_UNKNOWN_FORMATS 16

static ID3D11SamplerState* make_texture_sampler(const d3dt_sampler_choice_t* c, int u, int v);
/* CRasterVid::Lock and CRasterWin::Lock (RTTI vtables 0x0064DAE4 / 0x0064DB54): every CPU access to
 * the game's rasters goes through them, so a readback is charged to the function that called them. */
#define RASTER_LOCK GVA(0x00503400)
#define RASTER_WIN_LOCK GVA(0x00504D20)
#define RASTER_WIN_LOCK_THUNK GVA(0x00504D40)
#define UNTRACKED_LOG_LIMIT 8
#define WATCH_PAGES 1024
#define STATE_TEX_NONE 0u
#define STATE_TEX_UNUSABLE 0xFu

enum { PERF_TRANSLATE, PERF_DRAW, PERF_UPLOAD, PERF_READBACK, PERF_OVERLAY, PERF_PRESENT, PERF_COUNT };
/* DrawPrimitive runs thousands of times a frame: one call in TRANSLATE_SAMPLE is timed and counted for all of them. */
#define TRANSLATE_SAMPLE 8u

/* What ended an open batch besides a state change (D3DR_CHANGE_*). */
enum {
    FLUSH_DEVICE = D3DR_CHANGES, FLUSH_TOPOLOGY, FLUSH_EFFECT, FLUSH_ARRAYS_FULL, FLUSH_SKY, FLUSH_CPU_ACCESS,
    FLUSH_GPU_SYNC, FLUSH_CLEAR, FLUSH_SCENE_END, FLUSH_TEXTURE, FLUSH_FRAME, FLUSH_SURFACE, FLUSH_CAUSES
};

typedef struct {
    uint32_t caller;
    readback_reason_t reason;
    unsigned long long count, bytes;
    double ms;
} readback_caller_t;

typedef struct {
    double ms[PERF_COUNT];
    unsigned long long count[PERF_COUNT];
    unsigned long long readback_n[READBACK_REASON_COUNT];
    double readback_ms[READBACK_REASON_COUNT];
    unsigned long long readback_bytes;
    unsigned long long frames, no_read_accesses, synthesized, front_copies;
    unsigned long long deferred_locks, deferred_untouched, deferred_touched;
    unsigned long long draws, triangles, terrain_triangles, target_accesses, composites, composited_pixels;
    unsigned long long composited_black, uploads;
    unsigned long long cpu_polygons, cpu_polygon_locks, cpu_polygon_readbacks, cpu_polygon_readback_pixels;
    unsigned long long cpu_polygon_adopted, inert_locks, filled_pixels, scanned_pixels, text_boxes, watch_reads;
    unsigned long long texture_joins;
    readback_caller_t callers[MAX_READBACK_CALLERS];
} perf_window_t;

typedef struct {
    uint32_t key;
    unsigned long long draws, triangles;
} state_class_t;

typedef struct {
    float x, y, z, rhw;
    uint32_t diffuse, specular;
    float u, v;
    uint32_t layer; /* the texture's slice in its array */
} tl_vertex_t;

/* Beside each tl_vertex_t of an EFFECT_LIT batch. */
typedef struct {
    jpt_lit_vertex_t lit;
    uint32_t normal; /* the normal map's layer */
} lit_vertex_t;

typedef struct {
    float rect[4], uv[4], color[4];
    float depth, pad[3];
} pass_constants_t;

typedef struct texture_pool texture_pool_t;

/* A texture is a slice of a pool's array, or its own one-slice array (dynamic ones, and when no pool can take it). */
typedef struct d3dr_texture {
    ID3D11Texture2D* tex;
    ID3D11ShaderResourceView* srv;
    texture_pool_t* pool;
    UINT slice;
    unsigned long long batch; /* the batch that last drew it */
    UINT width, height, levels;
    int format;
    int alpha_kind;
    d3dt_upload_history_t history;
    unsigned generation; /* the Direct3D 11 device generation that owns the GPU copy */
    unsigned world;      /* the level world that created it */
    size_t bytes;
    uint32_t palette_sum;
    unsigned long untracked;
    unsigned long uploads;
    /* What the last upload put on the GPU: its box and a hash of the source rows, palette and colour key. */
    D3D11_BOX sent_box;
    uint64_t sent_hash;
    int sent_valid;
} d3dr_texture_t;

struct d3dr_target {
    d3d_device_t* device;
    dd_surface_t* surface;
    UINT legacy_w, legacy_h, width, height, samples;
    unsigned generation;
    ID3D11Texture2D *water_mask, *water_resolved, *water_output;
    ID3D11RenderTargetView *water_mask_rtv, *water_output_rtv;
    ID3D11ShaderResourceView *water_mask_srv, *water_output_srv;
    unsigned water_generation;
    size_t water_bytes;
    int water_active;
    ID3D11Texture2D* color;
    ID3D11RenderTargetView* rtv;
    ID3D11Texture2D* single;
    ID3D11ShaderResourceView* single_srv;
    ID3D11Texture2D* depth;
    ID3D11DepthStencilView* dsv;
    ID3D11ShaderResourceView* depth_srv;
    ID3D11ShaderResourceView* stencil_srv;
    ID3D11Texture2D* packed;
    ID3D11RenderTargetView* packed_rtv;
    ID3D11Texture2D* staging;
    ID3D11Texture2D* picture;
    ID3D11ShaderResourceView* picture_srv;
    ID3D11Texture2D* raw;
    ID3D11ShaderResourceView* raw_srv;
    /* Every box in dirty came from the polygon run s_polys.run, inside tiles it captured. */
    int dirty_captured;
    unsigned dirty_run;
    uint16_t* reference;
    uint32_t* scratch;
    d3dt_dirty_t dirty;
    tsync_t sync;
    tsync_deferred_t deferred;
    d3dt_rect_t deferred_region;
    readback_reason_t deferred_reason;
    uint32_t deferred_caller;
    int inert_lock;
    /* After a Flip the reference no longer matches the CPU buffer: in a lazy capture only the tiles in fresh were
     * captured since, and nothing else is compared or uploaded. */
    int lazy;
    tsync_tiles_t fresh;
    int frame_started;
    /* Since the last full clear (gpu_box_known), the GPU has drawn only inside gpu_box (legacy pixels); the rest of
     * the target holds gpu_clear. A readback then needs only the box. */
    int gpu_box_known;
    d3dt_rect_t gpu_box;
    uint16_t gpu_clear;
    int ao_scene; /* a depth-writing draw since the last Flip */
    float ao_fog[3];
};

/* What a batch bound on the GPU, compared across a batch break a state change caused. */
typedef struct {
    d3dt_draw_constants_t dc;
    const void *rtv, *dsv, *ps, *raster, *blend, *depth;
    const void* sampler[D3D11_DEVICE_SAMPLER + 1];
    D3D11_RECT scissor;
    int topology, effect;
} batch_sig_t;

typedef HRESULT(WINAPI* compile_fn)(LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT,
                                    UINT, ID3DBlob**, ID3DBlob**);

/* The context commands are recorded into: the immediate one, or a deferred one for the render thread. */
#define RCTX d3d11rt_ctx()

static struct {
    int requested, hardware, prepared, prepare_failed;
    int filter;
    unsigned msaa_request, fixed_w, fixed_h, anisotropy;
    ID3D11Device* dev;
    ID3D11DeviceContext* ctx;
    unsigned generation;
    unsigned world_generation;
    compile_fn compile;
    ID3DBlob* code[D3D11_SHADER_COUNT];
    char shader_cache[MAX_PATH];
    ID3D11VertexShader* vs_tl;
    ID3D11VertexShader* vs_quad;
    ID3D11VertexShader* vs_poly;
    ID3D11VertexShader* vs_geometry;
    ID3D11InputLayout* geometry_layout;
    ID3D11Buffer *geometry_vb, *geometry_ib, *geometry_cb;
    jpt_geometry_packet_t geometry_mesh;
    ID3D11PixelShader* ps[D3D11_SHADER_COUNT];
    ID3D11InputLayout* layout;
    ID3D11Buffer *vb, *ib, *cb_frame, *cb_draw, *cb_pass;
    UINT vb_size, ib_size, vb_pos, ib_pos;
    unsigned vb_epoch, ib_epoch, bound_epoch;
    ID3D11BlendState* blend[2][14][14];
    ID3D11BlendState *blend_overlay, *blend_none, *blend_nowrite, *blend_premultiplied;
    ID3D11DepthStencilState* depth[2][2][9];
    ID3D11DepthStencilState* depth_write_always;
    ID3D11DepthStencilState* polygon_depth[2]; /* a software polygon behind nearer depth is hidden; 1: what shows is marked as CPU pixels */
    ID3D11RasterizerState* raster[4][4][2][MAX_BIAS_STEPS][2]; /* last: the bias pushes towards greater depth */
    ID3D11RasterizerState* raster_pass;
    ID3D11SamplerState* sampler[2][2][5][5];
    ID3D11SamplerState *point_clamp, *linear_clamp, *terrain_wrap, *terrain_clamp;
    ID3D11Texture2D* gamma_tex;
    ID3D11ShaderResourceView* gamma_srv;
    WORD gamma_last[3][256];
    int gamma_valid;
    ID3D11Texture2D* screen;
    ID3D11ShaderResourceView* screen_srv;
    UINT screen_w, screen_h;
    uint32_t* screen_scratch;
    ID3D11Texture2D* ui_tex;
    ID3D11ShaderResourceView* ui_srv;
    ID3D11Texture2D* still_tex;
    ID3D11ShaderResourceView* still_srv;
    UINT still_w, still_h;
    const void* still_bits;
    uint32_t still_key;
    unsigned long long still_uploads, still_draws;
    uint32_t ui_pixels[JPT_UI_CANVAS_W * JPT_UI_CANVAS_H];
    struct {
        const uint16_t* bits;
        long pitch;
        int guest_w, guest_h;
    } ui;
    struct {
        const uint32_t* pixels;
        int w, h, failed, pending;
        RECT dirty;
        ID3D11Texture2D* tex;
        ID3D11ShaderResourceView* srv;
        int tex_w, tex_h;
        const uint32_t* pointer;
        int pointer_size, pointer_x, pointer_y;
        unsigned pointer_generation, pointer_uploaded;
        ID3D11Texture2D* pointer_tex;
        ID3D11ShaderResourceView* pointer_srv;
        int pointer_tex_size;
    } fe;
    struct {
        ID3D11Texture2D* tex;
        ID3D11ShaderResourceView* srv;
        int w, h;
        unsigned uploaded;
        const video_subtitle_image_t* pending;
    } subtitle;
    ID3D11Texture2D* last_frame;
    ID3D11ShaderResourceView* last_frame_srv;
    UINT last_w, last_h, last_legacy_w, last_legacy_h;
    int last_valid;
    ID3D11Texture2D *front_down, *front_staging;
    ID3D11RenderTargetView* front_rtv;
    UINT front_w, front_h;
    d3dt_draw_constants_t draw_cb;
    int draw_cb_valid;
    float frame_cb[4];
    int frame_cb_valid;
    d3d_device_t* batch_dev;
    D3D11_PRIMITIVE_TOPOLOGY batch_topology;
    /* Draws join the open batch while their texture's array is one of the D3D11_WORLD_ARRAYS it binds; the slice,
     * the array and the texture's flags travel in each vertex. */
    unsigned long long batch_serial;
    ID3D11ShaderResourceView* batch_srv[D3D11_WORLD_ARRAYS];
    unsigned batch_arrays;
    d3dr_texture_t* batch_tex;
    int batch_has_texture;
    int batch_shaded;            /* some vertex of the batch carries D3D11_LAYER_SHADED */
    int batch_overlay;           /* ao_overlay_draw of the batch */
    int batch_effect;            /* EFFECT_* */
    dd_surface_t* batch_water;   /* the water texture of an EFFECT_WATER batch */
    struct {
        ID3D11VertexShader* vs;
        ID3D11InputLayout* layout;
        ID3D11Buffer* vb;
        UINT vb_size, vb_pos, cap;
        unsigned vb_epoch;
        lit_vertex_t* verts; /* parallel to verts in an EFFECT_LIT batch */
    } lit;
    struct {
        ID3D11VertexShader* vs;
        ID3D11InputLayout* layout;
        ID3D11Buffer* cb;
        ID3D11Buffer* fog_cb;
        uint32_t count, uploaded, fog_count, fog_uploaded;
        struct {
            uint32_t materials[1024][4];
            float fog_params[16][4];
        } constants;
        float fog_tables[16][1024];
    } shade;
    /* The level's terrain mesh (stable_terrain.c), kept until another serial replaces it; a draw of one range is a
     * batch of its own. */
    struct {
        ID3D11VertexShader* vs;
        ID3D11InputLayout* layout;
        ID3D11Buffer *vb, *ib, *cb;
        uint32_t serial, index_count;
        size_t bytes;
        int pending, drawn;
        UINT layer;
        const jpt_terrain_materials_t* materials;
        int material;
        jpt_terrain_draw_t draw;
        ID3D11DepthStencilState* kept[2][2][9];
        const d3d_device_t* state_dev; /* the device whose states the frame's whole mesh was drawn with */
        DWORD render[D3D_RENDER_STATES], stage[D3D_TEXTURE_STAGES][D3D_STAGE_STATES];
        d3dr_texture_t* pages[JPT_TERRAIN_PAGE_SLOTS];
        uint32_t world[JPT_TERRAIN_PAGE_SLOTS], region[JPT_TERRAIN_PAGE_SLOTS], revision[JPT_TERRAIN_PAGE_SLOTS];
        unsigned long long draws, triangles;
    } terrain;
    /* Static meshes (mesh_draw.c): every mesh the level has shown, kept until the store's serial changes, and each
     * batch's instances and corner colours. */
    struct {
        ID3D11VertexShader* vs;
        ID3D11InputLayout* layout;
        ID3D11Buffer *vb, *ib, *cb, *inst, *colours;
        ID3D11ShaderResourceView* colours_srv;
        UINT inst_size, colour_size, vb_size, ib_size;
        uint32_t serial, vertex_count, index_count, batch;
        unsigned epoch;
        int pending, drawn, uploaded;
        UINT layer;
        jpt_mesh_gpu_draw_t draw;
        unsigned long long draws, instances, triangles;
    } mesh;
    /* The level's original ground materials (terrain_native.c): the fixed distribution grid, the triangles' affine
     * maps, the materials with their mip chains, the base texture and the light, apart from the pixels. */
    struct {
        ID3D11Texture2D *map, *indices, *tris, *materials, *base, *light;
        ID3D11ShaderResourceView *map_srv, *indices_srv, *tris_srv, *materials_srv, *base_srv, *light_srv;
        ID3D11Buffer* cb;
        uint32_t serial, revision, side;
        int ready;
    } terrain_mat;
    /* What flush() last bound; any other binding clears valid. */
    struct {
        int valid;
        ID3D11RenderTargetView* rtv;
        ID3D11DepthStencilView* dsv;
        ID3D11Buffer *vb, *ib;
        ID3D11ShaderResourceView* srv[D3D11_WORLD_ARRAYS];
        unsigned srvs;
        ID3D11SamplerState* sampler[D3D11_DEVICE_SAMPLER + 1];
        ID3D11PixelShader* ps;
        ID3D11RasterizerState* raster;
        ID3D11BlendState* blend;
        ID3D11DepthStencilState* depth;
        D3D11_PRIMITIVE_TOPOLOGY topology;
        D3D11_VIEWPORT vp;
        D3D11_RECT scissor;
    } bound;
    unsigned pool_pages, pool_pages_peak;
    unsigned translate_calls;
    unsigned long long texture_joins;
    /* Uploads in the window by kind (UPLOAD_*): count, texels, ms. */
    struct {
        unsigned long long n, texels;
        double ms;
    } uploads_by[3], upload_totals[3];
    unsigned long long uploads_seen_before; /* First uploads of content uploaded earlier */
    tl_vertex_t* verts;
    uint32_t* indices;
    UINT nverts, nindices, cap_verts, cap_indices;
    uint32_t* rgb565_table;
    unsigned long long frames_hw, frames_dib, draw_calls, triangles, vertices, index_count, textures_bound;
    unsigned long long texture_uploads, readbacks, overlays, clears, selfmod_hw;
    size_t texture_memory;
    int depth_active, first_frame_logged;
    batch_sig_t break_sig;
    int break_pending, break_last;
    unsigned long selfmod_mark;
    double last_summary;
    unsigned char fvf_logged, type_logged, scene_logged;
    double qpc_ms;
    perf_window_t perf, total;
    struct { /* Session timings for the performance investigation */
        perf_stat_t frame, present, assao_cpu, assao_gpu, water_cpu, poly_map, poly_fill;
        unsigned long long poly_reads, poly_reads_skipped, poly_w, poly_h, poly_pixels;
        double last_present, assao_gpu_last, prev_ms[PERF_COUNT], prev_selfmod, prev_sections[PS_COUNT], prev_water;
        unsigned long long skipped_by_caller[CPU_POLYGON_STORE_ONLY_CALLERS], prev_selfmod_entries, slow[3], stable_frames;
        unsigned long long all_frames;
        unsigned prev_samples[GUEST_PROFILE_MAX_SLOTS], device_seen, stable_run, slow_logged;
        perf_stat_t stable, stable_host[PERF_COUNT], stable_selfmod, stable_section[PS_COUNT], stable_rest;
        /* threaded: the guest thread's waits for the render thread, and the frames that ran there */
        perf_stat_t stable_rt_wait;
        double prev_rt_wait;
        unsigned long long stable_threaded;
        perf_stat_t stable_physics;
        double stable_physics_slot[GUEST_PROFILE_MAX_SLOTS];
        /* batches drawn early, by what ended them: D3DR_CHANGE_*, then the four below; the rest are Locks, clears,
         * frame ends */
        unsigned long long flushes_by[FLUSH_CAUSES], flushes_by_state[D3D_RENDER_STATES], state_changes[D3DR_CHANGES];
        unsigned long long flush_state_value[D3D_RENDER_STATES][3];
        /* DrawPrimitive, one call in TRANSLATE_SAMPLE: total, uploads and flushes inside it, then its stages */
        double draw_ms[6];
        unsigned long long draw_sampled;
        unsigned long long texture_array_full_batches;
        unsigned long long batches_kept, draw_primitive_calls, composite_calls, composite_boxes, raw_composites;
        unsigned long long stable_pairs, stable_sub_pairs, stable_kills, stable_awake;
        physics_counts_t physics;
    } detail;
    double perf_start, last_present;
    state_class_t classes[MAX_STATE_CLASSES];
    unsigned class_count;
    struct {
        uint32_t flags, bits, r, g, b, a, caps, width, height, caller;
    } unknown[MAX_UNKNOWN_FORMATS];
    unsigned unknown_count;
    unsigned devices, textures_alive;
    unsigned textures_peak, textures_created_window, textures_released_window;
    unsigned textures_reused_window, textures_parked_window;
    unsigned long long textures_reused;
    uint32_t* mip_chain;
    size_t mip_capacity;
    unsigned long long textures_mipped, textures_dynamic, mip_texels, uploads_identical, uploads_identical_texels;
    double mip_ms, upload_hash_ms, upload_convert_ms, upload_alpha_ms, upload_build_ms, upload_update_ms;
    unsigned long long upload_update_calls;
    unsigned anisotropy_logged, msaa_logged;
    unsigned long long va_total, va_used, va_peak;
    uint32_t charge_caller;
    unsigned long long untracked_writes;
    unsigned untracked_logged;
    /* [0] menus, in-game dialogs, videos and loading, [1] gameplay */
    unsigned long long cpu_pixels[2], black_over_gpu[2], black_over_unknown[2];
    int debug_output;
    unsigned char sampler_logged[2][2][5][5];
    uint32_t* upload_buffer;
    size_t upload_capacity;
    d3dr_target_t* deferred;
    int capture_text;
    d3dr_target_t* text_target;
    /* Water refraction and Enhanced sky (ce_effects.h). Their resources live from first use to the device's end. */
    struct {
        fx_switch_t sky;
        int water_setting, water_failed, sky_drawing, sky_usable;
        unsigned water_linked, water_reported;
        float sky_constants[5];
        ID3D11Buffer* cb;
        ID3D11BlendState *mask_erase, *mask_attenuate;
        struct {
            dd_surface_t* surface;
            ID3D11Texture2D* tex;
            ID3D11ShaderResourceView* srv;
            UINT w, h;
            unsigned serial;
        } waves[FX_WAVE_TEXTURES];
        const dd_surface_t* values_of;
        float* wave_values;
        size_t wave_capacity, water_bytes;
        unsigned long long copies, resolves, water_batches, sky_batches;
    } fx;
    /* Ambient occlusion: while marking, the stencil holds 0 where a depth-writing draw made the pixel and 1 where the
     * CPU, a colour fill or a draw without depth writes did; the effect darkens only the 0s, by the fog visibility in
     * the target's alpha. */
    struct {
        int level, capable, marking;
        ID3D11DepthStencilState* depth[2][2][9];
        ID3D11DepthStencilState* overlay[2][9]; /* no depth writes, stencil kept: a layer over the scene */
        ID3D11DepthStencilState* cpu;
        ID3D11BlendState* blend[14][14];
        ID3D11BlendState* blend_opaque;
        d3dr_target_t* frame;
    } ao;
} R;

/* The 64-bit host's device (d3d11_seam.h): host-owned shadow objects that the draw path takes as a guest device. */
typedef struct {
    dd_surface_t surface; /* no pixels: its GPU copy is made by the seam */
} seam_texture_t;

#ifdef JPT_HOST64
#define SEAM_STATE_WORDS ((offsetof(jpt_render_state_t, tex_mip_filter) - offsetof(jpt_render_state_t, z_enable)) / sizeof(uint32_t) + 1u)
JPT_STATIC_ASSERT(SEAM_STATE_WORDS == 23u, seam_states_contiguous);
#endif

static struct {
    int active, frame_open, water, ao_gameplay, shaded;
    dd_device_t dd;
    dd_surface_t target, zbuffer, waves[FX_WAVE_TEXTURES];
    d3d_device_t dev;
    d3d_viewport_t viewport;
    d3dr_target_t* t;
    D3D11_RECT scissor;
    unsigned wave_slot, epoch, device_generation;
    float sky[5];
    const jpt_lit_draw_t* lit;
    struct d3dr_texture* normal;
    seam_texture_t** textures;
    unsigned texture_count, texture_cap, free_hint;
    ID3D11Texture2D *frame, *overlay, *picture, *panel;
    ID3D11RenderTargetView *frame_rtv, *panel_rtv;
    ID3D11ShaderResourceView *frame_srv, *overlay_srv, *picture_srv, *panel_srv;
    UINT frame_w, frame_h, overlay_w, overlay_h, picture_w, picture_h, panel_w, panel_h;
    uint32_t* rows;
    size_t rows_cap;
    DDGAMMARAMP gamma;
#ifdef JPT_HOST64
    struct video_gpu* video;
    ID3D11DeviceContext* video_ctx;
    int applied_valid;
    uint32_t applied[SEAM_STATE_WORDS];
#endif
} S;

static int seam_device(const d3d_device_t* dev) { return S.active && dev == &S.dev; }

enum { EFFECT_NONE, EFFECT_WATER, EFFECT_SKY, EFFECT_LIT };

static void flush(void);
static void flush_for(int cause);
static void fx_release(void);
static void fx_release_wave(int i);

static const char* const k_filter_names[] = { "original", "point", "bilinear", "trilinear", "anisotropic", "nearest" };

static void log_hr(const char* what, HRESULT hr) { host_log("d3d11", "%s failed, HRESULT 0x%08lX", what, (unsigned long)hr); }

static double now_seconds(void) {
    LARGE_INTEGER f, t;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)f.QuadPart;
}

static int64_t ticks(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

static double elapsed_ms(int64_t start) {
    if (R.qpc_ms == 0.0) {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        R.qpc_ms = 1000.0 / (double)f.QuadPart;
    }
    return (double)(ticks() - start) * R.qpc_ms;
}

static double ticks_ms(int64_t from, int64_t to) {
    elapsed_ms(to);
    return (double)(to - from) * R.qpc_ms;
}

static double s_draw_nested_ms[PERF_COUNT];
static int s_draw_timed;

static void perf_add(int category, int64_t start) {
    double ms = elapsed_ms(start);
    R.perf.ms[category] += ms;
    R.perf.count[category]++;
    if (s_draw_timed) s_draw_nested_ms[category] += ms;
    if (category == PERF_DRAW) fm_time(FM_T_SUBMIT, ms);
    else if (category == PERF_UPLOAD) fm_time(FM_T_UPLOAD, ms);
    else if (category == PERF_OVERLAY) fm_time(FM_T_COMPOSITE, ms);
}

#define SAFE_RELEASE(p) do { if (p) { IUnknown_Release((IUnknown*)(p)); (p) = NULL; } } while (0)

/* ---- configuration and start-up ---- */

static void d3d11_be_level_loaded(unsigned generation);

static void d3d11_be_configure_raw(int hardware, unsigned box_w, unsigned box_h, int filter, unsigned anisotropy, unsigned msaa) {
    R.requested = hardware;
    R.fixed_w = box_w;
    R.fixed_h = box_h;
    R.filter = filter;
    R.anisotropy = d3dt_pick_anisotropy(anisotropy < 2 ? 2 : anisotropy, D3D11_REQ_MAXANISOTROPY);
    R.msaa_request = msaa;
}

static int d3d11_be_hardware(void) { return R.hardware; }

static unsigned long long d3d11_be_hardware_frames(void) { return R.frames_hw; }

static float s_scene_view[4], s_scene_frame[4];

static int d3d11_be_scene_view(float out[4]) {
    if (s_scene_frame[2] > 0.0f) {
        memcpy(s_scene_view, s_scene_frame, sizeof s_scene_view);
        memset(s_scene_frame, 0, sizeof s_scene_frame);
    }
    memcpy(out, s_scene_view, sizeof s_scene_view);
    return s_scene_view[2] > 0.0f && s_scene_view[3] > 0.0f;
}

static int d3d11_be_set_debug_output(const char* mode) {
    static const char* const modes[] = { "texture", "vertex-color", "depth" };
    for (int i = 0; i < 3; i++)
        if (!strcmp(mode, modes[i])) {
            R.debug_output = i + 1;
            return 1;
        }
    return 0;
}

static const char* d3d11_be_name(void) { return R.hardware ? "D3D11" : "Software"; }

/* ---- ambient occlusion (Intel ASSAO, assao_host.cpp) ---- */

static void ao_stop(void) {
    assao_shutdown();
    R.ao.marking = 0;
    R.ao.frame = NULL;
}

/* A failure turns ambient occlusion off for this device; the renderer goes on without it. */
static int ao_start(void) {
    const char* hlsl;
    size_t size = 0;
    if (R.ao.level == JPT_AO_OFF || !R.dev) return 0;
    if (!R.ao.capable) {
        R.ao.level = JPT_AO_OFF;
        host_log("graphics", "Ambient Occlusion -> Off: it needs Direct3D feature level 11.0");
        return 0;
    }
    if (assao_ready()) return 1;
    hlsl = assao_embedded_shader(&size);
    if (assao_init(R.dev, hlsl, size)) return 1;
    R.ao.level = JPT_AO_OFF;
    R.ao.capable = 0;
    assao_set_quality(JPT_AO_OFF);
    host_log("graphics", "Ambient Occlusion -> Off: Intel ASSAO is unavailable; the D3D11 renderer continues without it");
    return 0;
}

static void d3d11_be_configure_ao(int level) {
    R.ao.level = level > JPT_AO_OFF && level < JPT_AO_COUNT ? level : JPT_AO_OFF;
    assao_set_quality(R.ao.level);
    if (R.ao.level != JPT_AO_OFF) ao_start();
}

static void d3d11_be_configure_effects(int water_refraction, int enhanced_sky) {
    const char* scope = R.requested ? "" : " (hardware renderer only: the Software renderer draws water and sky as the original)";
    R.fx.water_setting = water_refraction != 0;
    fx_switch_start(&R.fx.sky, enhanced_sky);
    host_log("video", "water refraction: %s%s", R.fx.water_setting ? "on" : "off", scope);
    host_log("video", "enhanced sky: %s%s", R.fx.sky.setting ? "on" : "off", scope);
}

/* CSkyRender::DrawD3D's draws, between these two: the sky's own batch. */
static void d3d11_be_sky_begin(const float sky[5]) {
    if (!R.hardware) return;
    if (R.nindices) flush_for(FLUSH_SKY);
    memcpy(R.fx.sky_constants, sky, sizeof R.fx.sky_constants);
    R.fx.sky_usable = fx_sky_usable(sky[3], sky[4], sky[2]);
    R.fx.sky_drawing = 1;
}

static void d3d11_be_sky_end(void) {
    if (!R.hardware) return;
    if (R.nindices) flush_for(FLUSH_SKY);
    R.fx.sky_drawing = 0;
}

/* Bumped whenever the renderer reads its shaders differently (constant layout, input layouts, entry table). */
#define SHADER_CACHE_ABI 1u
#define SHADER_COMPILE_FLAGS D3DCOMPILE_OPTIMIZATION_LEVEL3

typedef HRESULT(WINAPI* create_blob_fn)(SIZE_T, ID3DBlob**);

typedef struct {
    const char* source;
    ID3DBlob** code;
    int index;
    HRESULT hr;
    ID3DBlob* errors;
} shader_job_t;

static void compile_shader(void* ctx) {
    shader_job_t* j = (shader_job_t*)ctx;
    j->hr = R.compile(j->source, strlen(j->source), "trespasser_d3d6", NULL, NULL, d3d11_shader_entries[j->index].entry,
                      d3d11_shader_entries[j->index].profile, SHADER_COMPILE_FLAGS, 0, &j->code[j->index], &j->errors);
}

/* The sources, entry points, flags, ABI and the compiler DLL itself (its size and time stamp). */
static uint64_t shader_fingerprint(HMODULE dll, const char* source) {
    char path[MAX_PATH];
    WIN32_FILE_ATTRIBUTE_DATA a;
    uint32_t fixed[3] = { SHADER_CACHE_ABI, SHADER_COMPILE_FLAGS, D3D11_SHADER_COUNT };
    uint64_t h = jpt_blob_cache_hash(0, source, strlen(source));
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) {
        h = jpt_blob_cache_hash(h, d3d11_shader_entries[i].entry, strlen(d3d11_shader_entries[i].entry) + 1);
        h = jpt_blob_cache_hash(h, d3d11_shader_entries[i].profile, strlen(d3d11_shader_entries[i].profile) + 1);
    }
    h = jpt_blob_cache_hash(h, fixed, sizeof fixed);
    if (GetModuleFileNameA(dll, path, sizeof path) && GetFileAttributesExA(path, GetFileExInfoStandard, &a)) {
        h = jpt_blob_cache_hash(h, &a.nFileSizeLow, sizeof a.nFileSizeLow);
        h = jpt_blob_cache_hash(h, &a.ftLastWriteTime, sizeof a.ftLastWriteTime);
    }
    return h;
}

static int load_cached_shaders(HMODULE dll, const char* path, uint64_t fingerprint, ID3DBlob** code,
                               jpt_blob_cache_status_t* status) {
    create_blob_fn create = (create_blob_fn)GetProcAddress(dll, "D3DCreateBlob");
    jpt_blob_t blobs[D3D11_SHADER_COUNT];
    void* storage = NULL;
    int i;
    *status = jpt_blob_cache_load(path, fingerprint, D3D11_SHADER_COUNT, blobs, &storage);
    if (*status != JPT_BLOB_CACHE_OK) return 0;
    for (i = 0; create && i < D3D11_SHADER_COUNT; i++) {
        if (FAILED(create(blobs[i].size, &code[i]))) break;
        memcpy(ID3D10Blob_GetBufferPointer(code[i]), blobs[i].data, blobs[i].size);
    }
    free(storage);
    if (create && i == D3D11_SHADER_COUNT) return 1;
    for (int k = 0; k < D3D11_SHADER_COUNT; k++) SAFE_RELEASE(code[k]);
    *status = JPT_BLOB_CACHE_NO_MEMORY;
    return 0;
}

/* Every shader compiled at once on the resource workers when they run (the calling thread takes the jobs no worker
 * has started), otherwise one after another. */
static int compile_all_shaders(const char* source, ID3DBlob** code, unsigned* threads) {
    jpt_worker_pool_t* pool = rw_pool();
    shader_job_t jobs[D3D11_SHADER_COUNT];
    jpt_wp_job_t* handles[D3D11_SHADER_COUNT];
    int ok = 1;
    memset(jobs, 0, sizeof jobs);
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) {
        jobs[i].source = source;
        jobs[i].code = code;
        jobs[i].index = i;
        jobs[i].hr = E_FAIL;
        handles[i] = pool ? jpt_wp_submit(pool, 0, compile_shader, &jobs[i]) : NULL;
        if (!handles[i]) compile_shader(&jobs[i]);
    }
    for (int i = 0; i < D3D11_SHADER_COUNT; i++)
        if (handles[i]) {
            jpt_wp_wait(pool, handles[i]);
            jpt_wp_release(pool, handles[i]);
        }
    *threads = pool ? rw_threads() + 1u : 1u;
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) {
        if ((FAILED(jobs[i].hr) || !code[i]) && ok) {
            host_log("d3d11", "shader %s failed to compile: %s", d3d11_shader_entries[i].entry,
                     jobs[i].errors ? (const char*)ID3D10Blob_GetBufferPointer(jobs[i].errors) : "no message");
            ok = 0;
        }
        SAFE_RELEASE(jobs[i].errors);
    }
    if (!ok)
        for (int i = 0; i < D3D11_SHADER_COUNT; i++) SAFE_RELEASE(code[i]);
    return ok;
}

static void save_shaders(const char* path, uint64_t fingerprint, ID3DBlob* const* code) {
    jpt_blob_t blobs[D3D11_SHADER_COUNT];
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) {
        blobs[i].data = ID3D10Blob_GetBufferPointer(code[i]);
        blobs[i].size = ID3D10Blob_GetBufferSize(code[i]);
    }
    if (!jpt_blob_cache_save(path, fingerprint, blobs, D3D11_SHADER_COUNT))
        host_log("d3d11", "shader cache %s could not be written", path);
}

static HMODULE load_compiler(void) {
    HMODULE dll = LoadLibraryExA("d3dcompiler_47.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!dll) dll = LoadLibraryA("d3dcompiler_47.dll");
    R.compile = dll ? (compile_fn)GetProcAddress(dll, "D3DCompile") : NULL;
    return R.compile ? dll : NULL;
}

/* The shader set from the cache at path (NULL or "": no cache), or compiled and then saved there. */
static int build_shader_set(const char* path, const char* source, ID3DBlob** code, d3d11_shader_set_result_t* out) {
    HMODULE dll = load_compiler();
    jpt_blob_cache_status_t status = JPT_BLOB_CACHE_MISSING;
    int64_t start = ticks();
    uint64_t fingerprint;
    const int cached = path && path[0];
    memset(out, 0, sizeof *out);
    out->threads = 1;
    if (!dll) {
        host_log("d3d11", "d3dcompiler_47.dll (D3DCompile) is unavailable");
        return 0;
    }
    fingerprint = shader_fingerprint(dll, source);
    if (cached && load_cached_shaders(dll, path, fingerprint, code, &status)) {
        out->from_cache = 1;
        out->status = (int)status;
        out->ms = elapsed_ms(start);
        return 1;
    }
    out->status = (int)status;
    if (!compile_all_shaders(source, code, &out->threads)) return 0;
    out->ms = elapsed_ms(start);
    if (cached) save_shaders(path, fingerprint, code);
    return 1;
}

int d3d11_shader_set_probe(const char* path, const char* source, d3d11_shader_set_result_t* out) {
    ID3DBlob* code[D3D11_SHADER_COUNT];
    int ok;
    memset(code, 0, sizeof code);
    ok = build_shader_set(path, source ? source : d3d11_shader_source, code, out);
    for (int i = 0; ok && i < D3D11_SHADER_COUNT; i++) {
        out->bytes += ID3D10Blob_GetBufferSize(code[i]);
        out->hash = jpt_blob_cache_hash(out->hash, ID3D10Blob_GetBufferPointer(code[i]), ID3D10Blob_GetBufferSize(code[i]));
    }
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) SAFE_RELEASE(code[i]);
    return ok;
}

static int compile_shaders(void) {
    d3d11_shader_set_result_t res;
    if (!build_shader_set(R.shader_cache, d3d11_shader_source, R.code, &res)) return 0;
    fm_count(FM_SHADER_BUILDS, D3D11_SHADER_COUNT);
    if (res.from_cache) {
        fm_count(FM_SHADER_CACHE_HITS, D3D11_SHADER_COUNT);
        host_log("d3d11", "%d shaders loaded from the shader cache in %.1f ms (warm cache)", D3D11_SHADER_COUNT, res.ms);
    } else {
        host_log("d3d11", "%d shaders compiled in %.1f ms on %u thread%s (%s)", D3D11_SHADER_COUNT, res.ms, res.threads,
                 res.threads == 1 ? "" : "s",
                 R.shader_cache[0] ? jpt_blob_cache_status_name((jpt_blob_cache_status_t)res.status) : "shader cache off");
    }
    return 1;
}

static ID3D11Buffer* make_buffer(UINT size, UINT bind) {
    D3D11_BUFFER_DESC desc;
    ID3D11Buffer* buffer = NULL;
    memset(&desc, 0, sizeof desc);
    desc.ByteWidth = size;
    desc.Usage = D3D11_USAGE_DYNAMIC;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &desc, NULL, &buffer))) return NULL;
    return buffer;
}

static ID3D11BlendState* make_blend(int enable, int src, int dst, int src_a, int dst_a, UINT8 mask) {
    D3D11_BLEND_DESC desc;
    ID3D11BlendState* state = NULL;
    memset(&desc, 0, sizeof desc);
    desc.RenderTarget[0].BlendEnable = enable;
    desc.RenderTarget[0].SrcBlend = (D3D11_BLEND)src;
    desc.RenderTarget[0].DestBlend = (D3D11_BLEND)dst;
    desc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].SrcBlendAlpha = (D3D11_BLEND)src_a;
    desc.RenderTarget[0].DestBlendAlpha = (D3D11_BLEND)dst_a;
    desc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    desc.RenderTarget[0].RenderTargetWriteMask = mask;
    ID3D11Device_CreateBlendState(R.dev, &desc, &state);
    return state;
}

static ID3D11SamplerState* make_sampler(D3D11_FILTER filter, int address_u, int address_v, float max_lod, UINT anisotropy) {
    D3D11_SAMPLER_DESC desc;
    ID3D11SamplerState* state = NULL;
    memset(&desc, 0, sizeof desc);
    desc.Filter = filter;
    desc.AddressU = (D3D11_TEXTURE_ADDRESS_MODE)address_u;
    desc.AddressV = (D3D11_TEXTURE_ADDRESS_MODE)address_v;
    desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    desc.MaxAnisotropy = anisotropy;
    desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
    desc.MaxLOD = max_lod;
    ID3D11Device_CreateSamplerState(R.dev, &desc, &state);
    return state;
}

/* Every pixel a draw writes gets the stencil op; the depth test still decides which. */
static void stencil_writes(D3D11_DEPTH_STENCIL_DESC* d, D3D11_STENCIL_OP pass) {
    d->StencilEnable = TRUE;
    d->StencilReadMask = d->StencilWriteMask = 0xFF;
    d->FrontFace.StencilFailOp = d->FrontFace.StencilDepthFailOp = D3D11_STENCIL_OP_KEEP;
    d->FrontFace.StencilPassOp = pass;
    d->FrontFace.StencilFunc = D3D11_COMPARISON_ALWAYS;
    d->BackFace = d->FrontFace;
}

/* Without these the terrain mesh is refused, and the guest draws its own terrain. */
static void create_terrain_objects(void) {
    static const D3D11_INPUT_ELEMENT_DESC point = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    ID3DBlob* code = R.code[D3D11_SHADER_VS_TERRAIN];
    if (FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL,
                                               &R.terrain.vs)) ||
        FAILED(ID3D11Device_CreateInputLayout(R.dev, &point, 1, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code),
                                              &R.terrain.layout)) ||
        !(R.terrain.cb = make_buffer(sizeof(float) * 4 * (7 + JPT_TERRAIN_CLIP_PLANES), D3D11_BIND_CONSTANT_BUFFER))) {
        SAFE_RELEASE(R.terrain.vs);
        SAFE_RELEASE(R.terrain.layout);
        SAFE_RELEASE(R.terrain.cb);
    }
}

/* Without these the static meshes stay on the transformed-vertex path. */
static void create_mesh_objects(void) {
    static const D3D11_INPUT_ELEMENT_DESC e[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32_UINT, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 2, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 3, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 4, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 5, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 6, DXGI_FORMAT_R32G32B32_FLOAT, 1, 48, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        { "TEXCOORD", 7, DXGI_FORMAT_R32_UINT, 1, 60, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
    };
    ID3DBlob* code = R.code[D3D11_SHADER_VS_MESH];
    if (!code ||
        FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL,
                                               &R.mesh.vs)) ||
        FAILED(ID3D11Device_CreateInputLayout(R.dev, e, (UINT)(sizeof e / sizeof e[0]), ID3D10Blob_GetBufferPointer(code),
                                              ID3D10Blob_GetBufferSize(code), &R.mesh.layout)) ||
        !(R.mesh.cb = make_buffer(sizeof(float) * 4 * 3, D3D11_BIND_CONSTANT_BUFFER))) {
        SAFE_RELEASE(R.mesh.vs);
        SAFE_RELEASE(R.mesh.layout);
        SAFE_RELEASE(R.mesh.cb);
    }
}

static void release_mesh_store(void) {
    SAFE_RELEASE(R.mesh.vb);
    SAFE_RELEASE(R.mesh.ib);
    R.mesh.serial = R.mesh.vertex_count = R.mesh.index_count = 0;
    R.mesh.vb_size = R.mesh.ib_size = 0;
}

static void release_mesh_objects(void) {
    release_mesh_store();
    SAFE_RELEASE(R.mesh.inst);
    SAFE_RELEASE(R.mesh.colours_srv);
    SAFE_RELEASE(R.mesh.colours);
    R.mesh.inst_size = R.mesh.colour_size = 0;
    R.mesh.uploaded = 0;
    SAFE_RELEASE(R.mesh.vs);
    SAFE_RELEASE(R.mesh.layout);
    SAFE_RELEASE(R.mesh.cb);
}

static void destroy_texture(d3dr_texture_t* t);
static void terrain_mat_release(void);
static int terrain_mat_ready(const jpt_terrain_materials_t* m);
static void terrain_mat_bind(int mesh);

static void release_terrain_mesh(void) {
    for (unsigned i = 0; i < JPT_TERRAIN_PAGE_SLOTS; ++i) {
        if (R.terrain.pages[i]) destroy_texture(R.terrain.pages[i]);
        R.terrain.pages[i] = NULL;
    }
    SAFE_RELEASE(R.terrain.vb);
    SAFE_RELEASE(R.terrain.ib);
    R.terrain.serial = R.terrain.index_count = 0;
    R.terrain.bytes = 0;
}

/* Without these the shaded draws are refused to the caller, which computes the colours itself. */
static void create_shade_objects(const D3D11_INPUT_ELEMENT_DESC* tl_elements) {
    static const D3D11_INPUT_ELEMENT_DESC words = { "COLOR", 2, DXGI_FORMAT_R32G32_UINT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 };
    ID3DBlob* code = R.code[D3D11_SHADER_VS_TL_SHADED];
    D3D11_INPUT_ELEMENT_DESC elements[6];
    D3D11_BUFFER_DESC bd;
    memcpy(elements, tl_elements, 5 * sizeof *elements);
    elements[5] = words;
    memset(&bd, 0, sizeof bd);
    bd.ByteWidth = sizeof R.shade.constants;
    bd.Usage = D3D11_USAGE_DEFAULT;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    R.shade.uploaded = R.shade.fog_uploaded = 0;
    if (FAILED(ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code), NULL,
                                               &R.shade.vs)) ||
        FAILED(ID3D11Device_CreateInputLayout(R.dev, elements, 6, ID3D10Blob_GetBufferPointer(code), ID3D10Blob_GetBufferSize(code),
                                              &R.shade.layout)) ||
        FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.shade.cb)) ||
        (bd.ByteWidth = sizeof R.shade.fog_tables, FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &R.shade.fog_cb)))) {
        SAFE_RELEASE(R.shade.vs);
        SAFE_RELEASE(R.shade.layout);
        SAFE_RELEASE(R.shade.cb);
        SAFE_RELEASE(R.shade.fog_cb);
    }
}

static int create_static_objects(void) {
    static const D3D11_INPUT_ELEMENT_DESC elements[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 1, DXGI_FORMAT_B8G8R8A8_UNORM, 0, 20, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 1, DXGI_FORMAT_R32_UINT, 0, 32, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    D3D11_RASTERIZER_DESC rd;
    D3D11_DEPTH_STENCIL_DESC dd;
    D3D11_TEXTURE2D_DESC td;
    HRESULT hr;
    hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_TL]),
                                         ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_TL]), NULL, &R.vs_tl);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_QUAD]),
                                             ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_QUAD]), NULL, &R.vs_quad);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_POLY]),
                                             ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_POLY]), NULL, &R.vs_poly);
    for (int i = D3D11_SHADER_PS_FIXED; i < D3D11_SHADER_COUNT && SUCCEEDED(hr); i++)
        if (i != D3D11_SHADER_VS_QUAD && i != D3D11_SHADER_VS_POLY && i != D3D11_SHADER_VS_LIT &&
            i != D3D11_SHADER_VS_GEOMETRY && i != D3D11_SHADER_VS_TL_SHADED && i != D3D11_SHADER_VS_TERRAIN &&
            i != D3D11_SHADER_VS_MESH)
            hr = ID3D11Device_CreatePixelShader(R.dev, ID3D10Blob_GetBufferPointer(R.code[i]),
                                                ID3D10Blob_GetBufferSize(R.code[i]), NULL, &R.ps[i]);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateInputLayout(R.dev, elements, 5, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_TL]),
                                            ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_TL]), &R.layout);
    if (SUCCEEDED(hr))
        hr = ID3D11Device_CreateVertexShader(R.dev, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_LIT]),
                                             ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_LIT]), NULL, &R.lit.vs);
    if (SUCCEEDED(hr)) {
        D3D11_INPUT_ELEMENT_DESC lit[9];
        static const struct {
            UINT index;
            DXGI_FORMAT format;
            UINT at;
        } k_lit[4] = { { 2, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(lit_vertex_t, lit.light) },
                       { 3, DXGI_FORMAT_R32G32B32A32_FLOAT, offsetof(lit_vertex_t, lit.material) },
                       { 4, DXGI_FORMAT_R32G32_FLOAT, offsetof(lit_vertex_t, lit.shade) },
                       { 5, DXGI_FORMAT_R32_UINT, offsetof(lit_vertex_t, normal) } };
        memcpy(lit, elements, 5 * sizeof lit[0]);
        for (int i = 0; i < 4; i++) {
            const D3D11_INPUT_ELEMENT_DESC e = { "TEXCOORD", k_lit[i].index, k_lit[i].format, 1, k_lit[i].at, D3D11_INPUT_PER_VERTEX_DATA, 0 };
            lit[5 + i] = e;
        }
        hr = ID3D11Device_CreateInputLayout(R.dev, lit, 9, ID3D10Blob_GetBufferPointer(R.code[D3D11_SHADER_VS_LIT]),
                                            ID3D10Blob_GetBufferSize(R.code[D3D11_SHADER_VS_LIT]), &R.lit.layout);
    }
    if (FAILED(hr)) {
        log_hr("shader object creation", hr);
        return 0;
    }
    create_shade_objects(elements);
    create_terrain_objects();
    create_mesh_objects();
    R.vb_size = VB_INITIAL;
    R.ib_size = IB_INITIAL;
    R.vb = make_buffer(R.vb_size, D3D11_BIND_VERTEX_BUFFER);
    R.ib = make_buffer(R.ib_size, D3D11_BIND_INDEX_BUFFER);
    R.cb_frame = make_buffer(16, D3D11_BIND_CONSTANT_BUFFER);
    R.cb_draw = make_buffer(sizeof(d3dt_draw_constants_t), D3D11_BIND_CONSTANT_BUFFER);
    R.cb_pass = make_buffer(sizeof(pass_constants_t), D3D11_BIND_CONSTANT_BUFFER);
    R.vb_pos = R.ib_pos = 0;
    R.blend_none = make_blend(0, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO,
                              D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE);
    R.blend_overlay = make_blend(1, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_ZERO,
                                 D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                     D3D11_COLOR_WRITE_ENABLE_BLUE);
    R.blend_nowrite = make_blend(0, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, 0);
    R.ao.blend_opaque = make_blend(0, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO,
                                   D3D11_COLOR_WRITE_ENABLE_ALL);
    R.blend_premultiplied = make_blend(1, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_ZERO,
                                       D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN |
                                           D3D11_COLOR_WRITE_ENABLE_BLUE);
    memset(&dd, 0, sizeof dd);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
    dd.DepthFunc = D3D11_COMPARISON_ALWAYS;
    stencil_writes(&dd, D3D11_STENCIL_OP_ZERO);
    ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.depth_write_always);
    memset(&dd, 0, sizeof dd);
    stencil_writes(&dd, D3D11_STENCIL_OP_INCR_SAT);
    ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.ao.cpu);
    dd.DepthEnable = TRUE;
    dd.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dd.DepthFunc = D3D11_COMPARISON_GREATER_EQUAL;
    ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.polygon_depth[1]);
    dd.StencilEnable = FALSE;
    ID3D11Device_CreateDepthStencilState(R.dev, &dd, &R.polygon_depth[0]);
    memset(&rd, 0, sizeof rd);
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.DepthClipEnable = FALSE;
    rd.ScissorEnable = TRUE;
    ID3D11Device_CreateRasterizerState(R.dev, &rd, &R.raster_pass);
    R.point_clamp = make_sampler(D3D11_FILTER_MIN_MAG_MIP_POINT, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0.0f, 1);
    R.linear_clamp = make_sampler(D3D11_FILTER_MIN_MAG_MIP_LINEAR, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP, 0.0f, 1);
    {
        /* The ground's own materials keep the configured filter whatever the game asks of its pages. */
        const d3dt_sampler_choice_t choice = d3dt_choose_sampler(R.filter, 1, 1, R.anisotropy);
        R.terrain_wrap = make_texture_sampler(&choice, D3D11_TEXTURE_ADDRESS_WRAP, D3D11_TEXTURE_ADDRESS_WRAP);
        R.terrain_clamp = make_texture_sampler(&choice, D3D11_TEXTURE_ADDRESS_CLAMP, D3D11_TEXTURE_ADDRESS_CLAMP);
    }
    memset(&td, 0, sizeof td);
    td.Width = 256;
    td.Height = 1;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (SUCCEEDED(ID3D11Device_CreateTexture2D(R.dev, &td, NULL, &R.gamma_tex)))
        ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.gamma_tex, NULL, &R.gamma_srv);
    R.gamma_valid = 0;
    R.draw_cb_valid = R.frame_cb_valid = 0;
    if (!R.vb || !R.ib || !R.cb_frame || !R.cb_draw || !R.cb_pass || !R.blend_none || !R.blend_overlay || !R.blend_nowrite ||
        !R.depth_write_always || !R.polygon_depth[0] || !R.polygon_depth[1] || !R.ao.cpu || !R.ao.blend_opaque || !R.raster_pass || !R.point_clamp || !R.linear_clamp ||
        !R.terrain_wrap || !R.terrain_clamp || !R.gamma_srv) {
        host_log("d3d11", "creating the renderer's buffers and states failed");
        return 0;
    }
    return 1;
}

static void release_poly_resources(void);
static void gpu_span_release(void);
static void frame_gpu_release(void);
static void frame_gpu_begin(void);
static void frame_gpu_mark(fm_gpu_stage_t stage);
static void frame_gpu_after_present(ID3D11DeviceContext* immediate);

static void release_static_objects(void) {
    SAFE_RELEASE(R.vs_tl);
    SAFE_RELEASE(R.vs_quad);
    SAFE_RELEASE(R.vs_poly);
    SAFE_RELEASE(R.vs_geometry);
    SAFE_RELEASE(R.geometry_layout);
    SAFE_RELEASE(R.geometry_vb);
    SAFE_RELEASE(R.geometry_ib);
    SAFE_RELEASE(R.geometry_cb);
    release_poly_resources();
    for (int i = 0; i < D3D11_SHADER_COUNT; i++) SAFE_RELEASE(R.ps[i]);
    SAFE_RELEASE(R.layout);
    SAFE_RELEASE(R.lit.layout);
    SAFE_RELEASE(R.lit.vs);
    SAFE_RELEASE(R.lit.vb);
    R.lit.vb_size = R.lit.vb_pos = 0;
    SAFE_RELEASE(R.vb);
    SAFE_RELEASE(R.ib);
    SAFE_RELEASE(R.cb_frame);
    SAFE_RELEASE(R.cb_draw);
    SAFE_RELEASE(R.cb_pass);
    SAFE_RELEASE(R.shade.fog_cb);
    SAFE_RELEASE(R.shade.vs);
    SAFE_RELEASE(R.shade.layout);
    SAFE_RELEASE(R.shade.cb);
    release_terrain_mesh();
    terrain_mat_release();
    SAFE_RELEASE(R.terrain.vs);
    SAFE_RELEASE(R.terrain.layout);
    SAFE_RELEASE(R.terrain.cb);
    release_mesh_objects();
    for (int a = 0; a < 2; a++)
        for (int b = 0; b < 14; b++)
            for (int c = 0; c < 14; c++) SAFE_RELEASE(R.blend[a][b][c]);
    for (int a = 0; a < 14; a++)
        for (int b = 0; b < 14; b++) SAFE_RELEASE(R.ao.blend[a][b]);
    SAFE_RELEASE(R.ao.blend_opaque);
    SAFE_RELEASE(R.blend_overlay);
    SAFE_RELEASE(R.blend_none);
    SAFE_RELEASE(R.blend_nowrite);
    SAFE_RELEASE(R.blend_premultiplied);
    SAFE_RELEASE(R.ui_srv);
    SAFE_RELEASE(R.ui_tex);
    SAFE_RELEASE(R.subtitle.srv);
    SAFE_RELEASE(R.subtitle.tex);
    R.subtitle.w = R.subtitle.h = 0;
    d3dr_frontend_release();
    SAFE_RELEASE(R.still_srv);
    SAFE_RELEASE(R.still_tex);
    R.still_w = R.still_h = 0;
    R.still_bits = NULL;
    for (int a = 0; a < 2; a++)
        for (int b = 0; b < 2; b++)
            for (int c = 0; c < 9; c++) {
                SAFE_RELEASE(R.depth[a][b][c]);
                SAFE_RELEASE(R.ao.depth[a][b][c]);
                SAFE_RELEASE(R.terrain.kept[a][b][c]);
            }
    for (int a = 0; a < 2; a++)
        for (int c = 0; c < 9; c++) SAFE_RELEASE(R.ao.overlay[a][c]);
    SAFE_RELEASE(R.depth_write_always);
    SAFE_RELEASE(R.polygon_depth[0]);
    SAFE_RELEASE(R.polygon_depth[1]);
    SAFE_RELEASE(R.ao.cpu);
    ao_stop();
    gpu_span_release();
    frame_gpu_release();
    for (int a = 0; a < 4; a++)
        for (int b = 0; b < 4; b++)
            for (int c = 0; c < 2; c++)
                for (int d = 0; d < MAX_BIAS_STEPS; d++) {
                    SAFE_RELEASE(R.raster[a][b][c][d][0]);
                    SAFE_RELEASE(R.raster[a][b][c][d][1]);
                }
    SAFE_RELEASE(R.raster_pass);
    for (int a = 0; a < 2; a++)
        for (int b = 0; b < 2; b++)
            for (int c = 0; c < 5; c++)
                for (int d = 0; d < 5; d++) SAFE_RELEASE(R.sampler[a][b][c][d]);
    SAFE_RELEASE(R.point_clamp);
    SAFE_RELEASE(R.linear_clamp);
    SAFE_RELEASE(R.terrain_wrap);
    SAFE_RELEASE(R.terrain_clamp);
    SAFE_RELEASE(R.gamma_srv);
    SAFE_RELEASE(R.gamma_tex);
    SAFE_RELEASE(R.screen_srv);
    SAFE_RELEASE(R.screen);
    R.screen_w = R.screen_h = 0;
    SAFE_RELEASE(R.last_frame_srv);
    SAFE_RELEASE(R.last_frame);
    R.last_valid = 0;
    SAFE_RELEASE(R.front_rtv);
    SAFE_RELEASE(R.front_down);
    SAFE_RELEASE(R.front_staging);
    R.front_w = R.front_h = 0;
    fx_release();
}

static unsigned flush_stale_parked(void);

static int ensure_device(void) {
    unsigned generation, previous;
    if (!R.prepared) return 0;
    generation = present_device_generation();
    if (R.dev && R.generation == generation) return 1;
    previous = R.generation;
    if (!present_device(&R.dev, &R.ctx)) return 0;
    ID3D11Device_AddRef(R.dev);
    ID3D11DeviceContext_AddRef(R.ctx);
    R.generation = present_device_generation();
    if (previous && previous != R.generation) {
        jpt_geometry_invalidate();
        const unsigned removed = flush_stale_parked();
        host_log("d3d11", "device generation %u: %u cached textures from the previous device rejected", R.generation,
                 removed);
    }
    if (!create_static_objects()) {
        release_static_objects();
        return 0;
    }
    R.ao.capable = ID3D11Device_GetFeatureLevel(R.dev) >= D3D_FEATURE_LEVEL_11_0;
    ao_start();
    if (R.requested) {
        d3d11rt_after_frame(frame_gpu_after_present);
        d3d11rt_start(R.dev, R.ctx);
    }
    return 1;
}

/* Shaders, device and tables, once, whichever renderer the game starts with. */
static int prepare_hardware(void) {
    D3D_FEATURE_LEVEL level;
    if (R.prepared) return 1;
    if (R.prepare_failed) return 0;
    R.prepare_failed = 1;
    if (!compile_shaders()) return 0;
    R.prepared = 1;
    if (!ensure_device()) {
        R.prepared = 0;
        return 0;
    }
    level = ID3D11Device_GetFeatureLevel(R.dev);
    if (level < D3D_FEATURE_LEVEL_10_0) {
        R.prepared = 0;
        host_log("renderer", "feature level %u.%u is below the 10.0 the shaders need", ((unsigned)level >> 12) & 0xF,
                 ((unsigned)level >> 8) & 0xF);
        return 0;
    }
    R.rgb565_table = (uint32_t*)malloc(65536 * sizeof(uint32_t));
    if (!R.rgb565_table) {
        R.prepared = 0;
        return 0;
    }
    for (uint32_t v = 0; v < 65536; v++) R.rgb565_table[v] = d3dt_rgb565_to_bgra((uint16_t)v);
    R.prepare_failed = 0;
    return 1;
}

static const char* anisotropy_text(void) {
    static char text[16];
    if (R.filter != D3DR_FILTER_ANISOTROPIC) return "";
    _snprintf(text, sizeof text - 1, " %ux", R.anisotropy);
    return text;
}

static void log_renderer_line(void) {
    if (!R.hardware) {
        host_log("renderer", "Renderer: Software RGB565: SelfMod rasterises, D3D11 presents");
        return;
    }
    host_log("renderer", "Renderer: D3D11 hardware (Direct3D 6 translated: IDirect3D3/Device3/Viewport3/Texture2)");
    if (R.fixed_w)
        host_log("renderer", "render box %ux%u (each target keeps its surface's shape inside it), texture filter %s%s, "
                 "MSAA requested %ux", R.fixed_w, R.fixed_h, k_filter_names[R.filter], anisotropy_text(), R.msaa_request);
    else
        host_log("renderer", "render resolution original (compatibility size covering the presentation area), texture "
                 "filter %s%s, MSAA requested %ux", k_filter_names[R.filter], anisotropy_text(), R.msaa_request);
}

static int d3d11_be_startup(void) {
    if (R.requested && !renderer_backend_guard_d3d11("d3d11_renderer::startup")) return 0;
    R.batch_serial = 1;
    R.selfmod_mark = selfmod_entries();
    R.last_summary = R.perf_start = now_seconds();
    if (R.requested) {
        R.hardware = prepare_hardware();
        if (!R.hardware) host_log("renderer", "the D3D11 hardware path could not start (see the lines above)");
    }
    log_renderer_line();
    if (R.hardware)
        host_log("graphics", "Ambient Occlusion %s%s", jpt_ao_names[R.ao.level],
                 !R.ao.capable ? " (unavailable: it needs Direct3D feature level 11.0)"
                 : R.ao.level != JPT_AO_OFF ? ": Intel ASSAO over the 3D scene, before the game's UI and the host's overlays"
                                            : ": the effect is not created");
    return 1;
}

static void flush(void);
static void apply_sync(d3dr_target_t* t, unsigned acts, const d3dt_rect_t* region, readback_reason_t reason, int exact);
static void check_front(d3dr_target_t* t);
static void settle_deferred(void);
static void drop_deferred(const d3dr_target_t* t);
static void end_polygon_run(const d3dr_target_t* t);

/* ---- per-surface GPU objects ---- */

/* Texture arrays by size and mip count; a page goes when its last slice does. A batch binds at most
 * D3D11_WORLD_ARRAYS pages, so the small classes (most textures, little memory) get deeper pages: fewer distinct pages
 * per frame end fewer batches early. */
#define POOL_SLICES 64u
#define POOL_MAX_SLICES 256u
#define MAX_POOLS 128u

struct texture_pool {
    ID3D11Texture2D* tex;
    ID3D11ShaderResourceView* srv;
    UINT width, height, levels;
    unsigned generation, used;
    unsigned slices;
    uint32_t free_slices[POOL_MAX_SLICES / 32];
};

static texture_pool_t s_pools[MAX_POOLS];

static ID3D11ShaderResourceView* array_view(ID3D11Texture2D* tex, UINT levels, UINT slices) {
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    ID3D11ShaderResourceView* srv = NULL;
    memset(&desc, 0, sizeof desc);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
    desc.Texture2DArray.MipLevels = levels;
    desc.Texture2DArray.ArraySize = slices;
    if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)tex, &desc, &srv))) return NULL;
    return srv;
}

static ID3D11Texture2D* make_array(UINT w, UINT h, UINT levels, UINT slices) {
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D* tex = NULL;
    memset(&desc, 0, sizeof desc);
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = levels;
    desc.ArraySize = slices;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &desc, NULL, &tex))) return NULL;
    return tex;
}

static int free_slice(const texture_pool_t* p) {
    for (unsigned w = 0; w < p->slices / 32; w++) {
        unsigned long bit;
        if (_BitScanForward(&bit, p->free_slices[w])) return (int)(w * 32 + bit);
    }
    return -1;
}

/* The array classes (size and mip count) by pages made, slices taken and slots held by full batches. */
#define POOL_CLASSES 32u
static struct {
    UINT width, height, levels;
    unsigned long long pages, takes, in_full_batches;
} s_pool_class[POOL_CLASSES];
static unsigned s_pool_class_count;

static unsigned pool_class(UINT w, UINT h, UINT levels) {
    for (unsigned i = 0; i < s_pool_class_count; i++)
        if (s_pool_class[i].width == w && s_pool_class[i].height == h && s_pool_class[i].levels == levels) return i;
    if (s_pool_class_count < POOL_CLASSES) {
        s_pool_class[s_pool_class_count].width = w;
        s_pool_class[s_pool_class_count].height = h;
        s_pool_class[s_pool_class_count].levels = levels;
        return s_pool_class_count++;
    }
    return POOL_CLASSES - 1u;
}

static void note_full_batch(void) {
    static unsigned s_every;
    if (++s_every & 7u) return;
    for (unsigned i = 0; i < R.batch_arrays; i++)
        for (unsigned k = 0; k < MAX_POOLS; k++)
            if (s_pools[k].tex && s_pools[k].srv == R.batch_srv[i]) {
                s_pool_class[pool_class(s_pools[k].width, s_pools[k].height, s_pools[k].levels)].in_full_batches++;
                break;
            }
}

static void log_pool_classes(void) {
    char line[900] = "";
    int n = 0;
    unsigned long long full_total = 0;
    for (unsigned i = 0; i < s_pool_class_count; i++) full_total += s_pool_class[i].in_full_batches;
    for (unsigned i = 0; i < s_pool_class_count; i++) {
        n += _snprintf(line + n, sizeof line - 1 - (size_t)n, "%s%ux%u/%u mips: %llu pages, %llu slices taken, %.0f%% of full-batch slots",
                       n ? "; " : "", s_pool_class[i].width, s_pool_class[i].height, s_pool_class[i].levels,
                       s_pool_class[i].pages, s_pool_class[i].takes,
                       full_total ? 100.0 * (double)s_pool_class[i].in_full_batches / (double)full_total : 0.0);
        if (n < 0 || (size_t)n >= sizeof line - 80) break;
    }
    line[sizeof line - 1] = 0;
    if (line[0]) host_log("perf-detail", "texture array classes: %s", line);
}

static unsigned pool_slices(UINT w, UINT h) {
    const UINT texels = w * h;
    if (texels <= 32u * 32u) return POOL_MAX_SLICES;
    return texels <= 64u * 64u ? POOL_MAX_SLICES / 2u : POOL_SLICES;
}

static int pool_take(d3dr_texture_t* t, UINT w, UINT h, UINT levels) {
    texture_pool_t* p = NULL;
    int slice = -1;
    for (unsigned i = 0; i < MAX_POOLS && slice < 0; i++) {
        texture_pool_t* c = &s_pools[i];
        if (c->tex && c->generation == R.generation && c->width == w && c->height == h && c->levels == levels &&
            (slice = free_slice(c)) >= 0)
            p = c;
    }
    if (!p) {
        for (unsigned i = 0; i < MAX_POOLS && !p; i++)
            if (!s_pools[i].tex) p = &s_pools[i];
        if (!p) return 0;
        p->slices = pool_slices(w, h);
        if (!(p->tex = make_array(w, h, levels, p->slices))) return 0;
        if (!(p->srv = array_view(p->tex, levels, p->slices))) {
            SAFE_RELEASE(p->tex);
            return 0;
        }
        p->width = w;
        p->height = h;
        p->levels = levels;
        p->generation = R.generation;
        p->used = 0;
        memset(p->free_slices, 0xFF, sizeof p->free_slices);
        slice = 0;
        if (++R.pool_pages > R.pool_pages_peak) R.pool_pages_peak = R.pool_pages;
        s_pool_class[pool_class(w, h, levels)].pages++;
    }
    s_pool_class[pool_class(w, h, levels)].takes++;
    p->free_slices[slice / 32] &= ~(1u << (slice % 32));
    p->used++;
    t->pool = p;
    t->slice = (UINT)slice;
    return 1;
}

static void invalidate_bound_srv(ID3D11ShaderResourceView* srv) {
    if (!srv || !R.bound.valid) return;
    for (unsigned i = 0; i < R.bound.srvs; i++)
        if (R.bound.srv[i] == srv) R.bound.srv[i] = NULL;
}

static void pool_give_back(d3dr_texture_t* t) {
    texture_pool_t* p = t->pool;
    if (!p) return;
    p->free_slices[t->slice / 32] |= 1u << (t->slice % 32);
    t->pool = NULL;
    if (--p->used) return;
    invalidate_bound_srv(p->srv);
    SAFE_RELEASE(p->srv);
    SAFE_RELEASE(p->tex);
    R.pool_pages--;
}

static ID3D11Resource* texture_resource(const d3dr_texture_t* t) {
    return (ID3D11Resource*)(t->pool ? t->pool->tex : t->tex);
}

static UINT texture_subresource(const d3dr_texture_t* t, UINT level) {
    return t->pool ? level + t->slice * t->pool->levels : level;
}

static ID3D11ShaderResourceView* texture_view(const d3dr_texture_t* t) { return t->pool ? t->pool->srv : t->srv; }

/* The open batch still has to draw what this texture holds now. */
static void settle_batch_texture(const d3dr_texture_t* t) {
    if (t && R.nindices && t->batch == R.batch_serial) flush_for(FLUSH_TEXTURE);
}

static void destroy_texture(d3dr_texture_t* t) {
    settle_batch_texture(t);
    pool_give_back(t);
    invalidate_bound_srv(t->srv);
    SAFE_RELEASE(t->srv);
    SAFE_RELEASE(t->tex);
    R.texture_memory -= t->bytes;
    R.textures_alive--;
    R.textures_released_window++;
    free(t);
}

static void drop_overrides(void);

static void release_texture(dd_surface_t* s) {
    d3dr_texture_t* t = (d3dr_texture_t*)s->gpu_texture;
    if (!t) return;
    destroy_texture(t);
    s->gpu_texture = NULL;
}

/* The game drops every texture surface when it releases its Direct3D device (focus loss, menus) and loads the same
 * pixels into new surfaces right after. A texture whose GPU copy matches its surface is parked under the surface's
 * content and adopted by a new surface with the same content, size and conversion; the real device is the same. */
#define PARK_SLOTS 2048u
#define PARK_MAX_BYTES ((size_t)256 << 20)
#define PARK_MAX_SECONDS 120.0

typedef struct {
    d3dr_texture_t* texture;
    uint64_t hash;
    DWORD width, height, key_low, key_high;
    int format, has_key;
    uint32_t palette_sum;
    unsigned world; /* the level world that created the texture */
    double parked_at;
} parked_texture_t;

static parked_texture_t s_parked[PARK_SLOTS];
static unsigned s_parked_count;
static size_t s_parked_bytes;
static struct {
    unsigned long long reused, rejected_world, rejected_device;
} s_tex_cache;

static uint64_t content_hash(const dd_surface_t* s) {
    uint32_t a = 2166136261u, b = 0x9E3779B9u;
    size_t row_bytes = (size_t)s->width * ((s->format.dwRGBBitCount + 7) / 8);
    for (DWORD y = 0; y < s->height; y++) {
        const BYTE* row = s->bits + (size_t)y * (size_t)s->pitch;
        size_t i = 0;
        uint32_t w0, w1;
        for (; i + 8 <= row_bytes; i += 8) {
            memcpy(&w0, row + i, 4);
            memcpy(&w1, row + i + 4, 4);
            a = (a ^ w0) * 16777619u;
            b = (b ^ w1) * 2246822519u;
        }
        for (; i < row_bytes; i++) a = (a ^ row[i]) * 16777619u;
        b = (b ^ y) * 2246822519u;
    }
    return (uint64_t)a << 32 | b;
}

static uint64_t upload_hash(const dd_surface_t* s, const D3D11_BOX* box, uint32_t palette_sum) {
    return d3dt_rows_hash(s->bits, (size_t)s->pitch, (s->format.dwRGBBitCount + 7) / 8, box->left, box->top, box->right,
                          box->bottom, palette_sum, s->has_src_key, s->src_key.dwColorSpaceLowValue,
                          s->src_key.dwColorSpaceHighValue);
}

static parked_texture_t parked_key(const dd_surface_t* s, int format, uint32_t palette_sum) {
    parked_texture_t k;
    memset(&k, 0, sizeof k);
    k.hash = content_hash(s);
    k.width = s->width;
    k.height = s->height;
    k.format = format;
    k.palette_sum = palette_sum;
    k.has_key = s->has_src_key;
    if (s->has_src_key) {
        k.key_low = s->src_key.dwColorSpaceLowValue;
        k.key_high = s->src_key.dwColorSpaceHighValue;
    }
    return k;
}

static void unpark(unsigned i, int destroy) {
    s_parked_bytes -= s_parked[i].texture->bytes;
    if (destroy) destroy_texture(s_parked[i].texture);
    s_parked[i] = s_parked[--s_parked_count];
}

static void unpark_oldest(void) {
    unsigned oldest = 0;
    for (unsigned i = 1; i < s_parked_count; i++)
        if (s_parked[i].parked_at < s_parked[oldest].parked_at) oldest = i;
    unpark(oldest, 1);
}

static void flush_parked(void) {
    while (s_parked_count) unpark(s_parked_count - 1, 1);
}

static void age_parked(double now) {
    for (unsigned i = 0; i < s_parked_count;)
        if (now - s_parked[i].parked_at > PARK_MAX_SECONDS) unpark(i, 1);
        else i++;
}

/* Parked textures belong to the world and the device that made them; another one may reuse the same guest address. */
static unsigned flush_stale_parked(void) {
    const unsigned world = jpt_session_world_generation();
    unsigned removed = 0;
    for (unsigned i = 0; i < s_parked_count;) {
        if (s_parked[i].texture->generation != R.generation) {
            s_tex_cache.rejected_device++;
        } else if (s_parked[i].world != world) {
            s_tex_cache.rejected_world++;
        } else {
            i++;
            continue;
        }
        unpark(i, 1);
        removed++;
    }
    return removed;
}

/* The surface was written after its last upload (pages the write watch has not handed over yet). */
static int written_since_upload(dd_surface_t* s) {
    static PVOID pages[1];
    ULONG_PTR count = 1;
    ULONG granularity = 0;
    if (!s->watched || !s->exposed) return 0;
    return GetWriteWatch(0, s->bits, (size_t)s->pitch * s->height, pages, &count, &granularity) || count != 0;
}

static int park_texture(dd_surface_t* s) {
    d3dr_texture_t* t = (d3dr_texture_t*)s->gpu_texture;
    parked_texture_t k;
    if (!R.dev || !R.hardware || t->generation != R.generation || t->history.dynamic || !s->bits) return 0;
    if (!d3dt_rect_empty(&s->texture_dirty) || written_since_upload(s) || t->bytes > PARK_MAX_BYTES) return 0;
    k = parked_key(s, t->format, t->palette_sum);
    k.world = t->world;
    while (s_parked_count == PARK_SLOTS || s_parked_bytes + t->bytes > PARK_MAX_BYTES) unpark_oldest();
    k.texture = t;
    k.parked_at = now_seconds();
    s_parked[s_parked_count++] = k;
    s_parked_bytes += t->bytes;
    R.textures_parked_window++;
    s->gpu_texture = NULL;
    return 1;
}

static d3dr_texture_t* adopt_parked(const dd_surface_t* s, int format, UINT levels, uint32_t palette_sum) {
    parked_texture_t k;
    const unsigned world = jpt_session_world_generation();
    if (!s_parked_count || !s->bits) return NULL;
    k = parked_key(s, format, palette_sum);
    for (unsigned i = 0; i < s_parked_count; i++) {
        const parked_texture_t* p = &s_parked[i];
        d3dr_texture_t* t = p->texture;
        if (t->generation != R.generation) {
            s_tex_cache.rejected_device++;
            continue;
        }
        if (p->world != world) {
            s_tex_cache.rejected_world++;
            continue;
        }
        if (p->hash != k.hash || p->width != k.width || p->height != k.height || p->format != k.format ||
            p->palette_sum != k.palette_sum || p->has_key != k.has_key || p->key_low != k.key_low ||
            p->key_high != k.key_high || t->levels != levels)
            continue;
        unpark(i, 0);
        R.textures_reused++;
        R.textures_reused_window++;
        s_tex_cache.reused++;
        return t;
    }
    return NULL;
}

static void release_water_targets(d3dr_target_t* t) {
    SAFE_RELEASE(t->water_mask_srv);
    SAFE_RELEASE(t->water_output_srv);
    SAFE_RELEASE(t->water_mask_rtv);
    SAFE_RELEASE(t->water_output_rtv);
    SAFE_RELEASE(t->water_mask);
    SAFE_RELEASE(t->water_resolved);
    SAFE_RELEASE(t->water_output);
    R.fx.water_bytes -= t->water_bytes;
    t->water_bytes = 0;
    t->water_active = 0;
}

static void release_target_resources(d3dr_target_t* t) {
    release_water_targets(t);
    SAFE_RELEASE(t->rtv);
    SAFE_RELEASE(t->color);
    SAFE_RELEASE(t->single_srv);
    SAFE_RELEASE(t->single);
    SAFE_RELEASE(t->depth_srv);
    SAFE_RELEASE(t->stencil_srv);
    SAFE_RELEASE(t->dsv);
    SAFE_RELEASE(t->depth);
    SAFE_RELEASE(t->packed_rtv);
    SAFE_RELEASE(t->packed);
    SAFE_RELEASE(t->staging);
    SAFE_RELEASE(t->picture_srv);
    SAFE_RELEASE(t->raw_srv);
    SAFE_RELEASE(t->raw);
    SAFE_RELEASE(t->picture);
    t->width = t->height = 0;
}

static ID3D11Texture2D* make_texture(UINT w, UINT h, DXGI_FORMAT format, UINT samples, D3D11_USAGE usage, UINT bind,
                                     UINT cpu, UINT levels, UINT misc) {
    D3D11_TEXTURE2D_DESC desc;
    ID3D11Texture2D* tex = NULL;
    UINT quality = 0;
    memset(&desc, 0, sizeof desc);
    desc.Width = w;
    desc.Height = h;
    desc.MipLevels = levels;
    desc.ArraySize = 1;
    desc.Format = format;
    desc.SampleDesc.Count = samples;
    desc.SampleDesc.Quality = quality;
    desc.Usage = usage;
    desc.BindFlags = bind;
    desc.CPUAccessFlags = cpu;
    desc.MiscFlags = misc;
    if (FAILED(ID3D11Device_CreateTexture2D(R.dev, &desc, NULL, &tex))) return NULL;
    return tex;
}

static UINT supported_samples(void) {
    uint32_t supported = 0;
    for (UINT n = 2; n <= 16; n++) {
        UINT color = 0, depth = 0;
        if (SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(R.dev, DXGI_FORMAT_B8G8R8A8_UNORM, n, &color)) && color &&
            SUCCEEDED(ID3D11Device_CheckMultisampleQualityLevels(R.dev, DXGI_FORMAT_D24_UNORM_S8_UINT, n, &depth)) && depth)
            supported |= 1u << n;
    }
    return d3dt_pick_msaa(R.msaa_request, supported);
}

static void choose_size(UINT legacy_w, UINT legacy_h, UINT* w, UINT* h) {
    int view_w = 0, view_h = 0;
    unsigned rw = 0, rh = 0;
    if (!R.fixed_w) window_host_view_size(&view_w, &view_h);
    jpt_choose_render_size(R.fixed_w, R.fixed_h, view_w, view_h, legacy_w, legacy_h, &rw, &rh);
    *w = rw;
    *h = rh;
}

static void d3d11_be_render_box(unsigned* w, unsigned* h) {
    *w = R.fixed_w;
    *h = R.fixed_h;
}

static int d3d11_be_frame_size(int guest_w, int guest_h, int* w, int* h) {
    UINT out_w, out_h;
    if (!R.hardware || guest_w <= 0 || guest_h <= 0) return 0;
    choose_size((UINT)guest_w, (UINT)guest_h, &out_w, &out_h);
    if (!out_w || !out_h) return 0;
    *w = (int)out_w;
    *h = (int)out_h;
    return 1;
}

static int create_target_resources_with(d3dr_target_t* t, UINT samples);

/* The DSV keeps D24_UNORM_S8_UINT; the typeless texture adds the depth and stencil views ambient occlusion reads. */
static int readable_depth_views(d3dr_target_t* t, UINT samples) {
    D3D11_DEPTH_STENCIL_VIEW_DESC dv;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv;
    memset(&dv, 0, sizeof dv);
    dv.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dv.ViewDimension = samples > 1 ? D3D11_DSV_DIMENSION_TEXTURE2DMS : D3D11_DSV_DIMENSION_TEXTURE2D;
    memset(&sv, 0, sizeof sv);
    sv.ViewDimension = samples > 1 ? D3D11_SRV_DIMENSION_TEXTURE2DMS : D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    if (FAILED(ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource*)t->depth, &dv, &t->dsv))) return 0;
    sv.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
    if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->depth, &sv, &t->depth_srv))) return 0;
    sv.Format = DXGI_FORMAT_X24_TYPELESS_G8_UINT;
    return SUCCEEDED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->depth, &sv, &t->stencil_srv));
}

static void create_depth(d3dr_target_t* t, UINT w, UINT h, UINT samples) {
    static int s_logged;
    if (R.ao.capable) {
        t->depth = make_texture(w, h, DXGI_FORMAT_R24G8_TYPELESS, samples, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (t->depth && readable_depth_views(t, samples)) return;
        SAFE_RELEASE(t->stencil_srv);
        SAFE_RELEASE(t->depth_srv);
        SAFE_RELEASE(t->dsv);
        SAFE_RELEASE(t->depth);
        if (!s_logged++)
            host_log("d3d11", "a readable %ux%u depth buffer (%ux MSAA) could not be created: this target keeps the "
                     "plain one and gets no ambient occlusion", w, h, samples);
    }
    t->depth = make_texture(w, h, DXGI_FORMAT_D24_UNORM_S8_UINT, samples, D3D11_USAGE_DEFAULT, D3D11_BIND_DEPTH_STENCIL, 0, 1, 0);
    if (t->depth && FAILED(ID3D11Device_CreateDepthStencilView(R.dev, (ID3D11Resource*)t->depth, NULL, &t->dsv)))
        SAFE_RELEASE(t->depth);
}

static int create_target_resources(d3dr_target_t* t) {
    UINT samples = supported_samples();
    if (samples < R.msaa_request && !R.msaa_logged) {
        R.msaa_logged = 1;
        host_log("d3d11", "MSAA %ux is not supported by this graphics card for the game's formats: %s instead",
                 R.msaa_request, samples > 1 ? (samples == 4 ? "4x" : "2x") : "off");
    }
    if (create_target_resources_with(t, samples)) return 1;
    if (samples == 1) return 0;
    host_log("d3d11", "the %ux multisampled render target could not be created: the target is created without MSAA",
             samples);
    return create_target_resources_with(t, 1);
}

static int create_target_resources_with(d3dr_target_t* t, UINT samples) {
    float clear_color[4] = { 0, 0, 0, 1 };
    UINT w, h;
    HRESULT hr = S_OK;
    choose_size(t->legacy_w, t->legacy_h, &w, &h);
    t->samples = samples;
    t->color = make_texture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, samples, D3D11_USAGE_DEFAULT,
                            D3D11_BIND_RENDER_TARGET | (samples == 1 ? D3D11_BIND_SHADER_RESOURCE : 0), 0, 1, 0);
    t->single = samples == 1 ? t->color : make_texture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                                        D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    if (samples == 1 && t->single) ID3D11Texture2D_AddRef(t->single);
    create_depth(t, w, h, samples);
    t->packed = make_texture(t->legacy_w, t->legacy_h, DXGI_FORMAT_R16_UINT, 1, D3D11_USAGE_DEFAULT,
                             D3D11_BIND_RENDER_TARGET, 0, 1, 0);
    t->staging = make_texture(t->legacy_w, t->legacy_h, DXGI_FORMAT_R16_UINT, 1, D3D11_USAGE_STAGING, 0,
                              D3D11_CPU_ACCESS_READ, 1, 0);
    t->picture = make_texture(t->legacy_w, t->legacy_h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    if (!t->color || !t->single || !t->dsv || !t->packed || !t->staging || !t->picture) {
        host_log("d3d11", "render target %ux%u (%ux MSAA) could not be created", w, h, samples);
        release_target_resources(t);
        return 0;
    }
    hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)t->color, NULL, &t->rtv);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->single, NULL, &t->single_srv);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)t->packed, NULL, &t->packed_rtv);
    if (SUCCEEDED(hr)) hr = ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->picture, NULL, &t->picture_srv);
    t->raw = make_texture(t->legacy_w, t->legacy_h, DXGI_FORMAT_R16_UINT, 1, D3D11_USAGE_DEFAULT,
                          D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    if (SUCCEEDED(hr) && t->raw &&
        FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->raw, NULL, &t->raw_srv)))
        SAFE_RELEASE(t->raw);
    if (FAILED(hr)) {
        log_hr("render target views", hr);
        release_target_resources(t);
        return 0;
    }
    ID3D11DeviceContext_ClearRenderTargetView(RCTX, t->rtv, clear_color);
    ID3D11DeviceContext_ClearDepthStencilView(RCTX, t->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 0.0f, 0);
    t->width = w;
    t->height = h;
    t->generation = R.generation;
    t->gpu_box_known = 0;
    memset(&t->dirty, 0, sizeof t->dirty);
    t->dirty_captured = 0;
    host_log("d3d11", "3D render target %ux%u B8G8R8A8 (rasterised at this size) for the game's %ux%u screen, %ux MSAA%s", w, h, t->legacy_w,
             t->legacy_h, samples, samples < R.msaa_request ? " (requested level unsupported: reduced)" : "");
    host_log("d3d11", "depth buffer %ux%u D24_UNORM_S8_UINT%s", w, h,
             t->depth_srv ? " (R24G8_TYPELESS: also readable by ambient occlusion)" : "");
    return 1;
}

static int target_usable(const d3dr_target_t* t) { return R.dev && t->color && t->generation == R.generation; }

static int target_ready(d3dr_target_t* t) {
    if (!ensure_device()) return 0;
    if (target_usable(t)) return 1;
    if (t->color) tsync_gpu_gone(&t->sync);
    release_target_resources(t);
    return create_target_resources(t);
}

static HRESULT d3d11_be_attach(d3d_device_t* dev) {
    dd_surface_t* s = dev->target;
    d3dr_target_t* t;
    d3d11_be_level_loaded(jpt_session_world_generation());
    if (!R.hardware || !ensure_device()) return DDERR_GENERIC;
    if (s->target) {
        host_log("d3d", "CreateDevice: surface 0x%08X already has a Direct3D device", (uint32_t)(uintptr_t)s);
        return DDERR_INVALIDPARAMS;
    }
    if (s->format.dwRGBBitCount != 16 || s->format.dwRBitMask != 0xF800 || s->format.dwGBitMask != 0x07E0) {
        host_log("d3d", "CreateDevice: render target format %lu bpp %lX/%lX/%lX is not RGB565", s->format.dwRGBBitCount,
                 s->format.dwRBitMask, s->format.dwGBitMask, s->format.dwBBitMask);
        return DDERR_INVALIDPIXELFORMAT;
    }
    t = (d3dr_target_t*)calloc(1, sizeof *t);
    if (!t) return DDERR_OUTOFMEMORY;
    t->device = dev;
    t->surface = s;
    t->legacy_w = s->width;
    t->legacy_h = s->height;
    t->reference = (uint16_t*)malloc((size_t)s->width * s->height * sizeof(uint16_t));
    t->scratch = (uint32_t*)malloc((size_t)s->width * s->height * sizeof(uint32_t));
    if (!t->reference || !t->scratch || !create_target_resources(t)) {
        free(t->reference);
        free(t->scratch);
        free(t);
        return DDERR_OUTOFMEMORY;
    }
    tsync_attach(&t->sync);
    s->target = t;
    dev->backend = t;
    R.bound.valid = 0;
    R.draw_cb_valid = 0;
    R.frame_cb_valid = 0;
    R.devices++;
    host_log("d3d", "Direct3D device #%u: %lux%lu target at %ux%u, %ux MSAA, %u textures alive, texture filter %s%s, "
             "mipmaps %s", R.devices, s->width, s->height, t->width, t->height, t->samples, R.textures_alive,
             k_filter_names[R.filter], anisotropy_text(),
             !d3dt_filter_uses_mips(R.filter)    ? "none (as the game's textures)"
             : R.filter == D3DR_FILTER_NEAREST ? "generated for the 3D world's textures, nearest level without blending"
                                               : "generated for the 3D world's textures");
    return DD_OK;
}

/* The surface keeps the last picture when its device goes, as DirectDraw memory would. */
static void d3d11_be_detach(d3d_device_t* dev) {
    d3dr_target_t* t = dev->backend;
    settle_deferred();
    if (R.batch_dev == dev) flush_for(FLUSH_SURFACE);
    if (R.batch_dev == dev) R.batch_dev = NULL;
    R.bound.valid = 0;
    R.draw_cb_valid = 0;
    R.frame_cb_valid = 0;
    R.batch_tex = NULL;
    if (!t) return;
    if (t->surface && target_usable(t)) {
        int exact = t->sync.exact;
        check_front(t);
        apply_sync(t, tsync_gpu_release(&t->sync), NULL, READBACK_OTHER, exact);
    }
    end_polygon_run(t);
    release_target_resources(t);
    if (t->surface) t->surface->target = NULL;
    free(t->reference);
    free(t->scratch);
    free(t);
    dev->backend = NULL;
}

static void d3d11_be_surface_freed(dd_surface_t* s) {
    if (R.batch_water == s) flush_for(FLUSH_SURFACE);
    fx_water_surface_freed(s, (uintptr_t)s->bits, s->bits ? (uintptr_t)s->bits + (uintptr_t)s->pitch * s->height : 0);
    for (int i = 0; i < FX_WAVE_TEXTURES; i++)
        if (R.fx.waves[i].surface == s) fx_release_wave(i);
    if (s->gpu_texture && !park_texture(s)) release_texture(s);
    if (s->target) {
        drop_deferred(s->target);
        end_polygon_run(s->target);
        s->target->surface = NULL;
    }
}

static void d3d11_be_device_lost(void) {
    d3d11rt_stop();
    R.nverts = R.nindices = 0;
    R.batch_arrays = 0;
    R.bound.valid = 0;
    s_tex_cache.rejected_device += s_parked_count;
    flush_parked();
    drop_overrides();
    drop_deferred(NULL);
    end_polygon_run(NULL);
    R.batch_dev = NULL;
    release_static_objects();
    SAFE_RELEASE(R.ctx);
    SAFE_RELEASE(R.dev);
}

/* ---- passes ---- */

static void set_pass(const float rect[4], const float uv[4], const float color[4], float depth) {
    D3D11_MAPPED_SUBRESOURCE m;
    pass_constants_t c;
    memset(&c, 0, sizeof c);
    memcpy(c.rect, rect, sizeof c.rect);
    if (uv) memcpy(c.uv, uv, sizeof c.uv);
    if (color) memcpy(c.color, color, sizeof c.color);
    c.depth = depth;
    if (SUCCEEDED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)R.cb_pass, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) {
        memcpy(m.pData, &c, sizeof c);
        ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)R.cb_pass, 0);
    }
}

/* Draws a rectangle (NDC) with a quad pass on the bound render target. */
static void draw_pass(ID3D11PixelShader* ps, ID3D11ShaderResourceView* srv, ID3D11SamplerState* sampler,
                      ID3D11BlendState* blend, ID3D11DepthStencilState* depth, UINT width, UINT height, const D3D11_RECT* scissor) {
    D3D11_VIEWPORT vp = { 0, 0, (float)width, (float)height, 0.0f, 1.0f };
    D3D11_RECT full = { 0, 0, (LONG)width, (LONG)height };
    ID3D11ShaderResourceView* views[2] = { srv, R.gamma_srv };
    float factor[4] = { 0, 0, 0, 0 };
    R.bound.valid = 0;
    ID3D11DeviceContext_IASetInputLayout(RCTX, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(RCTX, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ID3D11DeviceContext_VSSetShader(RCTX, R.vs_quad, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, 2, 1, &R.cb_pass);
    ID3D11DeviceContext_PSSetShader(RCTX, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 2, 1, &R.cb_pass);
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 0, 2, views);
    if (sampler) ID3D11DeviceContext_PSSetSamplers(RCTX, 0, 1, &sampler);
    ID3D11DeviceContext_RSSetState(RCTX, R.raster_pass);
    ID3D11DeviceContext_RSSetViewports(RCTX, 1, &vp);
    ID3D11DeviceContext_RSSetScissorRects(RCTX, 1, scissor ? scissor : &full);
    ID3D11DeviceContext_OMSetBlendState(RCTX, blend, factor, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(RCTX, depth, 0);
    ID3D11DeviceContext_Draw(RCTX, 4, 0);
}

static void unbind_views(void) {
    ID3D11ShaderResourceView* none[2] = { NULL, NULL };
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 0, 2, none);
}

static const float k_full_rect[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
static const float k_full_uv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };

static void upload_picture(ID3D11Texture2D* tex, const uint32_t* pixels, UINT w, UINT h) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (UINT y = 0; y < h; y++) memcpy((BYTE*)m.pData + (size_t)y * m.RowPitch, pixels + (size_t)y * w, (size_t)w * 4);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)tex, 0);
    d3d11rt_note_snapshot((size_t)w * h * 4, D3D11RT_DATA_OTHER);
}

static void count_copy(UINT w, UINT h, fm_counter_t kind) {
    fm_count(FM_COPIES, 1);
    fm_count(FM_COPY_BYTES, (uint64_t)w * h * 4u);
    fm_count(kind, (uint64_t)w * h * 4u);
}

static ID3D11ShaderResourceView* resolved_view(d3dr_target_t* t) {
    if (t->samples > 1) {
        ID3D11DeviceContext_ResolveSubresource(RCTX, (ID3D11Resource*)t->single, 0, (ID3D11Resource*)t->color, 0,
                                               DXGI_FORMAT_B8G8R8A8_UNORM);
        count_copy(t->width, t->height, FM_COPY_RESOLVE_BYTES);
    }
    return t->single_srv;
}

/* The game function behind a raster Lock: the newest virtual call into a Lock wrapper names it. */
static uint32_t readback_caller(void) {
    const uint32_t wrappers[] = { RASTER_LOCK, RASTER_WIN_LOCK, RASTER_WIN_LOCK_THUNK };
    uint32_t caller = g_cur_func, found;
    if (caller != RASTER_LOCK && caller != RASTER_WIN_LOCK && caller != RASTER_WIN_LOCK_THUNK) return caller;
    found = icall_ring_caller(g_icall_trace, g_icall_from, g_icall_trace_idx, ICALL_TRACE_SIZE, wrappers, 3);
    return found ? found : caller;
}

static readback_caller_t* caller_slot(readback_caller_t* table, uint32_t caller, readback_reason_t reason) {
    readback_caller_t* free_slot = NULL;
    for (int i = 0; i < MAX_READBACK_CALLERS; i++) {
        if (table[i].count && table[i].caller == caller && table[i].reason == reason) return &table[i];
        if (!table[i].count && !free_slot) free_slot = &table[i];
    }
    if (free_slot) {
        free_slot->caller = caller;
        free_slot->reason = reason;
    }
    return free_slot;
}

static void charge_caller(readback_caller_t* table, uint32_t caller, readback_reason_t reason, double ms, size_t bytes) {
    readback_caller_t* slot = caller_slot(table, caller, reason);
    if (!slot) return;
    slot->count++;
    slot->bytes += bytes;
    slot->ms += ms;
}

static void note_readback(readback_reason_t reason, double ms, size_t bytes) {
    R.readbacks++;
    R.perf.readback_n[reason]++;
    R.perf.readback_ms[reason] += ms;
    R.perf.readback_bytes += bytes;
    R.perf.ms[PERF_READBACK] += ms;
    if (s_draw_timed) s_draw_nested_ms[PERF_READBACK] += ms;
    R.perf.count[PERF_READBACK]++;
    charge_caller(R.perf.callers, R.charge_caller ? R.charge_caller : readback_caller(), reason, ms, bytes);
    fm_count(FM_READBACKS, 1);
    fm_count(FM_READBACK_BYTES, bytes);
    fm_time(FM_T_READBACK, ms);
}

static HRESULT map_for_read(ID3D11Texture2D* staging, D3D11_MAPPED_SUBRESOURCE* m) {
    int64_t wait = ticks();
    HRESULT hr;
    d3d11rt_acquire(JPT_RQ_BARRIER_READBACK);
    hr = ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)staging, 0, D3D11_MAP_READ, 0, m);
    fm_time(FM_T_SYNC, elapsed_ms(wait));
    return hr;
}

/* The GPU picture at the legacy size, packed to RGB565 on the GPU. Point sampling returns exactly the
 * pixels the CPU composited; the pixel calibration keeps the filtered edges it measures. Mapping waits
 * for the GPU, which is what makes reading the target expensive. Only the box is packed: nothing else
 * of the packed target is copied out. */
static int map_target(d3dr_target_t* t, int filtered, const d3dt_rect_t* box, D3D11_MAPPED_SUBRESOURCE* m,
                      ID3D11ShaderResourceView* srv) {
    if (!srv) srv = resolved_view(t);
    D3D11_BOX region = { (UINT)box->left, (UINT)box->top, 0, (UINT)box->right, (UINT)box->bottom, 1 };
    D3D11_RECT packed = { box->left, box->top, box->right, box->bottom };
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->packed_rtv, NULL);
    R.bound.valid = 0;
    set_pass(k_full_rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PACK565], srv, filtered ? R.linear_clamp : R.point_clamp, R.blend_none, NULL,
              t->legacy_w, t->legacy_h, &packed);
    unbind_views();
    ID3D11DeviceContext_CopySubresourceRegion(RCTX, (ID3D11Resource*)t->staging, 0, region.left, region.top, 0,
                                              (ID3D11Resource*)t->packed, 0, &region);
    return SUCCEEDED(map_for_read(t->staging, m));
}

static d3dt_rect_t whole_target(const d3dr_target_t* t) {
    d3dt_rect_t r = { 0, 0, (long)t->legacy_w, (long)t->legacy_h };
    return r;
}

/* The CPU copy and its reference over r := value. */
static void fill_copy(d3dr_target_t* t, const d3dt_rect_t* r, uint16_t value) {
    tsync_fill(t->surface->bits, t->surface->pitch, t->reference, t->legacy_w, r, value);
    R.perf.filled_pixels += (unsigned long long)(r->right - r->left) * (unsigned long long)(r->bottom - r->top);
}

static void capture_tile(void* context, const d3dt_rect_t* r) { fill_copy((d3dr_target_t*)context, r, TSYNC_UNWRITTEN); }

static void mark_fresh(void* context, const d3dt_rect_t* r) {
    (void)context;
    (void)r;
}

/* Tiles of r not captured since the last Flip become captured. */
static void claim_fresh(d3dr_target_t* t, const d3dt_rect_t* r) {
    if (t->lazy) tsync_tiles_claim(&t->fresh, r, capture_tile, t);
}

static void start_lazy_capture(d3dr_target_t* t) {
    d3dt_rect_t all = { 0, 0, (long)t->legacy_w, (long)t->legacy_h };
    t->lazy = tsync_tiles_reset(&t->fresh, t->legacy_w, t->legacy_h);
    if (!t->lazy) fill_copy(t, &all, TSYNC_UNWRITTEN);
}

static uint64_t overlap_pixels(const d3dt_rect_t* a, const d3dt_rect_t* b) {
    long l = a->left > b->left ? a->left : b->left, r = a->right < b->right ? a->right : b->right;
    long top = a->top > b->top ? a->top : b->top, bottom = a->bottom < b->bottom ? a->bottom : b->bottom;
    return r > l && bottom > top ? (uint64_t)(r - l) * (uint64_t)(bottom - top) : 0u;
}

/* asked: what the CPU access covers (NULL: the whole surface). */
static void readback(d3dr_target_t* t, readback_reason_t reason, const d3dt_rect_t* asked) {
    D3D11_MAPPED_SUBRESOURCE m;
    dd_surface_t* s = t->surface;
    int64_t start = ticks();
    int filtered = reason == READBACK_PIXEL_CALIBRATION && (t->width != t->legacy_w || t->height != t->legacy_h);
    d3dt_rect_t all = whole_target(t);
    d3dt_rect_t box = d3dt_readback_box(t->gpu_box_known, &t->gpu_box, t->legacy_w, t->legacy_h);
    size_t row_bytes = (size_t)(box.right - box.left) * 2;
    if (!target_usable(t)) return;
    if (d3dt_rect_empty(&box)) {
        fill_copy(t, &all, t->gpu_clear);
        t->lazy = 0;
        R.perf.synthesized++;
        fm_count(FM_READBACKS_AVOIDED, 1);
        return;
    }
    if (!map_target(t, filtered, &box, &m, NULL)) return;
    fm_count(FM_READBACK_WANTED_BYTES, overlap_pixels(&box, asked ? asked : &all) * 2u);
    t->lazy = 0;
    if (box.left || box.top || box.right != all.right || box.bottom != all.bottom)
        fill_copy(t, &all, t->gpu_clear);
    for (long y = box.top; y < box.bottom; y++) {
        const uint16_t* in = (const uint16_t*)((const BYTE*)m.pData + (size_t)y * m.RowPitch) + box.left;
        memcpy(s->bits + (size_t)y * s->pitch + (size_t)box.left * 2, in, row_bytes);
        memcpy(t->reference + (size_t)y * t->legacy_w + box.left, in, row_bytes);
    }
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)t->staging, 0);
    note_readback(reason, elapsed_ms(start), row_bytes * (size_t)(box.bottom - box.top));
}

static int front_mirrors_target(const d3dr_target_t* t) {
    const dd_surface_t* s = t->surface;
    const dd_surface_t* front = s ? s->root : NULL;
    return front && front->bits && front->width == s->width && front->height == s->height &&
           front->format.dwRGBBitCount == 16;
}

/* After a frame made from the CPU copy, the front buffer holds what the GPU target shows. */
static void copy_front(d3dr_target_t* t) {
    dd_surface_t* s = t->surface;
    const dd_surface_t* front = s->root;
    t->lazy = 0;
    for (UINT y = 0; y < t->legacy_h; y++) {
        const BYTE* in = front->bits + (size_t)y * front->pitch;
        memcpy(s->bits + (size_t)y * s->pitch, in, (size_t)t->legacy_w * 2);
        memcpy(t->reference + (size_t)y * t->legacy_w, in, (size_t)t->legacy_w * 2);
    }
    R.perf.front_copies++;
}

static int water_mask_live(const d3dr_target_t* t);

enum { PICTURE_WRITTEN, PICTURE_OPAQUE, PICTURE_DEPTH };

/* Mark CPU pixels in the stencil so ambient occlusion uses no underlying depth for them. */
static void draw_picture_box(d3dr_target_t* t, const d3dt_rect_t* box, int mode) {
    const int opaque = mode == PICTURE_OPAQUE, tested = mode == PICTURE_DEPTH;
    float w = (float)t->legacy_w, h = (float)t->legacy_h;
    float rect[4] = { box->left / w * 2.0f - 1.0f, 1.0f - box->top / h * 2.0f, box->right / w * 2.0f - 1.0f,
                      1.0f - box->bottom / h * 2.0f };
    float uv[4] = { box->left / w, box->top / h, box->right / w, box->bottom / h };
    const int mark = R.ao.marking && t->stencil_srv;
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark || tested ? t->dsv : NULL);
    R.bound.valid = 0;
    set_pass(rect, uv, NULL, 0.0f);
    draw_pass(R.ps[tested ? D3D11_SHADER_PS_COPY_CPU_DEPTH : mark ? D3D11_SHADER_PS_COPY_CPU : D3D11_SHADER_PS_COPY],
              t->picture_srv, opaque ? R.linear_clamp : R.point_clamp, opaque ? R.blend_none : R.blend_overlay,
              tested ? R.polygon_depth[mark] : mark ? R.ao.cpu : NULL, t->width, t->height, NULL);
    if (water_mask_live(t)) {
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_mask_rtv, tested ? t->dsv : NULL);
        draw_pass(R.ps[opaque   ? D3D11_SHADER_PS_MASK_CLEAR
                       : tested ? D3D11_SHADER_PS_MASK_CPU_DEPTH
                                : D3D11_SHADER_PS_MASK_CPU],
                  t->picture_srv, opaque ? R.linear_clamp : R.point_clamp, R.ao.blend_opaque,
                  tested ? R.polygon_depth[0] : NULL, t->width, t->height, NULL);
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark ? t->dsv : NULL);
    }
    unbind_views();
}

static void gpu_box_add(d3dr_target_t* t, const d3dt_rect_t* r) {
    if (t->gpu_box_known) d3dt_rect_union(&t->gpu_box, r);
}

static void gpu_box_cleared(d3dr_target_t* t, uint16_t color) {
    t->gpu_box_known = 1;
    t->gpu_clear = color;
    memset(&t->gpu_box, 0, sizeof t->gpu_box);
}

/* Where the CPU may have written since the last sync, inside the surface. */
static d3dt_rect_t dirty_region(const d3dr_target_t* t, const d3dt_rect_t* written) {
    d3dt_rect_t r = *written;
    if (d3dt_rect_empty(&r)) return whole_target(t);
    if (r.left < 0) r.left = 0;
    if (r.top < 0) r.top = 0;
    if (r.right > (long)t->legacy_w) r.right = (long)t->legacy_w;
    if (r.bottom > (long)t->legacy_h) r.bottom = (long)t->legacy_h;
    return r;
}

static int gameplay_now(void) {
    guest_ui_view_t v;
    guest_ui_probe(&v);
    return v.ui == GUEST_UI_GAMEPLAY;
}

/* Pixels the CPU composited, by screen kind. Black ones count as over the GPU picture only when the CPU copy held it
 * before the writes. */
static void note_cpu_pixels(const tsync_counts_t* c, int exact) {
    int gameplay = gameplay_now();
    R.cpu_pixels[gameplay] += c->changed;
    if (exact) R.black_over_gpu[gameplay] += c->black;
    else R.black_over_unknown[gameplay] += c->black;
}

/* CPU -> GPU: only pixels that differ from the reference, uploaded as the box that holds them. */
static void composite_region(d3dr_target_t* t, const d3dt_rect_t* written, int exact) {
    dd_surface_t* s = t->surface;
    d3dt_rect_t region = dirty_region(t, written), box;
    tsync_counts_t counts = { 0, 0 };
    if (t->lazy) region = tsync_tiles_clip(&t->fresh, &region);
    R.perf.scanned_pixels +=
        (unsigned long long)(region.right - region.left) * (unsigned long long)(region.bottom - region.top);
    if (tsync_changed_box_in(s->bits, s->pitch, t->reference, t->legacy_w, &region, t->lazy ? &t->fresh : NULL,
                             &box)) {
        /* The unchanged texels around the box upload transparent: an edge sample that rounds outside the box at a
         * non-integer scale would otherwise show an old picture as a line. */
        d3dt_rect_t apron = d3dt_overlay_upload_rect(&box, t->legacy_w, t->legacy_h);
        UINT bw = (UINT)(apron.right - apron.left);
        D3D11_BOX upload = { (UINT)apron.left, (UINT)apron.top, 0, (UINT)apron.right, (UINT)apron.bottom, 1 };
        tsync_overlay_box_in(s->bits, s->pitch, t->reference, t->legacy_w, &apron, t->lazy ? &t->fresh : NULL,
                             t->scratch, &counts);
        d3d11rt_update_subresource((ID3D11Resource*)t->picture, 0, &upload, t->scratch, bw * 4, 0,
                                   D3D11RT_DATA_COMPOSITE);
        draw_picture_box(t, &box, PICTURE_WRITTEN);
        gpu_box_add(t, &apron);
        R.overlays++;
        R.perf.composites++;
        R.perf.composited_pixels += counts.changed;
        R.perf.composited_black += counts.black;
        note_cpu_pixels(&counts, exact);
    }
}

static int composite_captured(d3dr_target_t* t, const d3dt_rect_t* written, unsigned run);

static void composite(d3dr_target_t* t, int exact) {
    const d3dt_dirty_t written = t->dirty;
    const d3dt_rect_t none = { 0, 0, 0, 0 };
    const int captured = t->dirty_captured;
    const unsigned run = t->dirty_run;
    int64_t start = ticks();
    memset(&t->dirty, 0, sizeof t->dirty);
    t->dirty_captured = 0;
    if (!target_usable(t)) return;
    if (!written.n) composite_region(t, &none, exact);
    for (unsigned i = 0; i < written.n; i++)
        if (!captured || !composite_captured(t, &written.r[i], run)) composite_region(t, &written.r[i], exact);
    R.detail.composite_calls++;
    R.detail.composite_boxes += written.n ? written.n : 1u;
    perf_add(PERF_OVERLAY, start);
}

/* The CPU copy is the whole picture: a device on a surface the game drew, or a recreated target. */
static void upload_all(d3dr_target_t* t) {
    dd_surface_t* s = t->surface;
    d3dt_rect_t all = whole_target(t);
    int64_t start = ticks();
    if (!target_usable(t)) return;
    for (UINT y = 0; y < t->legacy_h; y++) {
        const uint16_t* row = (const uint16_t*)(s->bits + (size_t)y * s->pitch);
        uint32_t* out = t->scratch + (size_t)y * t->legacy_w;
        for (UINT x = 0; x < t->legacy_w; x++) out[x] = R.rgb565_table[row[x]];
        memcpy(t->reference + (size_t)y * t->legacy_w, row, (size_t)t->legacy_w * 2);
    }
    t->lazy = 0;
    d3d11rt_update_subresource((ID3D11Resource*)t->picture, 0, NULL, t->scratch, t->legacy_w * 4, 0,
                               D3D11RT_DATA_COMPOSITE);
    draw_picture_box(t, &all, PICTURE_OPAQUE);
    gpu_box_add(t, &all);
    R.overlays++;
    R.perf.uploads++;
    perf_add(PERF_OVERLAY, start);
}

/* exact: whether the reference held the GPU picture when the pending writes were made. */
static void apply_sync(d3dr_target_t* t, unsigned acts, const d3dt_rect_t* region, readback_reason_t reason, int exact) {
    d3dt_rect_t all = whole_target(t), r = all;
    dd_surface_t* s = t->surface;
    if (!acts || !s) return;
    if (acts & TSYNC_COMPOSITE) composite(t, exact);
    if (acts & TSYNC_UPLOAD) upload_all(t);
    if (acts & TSYNC_READBACK) readback(t, reason, region);
    if (acts & (TSYNC_COPY_FRONT | TSYNC_SYNTHESIZE | TSYNC_CAPTURE | TSYNC_CAPTURE_ALL)) fm_count(FM_READBACKS_AVOIDED, 1);
    if (acts & TSYNC_COPY_FRONT) copy_front(t);
    if (acts & TSYNC_SYNTHESIZE) {
        fill_copy(t, &all, t->sync.color);
        t->lazy = 0;
        R.perf.synthesized++;
    }
    if (acts & (TSYNC_CAPTURE | TSYNC_CAPTURE_ALL)) {
        if (R.capture_text && tsync_tiles_reset(&t->fresh, t->legacy_w, t->legacy_h)) {
            /* Only TextOutA writes under the text overlay's DC: each string's box is captured before it is drawn. */
            t->lazy = 1;
            R.text_target = t;
        } else {
            if (!(acts & TSYNC_CAPTURE_ALL) && region) {
                r = *region;
                if (r.left < 0) r.left = 0;
                if (r.top < 0) r.top = 0;
                if (r.right > all.right) r.right = all.right;
                if (r.bottom > all.bottom) r.bottom = all.bottom;
            }
            if (acts & TSYNC_CAPTURE_ALL) t->lazy = 0;
            claim_fresh(t, &r);
            fill_copy(t, &r, TSYNC_UNWRITTEN);
        }
        R.perf.no_read_accesses++;
    }
}

/* The front buffer is checked before deciding, so a mirror the game has since changed is not used. */
static void check_front(d3dr_target_t* t) {
    if (t->sync.front_mirror && !front_mirrors_target(t)) tsync_front_changed(&t->sync);
}

/* Before the GPU target is drawn into (not a full clear). */
static void gpu_write(d3dr_target_t* t) {
    int exact;
    unsigned acts;
    settle_deferred();
    exact = t->sync.exact;
    acts = tsync_gpu_draw(&t->sync);
    if (acts && R.nindices && R.batch_dev == t->device) flush_for(FLUSH_GPU_SYNC);
    apply_sync(t, acts, NULL, READBACK_OTHER, exact);
}

/* ---- state objects (cached; created on first use) ---- */

static void state_lookup(int created) { fm_count(created ? FM_PIPELINE_MISSES : FM_PIPELINE_HITS, 1); }

static ID3D11BlendState* ao_blend_for(const d3d_device_t* dev) {
    DWORD src = dev->render[D3DRENDERSTATE_SRCBLEND], dst = dev->render[D3DRENDERSTATE_DESTBLEND];
    int s11, d11, sa, da;
    ID3D11BlendState** slot;
    if (!dev->render[D3DRENDERSTATE_ALPHABLENDENABLE] || src > 13 || dst > 13) return R.ao.blend_opaque;
    slot = &R.ao.blend[src][dst];
    state_lookup(!*slot);
    if (!*slot && d3dt_ao_blend_pair(src, dst, &s11, &d11, &sa, &da))
        *slot = make_blend(1, s11, d11, sa, da, D3D11_COLOR_WRITE_ENABLE_ALL);
    return *slot ? *slot : R.ao.blend_opaque;
}

static ID3D11BlendState* blend_for(const d3d_device_t* dev) {
    DWORD src = dev->render[D3DRENDERSTATE_SRCBLEND], dst = dev->render[D3DRENDERSTATE_DESTBLEND];
    int s11, d11, sa, da;
    ID3D11BlendState** slot;
    if (R.ao.marking) return ao_blend_for(dev);
    if (!dev->render[D3DRENDERSTATE_ALPHABLENDENABLE] || src > 13 || dst > 13) return R.blend_none;
    slot = &R.blend[1][src][dst];
    state_lookup(!*slot);
    if (!*slot && d3dt_blend_pair(src, dst, &s11, &d11, &sa, &da))
        *slot = make_blend(1, s11, d11, sa, da,
                           D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE);
    return *slot ? *slot : R.blend_none;
}

static ID3D11DepthStencilState* depth_for(const d3d_device_t* dev, int has_depth, int read_only) {
    int enable = has_depth && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE;
    int overlay = !read_only && R.ao.marking && R.batch_overlay;
    int write = !read_only && !overlay && dev->render[D3DRENDERSTATE_ZWRITEENABLE] != 0;
    int mark = !read_only && R.ao.marking;
    int func = d3dt_compare(dev->render[D3DRENDERSTATE_ZFUNC]);
    ID3D11DepthStencilState** slot = overlay ? &R.ao.overlay[enable][func] : mark ? &R.ao.depth[enable][write][func] : &R.depth[enable][write][func];
    state_lookup(!*slot);
    if (!*slot) {
        D3D11_DEPTH_STENCIL_DESC d;
        memset(&d, 0, sizeof d);
        d.DepthEnable = enable;
        d.DepthWriteMask = write ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = func ? (D3D11_COMPARISON_FUNC)func : D3D11_COMPARISON_LESS_EQUAL;
        if (mark) stencil_writes(&d, overlay ? D3D11_STENCIL_OP_KEEP : enable && write ? D3D11_STENCIL_OP_ZERO : D3D11_STENCIL_OP_INCR_SAT);
        ID3D11Device_CreateDepthStencilState(R.dev, &d, slot);
    }
    return *slot;
}

/* A terrain range drawn again over its own ground: depth tested, never written; for ambient occlusion it is ground. */
static ID3D11DepthStencilState* kept_depth_for(const d3d_device_t* dev, int has_depth) {
    const int enable = has_depth && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE, mark = R.ao.marking != 0;
    const int func = d3dt_compare(dev->render[D3DRENDERSTATE_ZFUNC]);
    ID3D11DepthStencilState** slot = &R.terrain.kept[mark][enable][func];
    state_lookup(!*slot);
    if (!*slot) {
        D3D11_DEPTH_STENCIL_DESC d;
        memset(&d, 0, sizeof d);
        d.DepthEnable = enable;
        d.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
        d.DepthFunc = func ? (D3D11_COMPARISON_FUNC)func : D3D11_COMPARISON_LESS_EQUAL;
        if (mark) stencil_writes(&d, D3D11_STENCIL_OP_ZERO);
        ID3D11Device_CreateDepthStencilState(R.dev, &d, slot);
    }
    return *slot;
}

static ID3D11RasterizerState* raster_for(const d3d_device_t* dev, int multisample) {
    int cull = d3dt_cull(dev->render[D3DRENDERSTATE_CULLMODE]);
    int fill = d3dt_fill(dev->render[D3DRENDERSTATE_FILLMODE]);
    DWORD zbias = dev->render[D3DRENDERSTATE_ZBIAS] < MAX_BIAS_STEPS ? dev->render[D3DRENDERSTATE_ZBIAS] : MAX_BIAS_STEPS - 1;
    int towards_greater = dev->render[D3DRENDERSTATE_ZFUNC] == D3DCMP_GREATER || dev->render[D3DRENDERSTATE_ZFUNC] == D3DCMP_GREATEREQUAL;
    ID3D11RasterizerState** slot;
    if (!cull) cull = D3D11_CULL_NONE;
    if (!fill) fill = D3D11_FILL_SOLID;
    slot = &R.raster[cull][fill][multisample != 0][zbias][zbias && towards_greater];
    state_lookup(!*slot);
    if (!*slot) {
        D3D11_RASTERIZER_DESC d;
        memset(&d, 0, sizeof d);
        d.FillMode = (D3D11_FILL_MODE)fill;
        d.CullMode = (D3D11_CULL_MODE)cull;
        d.DepthBias = d3dt_depth_bias(zbias, dev->render[D3DRENDERSTATE_ZFUNC]);
        d.DepthClipEnable = FALSE; /* depth nearer than the game's limit is limited per pixel (clip_depth) */
        d.ScissorEnable = TRUE;
        d.MultisampleEnable = multisample != 0;
        ID3D11Device_CreateRasterizerState(R.dev, &d, slot);
    }
    return *slot;
}

static ID3D11SamplerState* make_texture_sampler(const d3dt_sampler_choice_t* c, int u, int v) {
    UINT anisotropy = c->anisotropy;
    ID3D11SamplerState* state = make_sampler((D3D11_FILTER)c->filter, u, v, c->mips ? D3D11_FLOAT32_MAX : 0.0f, anisotropy);
    while (!state && anisotropy > 1) {
        anisotropy /= 2;
        state = make_sampler(anisotropy > 1 ? D3D11_FILTER_ANISOTROPIC : D3D11_FILTER_MIN_MAG_MIP_LINEAR, u, v,
                             D3D11_FLOAT32_MAX, anisotropy > 1 ? anisotropy : 1);
    }
    if (anisotropy != c->anisotropy && !R.anisotropy_logged) {
        R.anisotropy_logged = 1;
        host_log("d3d11", "anisotropic filtering %ux is not available: %ux instead", c->anisotropy, anisotropy);
    }
    return state;
}

static ID3D11SamplerState* sampler_with(const d3d_device_t* dev, DWORD address_u, DWORD address_v) {
    int game_mag = d3dt_mag_linear(dev->stage[0][D3DTSS_MAGFILTER]) == 1;
    int game_min = d3dt_min_linear(dev->stage[0][D3DTSS_MINFILTER]) == 1;
    int u = d3dt_address(address_u), v = d3dt_address(address_v);
    ID3D11SamplerState** slot;
    if (!u) u = D3D11_TEXTURE_ADDRESS_WRAP;
    if (!v) v = D3D11_TEXTURE_ADDRESS_WRAP;
    slot = &R.sampler[game_mag][game_min][u][v];
    state_lookup(!*slot);
    if (!*slot) {
        d3dt_sampler_choice_t c = d3dt_choose_sampler(R.filter, game_mag, game_min, R.anisotropy);
        *slot = make_texture_sampler(&c, u, v);
    }
    if (*slot && !R.sampler_logged[game_mag][game_min][u][v]) {
        D3D11_SAMPLER_DESC d;
        R.sampler_logged[game_mag][game_min][u][v] = 1;
        ID3D11SamplerState_GetDesc(*slot, &d);
        host_log("d3d11", "sampler bound for the game's MAG %lu MIN %lu MIP %lu, address %lu/%lu: D3D11 filter 0x%X, "
                 "MaxAnisotropy %u, %s, address %d/%d", dev->stage[0][D3DTSS_MAGFILTER], dev->stage[0][D3DTSS_MINFILTER],
                 dev->stage[0][D3DTSS_MIPFILTER], dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV],
                 (unsigned)d.Filter, d.MaxAnisotropy, d.MaxLOD > 0.0f ? "generated mipmaps" : "level 0 only",
                 (int)d.AddressU, (int)d.AddressV);
    }
    return *slot;
}

/* s0-s3: wrap or clamp per axis (d3dt_vertex_sampler), s4: the device's own address modes. */
static int samplers_for(const d3d_device_t* dev, ID3D11SamplerState** out) {
    static const DWORD k_u[4] = { 1, 3, 1, 3 }, k_v[4] = { 1, 1, 3, 3 };
    for (int i = 0; i < D3D11_DEVICE_SAMPLER; i++)
        if (!(out[i] = sampler_with(dev, k_u[i], k_v[i]))) return 0;
    out[D3D11_DEVICE_SAMPLER] = sampler_with(dev, dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV]);
    return out[D3D11_DEVICE_SAMPLER] != NULL;
}

/* ---- textures ---- */

static int pixelformat_texture_format(const DDPIXELFORMAT* pf) {
    return d3dt_format_from_pixelformat(pf->dwFlags, pf->dwRGBBitCount, pf->dwRBitMask, pf->dwGBitMask, pf->dwBBitMask,
                                        pf->dwRGBAlphaBitMask);
}

static int d3d11_be_texture_format_known(const DDPIXELFORMAT* pf) { return pixelformat_texture_format(pf) != D3DT_FMT_UNKNOWN; }

/* Once per distinct layout: what the game asked for, so the format can be added. */
static void log_unknown_format(const dd_surface_t* s) {
    const DDPIXELFORMAT* pf = &s->format;
    unsigned i;
    for (i = 0; i < R.unknown_count; i++)
        if (R.unknown[i].flags == pf->dwFlags && R.unknown[i].bits == pf->dwRGBBitCount && R.unknown[i].r == pf->dwRBitMask &&
            R.unknown[i].g == pf->dwGBitMask && R.unknown[i].b == pf->dwBBitMask && R.unknown[i].a == pf->dwRGBAlphaBitMask)
            return;
    if (R.unknown_count == MAX_UNKNOWN_FORMATS) return;
    R.unknown[i].flags = pf->dwFlags;
    R.unknown[i].bits = pf->dwRGBBitCount;
    R.unknown[i].r = pf->dwRBitMask;
    R.unknown[i].g = pf->dwGBitMask;
    R.unknown[i].b = pf->dwBBitMask;
    R.unknown[i].a = pf->dwRGBAlphaBitMask;
    R.unknown[i].caps = s->caps;
    R.unknown[i].width = s->width;
    R.unknown[i].height = s->height;
    R.unknown[i].caller = g_cur_func;
    R.unknown_count++;
    host_log("d3d", "unknown texture format: flags 0x%lX, %lu bits, R %08lX G %08lX B %08lX A %08lX, caps 0x%08lX, %lux%lu, "
             "palette %s, source key %s, drawn from sub_%08X: drawn untextured",
             pf->dwFlags, pf->dwRGBBitCount, pf->dwRBitMask, pf->dwGBitMask, pf->dwBBitMask, pf->dwRGBAlphaBitMask, s->caps,
             s->width, s->height, s->palette ? "set" : "none", s->has_src_key ? "set" : "none", g_cur_func);
}

static uint32_t palette_bgra(const dd_surface_t* s, uint32_t* out) {
    uint32_t sum = 2166136261u;
    for (int i = 0; i < 256; i++) {
        const PALETTEENTRY* e = s->palette ? &s->palette->entries[i] : NULL;
        out[i] = e ? 0xFF000000u | ((uint32_t)e->peRed << 16) | ((uint32_t)e->peGreen << 8) | e->peBlue : 0xFF000000u;
        sum = (sum ^ out[i]) * 16777619u;
    }
    return sum;
}

static uint32_t* upload_rows(size_t texels) {
    if (texels > R.upload_capacity) {
        uint32_t* grown = (uint32_t*)realloc(R.upload_buffer, texels * 4);
        if (!grown) return NULL;
        R.upload_buffer = grown;
        R.upload_capacity = texels;
    }
    return R.upload_buffer;
}

static uint32_t* mip_chain(size_t texels) {
    if (texels > R.mip_capacity) {
        uint32_t* grown = (uint32_t*)realloc(R.mip_chain, texels * 4);
        if (!grown) return NULL;
        R.mip_chain = grown;
        R.mip_capacity = texels;
    }
    return R.mip_chain;
}

static void convert_rows(const dd_surface_t* s, int format, const uint32_t* palette, const D3D11_BOX* box, uint32_t* out) {
    UINT w = box->right - box->left;
    int bytes = d3dt_format_bytes(format);
    for (UINT y = box->top; y < box->bottom; y++) {
        const BYTE* in = s->bits + (size_t)y * s->pitch + (size_t)box->left * bytes;
        uint32_t* row = out + (size_t)(y - box->top) * w;
        if (format == D3DT_FMT_PAL8)
            d3dt_convert_row_pal8(in, row, w, palette, s->has_src_key, s->src_key.dwColorSpaceLowValue,
                                  s->src_key.dwColorSpaceHighValue);
        else
            d3dt_convert_row(format, in, row, w, s->has_src_key, s->src_key.dwColorSpaceLowValue,
                             s->src_key.dwColorSpaceHighValue);
    }
}

/* Level 0 only from now on: the texture changes too often for its generated levels to be worth building. It moves to a
 * one-level array of its size, which other textures of that size share in a batch. */
static void make_dynamic(d3dr_texture_t* t) {
    ID3D11ShaderResourceView* top;
    d3dr_texture_t moved;
    memset(&moved, 0, sizeof moved);
    if (pool_take(&moved, t->width, t->height, 1)) {
        settle_batch_texture(t);
        ID3D11DeviceContext_CopySubresourceRegion(RCTX, texture_resource(&moved), texture_subresource(&moved, 0), 0, 0,
                                                  0, texture_resource(t), texture_subresource(t, 0), NULL);
        count_copy(t->width, t->height, FM_COPY_TEXTURE_BYTES);
        if (t->pool) {
            pool_give_back(t);
        } else {
            invalidate_bound_srv(t->srv);
            SAFE_RELEASE(t->srv);
            SAFE_RELEASE(t->tex);
        }
        t->pool = moved.pool;
        t->slice = moved.slice;
        t->levels = 1;
        R.textures_dynamic++;
        return;
    }
    if (t->pool) {
        ID3D11Texture2D* own = make_texture(t->width, t->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                            D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (!own || !(top = array_view(own, 1, 1))) {
            SAFE_RELEASE(own);
            return;
        }
        settle_batch_texture(t);
        ID3D11DeviceContext_CopySubresourceRegion(RCTX, (ID3D11Resource*)own, 0, 0, 0, 0, texture_resource(t),
                                                  texture_subresource(t, 0), NULL);
        count_copy(t->width, t->height, FM_COPY_TEXTURE_BYTES);
        pool_give_back(t);
        t->tex = own;
        t->levels = 1;
    } else if (!(top = array_view(t->tex, 1, 1))) {
        return;
    }
    invalidate_bound_srv(t->srv);
    SAFE_RELEASE(t->srv);
    t->srv = top;
    R.textures_dynamic++;
}

/* The whole texture with every generated level: a changed row changes each level above it. */
static void upload_with_mips(dd_surface_t* s, d3dr_texture_t* t, int format, const uint32_t* palette) {
    D3D11_BOX all = { 0, 0, 0, t->width, t->height, 1 };
    const uint32_t* level;
    int64_t begin = ticks(), start = begin, mark;
    uint32_t* chain = mip_chain(d3dt_mip_chain_texels(t->width, t->height, t->levels));
    if (!chain) return;
    convert_rows(s, format, palette, &all, chain);
    mark = ticks();
    R.upload_convert_ms += ticks_ms(start, mark);
    fm_time(FM_T_TEX_CONVERT, ticks_ms(start, mark));
    t->alpha_kind = d3dt_alpha_kind(chain, (size_t)t->width * t->height);
    start = ticks();
    R.upload_alpha_ms += ticks_ms(mark, start);
    d3dt_build_mips(chain, t->width, t->height, t->levels, t->alpha_kind);
    mark = ticks();
    R.upload_build_ms += ticks_ms(start, mark);
    fm_time(FM_T_TEX_MIPS, ticks_ms(start, mark));
    fm_time(FM_T_TEX_PREP_GUEST, ticks_ms(begin, mark));
    level = chain;
    for (UINT i = 0; i < t->levels; i++) {
        unsigned lw, lh;
        d3dt_mip_size(t->width, t->height, i, &lw, &lh);
        d3d11rt_update_subresource(texture_resource(t), texture_subresource(t, i), NULL, level, lw * 4, 0,
                                   D3D11RT_DATA_TEXTURE);
        level += (size_t)lw * lh;
        R.upload_update_calls++;
    }
    start = ticks();
    R.upload_update_ms += ticks_ms(mark, start);
    R.mip_texels += d3dt_mip_chain_texels(t->width, t->height, t->levels) - (size_t)t->width * t->height;
    R.mip_ms += ticks_ms(begin, start);
}

/* Texture memory is write-watched: pages the game changed without a Lock/Unlock, Blt or Load that
 * announced it (a kept pointer, another thread) are found here and uploaded too. */
static void collect_written_rows(dd_surface_t* s, d3dr_texture_t* t) {
    static PVOID pages[WATCH_PAGES];
    ULONG_PTR count = WATCH_PAGES;
    ULONG granularity = 0;
    size_t bytes = (size_t)s->pitch * s->height;
    d3dt_rect_t rows = { 0, 0, (long)s->width, 0 };
    int announced = !d3dt_rect_empty(&s->texture_dirty);
    R.perf.watch_reads++;
    if (GetWriteWatch(WRITE_WATCH_FLAG_RESET, s->bits, bytes, pages, &count, &granularity) || !count) return;
    rows.top = (long)s->height;
    if (count == WATCH_PAGES) {
        rows.top = 0;
        rows.bottom = (long)s->height;
    }
    for (ULONG_PTR i = 0; i < count && count < WATCH_PAGES; i++) {
        size_t off = (size_t)((BYTE*)pages[i] - s->bits);
        long first = (long)(off / (size_t)s->pitch), end = (long)((off + granularity + (size_t)s->pitch - 1) / (size_t)s->pitch);
        if (first < rows.top) rows.top = first;
        if (end > rows.bottom) rows.bottom = end;
    }
    if (rows.bottom > (long)s->height) rows.bottom = (long)s->height;
    d3dt_rect_union(&s->texture_dirty, &rows);
    if (announced || !t) return;
    t->untracked++;
    R.untracked_writes++;
    if (R.untracked_logged >= UNTRACKED_LOG_LIMIT) return;
    R.untracked_logged++;
    host_log("d3d", "texture %lux%lu %s changed without Lock/Unlock: rows %ld-%ld uploaded again (%lu CPU writes "
             "announced, seen from sub_%08X)", s->width, s->height, d3dt_format_name(t->format), rows.top, rows.bottom,
             s->cpu_writes, g_cur_func);
}

/* Unannounced writes need a pointer the guest got from a Lock: such a surface's watch is read once a frame, and with
 * each upload so the rows it announced are not uploaded again. */
static int watch_due(dd_surface_t* s) {
    if (!s->watched || !s->exposed) return 0;
    if (s->watch_frame == R.frames_hw + 1 && d3dt_rect_empty(&s->texture_dirty)) return 0;
    s->watch_frame = R.frames_hw + 1;
    return 1;
}

enum { UPLOAD_FIRST, UPLOAD_WITH_MIPS, UPLOAD_REGION };

static void count_upload(int kind, size_t texels, int64_t start) {
    double ms = elapsed_ms(start);
    R.uploads_by[kind].n++;
    R.uploads_by[kind].texels += texels;
    R.uploads_by[kind].ms += ms;
    R.upload_totals[kind].n++;
    R.upload_totals[kind].texels += texels;
    R.upload_totals[kind].ms += ms;
}

/* Content hashes of every texture uploaded new, to count the ones the game evicted and loaded again. */
#define SEEN_SLOTS 65536u
static uint64_t s_seen[SEEN_SLOTS];

static void note_first_upload(const dd_surface_t* s) {
    uint64_t h = content_hash(s) | 1u;
    unsigned i = (unsigned)(h * 0x9E3779B97F4A7C15ull >> 48) & (SEEN_SLOTS - 1u);
    for (unsigned n = 0; n < 64; n++, i = (i + 1u) & (SEEN_SLOTS - 1u)) {
        if (s_seen[i] == h) {
            R.uploads_seen_before++;
            return;
        }
        if (!s_seen[i]) {
            s_seen[i] = h;
            return;
        }
    }
}

/* ---- pictures of a custom level that stand for textures ---- */

#define OVERRIDE_POOL_SIDE 256u
static d3dr_texture_t* s_overrides[JPT_TEXHW_FILES_MAX][JPT_TEXHW_CLASSES];
static unsigned s_override_generation;
static int s_override_count;

static void drop_overrides(void) {
    for (int i = 0; s_override_count && i < JPT_TEXHW_FILES_MAX; i++)
        for (int k = 0; k < JPT_TEXHW_CLASSES; k++)
            if (s_overrides[i][k]) {
                destroy_texture(s_overrides[i][k]);
                s_overrides[i][k] = NULL;
                s_override_count--;
            }
}

static jpt_texhw_class_t override_class(int format) {
    if (!d3dt_format_has_alpha(format)) return JPT_TEXHW_OPAQUE;
    return format == D3DT_FMT_ARGB1555 ? JPT_TEXHW_CUTOUT : JPT_TEXHW_BLENDED;
}

static d3dr_texture_t* make_override(const jpt_picture_t* p, int format) {
    const UINT levels = d3dt_filter_uses_mips(R.filter) ? (UINT)p->levels : 1;
    d3dr_texture_t* t = (d3dr_texture_t*)calloc(1, sizeof *t);
    if (!t) return NULL;
    if (p->width > OVERRIDE_POOL_SIDE || p->height > OVERRIDE_POOL_SIDE || !pool_take(t, p->width, p->height, levels)) {
        t->tex = make_texture(p->width, p->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, levels, 0);
        if (!t->tex || !(t->srv = array_view(t->tex, levels, 1))) {
            SAFE_RELEASE(t->tex);
            free(t);
            return NULL;
        }
    }
    t->width = p->width;
    t->height = p->height;
    t->levels = levels;
    t->format = format;
    t->generation = R.generation;
    t->world = jpt_session_world_generation();
    t->bytes = d3dt_mip_chain_texels(p->width, p->height, levels) * 4;
    t->alpha_kind = d3dt_format_has_alpha(format) && ao_texels_graded((const uint32_t*)p->bgra, (size_t)p->width * p->height) ? D3DT_ALPHA_BLENDED : D3DT_ALPHA_OPAQUE;
    R.texture_memory += t->bytes;
    R.textures_alive++;
    for (UINT i = 0; i < levels; i++) {
        uint32_t w, h;
        const uint8_t* level = jpt_picture_level(p, (int)i, &w, &h);
        d3d11rt_update_subresource(texture_resource(t), texture_subresource(t, i), NULL, level, w * 4, 0,
                                   D3D11RT_DATA_TEXTURE);
    }
    return t;
}

static d3dr_texture_t* override_picture(int id, jpt_texhw_class_t as, int format) {
    d3dr_texture_t** at;
    jpt_picture_t picture;
    if (s_override_generation != jpt_texhw_generation()) {
        drop_overrides();
        s_override_generation = jpt_texhw_generation();
    }
    if (!format || id < 1 || id > JPT_TEXHW_FILES_MAX) return NULL;
    at = &s_overrides[id - 1][as];
    if (*at && (*at)->generation != R.generation) {
        destroy_texture(*at);
        *at = NULL;
        s_override_count--;
    }
    if (*at || jpt_texhw_picture(id, as, &picture) <= 0) return *at;
    *at = make_override(&picture, format);
    s_override_count += *at != NULL;
    jpt_picture_free(&picture);
    return *at;
}

static d3dr_texture_t* override_for(const dd_surface_t* s) {
    const int format = pixelformat_texture_format(&s->format);
    return override_picture(s->override_id, override_class(format), format);
}

static d3dr_texture_t* texture_for(dd_surface_t* s) {
    d3dr_texture_t* t = (d3dr_texture_t*)s->gpu_texture;
    int format = pixelformat_texture_format(&s->format);
    d3dt_rect_t full = { 0, 0, (long)s->width, (long)s->height };
    D3D11_BOX box;
    uint32_t* rows;
    uint32_t palette[256], palette_sum = 0;
    int64_t upload_start;
    int uploaded = 0, whole;
    if (s->override_id) {
        d3dr_texture_t* picture = override_for(s);
        if (picture) return picture;
    }
    if (!format) {
        log_unknown_format(s);
        return NULL;
    }
    if (texture_anomaly(1, R.generation, R.generation, s->width, s->height, 0) == TEXTURE_BAD_DIMENSIONS) return NULL;
    if (format == D3DT_FMT_PAL8) palette_sum = palette_bgra(s, palette);
    if (t && t->generation != R.generation) {
        release_texture(s);
        t = NULL;
    }
    if (!t) {
        UINT levels = d3dt_filter_uses_mips(R.filter) ? d3dt_mip_count(s->width, s->height) : 1;
        if ((t = adopt_parked(s, format, levels, palette_sum)) != NULL) {
            fm_count(FM_TEXTURE_HITS, 1);
            s->gpu_texture = t;
            if (s->watched && s->exposed) collect_written_rows(s, NULL);
            memset(&s->texture_dirty, 0, sizeof s->texture_dirty);
            return t;
        }
        t = (d3dr_texture_t*)calloc(1, sizeof *t);
        if (!t) return NULL;
        fm_count(FM_TEXTURE_MISSES, 1);
        if (!s->device || !pool_take(t, s->width, s->height, levels)) {
            t->tex = make_texture(s->width, s->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                  D3D11_BIND_SHADER_RESOURCE, 0, levels, 0);
            if (!t->tex || !(t->srv = array_view(t->tex, levels, 1))) {
                SAFE_RELEASE(t->tex);
                free(t);
                return NULL;
            }
        }
        t->width = s->width;
        t->height = s->height;
        t->levels = levels;
        t->format = format;
        t->generation = R.generation;
        t->world = jpt_session_world_generation();
        t->bytes = d3dt_mip_chain_texels(s->width, s->height, levels) * 4;
        t->palette_sum = palette_sum;
        R.texture_memory += t->bytes;
        R.textures_alive++;
        R.textures_created_window++;
        if (R.textures_alive > R.textures_peak) R.textures_peak = R.textures_alive;
        if (levels > 1) R.textures_mipped++;
        s->gpu_texture = t;
        if (s->watched && s->exposed) collect_written_rows(s, NULL);
        s->texture_dirty = full;
        if (s->bits) note_first_upload(s);
    } else {
        fm_count(FM_TEXTURE_HITS, 1);
    }
    if (watch_due(s)) collect_written_rows(s, t);
    if (format == D3DT_FMT_PAL8 && t->palette_sum != palette_sum) {
        t->palette_sum = palette_sum;
        s->texture_dirty = full;
    }
    if (d3dt_rect_empty(&s->texture_dirty)) return t;
    if (s->texture_dirty.left < 0) s->texture_dirty.left = 0;
    if (s->texture_dirty.top < 0) s->texture_dirty.top = 0;
    if (s->texture_dirty.right > (long)s->width) s->texture_dirty.right = (long)s->width;
    if (s->texture_dirty.bottom > (long)s->height) s->texture_dirty.bottom = (long)s->height;
    box.left = (UINT)s->texture_dirty.left;
    box.top = (UINT)s->texture_dirty.top;
    box.right = (UINT)s->texture_dirty.right;
    box.bottom = (UINT)s->texture_dirty.bottom;
    box.front = 0;
    box.back = 1;
    if (t->levels > 1 && d3dt_note_upload(&t->history, R.frames_hw)) make_dynamic(t);
    whole = t->levels > 1 && !t->history.dynamic;
    {
        D3D11_BOX sent = { 0, 0, 0, s->width, s->height, 1 };
        int64_t hash_start = ticks();
        uint64_t hash;
        if (!whole) sent = box;
        hash = upload_hash(s, &sent, palette_sum);
        R.upload_hash_ms += elapsed_ms(hash_start);
        if (whole) fm_time(FM_T_TEX_PREP_GUEST, elapsed_ms(hash_start));
        if (t->sent_valid && t->sent_hash == hash && !memcmp(&t->sent_box, &sent, sizeof sent)) {
            R.uploads_identical++;
            R.uploads_identical_texels += (size_t)(sent.right - sent.left) * (sent.bottom - sent.top);
            fm_count(FM_UPLOADS_IDENTICAL, 1);
            memset(&s->texture_dirty, 0, sizeof s->texture_dirty);
            return t;
        }
        t->sent_box = sent;
        t->sent_hash = hash;
        t->sent_valid = 1;
    }
    settle_batch_texture(t);
    upload_start = ticks();
    if (whole) {
        upload_with_mips(s, t, format, palette);
        uploaded = 1;
        count_upload(t->uploads ? UPLOAD_WITH_MIPS : UPLOAD_FIRST, d3dt_mip_chain_texels(t->width, t->height, t->levels),
                     upload_start);
        fm_count(FM_UPLOADS, 1);
        fm_count(FM_UPLOAD_BYTES, (uint64_t)d3dt_mip_chain_texels(t->width, t->height, t->levels) * 4u);
        t->uploads++;
        R.texture_uploads++;
        perf_add(PERF_UPLOAD, upload_start);
    } else if ((rows = upload_rows((size_t)(box.right - box.left) * (box.bottom - box.top))) != NULL) {
        int64_t converted;
        convert_rows(s, format, palette, &box, rows);
        if (d3dt_format_has_alpha(format) || s->has_src_key)
            d3dt_fill_transparent_graded(rows, box.right - box.left, box.right - box.left, box.bottom - box.top, 0, NULL);
        if (d3dt_format_has_alpha(format) && ao_texels_graded(rows, (size_t)(box.right - box.left) * (box.bottom - box.top))) t->alpha_kind = D3DT_ALPHA_BLENDED;
        converted = ticks();
        R.upload_convert_ms += ticks_ms(upload_start, converted);
        uploaded = 1;
        t->uploads++;
        d3d11rt_update_subresource(texture_resource(t), texture_subresource(t, 0), &box, rows,
                                              (box.right - box.left) * 4, 0, D3D11RT_DATA_TEXTURE);
        R.upload_update_ms += elapsed_ms(converted);
        R.upload_update_calls++;
        count_upload(t->uploads > 1 ? UPLOAD_REGION : UPLOAD_FIRST,
                     (size_t)(box.right - box.left) * (box.bottom - box.top), upload_start);
        fm_count(FM_UPLOADS, 1);
        fm_count(FM_UPLOAD_BYTES, (uint64_t)(box.right - box.left) * (box.bottom - box.top) * 4u);
        R.texture_uploads++;
        perf_add(PERF_UPLOAD, upload_start);
    }
    if (uploaded) memset(&s->texture_dirty, 0, sizeof s->texture_dirty);
    else t->sent_valid = 0;
    return t;
}

/* ---- batching and drawing ---- */

static int ensure_capacity(UINT verts, UINT indices) {
    if (R.nverts + verts > R.cap_verts) {
        UINT cap = R.cap_verts ? R.cap_verts : 8192;
        tl_vertex_t* grown;
        while (cap < R.nverts + verts) cap *= 2;
        grown = (tl_vertex_t*)realloc(R.verts, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        R.verts = grown;
        R.cap_verts = cap;
    }
    if (R.nindices + indices > R.cap_indices) {
        UINT cap = R.cap_indices ? R.cap_indices : 16384;
        uint32_t* grown;
        while (cap < R.nindices + indices) cap *= 2;
        grown = (uint32_t*)realloc(R.indices, (size_t)cap * sizeof *grown);
        if (!grown) return 0;
        R.indices = grown;
        R.cap_indices = cap;
    }
    return 1;
}

static int grow_buffer(ID3D11Buffer** buffer, UINT* size, UINT needed, UINT bind) {
    UINT grown = *size;
    while (grown < needed) grown *= 2;
    SAFE_RELEASE(*buffer);
    *buffer = make_buffer(grown, bind);
    *size = *buffer ? grown : 0;
    return *buffer != NULL;
}

/* Ring use of the dynamic buffers: NO_OVERWRITE while space lasts, DISCARD when it wraps. */
static int stream(ID3D11Buffer** buffer, UINT* size, UINT* pos, unsigned* epoch, UINT bind, const void* data, UINT bytes,
                  UINT* offset) {
    D3D11_MAPPED_SUBRESOURCE m;
    D3D11_MAP mode = D3D11_MAP_WRITE_NO_OVERWRITE;
    /* A command list's first Map of a dynamic buffer must discard; NO_OVERWRITE ranges do not carry across lists. */
    int fresh = *epoch != d3d11rt_epoch();
    if (bytes > *size) {
        if (!grow_buffer(buffer, size, bytes, bind)) return 0;
        fresh = 1;
    }
    *epoch = d3d11rt_epoch();
    if (fresh || *pos + bytes > *size) {
        *pos = 0;
        mode = D3D11_MAP_WRITE_DISCARD;
    }
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)*buffer, 0, mode, 0, &m))) return 0;
    memcpy((BYTE*)m.pData + *pos, data, bytes);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)*buffer, 0);
    d3d11rt_note_snapshot(bytes, D3D11RT_DATA_GEOMETRY);
    *offset = *pos;
    *pos += bytes;
    return 1;
}

static void update_constants(ID3D11Buffer* buffer, const void* data, UINT size) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, data, size);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)buffer, 0);
}

static D3D11_RECT viewport_scissor(const d3d_device_t* dev, const d3dr_target_t* t) {
    D3D11_RECT r = { 0, 0, (LONG)t->width, (LONG)t->height };
    if (seam_device(dev)) return S.scissor;
    if (dev->current && dev->current->data_set) {
        const D3DVIEWPORT2* v = &dev->current->data;
        d3dt_rect_t s = d3dt_scale_rect((long)v->dwX, (long)v->dwY, (long)v->dwWidth, (long)v->dwHeight, t->legacy_w,
                                        t->legacy_h, t->width, t->height);
        r.left = s.left;
        r.top = s.top;
        r.right = s.right;
        r.bottom = s.bottom;
    }
    return r;
}

/* blend src/dst, alpha test, fog, specular, flat, texture map blend, texture format, z enable/write, z func */
static uint32_t state_key(const d3d_device_t* dev, uint32_t format) {
    const DWORD* r = dev->render;
    uint32_t blend = r[D3DRENDERSTATE_ALPHABLENDENABLE] ? ((r[D3DRENDERSTATE_SRCBLEND] & 0xF) << 4) | (r[D3DRENDERSTATE_DESTBLEND] & 0xF) : 0;
    return blend | (r[D3DRENDERSTATE_ALPHATESTENABLE] ? 1u << 8 : 0) | (r[D3DRENDERSTATE_FOGENABLE] ? 1u << 9 : 0) |
           (r[D3DRENDERSTATE_SPECULARENABLE] ? 1u << 10 : 0) | (r[D3DRENDERSTATE_SHADEMODE] == D3DSHADE_FLAT ? 1u << 11 : 0) |
           ((r[D3DRENDERSTATE_TEXTUREMAPBLEND] & 0xF) << 12) | (((uint32_t)format & 0xF) << 16) |
           (r[D3DRENDERSTATE_ZENABLE] ? 1u << 20 : 0) | (r[D3DRENDERSTATE_ZWRITEENABLE] ? 1u << 21 : 0) |
           ((r[D3DRENDERSTATE_ZFUNC] & 0xF) << 22);
}

static void count_state_class(uint32_t key, unsigned long long triangles) {
    for (unsigned i = 0; i < R.class_count; i++) {
        if (R.classes[i].key == key) {
            R.classes[i].draws++;
            R.classes[i].triangles += triangles;
            return;
        }
    }
    if (R.class_count < MAX_STATE_CLASSES) {
        R.classes[R.class_count].key = key;
        R.classes[R.class_count].draws = 1;
        R.classes[R.class_count].triangles = triangles;
        R.class_count++;
    }
}

static ID3D11PixelShader* fixed_shader(void) {
    return R.ps[R.ao.marking ? D3D11_SHADER_PS_FIXED_AO : D3D11_SHADER_PS_FIXED];
}

static ID3D11PixelShader* effect_shader(int effect) {
    if (effect == EFFECT_WATER) return R.ps[R.ao.marking ? D3D11_SHADER_PS_WATER_AO : D3D11_SHADER_PS_WATER];
    if (effect == EFFECT_LIT) return R.ps[R.ao.marking ? D3D11_SHADER_PS_LIT_AO : D3D11_SHADER_PS_LIT];
    return R.ps[R.ao.marking ? D3D11_SHADER_PS_SKY_AO : D3D11_SHADER_PS_SKY];
}

static void note_scene_view(const d3d_device_t* dev, const d3dr_target_t* t, const D3D11_RECT* scissor) {
    if (dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && t->width && t->height) {
        const float w = (float)(scissor->right - scissor->left) / (float)t->width;
        const float h = (float)(scissor->bottom - scissor->top) / (float)t->height;
        if (w * h > s_scene_frame[2] * s_scene_frame[3]) {
            s_scene_frame[0] = (float)scissor->left / (float)t->width;
            s_scene_frame[1] = (float)scissor->top / (float)t->height;
            s_scene_frame[2] = w;
            s_scene_frame[3] = h;
        }
    }
}

static void bind_frame_constants(const d3dr_target_t* t) {
    if (!R.frame_cb_valid || R.frame_cb[0] != (float)t->legacy_w || R.frame_cb[1] != (float)t->legacy_h) {
        float frame[4] = { (float)t->legacy_w, (float)t->legacy_h, 1.0f / t->legacy_w, 1.0f / t->legacy_h };
        update_constants(R.cb_frame, frame, sizeof frame);
        memcpy(R.frame_cb, frame, sizeof frame);
        R.frame_cb_valid = 1;
    }
}

/* The draw states flush() binds, each set only when it differs from what flush() last bound. */
static void bind_draw_states(d3d_device_t* dev, d3dr_target_t* t, int has_depth, ID3D11SamplerState* const* samplers,
                             const D3D11_VIEWPORT* vp, const D3D11_RECT* scissor) {
    ID3D11DepthStencilView* dsv = has_depth || R.ao.marking ? t->dsv : NULL;
    ID3D11RasterizerState* raster = raster_for(dev, t->samples > 1);
    ID3D11BlendState* blend = blend_for(dev);
    ID3D11DepthStencilState* depth = depth_for(dev, has_depth, 0);
    ID3D11PixelShader* ps = fixed_shader();
    float factor[4] = { 0, 0, 0, 0 };
    if (R.bound_epoch != d3d11rt_epoch()) {
        R.bound_epoch = d3d11rt_epoch();
        R.bound.valid = 0;
    }
    if (!R.bound.valid) {
        memset(&R.bound, 0, sizeof R.bound);
        ID3D11DeviceContext_IASetInputLayout(RCTX, R.layout);
        ID3D11DeviceContext_VSSetShader(RCTX, R.vs_tl, NULL, 0);
        ID3D11DeviceContext_VSSetConstantBuffers(RCTX, 0, 1, &R.cb_frame);
        ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 1, 1, &R.cb_draw);
        R.bound.valid = 1;
        R.bound.topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
        R.bound.vp.Width = -1.0f;
        R.bound.scissor.left = -1;
    }
    if (R.bound.rtv != t->rtv || R.bound.dsv != dsv) {
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, dsv);
        R.bound.rtv = t->rtv, R.bound.dsv = dsv;
    }
    if (R.bound.ps != ps) {
        ID3D11DeviceContext_PSSetShader(RCTX, ps, NULL, 0);
        R.bound.ps = ps;
    }
    if (R.bound.topology != R.batch_topology) {
        ID3D11DeviceContext_IASetPrimitiveTopology(RCTX, R.batch_topology);
        R.bound.topology = R.batch_topology;
    }
    if (R.bound.vb != R.vb) {
        UINT stride = sizeof(tl_vertex_t), zero = 0;
        ID3D11DeviceContext_IASetVertexBuffers(RCTX, 0, 1, &R.vb, &stride, &zero);
        R.bound.vb = R.vb;
    }
    if (R.bound.ib != R.ib) {
        ID3D11DeviceContext_IASetIndexBuffer(RCTX, R.ib, DXGI_FORMAT_R32_UINT, 0);
        R.bound.ib = R.ib;
    }
    if (R.batch_arrays &&
        (R.bound.srvs < R.batch_arrays || memcmp(R.bound.srv, R.batch_srv, R.batch_arrays * sizeof R.batch_srv[0]))) {
        ID3D11DeviceContext_PSSetShaderResources(RCTX, 2, R.batch_arrays, R.batch_srv);
        fm_count(FM_TEXTURE_BINDS, 1);
        memcpy(R.bound.srv, R.batch_srv, R.batch_arrays * sizeof R.batch_srv[0]);
        if (R.bound.srvs < R.batch_arrays) R.bound.srvs = R.batch_arrays;
    }
    if (samplers && memcmp(R.bound.sampler, samplers, sizeof R.bound.sampler)) {
        ID3D11DeviceContext_PSSetSamplers(RCTX, 0, D3D11_DEVICE_SAMPLER + 1, samplers);
        fm_count(FM_SAMPLER_BINDS, 1);
        memcpy(R.bound.sampler, samplers, sizeof R.bound.sampler);
    }
    if (R.bound.raster != raster) {
        ID3D11DeviceContext_RSSetState(RCTX, raster);
        R.bound.raster = raster;
    }
    if (memcmp(&R.bound.vp, vp, sizeof *vp)) {
        ID3D11DeviceContext_RSSetViewports(RCTX, 1, vp);
        R.bound.vp = *vp;
    }
    if (memcmp(&R.bound.scissor, scissor, sizeof *scissor)) {
        ID3D11DeviceContext_RSSetScissorRects(RCTX, 1, scissor);
        R.bound.scissor = *scissor;
    }
    if (R.bound.blend != blend) {
        ID3D11DeviceContext_OMSetBlendState(RCTX, blend, factor, 0xFFFFFFFF);
        R.bound.blend = blend;
    }
    if (R.bound.depth != depth) {
        ID3D11DeviceContext_OMSetDepthStencilState(RCTX, depth, 0);
        R.bound.depth = depth;
    }
}

static void fx_release_wave(int i) {
    SAFE_RELEASE(R.fx.waves[i].srv);
    SAFE_RELEASE(R.fx.waves[i].tex);
    memset(&R.fx.waves[i], 0, sizeof R.fx.waves[i]);
}

static void fx_release(void) {
    SAFE_RELEASE(R.fx.cb);
    SAFE_RELEASE(R.fx.mask_erase);
    SAFE_RELEASE(R.fx.mask_attenuate);
    for (int i = 0; i < FX_WAVE_TEXTURES; i++) fx_release_wave(i);
}

/* A new world at the same resolution and on the same device: no frame state of the previous one may reach it. */
static void d3d11_be_level_loaded(unsigned generation) {
    unsigned rejected;
    if (!generation || generation == R.world_generation) return;
    d3d11rt_acquire(JPT_RQ_BARRIER_EXTERNAL); /* a queued frame must not outlive the resources it refers to */
    R.world_generation = generation;
    rejected = flush_stale_parked();
    R.last_valid = 0;
    for (int i = 0; i < FX_WAVE_TEXTURES; i++) fx_release_wave(i);
    host_log("graphics", "world %u (%s): %u cached textures from an earlier world rejected; last picture invalidated",
             generation, jpt_session_current_scene(), rejected);
}

/* Headless tests read the ownership counters without a debugger. */
void d3d11_be_test_texture_cache(unsigned* parked, unsigned* reused, unsigned* rejected_world, unsigned* rejected_device) {
    if (parked) *parked = s_parked_count;
    if (reused) *reused = (unsigned)s_tex_cache.reused;
    if (rejected_world) *rejected_world = (unsigned)s_tex_cache.rejected_world;
    if (rejected_device) *rejected_device = (unsigned)s_tex_cache.rejected_device;
}

unsigned long long d3d11_be_test_water_copies(void) { return R.fx.copies; }

size_t d3d11_be_test_water_bytes(void) { return R.fx.water_bytes; }

static int water_unavailable(const char* why) {
    if (!R.fx.water_failed)
        host_log("video", "water refraction unavailable (%s): water is drawn as before for this session", why);
    R.fx.water_failed = 1;
    return 0;
}

/* The water is drawn from the texture the game's Load fills from the surface the water rows wrote. */
static int draw_effect(const d3d_device_t* dev) {
    const DWORD* r = dev->render;
    if (R.fx.sky_drawing) return R.fx.sky.running && R.fx.sky_usable ? EFFECT_SKY : EFFECT_NONE;
    if (!R.fx.water_setting || R.fx.water_failed || !dev->texture || !r[D3DRENDERSTATE_ALPHABLENDENABLE] ||
        r[D3DRENDERSTATE_SRCBLEND] != D3DBLEND_SRCALPHA || r[D3DRENDERSTATE_DESTBLEND] != D3DBLEND_INVSRCALPHA)
        return EFFECT_NONE;
    return (seam_device(dev) ? S.water : fx_water_link(dev->texture) != NULL) ? EFFECT_WATER : EFFECT_NONE;
}

static void d3d11_be_texture_loaded(dd_surface_t* dst, const dd_surface_t* src) {
    int water;
    if (!R.hardware) return;
    water = fx_water_loaded(dst, src, (uintptr_t)src->bits, src->pitch, (int)src->width, (int)src->height,
                            dd_format_bytes(&src->format));
    if (water && !R.fx.water_linked++)
        host_log("video", "water refraction: the %lux%lu water texture is loaded from the surface its wave rows write", dst->width,
                 dst->height);
}

static int fx_constants_ready(void) {
    if (!R.fx.cb) R.fx.cb = make_buffer(20 * sizeof(float), D3D11_BIND_CONSTANT_BUFFER);
    return R.fx.cb != NULL;
}

static int water_mask_live(const d3dr_target_t* t) {
    return t->water_active && t->water_generation == R.world_generation;
}

static size_t water_target_bytes(UINT width, UINT height, UINT samples) {
    size_t pixels = (size_t)width * height;
    return pixels * (8u * samples + (samples > 1 ? 8u : 0u) + 4u);
}

static int water_targets_ready(d3dr_target_t* t) {
    const DXGI_FORMAT format = DXGI_FORMAT_R16G16B16A16_FLOAT;
    if (t->water_mask) return 1;
    t->water_mask = make_texture(t->width, t->height, format, t->samples, D3D11_USAGE_DEFAULT,
                                 D3D11_BIND_RENDER_TARGET | (t->samples == 1 ? D3D11_BIND_SHADER_RESOURCE : 0), 0, 1, 0);
    if (t->samples > 1)
        t->water_resolved = make_texture(t->width, t->height, format, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    t->water_output = make_texture(t->width, t->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    ID3D11Texture2D* mask = t->samples == 1 ? t->water_mask : t->water_resolved;
    if (!mask || !t->water_mask || !t->water_output ||
        FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)t->water_mask, NULL, &t->water_mask_rtv)) ||
        FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)t->water_output, NULL, &t->water_output_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)mask, NULL, &t->water_mask_srv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)t->water_output, NULL, &t->water_output_srv))) {
        release_water_targets(t);
        return 0;
    }
    t->water_bytes = water_target_bytes(t->width, t->height, t->samples);
    R.fx.water_bytes += t->water_bytes;
    return 1;
}

static ID3D11ShaderResourceView* wave_view(dd_surface_t* s) {
    int at = -1, free_at = -1;
    for (int i = 0; S.active && i < FX_WAVE_TEXTURES; i++)
        if (s == &S.waves[i]) return R.fx.waves[i].surface == s ? R.fx.waves[i].srv : NULL;
    size_t bytes = (size_t)s->width * s->height * 8;
    unsigned serial = fx_water_serial();
    const fx_water_link_t* link = fx_water_link(s);
    fx_water_stats_t stats;
    D3D11_MAPPED_SUBRESOURCE m;
    if (!link) return NULL;
    for (int i = 0; i < FX_WAVE_TEXTURES; i++) {
        if (R.fx.waves[i].surface == s) at = i;
        else if (!R.fx.waves[i].surface && free_at < 0) free_at = i;
    }
    if (at < 0) {
        at = free_at >= 0 ? free_at : 0;
        fx_release_wave(at);
        R.fx.waves[at].surface = s;
    }
    if (!R.fx.waves[at].tex || R.fx.waves[at].w != s->width || R.fx.waves[at].h != s->height) {
        SAFE_RELEASE(R.fx.waves[at].srv);
        SAFE_RELEASE(R.fx.waves[at].tex);
        R.fx.waves[at].tex = make_texture(s->width, s->height, DXGI_FORMAT_R32G32_FLOAT, 1, D3D11_USAGE_DYNAMIC,
                                          D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, 1, 0);
        if (!R.fx.waves[at].tex || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.fx.waves[at].tex,
                                                                                 NULL, &R.fx.waves[at].srv))) {
            fx_release_wave(at);
            return NULL;
        }
        R.fx.waves[at].w = s->width;
        R.fx.waves[at].h = s->height;
        R.fx.waves[at].serial = serial - 1;
    }
    if (R.fx.waves[at].serial == serial) return R.fx.waves[at].srv;
    if (R.fx.wave_capacity < bytes) {
        float* grown = (float*)realloc(R.fx.wave_values, bytes);
        if (!grown) return NULL;
        R.fx.wave_values = grown;
        R.fx.wave_capacity = bytes;
    }
    fx_water_fill(link->bits, link->pitch, link->width, link->height, R.fx.wave_values, &stats);
    R.fx.values_of = s;
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)R.fx.waves[at].tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
        return NULL;
    for (UINT y = 0; y < s->height; y++)
        memcpy((BYTE*)m.pData + (size_t)y * m.RowPitch, R.fx.wave_values + (size_t)y * s->width * 2, (size_t)s->width * 8);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)R.fx.waves[at].tex, 0);
    R.fx.waves[at].serial = serial;
    return R.fx.waves[at].srv;
}

static void sample_shifts(const d3dr_target_t* t, const fx_water_link_t* link) {
    const double scale = t->legacy_w ? (double)t->width / t->legacy_w : 1.0;
    static const double bary[3][3] = { { 2.0 / 3, 1.0 / 6, 1.0 / 6 }, { 1.0 / 6, 2.0 / 3, 1.0 / 6 }, { 1.0 / 6, 1.0 / 6, 2.0 / 3 } };
    UINT triangles, step;
    if (R.batch_topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || R.fx.values_of != R.batch_water) return;
    triangles = R.nindices / 3;
    step = triangles > 2048 ? triangles / 2048 : 1;
    for (UINT i = 0; i < triangles; i += step) {
        const tl_vertex_t* v[3] = { &R.verts[R.indices[i * 3]], &R.verts[R.indices[i * 3 + 1]], &R.verts[R.indices[i * 3 + 2]] };
        double area = fabs((v[1]->x - v[0]->x) * (v[2]->y - v[0]->y) - (v[2]->x - v[0]->x) * (v[1]->y - v[0]->y)) * 0.5 * scale * scale;
        for (int k = 0; k < 3; k++) {
            double u = 0, w = 0, rhw = 0, wave[2], dx, dy;
            for (int c = 0; c < 3; c++) {
                u += v[c]->u * bary[k][c];
                w += v[c]->v * bary[k][c];
                rhw += v[c]->rhw * bary[k][c];
            }
            fx_water_wave_at(R.fx.wave_values, link->width, link->height, u, w, wave);
            fx_water_offset_px(wave[0], wave[1], FX_WATER_STRENGTH, rhw, t->height, &dx, &dy);
            fx_shift_add(fx_water_shifts(), sqrt(dx * dx + dy * dy), area / 3.0, sqrt(wave[0] * wave[0] + wave[1] * wave[1]), rhw);
        }
    }
}

static void water_numbers(const d3dr_target_t* t, const fx_water_link_t* link) {
    float lo = 1e30f, hi = 0.0f;
    unsigned alpha_lo = 255, alpha_hi = 0;
    for (UINT i = 0; i < R.nverts; i++) {
        float w = R.verts[i].rhw;
        unsigned a = R.verts[i].diffuse >> 24;
        if (w < lo) lo = w;
        if (w > hi) hi = w;
        if (a < alpha_lo) alpha_lo = a;
        if (a > alpha_hi) alpha_hi = a;
    }
    if (!R.nverts) lo = 0.0f, alpha_lo = 0;
    sample_shifts(t, link);
    if (!R.fx.water_reported++) {
        int tex_lo, tex_hi;
        fx_water_alpha_range(link->bits, link->pitch, link->width, link->height, &tex_lo, &tex_hi);
        host_log("video", "water refraction: first water batch, %dx%d texture (alpha %d..%d of 15), vertex alpha %u..%u, "
                 "texture blend %lu, distance %.1f..%.1f m (shift scale %.3f..%.3f), strength %.2f", link->width,
                 link->height, tex_lo, tex_hi, alpha_lo, alpha_hi, (unsigned long)R.batch_dev->render[D3DRENDERSTATE_TEXTUREMAPBLEND],
                 hi > 0.0f ? FX_WATER_RHW_METRE / hi : 0.0, lo > 0.0f ? FX_WATER_RHW_METRE / lo : 0.0,
                 fx_water_attenuation(lo), fx_water_attenuation(hi), FX_WATER_STRENGTH);
    }
}

static int water_ready(d3dr_target_t* t, dd_surface_t* s, const D3D11_RECT* viewport,
                       ID3D11ShaderResourceView** views) {
    float constants[20] = { 0 };
    if (R.fx.water_failed) return 0;
    if (!fx_constants_ready() || !water_targets_ready(t)) return water_unavailable("deferred targets are unavailable");
    views[0] = wave_view(s);
    if (!views[0]) return 0;
    const fx_water_link_t* link = fx_water_link(s);
    if (link) water_numbers(t, link);
    if (!water_mask_live(t)) {
        const float zero[4] = { 0 };
        ID3D11DeviceContext_ClearRenderTargetView(RCTX, t->water_mask_rtv, zero);
        t->water_active = 1;
        t->water_generation = R.world_generation;
    }
    for (int slot = 0; slot < FX_WAVE_TEXTURES; slot++)
        if (R.fx.waves[slot].surface == s) constants[13] = (float)(slot + 1);
    constants[0] = 1.0f / (float)t->width;
    constants[1] = 1.0f / (float)t->height;
    constants[2] = FX_WATER_STRENGTH;
    constants[3] = (float)t->height / (float)t->width;
    constants[12] = 1.0f / FX_WATER_RHW_METRE;
    fx_water_scene_bounds(viewport->left, viewport->top, viewport->right, viewport->bottom, (int)t->width, (int)t->height,
                          constants + 16);
    update_constants(R.fx.cb, constants, sizeof constants);
    R.fx.water_batches++;
    return 1;
}

static int sky_ready(void) {
    float constants[20] = { 0 };
    if (!fx_constants_ready()) return 0;
    memcpy(constants + 4, R.fx.sky_constants, sizeof R.fx.sky_constants);
    update_constants(R.fx.cb, constants, sizeof constants);
    R.fx.sky_batches++;
    return 1;
}

static void effect_bind(int effect, ID3D11ShaderResourceView* const* views) {
    ID3D11DeviceContext_PSSetShader(RCTX, effect_shader(effect), NULL, 0);
    if (effect == EFFECT_LIT) return;
    ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 3, 1, &R.fx.cb);
    if (effect != EFFECT_WATER) return;
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 18, 2, views);
    ID3D11DeviceContext_PSSetSamplers(RCTX, 5, 1, &R.linear_clamp);
}

static void effect_unbind(int effect) {
    ID3D11ShaderResourceView* none[2] = { NULL, NULL };
    ID3D11DeviceContext_PSSetShader(RCTX, R.bound.ps, NULL, 0);
    if (effect == EFFECT_WATER) ID3D11DeviceContext_PSSetShaderResources(RCTX, 18, 2, none);
}

static int lit_capacity(UINT verts) {
    lit_vertex_t* grown;
    if (R.nverts + verts <= R.lit.cap) return 1;
    grown = (lit_vertex_t*)realloc(R.lit.verts, (size_t)R.cap_verts * sizeof *grown);
    if (!grown) return 0;
    R.lit.verts = grown;
    R.lit.cap = R.cap_verts;
    return 1;
}

static int stream_lit(UINT* offset) {
    if (!R.lit.vb && (R.lit.vb = make_buffer(VB_INITIAL, D3D11_BIND_VERTEX_BUFFER)) == NULL) return 0;
    if (!R.lit.vb_size) R.lit.vb_size = VB_INITIAL;
    return stream(&R.lit.vb, &R.lit.vb_size, &R.lit.vb_pos, &R.lit.vb_epoch, D3D11_BIND_VERTEX_BUFFER, R.lit.verts, R.nverts * (UINT)sizeof(lit_vertex_t), offset);
}

/* A batch of lit polygons: both vertex streams start at their own offsets. */
static void draw_lit(UINT vb_offset, UINT lit_offset, UINT ib_offset) {
    ID3D11Buffer* buffers[2] = { R.vb, R.lit.vb };
    UINT strides[2] = { sizeof(tl_vertex_t), sizeof(lit_vertex_t) }, offsets[2] = { vb_offset, lit_offset };
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.lit.layout);
    ID3D11DeviceContext_VSSetShader(RCTX, R.lit.vs, NULL, 0);
    ID3D11DeviceContext_IASetVertexBuffers(RCTX, 0, 2, buffers, strides, offsets);
    ID3D11DeviceContext_DrawIndexed(RCTX, R.nindices, ib_offset / 4u, 0);
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.layout);
    ID3D11DeviceContext_VSSetShader(RCTX, R.vs_tl, NULL, 0);
    R.bound.vb = NULL;
}

static void record_water_mask(d3d_device_t* dev, d3dr_target_t* t, int has_depth, int effect,
                              ID3D11ShaderResourceView* const* views, UINT vb, UINT lit, UINT ib) {
    if (!water_mask_live(t)) return;
    const DWORD* render = dev->render;
    const float factor[4] = { 0 };
    const int over = render[D3DRENDERSTATE_ALPHABLENDENABLE] &&
                     render[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_SRCALPHA &&
                     render[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_INVSRCALPHA;
    const int shader = effect == EFFECT_WATER ? D3D11_SHADER_PS_WATER_MASK :
                       effect == EFFECT_LIT ? D3D11_SHADER_PS_MASK_LIT :
                       effect == EFFECT_SKY ? D3D11_SHADER_PS_MASK_SKY : D3D11_SHADER_PS_MASK_FIXED;
    if (effect != EFFECT_WATER && !R.fx.mask_erase) {
        R.fx.mask_erase = make_blend(1, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO, D3D11_BLEND_ZERO,
                                     D3D11_COLOR_WRITE_ENABLE_ALL);
        R.fx.mask_attenuate = make_blend(1, D3D11_BLEND_ZERO, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ZERO,
                                          D3D11_BLEND_INV_SRC_ALPHA, D3D11_COLOR_WRITE_ENABLE_ALL);
    }
    ID3D11BlendState* blend = effect == EFFECT_WATER ? R.ao.blend_opaque : over ? R.fx.mask_attenuate : R.fx.mask_erase;
    if (!blend) { t->water_active = 0; return; }
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_mask_rtv, R.bound.dsv);
    ID3D11DeviceContext_OMSetDepthStencilState(RCTX, depth_for(dev, has_depth, 1), 0);
    ID3D11DeviceContext_OMSetBlendState(RCTX, blend, factor, 0xFFFFFFFF);
    if (effect == EFFECT_WATER || effect == EFFECT_SKY) effect_bind(effect, views);
    ID3D11DeviceContext_PSSetShader(RCTX, R.ps[shader], NULL, 0);
    if (effect == EFFECT_LIT) draw_lit(vb, lit, ib);
    else if (R.terrain.pending) ID3D11DeviceContext_DrawIndexed(RCTX, R.terrain.draw.count, R.terrain.draw.first, 0);
    else if (R.mesh.pending)
        ID3D11DeviceContext_DrawIndexedInstanced(RCTX, R.mesh.draw.index_count, R.mesh.draw.instance_count, R.mesh.draw.first_index,
                                                 0, R.mesh.draw.first_instance);
    else ID3D11DeviceContext_DrawIndexed(RCTX, R.nindices, ib / 4u, (INT)(vb / sizeof(tl_vertex_t)));
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, R.bound.dsv);
    ID3D11DeviceContext_OMSetDepthStencilState(RCTX, R.bound.depth, 0);
    ID3D11DeviceContext_OMSetBlendState(RCTX, R.bound.blend, factor, 0xFFFFFFFF);
    effect_unbind(effect);
}

static void end_batch(void) {
    R.batch_effect = EFFECT_NONE;
    R.batch_water = NULL;
    R.nverts = R.nindices = 0;
    R.batch_arrays = 0;
    R.batch_has_texture = 0;
    R.batch_shaded = 0;
    R.batch_serial++;
}

/* A batch a state change ended, followed by one with the same GPU state: the break bought nothing. */
static void note_batch_break(const d3dt_draw_constants_t* dc, int effect) {
    batch_sig_t sig;
    memset(&sig, 0, sizeof sig);
    sig.dc = *dc;
    sig.rtv = R.bound.rtv, sig.dsv = R.bound.dsv, sig.ps = R.bound.ps;
    sig.raster = R.bound.raster, sig.blend = R.bound.blend, sig.depth = R.bound.depth;
    for (int i = 0; i <= D3D11_DEVICE_SAMPLER; i++) sig.sampler[i] = R.bound.sampler[i];
    sig.scissor = R.bound.scissor;
    sig.topology = (int)R.bound.topology;
    sig.effect = effect;
    if (R.break_last && !memcmp(&sig, &R.break_sig, sizeof sig)) fm_count(FM_STATE_BREAKS_SAME, 1);
    R.break_last = R.break_pending;
    R.break_pending = 0;
    if (R.break_last) R.break_sig = sig;
}

static void upload_shade_constants(void) {
    if (R.shade.uploaded != R.shade.count || R.shade.fog_uploaded != R.shade.fog_count) {
        ID3D11DeviceContext_UpdateSubresource(RCTX, (ID3D11Resource*)R.shade.cb, 0, NULL, &R.shade.constants, 0, 0);
        if (R.shade.fog_uploaded != R.shade.fog_count)
            ID3D11DeviceContext_UpdateSubresource(RCTX, (ID3D11Resource*)R.shade.fog_cb, 0, NULL, R.shade.fog_tables, 0, 0);
        R.shade.uploaded = R.shade.count;
        R.shade.fog_uploaded = R.shade.fog_count;
    }
}

static void bind_shaded(void) {
    upload_shade_constants();
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.shade.layout);
    ID3D11DeviceContext_VSSetShader(RCTX, R.shade.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_SLOT, 1, &R.shade.cb);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_FOG_SLOT, 1, &R.shade.fog_cb);
}

/* The mesh in place of the batch's streamed vertices: its buffers, vs_terrain and the range's constants. */
static void bind_terrain(void) {
    const jpt_terrain_draw_t* d = &R.terrain.draw;
    const float* m = d->transform;
    const UINT stride = 3 * sizeof(float), zero = 0;
    const float depth_scale = jpt_terrain_depth_scale(d);
    float c[7 + JPT_TERRAIN_CLIP_PLANES][4] = {
        { m[0], m[3], m[6], m[9] },
        { m[1], m[4], m[7], m[10] },
        { m[2], m[5], m[8], m[11] },
        { d->projection[0], d->projection[1] + d->offset[0], d->projection[2], d->projection[3] + d->offset[1] },
        { d->projection[4], d->depth_cap, d->near_y, d->far_y },
        { d->uv[0], d->uv[1], d->uv[2], d->uv[3] },
    };
    memcpy(&c[6][0], &R.terrain.layer, 4);
    memcpy(&c[6][1], &d->fog_slot, 4);
    memcpy(&c[6][2], &depth_scale, 4);
    for (unsigned i = 0; i < JPT_TERRAIN_CLIP_PLANES; ++i) jpt_terrain_clip_plane(d, i, c[7 + i]);
    upload_shade_constants();
    update_constants(R.terrain.cb, c, sizeof c);
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.terrain.layout);
    ID3D11DeviceContext_VSSetShader(RCTX, R.terrain.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_SLOT, 1, &R.shade.cb);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_FOG_SLOT, 1, &R.shade.fog_cb);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_TERRAIN_SLOT, 1, &R.terrain.cb);
    ID3D11DeviceContext_IASetVertexBuffers(RCTX, 0, 1, &R.terrain.vb, &stride, &zero);
    ID3D11DeviceContext_IASetIndexBuffer(RCTX, R.terrain.ib, DXGI_FORMAT_R32_UINT, 0);
    R.bound.vb = R.bound.ib = NULL;
}

/* The level's meshes and the batch's instances in place of the streamed vertices, with vs_mesh. */
static void bind_mesh(void) {
    const jpt_mesh_gpu_draw_t* d = &R.mesh.draw;
    const UINT strides[2] = { sizeof(jpt_mesh_gpu_vertex_t), sizeof(jpt_mesh_gpu_instance_t) }, offsets[2] = { 0, 0 };
    ID3D11Buffer* vbs[2] = { R.mesh.vb, R.mesh.inst };
    float c[3][4] = {
        { d->projection[0], d->projection[1] + d->offset[0], d->projection[2], d->projection[3] + d->offset[1] },
        { d->projection[4], d->depth_cap, d->near_y, d->far_y },
        { 0 },
    };
    memcpy(&c[2][0], &R.mesh.layer, 4);
    memcpy(&c[2][1], &d->fog_slot, 4);
    memcpy(&c[2][2], &d->depth_scale, 4);
    upload_shade_constants();
    update_constants(R.mesh.cb, c, sizeof c);
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.mesh.layout);
    ID3D11DeviceContext_VSSetShader(RCTX, R.mesh.vs, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_SLOT, 1, &R.shade.cb);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_SHADE_FOG_SLOT, 1, &R.shade.fog_cb);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, D3D11_MESH_SLOT, 1, &R.mesh.cb);
    ID3D11DeviceContext_VSSetShaderResources(RCTX, D3D11_MESH_COLOURS, 1, &R.mesh.colours_srv);
    ID3D11DeviceContext_IASetVertexBuffers(RCTX, 0, 2, vbs, strides, offsets);
    ID3D11DeviceContext_IASetIndexBuffer(RCTX, R.mesh.ib, DXGI_FORMAT_R32_UINT, 0);
    R.bound.vb = R.bound.ib = NULL;
}

static void flush(void) {
    d3d_device_t* dev = R.batch_dev;
    d3dr_target_t* t = dev ? dev->backend : NULL;
    d3dt_draw_constants_t dc;
    d3dr_texture_t* tex = R.batch_tex;
    UINT vb_offset = 0, ib_offset = 0, lit_offset = 0, stride = sizeof(tl_vertex_t);
    D3D11_VIEWPORT vp;
    D3D11_RECT scissor;
    ID3D11SamplerState* samplers[D3D11_DEVICE_SAMPLER + 1];
    ID3D11ShaderResourceView* effect_views[2] = { NULL, NULL };
    int has_depth, writes_depth, sampled = 0, effect = R.batch_effect;
    int64_t start;
    d3d11rt_resume();
    if (R.bound_epoch != d3d11rt_epoch()) {
        /* A new command list inherits neither bindings nor, on every driver, the last contents of dynamic buffers. */
        R.bound_epoch = d3d11rt_epoch();
        R.bound.valid = 0;
        R.draw_cb_valid = R.frame_cb_valid = 0;
    }
    const int terrain = R.terrain.pending, mesh = R.mesh.pending, resident = terrain || mesh;
    if ((!R.nindices && !resident) || !t || !t->surface || !target_ready(t)) {
        R.break_pending = 0;
        end_batch();
        return;
    }
    start = ticks();
    if (R.batch_arrays || (terrain && R.terrain.material)) {
        sampled = samplers_for(dev, samplers);
        if (!sampled && terrain) {
            end_batch();
            return;
        }
        R.textures_bound++;
    }
    has_depth = dev->target->zbuffer != NULL;
    writes_depth = has_depth && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dev->render[D3DRENDERSTATE_ZWRITEENABLE];
    d3dt_draw_constants((const uint32_t*)dev->render, &dc);
    /* The full-detail ground's creases, which the game's coarser adaptive mesh smoothed, would darken as lines; its
     * depth still occludes everything else. */
    if (R.ao.marking && (!writes_depth || terrain)) dc.flags |= D3D11_PS_AO_CLOSED;
    if (writes_depth && dev->render[D3DRENDERSTATE_ALPHABLENDENABLE] &&
        dev->render[D3DRENDERSTATE_SRCBLEND] == D3DBLEND_SRCALPHA && dev->render[D3DRENDERSTATE_DESTBLEND] == D3DBLEND_INVSRCALPHA)
        dc.flags |= D3D11_PS_BLEND_CLEAR;
    if (R.debug_output) dc.flags |= D3D11_PS_DEBUG_TEXTURE << (R.debug_output - 1);
    if (!R.draw_cb_valid || memcmp(&dc, &R.draw_cb, sizeof dc)) {
        update_constants(R.cb_draw, &dc, sizeof dc);
        R.draw_cb = dc;
        R.draw_cb_valid = 1;
    }
    bind_frame_constants(t);
    if (!resident &&
        (!stream(&R.vb, &R.vb_size, &R.vb_pos, &R.vb_epoch, D3D11_BIND_VERTEX_BUFFER, R.verts, R.nverts * stride, &vb_offset) ||
         !stream(&R.ib, &R.ib_size, &R.ib_pos, &R.ib_epoch, D3D11_BIND_INDEX_BUFFER, R.indices, R.nindices * 4, &ib_offset) ||
         (effect == EFFECT_LIT && !stream_lit(&lit_offset)))) {
        host_log("d3d11", "vertex or index buffer upload failed; %u vertices dropped", R.nverts);
        end_batch();
        return;
    }
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)t->width;
    vp.Height = (float)t->height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    scissor = viewport_scissor(dev, t);
    if (has_depth) note_scene_view(dev, t, &scissor);
    if (effect == EFFECT_WATER && !water_ready(t, R.batch_water, &scissor, effect_views)) effect = EFFECT_NONE;
    if (effect == EFFECT_SKY && !sky_ready()) effect = EFFECT_NONE;
    bind_draw_states(dev, t, has_depth, sampled ? samplers : NULL, &vp, &scissor);
    if (terrain && R.terrain.draw.keep_depth) {
        ID3D11DepthStencilState* kept = kept_depth_for(dev, has_depth);
        if (!kept) {
            end_batch();
            return;
        }
        if (R.bound.depth != kept) {
            ID3D11DeviceContext_OMSetDepthStencilState(RCTX, kept, 0);
            R.bound.depth = kept;
        }
    }
    note_batch_break(&dc, effect);
    if (terrain) bind_terrain();
    else if (mesh) bind_mesh();
    else if (R.batch_shaded) bind_shaded();
    if (terrain && R.terrain.material) terrain_mat_bind(1);
    record_water_mask(dev, t, has_depth, effect, effect_views, vb_offset, lit_offset, ib_offset);
    if (effect == EFFECT_WATER) effect = EFFECT_NONE;
    if (effect) effect_bind(effect, effect_views);
    if (terrain) {
        ID3D11DeviceContext_DrawIndexed(RCTX, R.terrain.draw.count, R.terrain.draw.first, 0);
        R.terrain.drawn = 1;
        R.terrain.draws++;
        R.terrain.triangles += R.terrain.draw.count / 3u;
        if (R.terrain.material) {
            ID3D11ShaderResourceView* none[6] = {0};
            ID3D11DeviceContext_PSSetShaderResources(RCTX, 25, 6, none);
            R.bound.valid = 0;
        }
    } else if (mesh) {
        const jpt_mesh_gpu_draw_t* d = &R.mesh.draw;
        ID3D11DeviceContext_DrawIndexedInstanced(RCTX, d->index_count, d->instance_count, d->first_index, 0, d->first_instance);
        R.mesh.drawn = 1;
        R.mesh.draws++;
        R.mesh.instances += d->instance_count;
        R.mesh.triangles += (unsigned long long)(d->index_count / 3u) * d->instance_count;
        R.perf.triangles += (d->index_count / 3u) * d->instance_count;
    } else if (effect == EFFECT_LIT) {
        draw_lit(vb_offset, lit_offset, ib_offset);
    } else {
        ID3D11DeviceContext_DrawIndexed(RCTX, R.nindices, ib_offset / 4u, (INT)(vb_offset / stride));
    }
    if (effect) effect_unbind(effect);
    if (R.batch_shaded || resident) {
        ID3D11DeviceContext_IASetInputLayout(RCTX, R.layout);
        ID3D11DeviceContext_VSSetShader(RCTX, R.vs_tl, NULL, 0);
    }
    if (writes_depth) {
        t->ao_scene = 1;
        if (dc.flags & D3D11_PS_FOG) memcpy(t->ao_fog, dc.fog, sizeof t->ao_fog);
    }
    if (has_depth && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && !R.depth_active) {
        R.depth_active = 1;
        host_log("renderer", "depth_buffer_active = true (z-tested draws into the %ux%u depth buffer)", t->width, t->height);
    }
    R.draw_calls++;
    R.perf.draws++;
    fm_count(FM_BATCHES, 1);
    R.vertices += R.nverts;
    R.index_count += R.nindices;
    if (R.batch_topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        R.triangles += R.nindices / 3;
        R.perf.triangles += R.nindices / 3;
        if (dc.blend_mode == 1) R.perf.terrain_triangles += R.nindices / 3; /* DECAL: only the terrain batches */
    }
    if (host_perf_logging())
        count_state_class(state_key(dev, tex ? (uint32_t)tex->format : R.batch_has_texture ? STATE_TEX_UNUSABLE
                                                                                           : STATE_TEX_NONE),
                          R.batch_topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST ? R.nindices / 3 : 0);
    end_batch();
    perf_add(PERF_DRAW, start);
}

static int array_slot(ID3D11ShaderResourceView* srv) {
    return d3dt_batch_slot((const void**)R.batch_srv, &R.batch_arrays, D3D11_WORLD_ARRAYS, srv);
}

/* What the pixel shader takes from the texture: whether it has alpha, and the colour key. */
static uint32_t texture_flags(const d3d_device_t* dev, const d3dr_texture_t* tex) {
    uint32_t flags;
    if (!tex) return 0;
    flags = D3D11_PS_TEXTURED;
    if (d3dt_format_has_alpha(tex->format)) flags |= D3D11_PS_TEX_ALPHA;
    if (dev->render[D3DRENDERSTATE_COLORKEYENABLE] && dev->texture->has_src_key && tex == dev->texture->gpu_texture) flags |= D3D11_PS_KEY_TEST;
    return flags;
}

static void count_flush(int cause) {
    if (R.nindices) R.detail.flushes_by[cause]++;
}

static void flush_for(int cause) {
    count_flush(cause);
    flush();
}

static void d3d11_be_state_will_change(d3d_device_t* dev, int change, DWORD state, DWORD value) {
    if (change >= 0 && change < D3DR_CHANGES) R.detail.state_changes[change]++;
    if (R.batch_dev != dev || !R.nindices) return;
    count_flush(change);
    fm_count(FM_STATE_BREAKS, 1);
    R.break_pending = 1;
    if (change == D3DR_CHANGE_RENDER && state < D3D_RENDER_STATES) {
        R.detail.flushes_by_state[state]++;
        R.detail.flush_state_value[state][value < 2 ? value : 2]++;
    }
    flush();
}

static void d3d11_be_state_kept_batch(d3d_device_t* dev) {
    R.detail.state_changes[D3DR_CHANGE_RENDER]++;
    if (R.batch_dev == dev && R.nindices) R.detail.batches_kept++;
}

static void log_once(unsigned char* flag, const char* fmt, DWORD a, DWORD b) {
    if (*flag) return;
    *flag = 1;
    host_log("d3d", fmt, a, b, g_cur_func);
}

static int64_t s_draw_stage[3];

/* The seam's part of a sampled draw (the one d3d11_be_draw times as well): states before it, bookkeeping after it. */
static double s_seam_ms[2];
static unsigned long long s_seam_sampled;

/* One range of the terrain mesh with the device's states and texture, drawn at once as a batch of its own. */
static d3dr_texture_t* terrain_texture(const jpt_terrain_page_t* p, uint32_t serial) {
    if (!jpt_terrain_page_valid(p)) return NULL;
    const uint32_t i = p->slot;
    d3dr_texture_t* old = R.terrain.pages[i];
    const int same = old && R.terrain.world[i] == serial && R.terrain.region[i] == p->region;
    if (same && R.terrain.revision[i] == p->revision) return old;
    const jpt_picture_t picture = { p->side, p->side, (int)p->levels, 0, (uint8_t*)p->bgra,
                                    4u * d3dt_mip_chain_texels(p->side, p->side, p->levels) };
    d3dr_texture_t* next = make_override(&picture, D3DT_FMT_XRGB8888);
    if (!next) return NULL;
    R.terrain.pages[i] = next;
    R.terrain.world[i] = serial;
    R.terrain.region[i] = p->region;
    R.terrain.revision[i] = p->revision;
    if (old) destroy_texture(old);
    return next;
}

static int draw_terrain(d3d_device_t* dev, const jpt_terrain_draw_t* d) {
    d3dr_target_t* t = dev->backend;
    d3dr_texture_t* tex = NULL;
    ID3D11ShaderResourceView* srv = NULL;
    const int material = d->materials != NULL;
    int slot = 0;
    if (!t || !dev->in_scene || !target_ready(t) || !R.terrain.vb || !R.terrain.vs) return 0;
    if (material) {
        if (!R.ps[D3D11_SHADER_PS_TERRAIN_MATERIAL_MESH] || !R.ps[D3D11_SHADER_PS_TERRAIN_MATERIAL_MESH_AO] ||
            !terrain_mat_ready(d->materials)) return 0;
    } else {
        tex = d->page ? terrain_texture(d->page, d->serial) : dev->texture ? texture_for(dev->texture) : NULL;
        srv = tex ? texture_view(tex) : NULL;
        if (((d->page || dev->texture) && !srv)) return 0;
    }
    if (draw_effect(dev) != EFFECT_NONE) return 0;
    if (R.ao.marking &&
        ao_overlay_draw(dev->target->zbuffer != NULL && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dev->render[D3DRENDERSTATE_ZWRITEENABLE],
                        dev->render[D3DRENDERSTATE_ALPHABLENDENABLE], dev->render[D3DRENDERSTATE_SRCBLEND],
                        dev->render[D3DRENDERSTATE_DESTBLEND], srv != NULL || material,
                        tex && tex->alpha_kind == D3DT_ALPHA_BLENDED))
        return 0;
    count_flush(FLUSH_EFFECT);
    flush();
    R.batch_dev = dev;
    R.batch_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    if (srv && (slot = array_slot(srv)) < 0) return 0;
    R.batch_effect = EFFECT_NONE;
    R.batch_water = NULL;
    R.batch_overlay = 0;
    R.batch_tex = tex;
    if (srv) R.batch_has_texture = 1;
    if (tex) tex->batch = R.batch_serial;
    R.terrain.materials = d->materials;
    R.terrain.material = material;
    R.terrain.layer = material ? 0u
                              : d3dt_world_layer(tex && tex->pool ? tex->slice : 0, (uint32_t)slot,
                                                 d->page ? D3D11_PS_TEXTURED : srv ? texture_flags(dev, tex) : 0,
                                                 d->page ? d3dt_vertex_sampler(3, 3) :
                                                 d3dt_vertex_sampler(dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV]));
    R.terrain.draw = *d;
    R.terrain.draw.page = NULL;
    R.terrain.draw.materials = NULL;
    R.terrain.drawn = 0;
    R.terrain.pending = 1;
    if (t->gpu_box_known) {
        const d3dt_rect_t whole = { 0, 0, (long)t->legacy_w, (long)t->legacy_h };
        gpu_box_add(t, &whole);
    }
    if (!seam_device(dev)) gpu_write(t);
    flush();
    R.terrain.pending = 0;
    return R.terrain.drawn;
}

static UINT mesh_capacity(UINT bytes) {
    UINT size = 64u * 1024u;
    while (size < bytes && size < 0x40000000u) size <<= 1;
    return size;
}

/* Bytes [from, to) of data appended to a default-usage buffer by GPU copies, growing it by copying what it held. */
static int append_mesh_buffer(ID3D11Buffer** buffer, UINT* capacity, UINT bind, const uint8_t* data, UINT from, UINT to) {
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA init;
    ID3D11Buffer* tail = NULL;
    if (to <= from) return 1;
    memset(&bd, 0, sizeof bd);
    bd.BindFlags = bind;
    if (!*buffer || to > *capacity) {
        ID3D11Buffer* grown = NULL;
        bd.Usage = D3D11_USAGE_DEFAULT;
        bd.ByteWidth = mesh_capacity(to);
        if (bd.ByteWidth < to || FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, NULL, &grown))) return 0;
        if (*buffer && from) {
            const D3D11_BOX held = { 0, 0, 0, from, 1, 1 };
            ID3D11DeviceContext_CopySubresourceRegion(RCTX, (ID3D11Resource*)grown, 0, 0, 0, 0, (ID3D11Resource*)*buffer, 0, &held);
        }
        SAFE_RELEASE(*buffer);
        *buffer = grown;
        *capacity = bd.ByteWidth;
    }
    memset(&init, 0, sizeof init);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.ByteWidth = to - from;
    init.pSysMem = data + from;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, &init, &tail))) return 0;
    ID3D11DeviceContext_CopySubresourceRegion(RCTX, (ID3D11Resource*)*buffer, 0, from, 0, 0, (ID3D11Resource*)tail, 0, NULL);
    ID3D11Buffer_Release(tail);
    d3d11rt_note_snapshot(to - from, D3D11RT_DATA_GEOMETRY);
    return 1;
}

/* The store only grows until its serial changes: what came since the last draw is appended. */
static int upload_mesh_store(const jpt_mesh_gpu_store_t* s) {
    const UINT vsize = (UINT)sizeof(jpt_mesh_gpu_vertex_t);
    if (!s->vertices || !s->indices || !s->vertex_count || !s->index_count || s->vertex_count > 0x200000u ||
        s->index_count > 0x1000000u)
        return 0;
    if (!R.mesh.vb || !R.mesh.ib || R.mesh.serial != s->serial || s->vertex_count < R.mesh.vertex_count ||
        s->index_count < R.mesh.index_count) {
        release_mesh_store();
        R.mesh.serial = s->serial;
    }
    if (!append_mesh_buffer(&R.mesh.vb, &R.mesh.vb_size, D3D11_BIND_VERTEX_BUFFER, (const uint8_t*)s->vertices,
                            R.mesh.vertex_count * vsize, s->vertex_count * vsize) ||
        !append_mesh_buffer(&R.mesh.ib, &R.mesh.ib_size, D3D11_BIND_INDEX_BUFFER, (const uint8_t*)s->indices,
                            R.mesh.index_count * 4u, s->index_count * 4u)) {
        release_mesh_store();
        return 0;
    }
    R.mesh.vertex_count = s->vertex_count;
    R.mesh.index_count = s->index_count;
    return 1;
}

static int map_into(ID3D11Buffer* buffer, const void* data, UINT bytes) {
    D3D11_MAPPED_SUBRESOURCE m;
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return 0;
    memcpy(m.pData, data, bytes);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)buffer, 0);
    d3d11rt_note_snapshot(bytes, D3D11RT_DATA_GEOMETRY);
    return 1;
}

/* One batch's instances and colours, uploaded once for all its draws, and again in a new command list. */
static int upload_mesh_batch(const jpt_mesh_gpu_draw_t* d) {
    const UINT inst_bytes = d->instance_total * (UINT)sizeof(jpt_mesh_gpu_instance_t), colour_bytes = d->colour_total * 8u;
    if (R.mesh.uploaded && R.mesh.batch == d->frame && R.mesh.epoch == d3d11rt_epoch()) return 1;
    R.mesh.uploaded = 0;
    if (!d->instances || !d->colours || !inst_bytes || !colour_bytes || d->instance_total > 0x100000u || d->colour_total > 0x1000000u)
        return 0;
    if (inst_bytes > R.mesh.inst_size) {
        SAFE_RELEASE(R.mesh.inst);
        R.mesh.inst_size = 0;
        if (!(R.mesh.inst = make_buffer(mesh_capacity(inst_bytes), D3D11_BIND_VERTEX_BUFFER))) return 0;
        R.mesh.inst_size = mesh_capacity(inst_bytes);
    }
    if (colour_bytes > R.mesh.colour_size) {
        D3D11_SHADER_RESOURCE_VIEW_DESC view;
        const UINT size = mesh_capacity(colour_bytes);
        SAFE_RELEASE(R.mesh.colours_srv);
        SAFE_RELEASE(R.mesh.colours);
        R.mesh.colour_size = 0;
        if (!(R.mesh.colours = make_buffer(size, D3D11_BIND_SHADER_RESOURCE))) return 0;
        memset(&view, 0, sizeof view);
        view.Format = DXGI_FORMAT_R32G32_UINT;
        view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
        view.Buffer.FirstElement = 0;
        view.Buffer.NumElements = size / 8u;
        if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.mesh.colours, &view, &R.mesh.colours_srv))) {
            SAFE_RELEASE(R.mesh.colours);
            return 0;
        }
        R.mesh.colour_size = size;
    }
    if (!map_into(R.mesh.inst, d->instances, inst_bytes) || !map_into(R.mesh.colours, d->colours, colour_bytes)) return 0;
    R.mesh.batch = d->frame;
    R.mesh.epoch = d3d11rt_epoch();
    R.mesh.uploaded = 1;
    return 1;
}

static int draw_mesh(d3d_device_t* dev, const jpt_mesh_gpu_store_t* s, const jpt_mesh_gpu_draw_t* d) {
    d3dr_target_t* t = dev->backend;
    d3dr_texture_t* tex;
    ID3D11ShaderResourceView* srv;
    int slot = 0, overlay;
    if (!t || !dev->in_scene || !target_ready(t) || !R.mesh.vs) return 0;
    tex = dev->texture ? texture_for(dev->texture) : NULL;
    srv = tex ? texture_view(tex) : NULL;
    if (dev->texture && !srv) return 0;
    if (draw_effect(dev) != EFFECT_NONE) return 0;
    overlay = R.ao.marking &&
              ao_overlay_draw(dev->target->zbuffer != NULL && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dev->render[D3DRENDERSTATE_ZWRITEENABLE],
                              dev->render[D3DRENDERSTATE_ALPHABLENDENABLE], dev->render[D3DRENDERSTATE_SRCBLEND],
                              dev->render[D3DRENDERSTATE_DESTBLEND], srv != NULL, tex && tex->alpha_kind == D3DT_ALPHA_BLENDED);
    count_flush(FLUSH_EFFECT);
    flush();
    if (!upload_mesh_store(s) || !upload_mesh_batch(d)) return 0;
    if ((uint64_t)d->first_index + d->index_count > R.mesh.index_count ||
        (uint64_t)d->first_instance + d->instance_count > d->instance_total)
        return 0;
    R.batch_dev = dev;
    R.batch_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    if (srv && (slot = array_slot(srv)) < 0) return 0;
    R.batch_effect = EFFECT_NONE;
    R.batch_water = NULL;
    R.batch_overlay = overlay;
    R.batch_tex = tex;
    if (srv) R.batch_has_texture = 1;
    if (tex) tex->batch = R.batch_serial;
    R.mesh.layer = d3dt_world_layer(tex && tex->pool ? tex->slice : 0, (uint32_t)slot, srv ? texture_flags(dev, tex) : 0,
                                    d3dt_vertex_sampler(dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV]));
    R.mesh.draw = *d;
    R.mesh.draw.instances = NULL;
    R.mesh.draw.colours = NULL;
    R.mesh.drawn = 0;
    R.mesh.pending = 1;
    if (t->gpu_box_known) {
        const d3dt_rect_t whole = { 0, 0, (long)t->legacy_w, (long)t->legacy_h };
        gpu_box_add(t, &whole);
    }
    if (!seam_device(dev)) gpu_write(t);
    flush();
    R.mesh.pending = 0;
    return R.mesh.drawn;
}

static HRESULT draw_translate(d3d_device_t* dev, int type, DWORD fvf, const void* vertices, DWORD count,
                              const WORD* indices, DWORD index_count, d3dr_texture_t* ground) {
    d3dr_target_t* t = dev->backend;
    D3D11_PRIMITIVE_TOPOLOGY topology;
    unsigned stride, diffuse, specular, uv;
    UINT base, n = 0, layer;
    d3dr_texture_t* tex;
    ID3D11ShaderResourceView* srv;
    uint32_t tex_flags;
    int slot = 0, normal_slot = 0, effect, overlay;
    dd_surface_t* water;
    const BYTE* src = (const BYTE*)vertices;
    const jpt_lit_draw_t* lit;
    d3dr_texture_t* normal = NULL;
    if (s_draw_timed) s_draw_stage[0] = ticks();
    if (!d3dt_fvf_layout(fvf, &stride, &diffuse, &specular, &uv)) {
        log_once(&R.fvf_logged, "DrawPrimitive vertex format 0x%lX (type %lu) from sub_%08X: only pre-transformed "
                 "(D3DFVF_XYZRHW) vertices are translated; refused", fvf, (DWORD)type);
        return DDERR_INVALIDPARAMS;
    }
    if (!dev->in_scene) {
        log_once(&R.scene_logged, "DrawPrimitive outside BeginScene/EndScene (type %lu, %lu vertices) from sub_%08X",
                 (DWORD)type, count);
        return D3DERR_SCENE_NOT_IN_SCENE;
    }
    switch (type) {
    case D3DT_PT_POINTLIST: topology = D3D11_PRIMITIVE_TOPOLOGY_POINTLIST; break;
    case D3DT_PT_LINELIST:
    case D3DT_PT_LINESTRIP: topology = D3D11_PRIMITIVE_TOPOLOGY_LINELIST; break;
    case D3DT_PT_TRIANGLELIST:
    case D3DT_PT_TRIANGLESTRIP:
    case D3DT_PT_TRIANGLEFAN: topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
    default:
        log_once(&R.type_logged, "DrawPrimitive primitive type %lu (%lu vertices) from sub_%08X: invalid", (DWORD)type, count);
        return DDERR_INVALIDPARAMS;
    }
    if (!t || !d3dt_primitive_count(type, indices ? index_count : count)) return DD_OK;
    if (!target_ready(t)) return DDERR_GENERIC;
    if (indices)
        for (DWORD i = 0; i < index_count; i++)
            if (indices[i] >= count) return DDERR_INVALIDPARAMS;
    tex = ground ? ground : dev->texture ? texture_for(dev->texture) : NULL;
    srv = tex ? texture_view(tex) : NULL;
    if (ground && !srv) return DDERR_GENERIC;
    tex_flags = ground ? D3D11_PS_TEXTURED : texture_flags(dev, tex);
    effect = draw_effect(dev);
    overlay = R.ao.marking && effect == EFFECT_NONE &&
              ao_overlay_draw(dev->target->zbuffer != NULL && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dev->render[D3DRENDERSTATE_ZWRITEENABLE],
                              dev->render[D3DRENDERSTATE_ALPHABLENDENABLE], dev->render[D3DRENDERSTATE_SRCBLEND], dev->render[D3DRENDERSTATE_DESTBLEND],
                              srv != NULL, tex && tex->alpha_kind == D3DT_ALPHA_BLENDED);
    water = effect != EFFECT_WATER ? NULL : seam_device(dev) ? &S.waves[S.wave_slot] : dev->texture;
    if (ground) {
        lit = NULL;
        normal = NULL;
    } else if (seam_device(dev)) {
        lit = effect == EFFECT_NONE && srv && !indices && !R.debug_output ? S.lit : NULL;
        normal = lit ? S.normal : NULL;
    } else {
        lit = effect == EFFECT_NONE && srv && !indices && !R.debug_output && tex != dev->texture->gpu_texture ? jpt_lit_draw(count) : NULL;
        normal = lit ? override_picture(lit->normal, JPT_TEXHW_NORMAL, D3DT_FMT_ARGB8888) : NULL;
    }
    if (lit && normal && texture_view(normal)) effect = EFFECT_LIT;
    if (s_draw_timed) s_draw_stage[1] = ticks();
    R.detail.draw_primitive_calls++;
    if (R.batch_dev != dev || R.batch_topology != topology ||
        (R.nindices && (R.batch_effect != effect || R.batch_water != water || R.batch_overlay != overlay))) {
        count_flush(R.batch_dev != dev ? FLUSH_DEVICE : R.batch_topology != topology ? FLUSH_TOPOLOGY : FLUSH_EFFECT);
        flush();
        R.batch_dev = dev;
        R.batch_topology = topology;
    }
    if (srv && (slot = array_slot(srv)) < 0) {
        R.detail.texture_array_full_batches++;
        note_full_batch();
        count_flush(FLUSH_ARRAYS_FULL);
        flush();
        slot = array_slot(srv);
    }
    if (effect == EFFECT_LIT && (normal_slot = array_slot(texture_view(normal))) < 0) {
        count_flush(FLUSH_ARRAYS_FULL);
        flush();
        slot = array_slot(srv);
        normal_slot = array_slot(texture_view(normal));
    }
    if (s_draw_timed) s_draw_stage[2] = ticks();
    if (R.nindices && tex != R.batch_tex) {
        R.perf.texture_joins++;
        R.texture_joins++;
    }
    if (!seam_device(dev)) gpu_write(t);
    R.batch_effect = effect;
    R.batch_water = water;
    R.batch_overlay = overlay;
    R.batch_tex = tex;
    if (ground || dev->texture) R.batch_has_texture = 1;
    if (tex) tex->batch = R.batch_serial;
    layer = d3dt_world_layer(tex && tex->pool ? tex->slice : 0, (uint32_t)slot, srv ? tex_flags : 0,
                             ground ? d3dt_vertex_sampler(3, 3) :
                                      d3dt_vertex_sampler(dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV]));
    if (seam_device(dev) && S.shaded && effect != EFFECT_LIT) {
        layer |= D3D11_LAYER_SHADED;
        R.batch_shaded = 1;
    }
    if (!ensure_capacity(count, (indices ? index_count : count) * 3) || (effect == EFFECT_LIT && !lit_capacity(count))) return DDERR_OUTOFMEMORY;
    base = R.nverts;
    for (DWORD i = 0; i < count; i++, src += stride) {
        tl_vertex_t* v = &R.verts[base + i];
        memcpy(&v->x, src, 16);
        v->diffuse = diffuse ? *(const uint32_t*)(src + diffuse) : 0xFFFFFFFFu;
        v->specular = specular ? *(const uint32_t*)(src + specular) : 0xFF000000u;
        if (uv) memcpy(&v->u, src + uv, 8);
        else v->u = v->v = 0.0f;
        v->layer = layer;
    }
    for (DWORD i = 0; effect == EFFECT_LIT && i < count; i++) {
        tl_vertex_t* v = &R.verts[base + i];
        v->diffuse = (v->diffuse & 0xFF000000u) | lit->dark;
        v->specular = (v->specular & 0xFF000000u) | lit->full;
        R.lit.verts[base + i].lit = lit->vertices[i];
        R.lit.verts[base + i].normal = d3dt_world_layer(normal->pool ? normal->slice : 0, (uint32_t)normal_slot, D3D11_PS_TEXTURED,
                                                        d3dt_vertex_sampler(dev->stage[0][D3DTSS_ADDRESSU], dev->stage[0][D3DTSS_ADDRESSV]));
    }
    if (normal && effect == EFFECT_LIT) normal->batch = R.batch_serial;
    if (t->gpu_box_known) {
        d3dt_rect_t drawn = d3dt_vertex_box(&R.verts[base].x, sizeof(tl_vertex_t), count, t->legacy_w, t->legacy_h);
        gpu_box_add(t, &drawn);
    }
    R.nverts += count;
    if (topology == D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST) {
        if (indices) n = d3dt_indexed_triangles(type, indices, index_count, base, R.indices + R.nindices);
        else if (type == D3DT_PT_TRIANGLEFAN) n = d3dt_fan_indices(base, count, R.indices + R.nindices);
        else if (type == D3DT_PT_TRIANGLESTRIP) n = d3dt_strip_indices(base, count, R.indices + R.nindices);
        else n = d3dt_list_indices(base, count, R.indices + R.nindices);
    } else {
        DWORD total = indices ? index_count : count;
        DWORD limit = type == D3DT_PT_LINELIST ? total & ~1u : total;
        for (DWORD i = 0; i < limit; i++) {
            uint32_t a = base + (indices ? indices[i] : i);
            if (type == D3DT_PT_LINESTRIP) {
                if (i + 1 >= total) break;
                R.indices[R.nindices + n++] = a;
                R.indices[R.nindices + n++] = base + (indices ? indices[i + 1] : i + 1);
            } else {
                R.indices[R.nindices + n++] = a;
            }
        }
    }
    R.nindices += n;
    return DD_OK;
}

/* One call in TRANSLATE_SAMPLE is timed for all of them. The translation row excludes the uploads and the flushes
 * inside it, which have their own rows. */
static HRESULT d3d11_be_draw(d3d_device_t* dev, int type, DWORD fvf, const void* vertices, DWORD count, const WORD* indices,
                  DWORD index_count) {
    int64_t start, end;
    double total, up, fl, other, translate;
    HRESULT hr;
    if (++R.translate_calls & (TRANSLATE_SAMPLE - 1u)) return draw_translate(dev, type, fvf, vertices, count, indices, index_count, NULL);
    memset(s_draw_nested_ms, 0, sizeof s_draw_nested_ms);
    s_draw_stage[0] = s_draw_stage[1] = s_draw_stage[2] = 0;
    start = ticks();
    s_draw_timed = 1;
    hr = draw_translate(dev, type, fvf, vertices, count, indices, index_count, NULL);
    s_draw_timed = 0;
    end = ticks();
    total = ticks_ms(start, end);
    up = s_draw_nested_ms[PERF_UPLOAD];
    fl = s_draw_nested_ms[PERF_DRAW];
    other = s_draw_nested_ms[PERF_READBACK] + s_draw_nested_ms[PERF_OVERLAY];
    translate = (total > up + fl + other ? total - up - fl - other : 0.0) * TRANSLATE_SAMPLE;
    R.perf.ms[PERF_TRANSLATE] += translate;
    fm_time(FM_T_SUBMIT, translate);
    R.perf.count[PERF_TRANSLATE] += TRANSLATE_SAMPLE;
    R.detail.draw_sampled++;
    R.detail.draw_ms[0] += total * TRANSLATE_SAMPLE;
    R.detail.draw_ms[1] += up * TRANSLATE_SAMPLE;
    R.detail.draw_ms[2] += (fl + other) * TRANSLATE_SAMPLE;
    if (s_draw_stage[2]) {
        R.detail.draw_ms[3] += ticks_ms(s_draw_stage[0], s_draw_stage[1]) * TRANSLATE_SAMPLE;
        R.detail.draw_ms[4] += ticks_ms(s_draw_stage[1], s_draw_stage[2]) * TRANSLATE_SAMPLE;
        R.detail.draw_ms[5] += ticks_ms(s_draw_stage[2], end) * TRANSLATE_SAMPLE;
    }
    return hr;
}

static void clear_rect(d3dr_target_t* t, const d3dt_rect_t* r, DWORD flags, D3DCOLOR color, float z) {
    D3D11_RECT scissor = { r->left, r->top, r->right, r->bottom };
    float rgba[4] = { ((color >> 16) & 0xFF) / 255.0f, ((color >> 8) & 0xFF) / 255.0f, (color & 0xFF) / 255.0f, 1.0f };
    int full = r->left <= 0 && r->top <= 0 && r->right >= (long)t->width && r->bottom >= (long)t->height;
    int target = (flags & D3DCLEAR_TARGET) != 0, depth = (flags & D3DCLEAR_ZBUFFER) != 0;
    int mark = R.ao.marking && target && !depth; /* a colour fill over a scene keeps no depth of its own */
    if (R.ao.marking) rgba[3] = 0.0f;
    if (target) {
        if (full) t->water_active = 0;
        else if (water_mask_live(t)) {
            ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_mask_rtv, NULL);
            set_pass(k_full_rect, NULL, NULL, 0.0f);
            draw_pass(R.ps[D3D11_SHADER_PS_MASK_CLEAR], NULL, NULL, R.ao.blend_opaque, NULL, t->width, t->height, &scissor);
        }
    }
    if (full) {
        if (target) ID3D11DeviceContext_ClearRenderTargetView(RCTX, t->rtv, rgba);
        if (depth) ID3D11DeviceContext_ClearDepthStencilView(RCTX, t->dsv, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, z, 0);
        if (mark) ID3D11DeviceContext_ClearDepthStencilView(RCTX, t->dsv, D3D11_CLEAR_STENCIL, 0.0f, 1);
        return;
    }
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, depth || mark ? t->dsv : NULL);
    R.bound.valid = 0;
    set_pass(k_full_rect, NULL, rgba, z);
    draw_pass(R.ps[D3D11_SHADER_PS_FILL], NULL, NULL,
              !target ? R.blend_nowrite : R.ao.marking ? R.ao.blend_opaque : R.blend_none,
              depth ? R.depth_write_always : mark ? R.ao.cpu : NULL, t->width, t->height, &scissor);
}

static int covers_surface(const d3dr_target_t* t, long x, long y, long w, long h) {
    return x <= 0 && y <= 0 && x + w >= (long)t->legacy_w && y + h >= (long)t->legacy_h;
}

static HRESULT d3d11_be_clear(d3d_device_t* dev, DWORD count, const D3DRECT* rects, DWORD flags, D3DCOLOR color, float z) {
    d3dr_target_t* t = dev->backend;
    settle_deferred();
    if (!t || !target_ready(t)) return DDERR_GENERIC;
    if (R.batch_dev == dev) flush_for(FLUSH_CLEAR);
    d3d11rt_resume();
    for (DWORD i = 0; i < count; i++) {
        long x = rects[i].x1, y = rects[i].y1, w = rects[i].x2 - rects[i].x1, h = rects[i].y2 - rects[i].y1;
        d3dt_rect_t r = d3dt_scale_rect(x, y, w, h, t->legacy_w, t->legacy_h, t->width, t->height);
        if (d3dt_rect_empty(&r)) continue;
        if ((flags & D3DCLEAR_TARGET) && covers_surface(t, x, y, w, h)) {
            tsync_gpu_clear(&t->sync, d3dt_bgra_to_rgb565(color));
            gpu_box_cleared(t, d3dt_bgra_to_rgb565(color));
        } else if (flags & D3DCLEAR_TARGET) {
            d3dt_rect_t legacy = { x, y, x + w, y + h };
            gpu_write(t);
            gpu_box_add(t, &legacy);
        }
        clear_rect(t, &r, flags, color, z);
        R.clears++;
    }
    return DD_OK;
}

/* A colour fill of the device's target is a GPU clear; the colour is in the surface's RGB565. */
static int d3d11_be_surface_fill(dd_surface_t* s, const RECT* r, DWORD color) {
    d3dr_target_t* t = s->target;
    D3DRECT rect;
    uint32_t bgra;
    if (!R.hardware || !t || !t->device) return 0;
    rect.x1 = r->left;
    rect.y1 = r->top;
    rect.x2 = r->right;
    rect.y2 = r->bottom;
    bgra = d3dt_rgb565_to_bgra((uint16_t)color);
    return SUCCEEDED(d3dr_clear(t->device, 1, &rect, D3DCLEAR_TARGET, bgra, 0.0f));
}

/* ---- scenes, coherence hooks and presentation ---- */

static void d3d11_be_begin_scene(d3d_device_t* dev) {
    d3dr_target_t* t = dev->backend;
    UINT w, h;
    settle_deferred();
    if (!t || !ensure_device()) return;
    if (!t->frame_started && !R.fixed_w && t->color) {
        choose_size(t->legacy_w, t->legacy_h, &w, &h);
        if (w != t->width || h != t->height) {
            int exact = t->sync.exact;
            if (R.batch_dev == dev) flush_for(FLUSH_SURFACE);
            if (target_usable(t)) {
                check_front(t);
                apply_sync(t, tsync_gpu_release(&t->sync), NULL, READBACK_OTHER, exact);
            }
            release_target_resources(t);
        }
    }
    t->frame_started = 1;
    target_ready(t);
    d3d11rt_resume();
    frame_gpu_begin();
}

static void d3d11_be_end_scene(d3d_device_t* dev) {
    if (R.batch_dev != dev) return;
    flush_for(FLUSH_SCENE_END);
}

/* The front buffer of a hardware frame is the last presented picture, read back only if the game asks. */
static void readback_last_frame(dd_surface_t* s) {
    D3D11_MAPPED_SUBRESOURCE m;
    UINT w = s->width, h = s->height;
    int64_t start = ticks();
    if (!R.last_valid || !R.last_frame_srv || R.last_legacy_w != w || R.last_legacy_h != h ||
        s->format.dwRGBBitCount != 16 || !ensure_device())
        return;
    if (!R.front_down || R.front_w != w || R.front_h != h) {
        SAFE_RELEASE(R.front_rtv);
        SAFE_RELEASE(R.front_down);
        SAFE_RELEASE(R.front_staging);
        R.front_down = make_texture(w, h, DXGI_FORMAT_R16_UINT, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 1, 0);
        R.front_staging = make_texture(w, h, DXGI_FORMAT_R16_UINT, 1, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 1, 0);
        if (!R.front_down || !R.front_staging ||
            FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)R.front_down, NULL, &R.front_rtv))) {
            SAFE_RELEASE(R.front_down);
            SAFE_RELEASE(R.front_staging);
            return;
        }
        R.front_w = w;
        R.front_h = h;
    }
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &R.front_rtv, NULL);
    R.bound.valid = 0;
    set_pass(k_full_rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PACK565], R.last_frame_srv, R.linear_clamp, R.blend_none, NULL, w, h, NULL);
    unbind_views();
    ID3D11DeviceContext_CopyResource(RCTX, (ID3D11Resource*)R.front_staging, (ID3D11Resource*)R.front_down);
    if (FAILED(map_for_read(R.front_staging, &m))) return;
    for (UINT y = 0; y < h; y++)
        memcpy(s->bits + (size_t)y * s->pitch, (const BYTE*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 2);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)R.front_staging, 0);
    note_readback(READBACK_FRONT_BUFFER, elapsed_ms(start), (size_t)w * h * 2);
    fm_count(FM_READBACK_WANTED_BYTES, (uint64_t)w * h * 2u);
}

/* ---- Locks that wait for the first touch ----
 * DDLOCK_WAIT alone does not say whether the game will read, write or only wait for the GPU, so the
 * CPU copy of a locked render target is made inaccessible instead: its first touch faults, and only
 * then does the Lock read back, capture or recreate the picture, exactly as it would have at Lock time.
 * A Lock that ends untouched was synchronisation only and leaves the target as it was. */

static void deferred_touched(void* context) {
    d3dr_target_t* t = (d3dr_target_t*)context;
    R.deferred = NULL;
    R.perf.deferred_touched++;
    R.charge_caller = t->deferred_caller;
    apply_sync(t, tsync_lock_touched(&t->deferred), &t->deferred_region, t->deferred_reason, t->sync.exact);
    R.charge_caller = 0;
}

/* Anything else that reads or changes the target first gives a waiting Lock the picture of its time. */
static void settle_deferred(void) {
    if (R.deferred) page_guard_touch();
}

/* The Lock hands out the surface's alias view, which stays closed between Locks: no protection change unless it is
 * touched. A surface without a section of its own is guarded in place. */
static page_guard_result_t arm_lock_guard(d3dr_target_t* t) {
    dd_surface_t* s = t->surface;
    size_t bytes = (size_t)s->pitch * s->height;
    if (!s->guard_alias && s->section) s->guard_alias = page_alias_create(s->section, JPT_SURFACE_MARGIN + bytes);
    if (s->guard_alias && page_guard_arm_alias(s->guard_alias, deferred_touched, t) == PAGE_GUARD_ARMED) {
        s->lock_alias = 1;
        return PAGE_GUARD_ARMED;
    }
    if (s->section) return page_guard_arm(s->view, JPT_SURFACE_MARGIN + bytes, deferred_touched, t);
    return page_guard_arm(s->bits, bytes, deferred_touched, t);
}

/* 0 leaves the Lock to the immediate path. */
static int defer_lock(d3dr_target_t* t, tsync_access_t kind, const d3dt_rect_t* region, readback_reason_t reason,
                      int exact, uint32_t caller) {
    page_guard_result_t armed;
    apply_sync(t, tsync_lock_deferred(&t->sync, kind, &t->deferred), region, reason, exact);
    if (!t->deferred.acts) return 1;
    t->deferred_region = *region;
    t->deferred_reason = reason;
    t->deferred_caller = caller;
    armed = arm_lock_guard(t);
    if (armed != PAGE_GUARD_ARMED) {
        apply_sync(t, tsync_lock_touched(&t->deferred), region, reason, t->sync.exact);
        return 1;
    }
    R.deferred = t;
    R.perf.deferred_locks++;
    return 1;
}

/* 1 when the Lock ended with its pixels untouched: nothing was read or written. */
static int d3d11_be_surface_unlocked(dd_surface_t* s) {
    d3dr_target_t* t = s->target;
    if (t && t->inert_lock) {
        t->inert_lock = 0;
        return 1;
    }
    if (!t || R.deferred != t || !page_guard_disarm()) return 0;
    R.deferred = NULL;
    if (t->deferred.acts & TSYNC_READBACK) fm_count(FM_READBACKS_AVOIDED, 1);
    tsync_lock_untouched(&t->sync, &t->deferred);
    R.perf.deferred_untouched++;
    return 1;
}

/* A Lock's target going away: its pages become ordinary memory again, nothing is read. */
static void drop_deferred(const d3dr_target_t* t) {
    if (!R.deferred || (t && R.deferred != t)) return;
    page_guard_disarm();
    tsync_lock_untouched(&R.deferred->sync, &R.deferred->deferred);
    R.deferred = NULL;
}

/* Polygons the game rasterises itself into a Direct3D frame (cpu_polygons.c). One Lock spans a run of them; each
 * polygon claims the tiles of its box, so only those are captured, and a primitive not known to only store pixels
 * reads its box from the GPU, never the frame. */
static struct {
    int pending, pending_reads;
    d3dt_rect_t pending_box;
    d3dr_target_t* target;
    int captured;
    d3dt_dirty_t dirty;
    tsync_tiles_t tiles;
    d3dr_target_t* tiles_target;
    unsigned run;
} s_polys;

static int tiles_cover(const tsync_tiles_t* m, const d3dt_rect_t* r) {
    for (long ty = r->top / TSYNC_TILE; ty <= (r->bottom - 1) / TSYNC_TILE; ty++)
        for (long tx = r->left / TSYNC_TILE; tx <= (r->right - 1) / TSYNC_TILE; tx++)
            if (!tsync_tile_claimed(m, (unsigned)tx, (unsigned)ty)) return 0;
    return 1;
}

static void draw_raw_box(d3dr_target_t* t, const d3dt_rect_t* box) {
    float w = (float)t->legacy_w, h = (float)t->legacy_h;
    float rect[4] = { box->left / w * 2.0f - 1.0f, 1.0f - box->top / h * 2.0f, box->right / w * 2.0f - 1.0f,
                      1.0f - box->bottom / h * 2.0f };
    float uv[4] = { box->left / w, box->top / h, box->right / w, box->bottom / h };
    float size[4] = { w, h, 0.0f, 0.0f };
    ID3D11ShaderResourceView* none = NULL;
    int mark = R.ao.marking && t->stencil_srv;
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark ? t->dsv : NULL);
    R.bound.valid = 0;
    set_pass(rect, uv, size, 0.0f);
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 20, 1, &t->raw_srv);
    draw_pass(R.ps[D3D11_SHADER_PS_COPY_RAW], NULL, NULL, R.blend_overlay, mark ? R.ao.cpu : NULL, t->width, t->height,
              NULL);
    if (water_mask_live(t)) {
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_mask_rtv, NULL);
        draw_pass(R.ps[D3D11_SHADER_PS_MASK_RAW], NULL, NULL, R.ao.blend_opaque, NULL, t->width, t->height, NULL);
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark ? t->dsv : NULL);
    }
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 20, 1, &none);
    unbind_views();
}

/* A region the last polygon run captured holds TSYNC_UNWRITTEN wherever the CPU did not draw: its rows go up as they
 * are and the shader skips the unwritten pixels, with no CPU comparison or conversion. */
static int composite_captured(d3dr_target_t* t, const d3dt_rect_t* written, unsigned run) {
    dd_surface_t* s = t->surface;
    d3dt_rect_t region;
    D3D11_BOX upload;
    size_t n;
    if (!t->raw_srv || t->lazy || run != s_polys.run || s_polys.tiles_target != t) return 0;
    region = dirty_region(t, written);
    if (d3dt_rect_empty(&region) || !tiles_cover(&s_polys.tiles, &region)) return 0;
    upload.left = (UINT)region.left;
    upload.top = (UINT)region.top;
    upload.front = 0;
    upload.right = (UINT)region.right;
    upload.bottom = (UINT)region.bottom;
    upload.back = 1;
    d3d11rt_update_subresource((ID3D11Resource*)t->raw, 0, &upload,
                               s->bits + (size_t)region.top * s->pitch + (size_t)region.left * 2, s->pitch, 0,
                               D3D11RT_DATA_COMPOSITE);
    n = (size_t)(region.right - region.left) * 2;
    for (long y = region.top; y < region.bottom; y++)
        memcpy(t->reference + (size_t)y * t->legacy_w + region.left, s->bits + (size_t)y * s->pitch + (size_t)region.left * 2, n);
    draw_raw_box(t, &region);
    gpu_box_add(t, &region);
    R.overlays++;
    R.perf.composites++;
    R.perf.scanned_pixels += (unsigned long long)(region.right - region.left) * (unsigned long long)(region.bottom - region.top);
    R.detail.raw_composites++;
    return 1;
}

static void readback_region(d3dr_target_t* t, const d3dt_rect_t* r) {
    D3D11_MAPPED_SUBRESOURCE m;
    dd_surface_t* s = t->surface;
    int64_t start = ticks(), mapped;
    size_t pixels = (size_t)(r->right - r->left) * (size_t)(r->bottom - r->top);
    if (!target_usable(t) || d3dt_rect_empty(r) || !map_target(t, 0, r, &m, NULL)) return;
    mapped = ticks();
    tsync_fill_unwritten(s->bits, s->pitch, t->reference, t->legacy_w, r,
                         (const uint16_t*)((const BYTE*)m.pData + (size_t)r->top * m.RowPitch) + r->left,
                         m.RowPitch / 2);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)t->staging, 0);
    perf_stat_add(&R.detail.poly_map, ticks_ms(start, mapped));
    perf_stat_add(&R.detail.poly_fill, elapsed_ms(mapped));
    R.detail.poly_reads++;
    R.detail.poly_w += (unsigned long long)(r->right - r->left);
    R.detail.poly_h += (unsigned long long)(r->bottom - r->top);
    R.detail.poly_pixels += pixels;
    note_readback(READBACK_LOCK_READ, elapsed_ms(start), pixels * 2);
    fm_count(FM_READBACK_WANTED_BYTES, (uint64_t)pixels * 2u);
    R.perf.cpu_polygon_readbacks++;
    R.perf.cpu_polygon_readback_pixels += pixels;
}

static void capture_polygon_tiles(void* context, const d3dt_rect_t* r) {
    d3dr_target_t* t = context;
    fill_copy(t, r, TSYNC_UNWRITTEN);
    if (t->lazy) tsync_tiles_claim(&t->fresh, r, mark_fresh, NULL);
}

static d3dt_rect_t clip_to_lock(const dd_surface_t* s, d3dt_rect_t box) {
    if (box.left < s->lock_rect.left) box.left = s->lock_rect.left;
    if (box.top < s->lock_rect.top) box.top = s->lock_rect.top;
    if (box.right > s->lock_rect.right) box.right = s->lock_rect.right;
    if (box.bottom > s->lock_rect.bottom) box.bottom = s->lock_rect.bottom;
    if (box.right < box.left) box.right = box.left;
    if (box.bottom < box.top) box.bottom = box.top;
    return box;
}

static void add_polygon(d3dr_target_t* t, const d3dt_rect_t* box, int reads) {
    d3dt_dirty_add(&s_polys.dirty, box);
    R.perf.cpu_polygons++;
    if (!s_polys.captured || d3dt_rect_empty(box)) return;
    tsync_tiles_claim(&s_polys.tiles, box, capture_polygon_tiles, t);
    if (reads) readback_region(t, box);
}

/* A run of CPU polygons starts on the target: the captured state, its tiles and its dirty boxes are fresh. */
static void begin_polygon_run(d3dr_target_t* t, uint32_t caller) {
    dd_surface_t* s = t->surface;
    d3dt_rect_t all = { 0, 0, (long)s->width, (long)s->height };
    int exact = t->sync.exact;
    unsigned acts;
    check_front(t);
    acts = tsync_cpu_access(&t->sync, TSYNC_ACCESS_NO_READ);
    R.charge_caller = caller;
    apply_sync(t, acts & ~(unsigned)(TSYNC_CAPTURE | TSYNC_CAPTURE_ALL), &all, READBACK_LOCK_WRITE, exact);
    s_polys.target = t;
    s_polys.captured = !(t->sync.valid & TSYNC_CPU);
    s_polys.tiles_target = t;
    s_polys.run++;
    memset(&s_polys.dirty, 0, sizeof s_polys.dirty);
    if (s_polys.captured) {
        if (!tsync_tiles_reset(&s_polys.tiles, s->width, s->height)) {
            fill_copy(t, &all, TSYNC_UNWRITTEN);
            t->lazy = 0;
            tsync_tiles_claim_all(&s_polys.tiles);
        } else if (acts & TSYNC_CAPTURE_ALL) {
            start_lazy_capture(t);
        }
        R.perf.no_read_accesses++;
    }
    R.charge_caller = 0;
}

static void polygon_lock(d3dr_target_t* t, uint32_t caller) {
    dd_surface_t* s = t->surface;
    d3dt_rect_t box = clip_to_lock(s, s_polys.pending_box);
    int reads = s_polys.pending_reads;
    s_polys.pending = 0;
    begin_polygon_run(t, caller);
    R.charge_caller = caller;
    add_polygon(t, &box, reads);
    R.charge_caller = 0;
    R.perf.cpu_polygon_locks++;
}

/* The run's polygons become pending CPU writes of the target; the number of boxes. */
static unsigned flush_polygon_run(d3dr_target_t* t) {
    const d3dt_dirty_t polygons = s_polys.dirty;
    end_polygon_run(t);
    if (!polygons.n) return 0;
    t->dirty_captured = s_polys.captured && (!t->dirty.n || (t->dirty_captured && t->dirty_run == s_polys.run));
    t->dirty_run = s_polys.run;
    tsync_cpu_wrote(&t->sync);
    for (unsigned i = 0; i < polygons.n; i++) d3dt_dirty_add(&t->dirty, &polygons.r[i]);
    return polygons.n;
}

static void d3d11_be_cpu_polygon(void* surface_iface, const long raster_box[4], uint32_t origin_bytes, int reads) {
    dd_surface_t* s = R.hardware && surface_iface ? dd_surface_from(surface_iface) : NULL;
    long at[4] = { raster_box[0], raster_box[1], raster_box[2], raster_box[3] };
    d3dt_rect_t box;
    uint32_t caller;
    int family;
    if (!s || !s->target || !s->target->device) return;
    cpu_polygon_to_surface(at, origin_bytes, s->pitch);
    box.left = at[0];
    box.top = at[1];
    box.right = at[2];
    box.bottom = at[3];
    caller = readback_caller();
    /* Lockers that never draw a polygon (BeginFrame, FlushBatch's wait, fills) keep their own path. */
    if (!target_access_reads(CPU_ACCESS_LOCK, 0, caller, 1)) return;
    family = cpu_polygon_store_only_caller(caller);
    if (reads && family >= 0 && jpt_active_lift() == JPT_LIFT_116) {
        reads = 0;
        R.detail.poly_reads_skipped++;
        R.detail.skipped_by_caller[family]++;
    }
    if (!s->locked) {
        s_polys.pending = 1;
        s_polys.pending_reads = reads;
        s_polys.pending_box = box;
        return;
    }
    if (s_polys.target == s->target) {
        box = clip_to_lock(s, box);
        add_polygon(s->target, &box, reads);
    } else if (R.deferred == s->target && page_guard_disarm()) {
        /* A Lock taken to hand the surface on (BeginFrame) and not touched yet: the polygons own it from here. */
        d3dr_target_t* t = s->target;
        R.deferred = NULL;
        tsync_lock_untouched(&t->sync, &t->deferred);
        if (R.batch_dev == t->device) flush_for(FLUSH_CPU_ACCESS);
        s_polys.pending_reads = reads;
        s_polys.pending_box = box;
        polygon_lock(t, readback_caller());
        R.perf.cpu_polygon_adopted++;
    }
}

static void d3d11_be_cpu_polygon_done(void) { s_polys.pending = 0; }

/* Perspective-textured software polygons drawn by the GPU (cpu_polygons.c): the guest's 8-bit texels and 256-entry
 * CLUTs live in two buffers. */
#define POLY_TEXEL_POOL (32u << 20)

#define POLY_MAX_VERTICES 64u

typedef struct {
    float xy[POLY_MAX_VERTICES / 2][4];
    float u[4], v[4], w[4];
    float origin[4], size[4], clamp[4];
    uint32_t tex[4], lut[4], bump[4];
    float shade[GPU_POLYGON_SHADES * 3u][4];
    uint32_t shade_info[4];
    float depth[POLY_MAX_VERTICES / 4][4];
} poly_constants_t;

#define POLY_BUMP_TABLE_POOL (1u << 20)
#define POLY_BUMP_CLUT_POOL (4u << 20)

static struct {
    unsigned generation;
    ID3D11Buffer *texels, *clut, *cb;
    ID3D11ShaderResourceView *texels_srv, *clut_srv;
    tgpu_texture_cache_t textures;
    tgpu_clut_cache_t cluts;
    ID3D11Buffer *bump_tables, *bump_clut;
    ID3D11ShaderResourceView *bump_tables_srv, *bump_clut_srv;
    tgpu_texture_cache_t bump_table_cache, bump_clut_cache;
    unsigned bump_generation;
    d3dr_target_t* prepared;
    uint32_t texel_offset, clut_slot, bump_table_offset, bump_clut_offset;
    unsigned long long drawn, uploads, upload_bytes;
} s_poly;

static void reset_poly_caches(void) {
    tgpu_texture_cache_reset(&s_poly.textures, POLY_TEXEL_POOL);
    tgpu_clut_cache_reset(&s_poly.cluts);
    tgpu_texture_cache_reset(&s_poly.bump_table_cache, POLY_BUMP_TABLE_POOL);
    tgpu_texture_cache_reset(&s_poly.bump_clut_cache, POLY_BUMP_CLUT_POOL);
}

static void release_poly_resources(void) {
    SAFE_RELEASE(s_poly.texels_srv);
    SAFE_RELEASE(s_poly.clut_srv);
    SAFE_RELEASE(s_poly.texels);
    SAFE_RELEASE(s_poly.clut);
    SAFE_RELEASE(s_poly.cb);
    SAFE_RELEASE(s_poly.bump_tables_srv);
    SAFE_RELEASE(s_poly.bump_clut_srv);
    SAFE_RELEASE(s_poly.bump_tables);
    SAFE_RELEASE(s_poly.bump_clut);
    s_poly.bump_generation = 0;
    s_poly.generation = 0;
    s_poly.prepared = NULL;
    reset_poly_caches();
}

static void d3d11_be_texture_polygon_reset(void) { reset_poly_caches(); }


static ID3D11Buffer* make_typed_buffer(UINT bytes, DXGI_FORMAT format, UINT elements, ID3D11ShaderResourceView** srv) {
    D3D11_BUFFER_DESC desc;
    D3D11_SHADER_RESOURCE_VIEW_DESC view;
    ID3D11Buffer* buffer = NULL;
    memset(&desc, 0, sizeof desc);
    desc.ByteWidth = bytes;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &desc, NULL, &buffer))) return NULL;
    memset(&view, 0, sizeof view);
    view.Format = format;
    view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
    view.Buffer.FirstElement = 0;
    view.Buffer.NumElements = elements;
    if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)buffer, &view, srv))) SAFE_RELEASE(buffer);
    return buffer;
}

/* Created on the current device; a new device generation releases the old ones and empties the caches first. */
static int poly_resources_ready(void) {
    if (s_poly.cb && s_poly.generation == R.generation) return 1;
    release_poly_resources();
    if (!R.dev || !R.vs_poly || !R.ps[D3D11_SHADER_PS_POLY_TEXTURE]) return 0;
    s_poly.texels = make_typed_buffer(POLY_TEXEL_POOL, DXGI_FORMAT_R8_UINT, POLY_TEXEL_POOL, &s_poly.texels_srv);
    s_poly.clut = make_typed_buffer(TGPU_CLUT_SLOTS * TGPU_CLUT_ENTRIES * 2u, DXGI_FORMAT_R16_UINT,
                                    TGPU_CLUT_SLOTS * TGPU_CLUT_ENTRIES, &s_poly.clut_srv);
    s_poly.cb = make_buffer((sizeof(poly_constants_t) + 15u) & ~15u, D3D11_BIND_CONSTANT_BUFFER);
    if (s_poly.texels && s_poly.clut && s_poly.cb) {
        s_poly.generation = R.generation;
        return 1;
    }
    release_poly_resources();
    return 0;
}

/* The bump path's own buffers, created with the first bump polygon on the current device. */
static int poly_bump_resources_ready(void) {
    if (s_poly.bump_clut && s_poly.bump_generation == R.generation) return 1;
    SAFE_RELEASE(s_poly.bump_tables_srv);
    SAFE_RELEASE(s_poly.bump_clut_srv);
    SAFE_RELEASE(s_poly.bump_tables);
    SAFE_RELEASE(s_poly.bump_clut);
    if (!R.ps[D3D11_SHADER_PS_POLY_BUMP]) return 0;
    s_poly.bump_tables = make_typed_buffer(POLY_BUMP_TABLE_POOL, DXGI_FORMAT_R8_UINT, POLY_BUMP_TABLE_POOL,
                                           &s_poly.bump_tables_srv);
    s_poly.bump_clut = make_typed_buffer(POLY_BUMP_CLUT_POOL, DXGI_FORMAT_R16_UINT, POLY_BUMP_CLUT_POOL / 2u,
                                         &s_poly.bump_clut_srv);
    if (s_poly.bump_tables && s_poly.bump_clut) {
        s_poly.bump_generation = R.generation;
        tgpu_texture_cache_reset(&s_poly.bump_table_cache, POLY_BUMP_TABLE_POOL);
        tgpu_texture_cache_reset(&s_poly.bump_clut_cache, POLY_BUMP_CLUT_POOL);
        return 1;
    }
    SAFE_RELEASE(s_poly.bump_tables_srv);
    SAFE_RELEASE(s_poly.bump_clut_srv);
    SAFE_RELEASE(s_poly.bump_tables);
    SAFE_RELEASE(s_poly.bump_clut);
    return 0;
}

/* The GPU polygon buffers exist on the level's final device before the first polygon needs them. */
static void d3d11_be_texture_polygon_warm(void) {
    if (R.hardware && R.dev && poly_resources_ready()) poly_bump_resources_ready();
}

static void poly_upload(ID3D11Buffer* buffer, uint32_t offset, const void* data, uint32_t bytes) {
    D3D11_BOX box = { offset, 0, 0, offset + bytes, 1, 1 };
    d3d11rt_update_subresource((ID3D11Resource*)buffer, 0, &box, data, 0, 0, D3D11RT_DATA_GEOMETRY);
    s_poly.uploads++;
    s_poly.upload_bytes += bytes;
}

static d3dr_target_t* poly_target(void* surface_iface, dd_surface_t** surface) {
    dd_surface_t* s = R.hardware && surface_iface ? dd_surface_from(surface_iface) : NULL;
    d3dr_target_t* t = s ? s->target : NULL;
    *surface = s;
    return t && t->device && s->pitch && target_ready(t) ? t : NULL;
}

/* The polygon's pixels on the target, and where its vertices sit in the surface's pixels. */
static d3dt_rect_t poly_box(const gpu_texture_polygon_t* p, const dd_surface_t* s, float* ox, float* oy) {
    d3dt_rect_t box = { 0, 0, 0, 0 };
    *ox = (float)((p->origin_bytes % (uint32_t)s->pitch) / 2u);
    *oy = (float)(p->origin_bytes / (uint32_t)s->pitch);
    for (unsigned i = 0; i < p->count; i++) {
        float x = p->x[i] + *ox, y = p->y[i] + *oy;
        if (!i || x < box.left) box.left = (long)floorf(x);
        if (!i || y < box.top) box.top = (long)floorf(y);
        if (!i || x > box.right) box.right = (long)ceilf(x) + 1;
        if (!i || y > box.bottom) box.bottom = (long)ceilf(y) + 1;
    }
    return box;
}

static int dirty_overlaps(const d3dt_dirty_t* d, const d3dt_rect_t* box) {
    for (unsigned i = 0; i < d->n; i++)
        if (d->r[i].left < box->right && box->left < d->r[i].right && d->r[i].top < box->bottom &&
            box->top < d->r[i].bottom)
            return 1;
    return 0;
}

/* The bump and Gouraud kinds read their CLUT rows from the bump CLUT buffer. */
static int poly_kind_ready(const gpu_texture_polygon_t* p) {
    if (p->kind == GPU_POLYGON_TEXTURE) return 1;
    if (p->kind == GPU_POLYGON_GOURAUD && !R.ps[D3D11_SHADER_PS_POLY_GOURAUD]) return 0;
    return poly_bump_resources_ready();
}

/* The Gouraud CLUT rows the captured walk reaches, known once the spans ran. */
static int poly_upload_shade(const gpu_texture_polygon_t* p) {
    int upload;
    int64_t clut;
    if (p->kind != GPU_POLYGON_GOURAUD) return 1;
    if (!p->shades || p->shades > GPU_POLYGON_SHADES || p->clut_entries < TGPU_CLUT_ENTRIES || !poly_bump_resources_ready())
        return 0;
    clut = tgpu_texture_cache_find(&s_poly.bump_clut_cache, (const uint8_t*)p->clut, p->clut_entries * 2u, R.frames_hw, &upload);
    if (clut < 0) return 0;
    if (upload) poly_upload(s_poly.bump_clut, (uint32_t)clut, p->clut, p->clut_entries * 2u);
    s_poly.bump_clut_offset = (uint32_t)clut / 2u;
    return 1;
}

/* The polygon's texels (placed at texels by the cache), its CLUT or its bump table and CLUT. */
static gpu_polygon_status_t poly_upload_inputs(const gpu_texture_polygon_t* p, int64_t texels, int upload) {
    if (upload) poly_upload(s_poly.texels, (uint32_t)texels, p->texels, p->texel_bytes);
    s_poly.texel_offset = (uint32_t)texels;
    if (p->kind == GPU_POLYGON_BUMP) {
        int64_t table, clut;
        if (!poly_bump_resources_ready()) return GPU_POLYGON_NO_RESOURCES;
        table = tgpu_texture_cache_find_checked(&s_poly.bump_table_cache, p->bump_table, TGPU_BUMP_TABLE_BYTES, &upload);
        if (table < 0) return GPU_POLYGON_NO_RESOURCES;
        if (upload) poly_upload(s_poly.bump_tables, (uint32_t)table, p->bump_table, TGPU_BUMP_TABLE_BYTES);
        s_poly.bump_table_offset = (uint32_t)table;
        clut = tgpu_texture_cache_find_checked(&s_poly.bump_clut_cache, (const uint8_t*)p->clut, p->clut_entries * 2u,
                                               &upload);
        if (clut < 0) return GPU_POLYGON_NO_RESOURCES;
        if (upload) poly_upload(s_poly.bump_clut, (uint32_t)clut, p->clut, p->clut_entries * 2u);
        s_poly.bump_clut_offset = (uint32_t)clut / 2u;
    } else if (p->kind == GPU_POLYGON_GOURAUD) {
        if (!poly_bump_resources_ready()) return GPU_POLYGON_NO_RESOURCES;
    } else {
        s_poly.clut_slot = tgpu_clut_cache_find(&s_poly.cluts, p->clut, &upload);
        if (upload) poly_upload(s_poly.clut, s_poly.clut_slot * TGPU_CLUT_ENTRIES * 2u, p->clut, TGPU_CLUT_ENTRIES * 2u);
    }
    return GPU_POLYGON_READY;
}

/* Everything that can fail before the polygon's spans run: the target, the resources, the texture and CLUT uploads and
 * the order against the CPU polygons already written (a surface the game holds locked keeps its run, split where the
 * polygon overlaps it so the pixels written earlier reach the target first). */
static gpu_polygon_status_t d3d11_be_texture_polygon_prepare(void* surface_iface, const gpu_texture_polygon_t* p) {
    dd_surface_t* s;
    d3dr_target_t* t = poly_target(surface_iface, &s);
    d3dt_rect_t box;
    tgpu_run_t action;
    int64_t texels;
    float ox, oy;
    int upload;
    s_poly.prepared = NULL;
    if (!t) return GPU_POLYGON_NO_TARGET;
    if (p->count < 3 || p->count > POLY_MAX_VERTICES || !poly_resources_ready() || !poly_kind_ready(p))
        return GPU_POLYGON_NO_RESOURCES;
    box = poly_box(p, s, &ox, &oy);
    action = tgpu_run_action(s->locked, s_polys.target == t, R.deferred == t, s_polys.captured,
                             dirty_overlaps(&s_polys.dirty, &box));
    if (action == TGPU_RUN_BUSY) return GPU_POLYGON_BUSY;
    if ((texels = tgpu_texture_cache_find(&s_poly.textures, p->texels, p->texel_bytes, R.frames_hw, &upload)) < 0)
        return GPU_POLYGON_NO_RESOURCES;
    if (action == TGPU_RUN_ADOPT) {
        if (!page_guard_disarm()) return GPU_POLYGON_BUSY;
        R.deferred = NULL;
        tsync_lock_untouched(&t->sync, &t->deferred);
    }
    if (R.nindices) flush_for(FLUSH_CPU_ACCESS);
    if (action != TGPU_RUN_KEEP) {
        if (action == TGPU_RUN_SPLIT) flush_polygon_run(t);
        gpu_write(t);
        if (action != TGPU_RUN_FRESH) begin_polygon_run(t, readback_caller());
    }
    if (action == TGPU_RUN_ADOPT) R.perf.cpu_polygon_adopted++;
    if (poly_upload_inputs(p, texels, upload) != GPU_POLYGON_READY) return GPU_POLYGON_NO_RESOURCES;
    s_poly.prepared = t;
    return GPU_POLYGON_READY;
}

/* The polygon's fan on the target, its vertices ox, oy from the surface's first pixel; drawn: the pixels it covers. */
static void poly_draw(d3dr_target_t* t, const gpu_texture_polygon_t* p, float ox, float oy, const d3dt_rect_t* drawn) {
    poly_constants_t c;
    ID3D11ShaderResourceView* views[2];
    ID3D11ShaderResourceView* bump_views[2];
    ID3D11ShaderResourceView* none[2] = { NULL, NULL };
    D3D11_VIEWPORT vp;
    D3D11_RECT scissor;
    float factor[4] = { 0, 0, 0, 0 };
    const int tested = p->depth_test != 0;
    int mark;
    memset(&c, 0, sizeof c);
    for (unsigned i = 0; i < p->count; i++) {
        c.xy[i >> 1][(i & 1u) * 2u] = p->x[i] + ox;
        c.xy[i >> 1][(i & 1u) * 2u + 1u] = p->y[i] + oy;
        if (tested) c.depth[i >> 2][i & 3u] = p->depth[i];
    }
    memcpy(c.u, p->plane[0], 3 * sizeof(float));
    memcpy(c.v, p->plane[1], 3 * sizeof(float));
    memcpy(c.w, p->plane[2], 3 * sizeof(float));
    c.origin[0] = p->plane[3][0] + ox;
    c.origin[1] = p->plane[3][1] + oy;
    c.size[0] = (float)t->legacy_w;
    c.size[1] = (float)t->legacy_h;
    c.size[2] = (float)t->legacy_w / (float)t->width;
    c.size[3] = (float)t->legacy_h / (float)t->height;
    c.clamp[0] = p->umin;
    c.clamp[1] = p->umax;
    c.clamp[2] = p->vmax;
    c.clamp[3] = p->clamped ? 1.0f : 0.0f;
    c.tex[0] = s_poly.texel_offset;
    c.tex[1] = p->line;
    c.tex[2] = p->umask;
    c.tex[3] = p->tile_mask;
    c.lut[0] = s_poly.clut_slot * TGPU_CLUT_ENTRIES;
    c.bump[0] = s_poly.bump_table_offset;
    c.bump[1] = p->light_theta;
    c.bump[2] = s_poly.bump_clut_offset;
    if (p->kind == GPU_POLYGON_GOURAUD) {
        memcpy(c.shade, p->shade, (size_t)p->shades * sizeof p->shade[0]);
        c.shade_info[0] = p->shades;
        c.shade_info[1] = p->clut_entries / TGPU_CLUT_ENTRIES - 1u;
        c.shade_info[2] = s_poly.bump_clut_offset;
    }
    update_constants(s_poly.cb, &c, sizeof c);
    mark = R.ao.marking && t->stencil_srv ? 1 : 0;
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)t->width;
    vp.Height = (float)t->height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    scissor.left = scissor.top = 0;
    scissor.right = (LONG)t->width;
    scissor.bottom = (LONG)t->height;
    views[0] = s_poly.texels_srv;
    views[1] = s_poly.clut_srv;
    bump_views[0] = s_poly.bump_clut_srv;
    bump_views[1] = s_poly.bump_tables_srv;
    R.bound.valid = 0;
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark || tested ? t->dsv : NULL);
    ID3D11DeviceContext_IASetInputLayout(RCTX, NULL);
    ID3D11DeviceContext_IASetPrimitiveTopology(RCTX, D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D11DeviceContext_VSSetShader(RCTX, R.vs_poly, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, 4, 1, &s_poly.cb);
    ID3D11DeviceContext_PSSetShader(RCTX, R.ps[p->kind == GPU_POLYGON_BUMP      ? D3D11_SHADER_PS_POLY_BUMP
                                               : p->kind == GPU_POLYGON_GOURAUD ? D3D11_SHADER_PS_POLY_GOURAUD
                                                                                : D3D11_SHADER_PS_POLY_TEXTURE],
                                    NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 4, 1, &s_poly.cb);
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 21, 2, views);
    if (p->kind != GPU_POLYGON_TEXTURE) ID3D11DeviceContext_PSSetShaderResources(RCTX, 23, 2, bump_views);
    ID3D11DeviceContext_RSSetState(RCTX, R.raster_pass);
    ID3D11DeviceContext_RSSetViewports(RCTX, 1, &vp);
    ID3D11DeviceContext_RSSetScissorRects(RCTX, 1, &scissor);
    ID3D11DeviceContext_OMSetBlendState(RCTX, R.blend_none, factor, 0xFFFFFFFF);
    ID3D11DeviceContext_OMSetDepthStencilState(RCTX, tested ? R.polygon_depth[mark] : mark ? R.ao.cpu : NULL, 0);
    ID3D11DeviceContext_Draw(RCTX, (p->count - 2u) * 3u, 0);
    if (water_mask_live(t)) {
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_mask_rtv, tested ? t->dsv : NULL);
        ID3D11DeviceContext_OMSetDepthStencilState(RCTX, tested ? R.polygon_depth[0] : NULL, 0);
        ID3D11DeviceContext_PSSetShader(RCTX, R.ps[D3D11_SHADER_PS_MASK_CLEAR], NULL, 0);
        ID3D11DeviceContext_OMSetBlendState(RCTX, R.ao.blend_opaque, factor, 0xFFFFFFFF);
        ID3D11DeviceContext_Draw(RCTX, (p->count - 2u) * 3u, 0);
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, mark ? t->dsv : NULL);
    }
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 21, 2, none);
    if (p->kind != GPU_POLYGON_TEXTURE) ID3D11DeviceContext_PSSetShaderResources(RCTX, 23, 2, none);
    gpu_box_add(t, drawn);
    s_poly.drawn++;
    R.overlays++;
}

/* Draws a polygon the preparation accepted. */
static int d3d11_be_texture_polygon(void* surface_iface, const gpu_texture_polygon_t* p) {
    dd_surface_t* s;
    d3dr_target_t* t = poly_target(surface_iface, &s);
    d3dt_rect_t drawn;
    float ox, oy;
    if (!t || t != s_poly.prepared || p->count < 3 || p->count > POLY_MAX_VERTICES) return 0;
    s_poly.prepared = NULL;
    if (!poly_upload_shade(p)) return 0;
    drawn = poly_box(p, s, &ox, &oy);
    poly_draw(t, p, ox, oy, &drawn);
    return 1;
}


static uint32_t d3d11_be_lock_caller(void) { return readback_caller(); }


static void end_polygon_run(const d3dr_target_t* t) {
    if (!t || s_polys.target == t) s_polys.target = NULL;
    if (!t || R.text_target == t) R.text_target = NULL;
}

/* Software: the DC's pixels, when it is a 16 bit top-down DIB. */
static int dc_pixels(HDC dc, uint8_t** bits, long* pitch, unsigned* w, unsigned* h) {
    DIBSECTION d;
    HGDIOBJ bitmap = GetCurrentObject(dc, OBJ_BITMAP);
    if (!bitmap || GetObjectA(bitmap, sizeof d, &d) != sizeof d || !d.dsBm.bmBits || d.dsBm.bmBitsPixel != 16 ||
        d.dsBmih.biHeight >= 0)
        return 0;
    *bits = (uint8_t*)d.dsBm.bmBits;
    *pitch = d.dsBm.bmWidthBytes;
    *w = (unsigned)d.dsBm.bmWidth;
    *h = (unsigned)-d.dsBmih.biHeight;
    return 1;
}

static void software_text_box(HDC dc, const RECT* box) {
    uint8_t* bits;
    long pitch;
    unsigned w, h;
    tl_rect_t r;
    if (!box || !dc_pixels(dc, &bits, &pitch, &w, &h)) return;
    r.left = box->left;
    r.top = box->top;
    r.right = box->right;
    r.bottom = box->bottom;
    GdiFlush();
    tl_claim(bits, pitch, w, h, &r);
}

typedef char text_layer_marker_is_the_capture_marker[TL_MARKER == TSYNC_UNWRITTEN ? 1 : -1];

const uint32_t* d3dr_rgb565_table(void) { return R.rgb565_table; }

static void d3d11_be_text_box(HDC dc, const RECT* box) {
    d3dr_target_t* t = R.text_target;
    d3dt_rect_t r;
    if (!R.hardware) {
        software_text_box(dc, box);
        return;
    }
    if (!t || !t->surface || !t->surface->dc_out || t->surface->dc != dc || !t->lazy) return;
    if (box) {
        r.left = box->left;
        r.top = box->top;
        r.right = box->right;
        r.bottom = box->bottom;
    } else {
        r = whole_target(t);
    }
    claim_fresh(t, &r);
    tl_note(t->legacy_w, t->legacy_h, &(tl_rect_t){ r.left, r.top, r.right, r.bottom });
    R.perf.text_boxes++;
}

/* Before the game touches a render target's pixels: writes still pending reach the GPU first, then
 * the CPU copy becomes the GPU picture only if this access reads it. */
static void target_cpu_access(d3dr_target_t* t, int will_write, cpu_access_t access) {
    dd_surface_t* s = t->surface;
    uint32_t caller = access == CPU_ACCESS_GETDC && game_text_drawing() ? GETDC_CALLER_TEXT_OVERLAY : readback_caller();
    int reads = target_access_reads(access, s->lock_flags, caller, ui_screen_blt_writes_only()), exact;
    int text_boxes = caller == GETDC_CALLER_TEXT_OVERLAY && game_text_boxes_known();
    tsync_access_t kind = reads ? TSYNC_ACCESS_READ : TSYNC_ACCESS_NO_READ;
    readback_reason_t reason = readback_classify(access, !will_write, g_cur_func);
    d3dt_rect_t region = { 0, 0, (long)s->width, (long)s->height };
    /* FlushBatch locks only to wait for the hardware and unlocks at once: nothing to synchronise or flush. */
    if (access == CPU_ACCESS_LOCK && caller == LOCK_CALLER_FLUSH_BATCH) {
        t->inert_lock = 1;
        R.perf.inert_locks++;
        return;
    }
    settle_deferred();
    if (R.batch_dev == t->device) flush_for(FLUSH_CPU_ACCESS);
    if (!target_ready(t)) return;
    if (access == CPU_ACCESS_LOCK && s_polys.pending) {
        polygon_lock(t, caller);
        R.perf.target_accesses++;
        return;
    }
    if (access == CPU_ACCESS_LOCK) {
        region.left = s->lock_rect.left;
        region.top = s->lock_rect.top;
        region.right = s->lock_rect.right;
        region.bottom = s->lock_rect.bottom;
    }
    check_front(t);
    exact = t->sync.exact;
    if (access != CPU_ACCESS_LOCK || !defer_lock(t, kind, &region, reason, exact, caller)) {
        R.charge_caller = caller;
        R.capture_text = text_boxes;
        apply_sync(t, tsync_cpu_access(&t->sync, kind), &region, reason, exact);
        R.capture_text = 0;
        R.charge_caller = 0;
    }
    R.perf.target_accesses++;
}

static void d3d11_be_surface_cpu_access(dd_surface_t* s, int will_write, cpu_access_t access) {
    if (!R.hardware) return;
    if (s->target && s->target->device) target_cpu_access(s->target, will_write, access);
    if (s->front_from_gpu) {
        s->front_from_gpu = 0;
        readback_last_frame(s);
    }
    if (will_write) settle_batch_texture((const d3dr_texture_t*)s->gpu_texture);
}

/* A change to a flip chain's front buffer ends its use as a copy of the GPU picture. */
static void front_written(dd_surface_t* s) {
    if (s->root || !s->next) return;
    for (dd_surface_t* m = s->next; m && m != s; m = m->next)
        if (m->target) tsync_front_changed(&m->target->sync);
}

static void d3d11_be_surface_cpu_written(dd_surface_t* s, const RECT* r) {
    s->cpu_writes++;
    if (!R.hardware) {
        tl_settle(s->bits);
        return;
    }
    if (R.text_target && R.text_target->surface == s) {
        tl_scan(s->bits, s->pitch, R.text_target->legacy_w, R.text_target->legacy_h);
        R.text_target = NULL;
    }
    front_written(s);
    if (s->target) {
        d3dt_rect_t add = { 0, 0, (long)s->width, (long)s->height };
        if (r) {
            add.left = r->left;
            add.top = r->top;
            add.right = r->right;
            add.bottom = r->bottom;
        }
        if (s_polys.target == s->target) {
            if (!flush_polygon_run(s->target)) return;
        } else {
            s->target->dirty_captured = 0;
            tsync_cpu_wrote(&s->target->sync);
            d3dt_dirty_add(&s->target->dirty, &add);
        }
    }
    if (s->caps & DDSCAPS_TEXTURE) {
        d3dt_rect_t add = { 0, 0, (long)s->width, (long)s->height };
        if (r) {
            add.left = r->left;
            add.top = r->top;
            add.right = r->right;
            add.bottom = r->bottom;
        }
        d3dt_rect_union(&s->texture_dirty, &add);
    }
}

static void update_gamma(const DDGAMMARAMP* gamma) {
    uint32_t lut[256];
    if (R.gamma_valid && !memcmp(R.gamma_last, gamma, sizeof R.gamma_last)) return;
    for (int i = 0; i < 256; i++)
        lut[i] = (uint32_t)(gamma->red[i] >> 8) | ((uint32_t)(gamma->green[i] >> 8) << 8) |
                 ((uint32_t)(gamma->blue[i] >> 8) << 16) | 0xFF000000u;
    d3d11rt_update_subresource((ID3D11Resource*)R.gamma_tex, 0, NULL, lut, sizeof lut, 0, D3D11RT_DATA_OTHER);
    memcpy(R.gamma_last, gamma, sizeof R.gamma_last);
    R.gamma_valid = 1;
}

/* Every 8th row and 4th pixel: the frozen picture is replaced whole when the game captures a new one. */
static uint32_t still_key(const uint16_t* bits, long pitch, int w, int h) {
    uint32_t key = 2166136261u;
    for (int y = 0; y < h; y += 8)
        for (int x = (y / 8) & 3; x < w; x += 4) key = (key ^ bits[(size_t)y * pitch + x]) * 16777619u;
    return key;
}

static int upload_still(const uint16_t* bits, long pitch, int w, int h) {
    uint32_t key = still_key(bits, pitch, w, h);
    uint32_t* rows;
    if (R.still_tex && R.still_w == (UINT)w && R.still_h == (UINT)h && R.still_bits == bits && R.still_key == key)
        return 1;
    if (!R.still_tex || R.still_w != (UINT)w || R.still_h != (UINT)h) {
        SAFE_RELEASE(R.still_srv);
        SAFE_RELEASE(R.still_tex);
        R.still_tex = make_texture((UINT)w, (UINT)h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                   D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (!R.still_tex ||
            FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.still_tex, NULL, &R.still_srv))) {
            SAFE_RELEASE(R.still_tex);
            return 0;
        }
        R.still_w = (UINT)w;
        R.still_h = (UINT)h;
    }
    rows = upload_rows((size_t)w * h);
    if (!rows) return 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++) rows[(size_t)y * w + x] = R.rgb565_table[bits[(size_t)y * pitch + x]];
    d3d11rt_update_subresource((ID3D11Resource*)R.still_tex, 0, NULL, rows, (UINT)w * 4, 0, D3D11RT_DATA_OTHER);
    R.still_bits = bits;
    R.still_key = key;
    R.still_uploads++;
    return 1;
}

/* The game's frozen gameplay picture behind its pause menus, drawn on the GPU target instead of being copied into the
 * screen's CPU copy every frame: no Lock, no full-screen compare and no full-screen upload while a menu is open. */
static int d3d11_be_draw_still_picture(void* surface, const uint16_t* bits, long pitch, int w, int h) {
    dd_surface_t* s = dd_surface_from(surface);
    d3dr_target_t* t = s ? s->target : NULL;
    d3dt_rect_t all;
    float rect[4] = { -1.0f, 1.0f, 1.0f, -1.0f };
    if (!R.hardware || !t || !t->device || !bits || t->legacy_w != (UINT)w || t->legacy_h != (UINT)h) return 0;
    settle_deferred();
    if (R.batch_dev == t->device) flush_for(FLUSH_FRAME);
    if (!target_ready(t)) return 0;
    gpu_write(t);
    if (!upload_still(bits, pitch, w, h)) return 0;
    t->water_active = 0;
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->rtv, NULL);
    R.bound.valid = 0;
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_COPY], R.still_srv, R.linear_clamp, R.blend_none, NULL, t->width, t->height, NULL);
    unbind_views();
    all = whole_target(t);
    gpu_box_add(t, &all);
    t->ao_scene = 0;
    R.still_draws++;
    return 1;
}

static void d3d11_be_set_ui_layer(const uint16_t* bits, long pitch, int guest_w, int guest_h) {
    R.ui.bits = bits;
    R.ui.pitch = pitch;
    R.ui.guest_w = guest_w;
    R.ui.guest_h = guest_h;
}

/* The game's 640x480 UI canvas over the frame: unwritten texels are transparent, the rest is scaled to the canvas
 * rectangle of the game's screen with the sampler the frontend uses. */
static void draw_ui_layer(UINT width, UINT height) {
    jpt_ui_canvas_t canvas;
    float rect[4];
    if (!R.ui.bits || R.ui.guest_w <= 0 || R.ui.guest_h <= 0 || !R.blend_premultiplied) return;
    if (!R.ui_tex) {
        R.ui_tex = make_texture(JPT_UI_CANVAS_W, JPT_UI_CANVAS_H, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (!R.ui_tex || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.ui_tex, NULL, &R.ui_srv))) {
            SAFE_RELEASE(R.ui_tex);
            return;
        }
    }
    for (int y = 0; y < JPT_UI_CANVAS_H; y++) {
        const uint16_t* in = R.ui.bits + (size_t)y * (size_t)R.ui.pitch;
        uint32_t* out = R.ui_pixels + (size_t)y * JPT_UI_CANVAS_W;
        for (int x = 0; x < JPT_UI_CANVAS_W; x++) out[x] = in[x] == TSYNC_UNWRITTEN ? 0u : R.rgb565_table[in[x]];
    }
    d3d11rt_update_subresource((ID3D11Resource*)R.ui_tex, 0, NULL, R.ui_pixels,
                                          JPT_UI_CANVAS_W * 4, 0, D3D11RT_DATA_OTHER);
    canvas = jpt_ui_canvas(R.ui.guest_w, R.ui.guest_h);
    jpt_ui_canvas_ndc(&canvas, R.ui.guest_w, R.ui.guest_h, rect);
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PRESENT], R.ui_srv, R.linear_clamp, R.blend_premultiplied, NULL, width, height, NULL);
}

static void d3d11_be_set_frontend(const uint32_t* pixels, int w, int h, const RECT* dirty) {
    R.fe.pixels = pixels;
    if (!pixels) return;
    R.fe.w = w;
    R.fe.h = h;
    if (!dirty || dirty->right <= dirty->left || dirty->bottom <= dirty->top) return;
    if (!R.fe.pending) R.fe.dirty = *dirty;
    else UnionRect(&R.fe.dirty, &R.fe.dirty, dirty);
    R.fe.pending = 1;
}

static void d3d11_be_set_frontend_pointer(const uint32_t* sprite, int size, unsigned generation, int x, int y) {
    R.fe.pointer = sprite;
    R.fe.pointer_size = size;
    R.fe.pointer_generation = generation;
    R.fe.pointer_x = x;
    R.fe.pointer_y = y;
}

static int d3d11_be_frontend_failed(void) { return R.fe.failed; }

static void d3d11_be_frontend_release(void) {
    SAFE_RELEASE(R.fe.srv);
    SAFE_RELEASE(R.fe.tex);
    SAFE_RELEASE(R.fe.pointer_srv);
    SAFE_RELEASE(R.fe.pointer_tex);
    R.fe.tex_w = R.fe.tex_h = R.fe.pointer_tex_size = 0;
    R.fe.pending = 0;
    /* The layer and its pointer belong to the caller, which frees them right after this call: a present that is not
     * held must not upload from them again. */
    R.fe.pixels = NULL;
    R.fe.w = R.fe.h = 0;
    R.fe.pointer = NULL;
    R.fe.pointer_size = 0;
}

static int frontend_texture(ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, int w, int h) {
    *tex = make_texture((UINT)w, (UINT)h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 1,
                        0);
    if (*tex && SUCCEEDED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)*tex, NULL, srv))) return 1;
    SAFE_RELEASE(*tex);
    return 0;
}

static void draw_pointer(UINT width, UINT height) {
    float rect[4];
    int size = R.fe.pointer_size;
    if (!R.fe.pointer || size <= 0) return;
    if (!R.fe.pointer_tex || R.fe.pointer_tex_size != size) {
        SAFE_RELEASE(R.fe.pointer_srv);
        SAFE_RELEASE(R.fe.pointer_tex);
        R.fe.pointer_tex_size = 0;
        if (!frontend_texture(&R.fe.pointer_tex, &R.fe.pointer_srv, size, size)) return;
        R.fe.pointer_tex_size = size;
        R.fe.pointer_uploaded = R.fe.pointer_generation - 1;
    }
    if (R.fe.pointer_uploaded != R.fe.pointer_generation) {
        d3d11rt_update_subresource((ID3D11Resource*)R.fe.pointer_tex, 0, NULL, R.fe.pointer,
                                              (UINT)size * 4, 0, D3D11RT_DATA_OTHER);
        R.fe.pointer_uploaded = R.fe.pointer_generation;
    }
    rect[0] = (float)R.fe.pointer_x / (float)R.fe.w * 2.0f - 1.0f;
    rect[1] = 1.0f - (float)R.fe.pointer_y / (float)R.fe.h * 2.0f;
    rect[2] = (float)(R.fe.pointer_x + size) / (float)R.fe.w * 2.0f - 1.0f;
    rect[3] = 1.0f - (float)(R.fe.pointer_y + size) / (float)R.fe.h * 2.0f;
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PRESENT], R.fe.pointer_srv, R.point_clamp, R.blend_premultiplied, NULL, width, height,
              NULL);
}

static void draw_subtitle(UINT width, UINT height, const video_subtitle_image_t* image) {
    float rect[4];
    if (!image || !image->pixels || image->w <= 0 || image->h <= 0 || !R.blend_premultiplied) return;
    if (!R.subtitle.tex || R.subtitle.w != image->w || R.subtitle.h != image->h) {
        SAFE_RELEASE(R.subtitle.srv);
        SAFE_RELEASE(R.subtitle.tex);
        R.subtitle.w = R.subtitle.h = 0;
        if (!frontend_texture(&R.subtitle.tex, &R.subtitle.srv, image->w, image->h)) return;
        R.subtitle.w = image->w;
        R.subtitle.h = image->h;
        R.subtitle.uploaded = image->generation - 1;
    }
    if (R.subtitle.uploaded != image->generation) {
        d3d11rt_update_subresource((ID3D11Resource*)R.subtitle.tex, 0, NULL, image->pixels,
                                              (UINT)image->w * 4, 0, D3D11RT_DATA_OTHER);
        R.subtitle.uploaded = image->generation;
    }
    rect[0] = (float)image->x / (float)width * 2.0f - 1.0f;
    rect[1] = 1.0f - (float)image->y / (float)height * 2.0f;
    rect[2] = (float)(image->x + image->w) / (float)width * 2.0f - 1.0f;
    rect[3] = 1.0f - (float)(image->y + image->h) / (float)height * 2.0f;
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_COPY], R.subtitle.srv, R.point_clamp, R.blend_premultiplied, NULL, width, height, NULL);
}

void d3dr_draw_video_subtitle(ID3D11RenderTargetView* target, int width, int height, const video_subtitle_image_t* image) {
    if (!target || width <= 0 || height <= 0 || !ensure_device()) return;
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &target, NULL);
    draw_subtitle((UINT)width, (UINT)height, image);
    unbind_views();
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    R.bound.valid = 0;
}

/* The HD menu layer (frontend_hd.c): the game's screen size, premultiplied, only its changed rectangle uploaded. */
static int draw_frontend_at(UINT width, UINT height, const float rect[4], int exact, int pointer) {
    if (!R.fe.pixels || R.fe.w <= 0 || R.fe.h <= 0 || R.fe.failed || !R.blend_premultiplied) return 0;
    if (!R.fe.tex || R.fe.tex_w != R.fe.w || R.fe.tex_h != R.fe.h) {
        SAFE_RELEASE(R.fe.srv);
        SAFE_RELEASE(R.fe.tex);
        R.fe.tex_w = R.fe.tex_h = 0;
        if (!frontend_texture(&R.fe.tex, &R.fe.srv, R.fe.w, R.fe.h)) {
            R.fe.failed = 1;
            host_log("d3d11", "the %dx%d HD menu texture could not be created: the game's own menus are shown", R.fe.w,
                     R.fe.h);
            return 0;
        }
        R.fe.tex_w = R.fe.w;
        R.fe.tex_h = R.fe.h;
        SetRect(&R.fe.dirty, 0, 0, R.fe.w, R.fe.h);
        R.fe.pending = 1;
    }
    if (R.fe.pending) {
        RECT d = R.fe.dirty;
        D3D11_BOX box;
        if (d.left < 0) d.left = 0;
        if (d.top < 0) d.top = 0;
        if (d.right > R.fe.w) d.right = R.fe.w;
        if (d.bottom > R.fe.h) d.bottom = R.fe.h;
        if (d.right > d.left && d.bottom > d.top) {
            box.left = (UINT)d.left;
            box.top = (UINT)d.top;
            box.right = (UINT)d.right;
            box.bottom = (UINT)d.bottom;
            box.front = 0;
            box.back = 1;
            d3d11rt_update_subresource((ID3D11Resource*)R.fe.tex, 0, &box,
                                                  R.fe.pixels + (size_t)d.top * (size_t)R.fe.w + (size_t)d.left,
                                                  (UINT)R.fe.w * 4, 0, D3D11RT_DATA_OTHER);
        }
        R.fe.pending = 0;
    }
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PRESENT], R.fe.srv, exact ? R.point_clamp : R.linear_clamp, R.blend_premultiplied, NULL, width,
              height, NULL);
    if (pointer) draw_pointer(width, height);
    return 1;
}

static int draw_frontend(UINT width, UINT height) {
    return draw_frontend_at(width, height, k_full_rect, width == (UINT)R.fe.w && height == (UINT)R.fe.h, 1);
}

/* GPU time of the work between begin and end, read some frames later without ever waiting for it. */
#define GPU_SPAN_RING 4u
static struct {
    ID3D11Query *disjoint[GPU_SPAN_RING], *start[GPU_SPAN_RING], *end[GPU_SPAN_RING];
    int pending[GPU_SPAN_RING];
    unsigned next;
    int failed;
} s_gpu_span;

/* A frame's GPU timeline, from its first GPU work to just before Present, read only once ready. The GPU may wait for the
 * CPU inside that span, so it is reported as elapsed time, never as GPU work. */
static struct {
    ID3D11Query *disjoint[FM_GPU_RING], *begin[FM_GPU_RING], *end[FM_GPU_RING], *mark[FM_GPU_RING][FM_GPU_WINDOW];
    unsigned char marks[FM_GPU_RING]; /* stages whose timestamp was written, one bit each */
    fm_gpu_ring_t ring;
    int failed;
} s_frame_gpu;

/* Query results are read by whichever thread owns the immediate context (the render thread after each Present when
 * rendering is threaded) and handed to the guest thread, which alone feeds the metrics. The lock covers both rings and
 * the results. */
#define GPU_RESULTS_MAX 16u
static SRWLOCK s_gpu_lock = SRWLOCK_INIT;
static struct {
    double frame[GPU_RESULTS_MAX], span[GPU_RESULTS_MAX], stage[GPU_RESULTS_MAX][FM_GPU_STAGES];
    unsigned char staged[GPU_RESULTS_MAX];
    unsigned frames, spans;
} s_gpu_results;

static void frame_gpu_release(void) {
    for (unsigned i = 0; i < FM_GPU_RING; i++) {
        SAFE_RELEASE(s_frame_gpu.disjoint[i]);
        SAFE_RELEASE(s_frame_gpu.begin[i]);
        SAFE_RELEASE(s_frame_gpu.end[i]);
        for (unsigned k = 0; k < FM_GPU_WINDOW; k++) SAFE_RELEASE(s_frame_gpu.mark[i][k]);
    }
    memset(&s_frame_gpu, 0, sizeof s_frame_gpu);
}

static int read_span(ID3D11DeviceContext* ctx, ID3D11Query* disjoint, ID3D11Query* a, ID3D11Query* b, double* ms) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 ta, tb;
    if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)disjoint, &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)a, &ta, sizeof ta, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)b, &tb, sizeof tb, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
        return -1;
    if (dj.Disjoint || !dj.Frequency || tb < ta) return 0;
    *ms = (double)(tb - ta) * 1000.0 / (double)dj.Frequency;
    return 1;
}

static int query_u64(ID3D11DeviceContext* ctx, ID3D11Query* q, UINT64* value) {
    return ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)q, value, sizeof *value, D3D11_ASYNC_GETDATA_DONOTFLUSH) == S_OK;
}

/* The frame's elapsed time and, when stage timestamps were written, its stages: each ends at its mark, the window pass at
 * the frame's end. -1: not ready, 0: unusable. */
static int read_frame(ID3D11DeviceContext* ctx, int i, double* ms, double* stage, int* staged) {
    D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj;
    UINT64 first, last, at, prev;
    const unsigned set = s_frame_gpu.marks[i];
    double tick;
    memset(stage, 0, FM_GPU_STAGES * sizeof stage[0]);
    *staged = 0;
    if (ID3D11DeviceContext_GetData(ctx, (ID3D11Asynchronous*)s_frame_gpu.disjoint[i], &dj, sizeof dj, D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
        !query_u64(ctx, s_frame_gpu.begin[i], &first) || !query_u64(ctx, s_frame_gpu.end[i], &last))
        return -1;
    prev = first;
    for (unsigned k = 0; k < FM_GPU_WINDOW; k++) {
        if (!(set & (1u << k))) continue;
        if (!query_u64(ctx, s_frame_gpu.mark[i][k], &at)) return -1;
        stage[k] = at >= prev ? (double)(at - prev) : 0.0;
        prev = at >= prev ? at : prev;
        *staged = 1;
    }
    if (dj.Disjoint || !dj.Frequency || last < first) return 0;
    tick = 1000.0 / (double)dj.Frequency;
    stage[FM_GPU_WINDOW] = last >= prev ? (double)(last - prev) : 0.0;
    for (unsigned k = 0; k < FM_GPU_STAGES; k++) stage[k] *= tick;
    *ms = (double)(last - first) * tick;
    return 1;
}

/* immediate: the immediate context, owned by the calling thread. */
static void gpu_collect_on(ID3D11DeviceContext* immediate) {
    AcquireSRWLockExclusive(&s_gpu_lock);
    for (int i = 0; i < FM_GPU_RING; i++) {
        double ms, stage[FM_GPU_STAGES];
        int got, staged;
        if (!s_frame_gpu.ring.pending[i]) continue;
        got = read_frame(immediate, i, &ms, stage, &staged);
        if (got < 0) continue;
        fm_gpu_ring_collected(&s_frame_gpu.ring, i);
        if (got && s_gpu_results.frames < GPU_RESULTS_MAX) {
            const unsigned n = s_gpu_results.frames++;
            s_gpu_results.frame[n] = ms;
            s_gpu_results.staged[n] = (unsigned char)staged;
            memcpy(s_gpu_results.stage[n], stage, sizeof stage);
        }
    }
    for (unsigned i = 0; i < GPU_SPAN_RING; i++) {
        double ms;
        int got;
        if (!s_gpu_span.pending[i]) continue;
        got = read_span(immediate, s_gpu_span.disjoint[i], s_gpu_span.start[i], s_gpu_span.end[i], &ms);
        if (got < 0) continue;
        s_gpu_span.pending[i] = 0;
        if (got && s_gpu_results.spans < GPU_RESULTS_MAX) s_gpu_results.span[s_gpu_results.spans++] = ms;
    }
    ReleaseSRWLockExclusive(&s_gpu_lock);
}

static void frame_gpu_after_present(ID3D11DeviceContext* immediate) { gpu_collect_on(immediate); }

/* Guest thread: reads what is ready (directly when it owns the immediate context) and feeds the metrics. */
static void gpu_take_results(void) {
    double frame[GPU_RESULTS_MAX], span[GPU_RESULTS_MAX], stage[GPU_RESULTS_MAX][FM_GPU_STAGES];
    unsigned char staged[GPU_RESULTS_MAX];
    unsigned frames, spans;
    if (!d3d11rt_active()) gpu_collect_on(RCTX);
    AcquireSRWLockExclusive(&s_gpu_lock);
    frames = s_gpu_results.frames;
    spans = s_gpu_results.spans;
    memcpy(frame, s_gpu_results.frame, frames * sizeof frame[0]);
    memcpy(span, s_gpu_results.span, spans * sizeof span[0]);
    memcpy(stage, s_gpu_results.stage, frames * sizeof stage[0]);
    memcpy(staged, s_gpu_results.staged, frames);
    s_gpu_results.frames = s_gpu_results.spans = 0;
    ReleaseSRWLockExclusive(&s_gpu_lock);
    for (unsigned i = 0; i < frames; i++) {
        fm_gpu_elapsed_sample(frame[i]);
        if (staged[i]) fm_gpu_stage_sample(stage[i]);
    }
    for (unsigned i = 0; i < spans; i++) {
        R.detail.assao_gpu_last = span[i];
        perf_stat_add(&R.detail.assao_gpu, span[i]);
    }
}

static int frame_gpu_queries(int i) {
    D3D11_QUERY_DESC d = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, t = { D3D11_QUERY_TIMESTAMP, 0 };
    int made;
    if (s_frame_gpu.disjoint[i]) return 1;
    made = SUCCEEDED(ID3D11Device_CreateQuery(R.dev, &d, &s_frame_gpu.disjoint[i])) &&
               SUCCEEDED(ID3D11Device_CreateQuery(R.dev, &t, &s_frame_gpu.begin[i])) &&
               SUCCEEDED(ID3D11Device_CreateQuery(R.dev, &t, &s_frame_gpu.end[i]));
    for (unsigned k = 0; made && k < FM_GPU_WINDOW; k++)
        made = SUCCEEDED(ID3D11Device_CreateQuery(R.dev, &t, &s_frame_gpu.mark[i][k]));
    if (made) return 1;
    SAFE_RELEASE(s_frame_gpu.disjoint[i]);
    SAFE_RELEASE(s_frame_gpu.begin[i]);
    SAFE_RELEASE(s_frame_gpu.end[i]);
    for (unsigned k = 0; k < FM_GPU_WINDOW; k++) SAFE_RELEASE(s_frame_gpu.mark[i][k]);
    s_frame_gpu.failed = 1;
    host_log("d3d11", "GPU timestamp queries unavailable: GPU elapsed time not measured");
    return 0;
}

static void frame_gpu_begin(void) {
    int i;
    if (!R.dev || !R.hardware || s_frame_gpu.failed) return;
    gpu_take_results();
    AcquireSRWLockExclusive(&s_gpu_lock);
    i = fm_gpu_ring_next(&s_frame_gpu.ring, fm_detail());
    if (i >= 0 && frame_gpu_queries(i)) {
        fm_gpu_ring_opened(&s_frame_gpu.ring, i);
        s_frame_gpu.marks[i] = 0;
    } else {
        i = -1;
    }
    ReleaseSRWLockExclusive(&s_gpu_lock);
    if (i < 0) return;
    ID3D11DeviceContext_Begin(RCTX, (ID3D11Asynchronous*)s_frame_gpu.disjoint[i]);
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_frame_gpu.begin[i]);
}

static void frame_gpu_mark(fm_gpu_stage_t stage) {
    const int i = (int)s_frame_gpu.ring.open - 1;
    if (i < 0 || stage >= FM_GPU_WINDOW) return;
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_frame_gpu.mark[i][stage]);
    s_frame_gpu.marks[i] |= (unsigned char)(1u << stage);
}

static void frame_gpu_end(void) {
    int i;
    AcquireSRWLockExclusive(&s_gpu_lock);
    i = fm_gpu_ring_end(&s_frame_gpu.ring);
    ReleaseSRWLockExclusive(&s_gpu_lock);
    if (i < 0) return;
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_frame_gpu.end[i]);
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_frame_gpu.disjoint[i]);
}

static void gpu_span_release(void) {
    for (unsigned i = 0; i < GPU_SPAN_RING; i++) {
        SAFE_RELEASE(s_gpu_span.disjoint[i]);
        SAFE_RELEASE(s_gpu_span.start[i]);
        SAFE_RELEASE(s_gpu_span.end[i]);
    }
    memset(&s_gpu_span, 0, sizeof s_gpu_span);
}

static int gpu_span_begin(void) {
    unsigned i;
    int busy;
    if (s_gpu_span.failed) return 0;
    gpu_take_results();
    i = s_gpu_span.next;
    AcquireSRWLockExclusive(&s_gpu_lock);
    busy = s_gpu_span.pending[i];
    ReleaseSRWLockExclusive(&s_gpu_lock);
    if (busy) return 0;
    if (!s_gpu_span.disjoint[i]) {
        D3D11_QUERY_DESC d = { D3D11_QUERY_TIMESTAMP_DISJOINT, 0 }, t = { D3D11_QUERY_TIMESTAMP, 0 };
        if (FAILED(ID3D11Device_CreateQuery(R.dev, &d, &s_gpu_span.disjoint[i])) ||
            FAILED(ID3D11Device_CreateQuery(R.dev, &t, &s_gpu_span.start[i])) ||
            FAILED(ID3D11Device_CreateQuery(R.dev, &t, &s_gpu_span.end[i]))) {
            s_gpu_span.failed = 1;
            return 0;
        }
    }
    ID3D11DeviceContext_Begin(RCTX, (ID3D11Asynchronous*)s_gpu_span.disjoint[i]);
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_gpu_span.start[i]);
    return 1;
}

static void gpu_span_end(void) {
    unsigned i = s_gpu_span.next;
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_gpu_span.end[i]);
    ID3D11DeviceContext_End(RCTX, (ID3D11Asynchronous*)s_gpu_span.disjoint[i]);
    AcquireSRWLockExclusive(&s_gpu_lock);
    s_gpu_span.pending[i] = 1;
    ReleaseSRWLockExclusive(&s_gpu_lock);
    s_gpu_span.next = (i + 1u) % GPU_SPAN_RING;
}

/* The 3D picture is on the back buffer, the game's UI layer and the host's overlays are not yet: only the scene is
 * darkened, and only where its stencil is open. */
static void apply_ambient_occlusion(d3dr_target_t* t, ID3D11RenderTargetView* rtv, ID3D11ShaderResourceView* color) {
    assao_scene_t scene;
    int64_t start;
    int timed;
    memset(&scene, 0, sizeof scene);
    scene.depth = t->depth_srv;
    scene.stencil = t->stencil_srv;
    scene.color = color;
    memcpy(scene.fog, t->ao_fog, sizeof scene.fog);
    scene.width = t->width;
    scene.height = t->height;
    scene.samples = t->samples;
    if (!ao_view_tangents(widescreen_view_tan_half_height(), t->legacy_w, t->legacy_h, &scene.tan_half_x,
                          &scene.tan_half_y))
        return;
    unbind_views();
    timed = gpu_span_begin();
    start = ticks();
    if (!assao_render(RCTX, &scene, rtv)) {
        R.ao.level = JPT_AO_OFF;
        assao_set_quality(JPT_AO_OFF);
        ao_stop();
        host_log("graphics", "Ambient Occlusion -> Off: Intel ASSAO could not draw; the D3D11 renderer continues without it");
    }
    perf_stat_add(&R.detail.assao_cpu, elapsed_ms(start));
    if (timed) gpu_span_end();
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &rtv, NULL);
    R.bound.valid = 0;
}

static int ao_frame_for(d3dr_target_t* t) {
    ao_frame_t f;
    f.level = R.ao.level;
    f.ready = assao_ready() && t->depth_srv && t->stencil_srv;
    f.masked = R.ao.marking;
    f.scene = t->ao_scene;
    f.gameplay = f.level != JPT_AO_OFF && f.scene && (S.active ? S.ao_gameplay : gameplay_now());
    f.tan_half_h = f.gameplay ? widescreen_view_tan_half_height() : 0.0f;
    return ao_frame_wanted(&f);
}

static ID3D11Buffer* geometry_buffer(UINT bind, const void* bytes, UINT size) {
    D3D11_BUFFER_DESC desc = { 0 };
    D3D11_SUBRESOURCE_DATA data = { 0 };
    ID3D11Buffer* buffer = NULL;
    desc.ByteWidth = size;
    desc.BindFlags = bind;
    desc.Usage = D3D11_USAGE_IMMUTABLE;
    data.pSysMem = bytes;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &desc, &data, &buffer))) return NULL;
    return buffer;
}

static int geometry_resources(const jpt_geometry_packet_t* packet) {
    if (!R.geometry_cb) R.geometry_cb = make_buffer(64, D3D11_BIND_CONSTANT_BUFFER);
    if (!R.vs_geometry || !R.geometry_layout) {
        const D3D11_INPUT_ELEMENT_DESC element = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 };
        ID3DBlob* code = R.code[D3D11_SHADER_VS_GEOMETRY];
        const void* bytes = ID3D10Blob_GetBufferPointer(code);
        const SIZE_T size = ID3D10Blob_GetBufferSize(code);
        if (!R.vs_geometry && FAILED(ID3D11Device_CreateVertexShader(R.dev, bytes, size, NULL, &R.vs_geometry))) return 0;
        if (!R.geometry_layout && FAILED(ID3D11Device_CreateInputLayout(R.dev, &element, 1, bytes, size, &R.geometry_layout)))
            return 0;
    }
    if (R.geometry_vb && R.geometry_ib && jpt_geometry_same_mesh(packet, &R.geometry_mesh)) return 1;
    SAFE_RELEASE(R.geometry_vb);
    SAFE_RELEASE(R.geometry_ib);
    uint16_t edges[JPT_GEOMETRY_EDGE_INDICES];
    jpt_geometry_edges(packet, edges);
    R.geometry_vb = geometry_buffer(D3D11_BIND_VERTEX_BUFFER, packet->points, packet->point_count * (UINT)sizeof packet->points[0]);
    R.geometry_ib = geometry_buffer(D3D11_BIND_INDEX_BUFFER, edges, packet->triangle_count * 6u * (UINT)sizeof edges[0]);
    if (!R.geometry_vb || !R.geometry_ib) return 0;
    R.geometry_mesh = *packet;
    return 2;
}

static int draw_geometry(ID3D11RenderTargetView* target, UINT width, UINT height, const jpt_geometry_packet_t* packet) {
    float matrix[4][4];
    D3D11_MAPPED_SUBRESOURCE mapped;
    const UINT stride = 3u * sizeof(float), offset = 0;
    const D3D11_VIEWPORT viewport = { 0, 0, (float)width, (float)height, 0, 1 };
    if (!packet || !jpt_geometry_clip_matrix(packet, (float)width, (float)height, matrix)) return 0;
    const int state = geometry_resources(packet);
    if (!state || !R.geometry_cb ||
        FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)R.geometry_cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) return 0;
    memcpy(mapped.pData, matrix, sizeof matrix);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)R.geometry_cb, 0);
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &target, NULL);
    ID3D11DeviceContext_OMSetBlendState(RCTX, R.blend_none, NULL, UINT_MAX);
    ID3D11DeviceContext_RSSetState(RCTX, R.raster_pass);
    ID3D11DeviceContext_RSSetViewports(RCTX, 1, &viewport);
    ID3D11DeviceContext_IASetInputLayout(RCTX, R.geometry_layout);
    ID3D11DeviceContext_IASetPrimitiveTopology(RCTX, D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    ID3D11DeviceContext_IASetVertexBuffers(RCTX, 0, 1, &R.geometry_vb, &stride, &offset);
    ID3D11DeviceContext_IASetIndexBuffer(RCTX, R.geometry_ib, DXGI_FORMAT_R16_UINT, 0);
    ID3D11DeviceContext_VSSetShader(RCTX, R.vs_geometry, NULL, 0);
    ID3D11DeviceContext_VSSetConstantBuffers(RCTX, 4, 1, &R.geometry_cb);
    ID3D11DeviceContext_PSSetShader(RCTX, R.ps[D3D11_SHADER_PS_GEOMETRY], NULL, 0);
    for (unsigned stroke = 0; stroke < 4; ++stroke) {
        D3D11_VIEWPORT shifted = viewport;
        shifted.TopLeftX += (float)(stroke & 1u);
        shifted.TopLeftY += (float)(stroke >> 1);
        ID3D11DeviceContext_RSSetViewports(RCTX, 1, &shifted);
        ID3D11DeviceContext_DrawIndexed(RCTX, packet->triangle_count * 6u, 0, 0);
    }
    if (jpt_geometry_submitted())
        host_log("geometry", "selected object %08X, D3D11 DrawIndexed submitted for mesh %08X, world %u",
                 packet->name, packet->mesh, packet->world);
    R.bound.valid = 0;
    return state;
}

static int present_view_frame(HWND window, ID3D11ShaderResourceView* srv, UINT width, UINT height,
                              ID3D11SamplerState* sampler, const DDGAMMARAMP* gamma, int vsync, unsigned generation) {
    static int s_held_logged;
    jpt_present_input_t pin;
    jpt_present_plan_t plan;
    ID3D11RenderTargetView* rtv;
    int allowed = window_host_frames_allowed();
    int ui_held = allowed ? ui_canvas_present_held() : 0;
    if (ui_held && !s_held_logged++)
        host_log("ui", "a blank present between two menu frames was held: the last menu frame stays on screen");
    memset(&pin, 0, sizeof pin);
    pin.frames_allowed = allowed;
    pin.ui_canvas_held = ui_held;
    pin.loading_hd_held = (allowed && !ui_held) ? loading_hd_present_held() : 0;
    pin.base_is_3d = R.ao.frame != NULL;
    pin.ao_wanted = R.ao.frame != NULL;
    pin.has_frontend_hd = R.fe.pixels && R.fe.w > 0 && R.fe.h > 0 && !R.fe.failed;
    pin.fe_w = R.fe.w;
    pin.fe_h = R.fe.h;
    pin.has_pointer = R.fe.pointer != NULL && R.fe.pointer_size > 0;
    pin.has_ui_layer = R.ui.bits != NULL && R.ui.guest_w > 0 && R.ui.guest_h > 0;
    pin.has_subtitle = R.subtitle.pending != NULL;
    pin.out_w = (int)width;
    pin.out_h = (int)height;
    jpt_present_plan_build(&pin, &plan);
    if (plan.held) return 1;
    d3d11rt_resume();
    frame_gpu_begin();
    rtv = present_target(window, width, height);
    if (!rtv) return 0;
    update_gamma(gamma);
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &rtv, NULL);
    R.bound.valid = 0;
    set_pass(k_full_rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_PRESENT], srv, sampler, R.blend_none, NULL, width, height, NULL);
    if (R.ao.frame) apply_ambient_occlusion(R.ao.frame, rtv, srv);
    if (jpt_geometry_enabled() && R.hardware && gameplay_now()) {
        const jpt_geometry_packet_t* geometry = jpt_geometry_consume(jpt_session_world_generation(), R.generation);
        if (draw_geometry(rtv, width, height, geometry) == 2 && jpt_geometry_uploaded()) {
            host_log("geometry", "D3D11 uploaded mesh %08X, world %u (cached across frames)", geometry->mesh, geometry->world);
        }
    }
    if (R.geometry_vb && (!jpt_geometry_enabled() || R.geometry_mesh.world != jpt_session_world_generation() ||
                          R.geometry_mesh.revision != jpt_geometry_revision())) {
        SAFE_RELEASE(R.geometry_vb);
        SAFE_RELEASE(R.geometry_ib);
        host_log("geometry", "D3D11 cache invalidated");
    }
    if (plan.draw_frontend_hd) {
        if (!draw_frontend(width, height) && pin.has_ui_layer) draw_ui_layer(width, height);
    } else if (plan.draw_ui_layer) {
        draw_ui_layer(width, height);
    }
    if (plan.draw_subtitle) draw_subtitle(width, height, R.subtitle.pending);
    unbind_views();
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    R.bound.valid = 0;
    frame_gpu_end();
    return present_submit(vsync, generation);
}

static int present_view(HWND window, ID3D11ShaderResourceView* srv, UINT width, UINT height, ID3D11SamplerState* sampler,
                        const DDGAMMARAMP* gamma, int vsync, unsigned generation) {
    const int presented = present_view_frame(window, srv, width, height, sampler, gamma, vsync, generation);
    tl_frame_end();
    return presented;
}

static ID3D11ShaderResourceView* compose_water(d3dr_target_t* t) {
    if (!R.fx.water_setting || !water_mask_live(t)) {
        if (water_mask_live(t)) t->water_active = 0;
        return resolved_view(t);
    }
    float constants[20] = { 1.0f / (float)t->width, 1.0f / (float)t->height };
    ID3D11ShaderResourceView* views[2] = { t->water_mask_srv, NULL }, *none[2] = { NULL, NULL };
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    views[1] = resolved_view(t);
    if (t->samples > 1) {
        ID3D11DeviceContext_ResolveSubresource(RCTX, (ID3D11Resource*)t->water_resolved, 0,
                                               (ID3D11Resource*)t->water_mask, 0, DXGI_FORMAT_R16G16B16A16_FLOAT);
        fm_count(FM_COPIES, 1);
        fm_count(FM_COPY_BYTES, (uint64_t)t->width * t->height * 8u);
        fm_count(FM_COPY_WATER_BYTES, (uint64_t)t->width * t->height * 8u);
        R.fx.resolves++;
    }
    R.fx.copies++;
    fx_water_scene_bounds(0, 0, (int)t->width, (int)t->height, (int)t->width, (int)t->height, constants + 16);
    update_constants(R.fx.cb, constants, sizeof constants);
    ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 3, 1, &R.fx.cb);
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 18, 2, views);
    ID3D11DeviceContext_PSSetSamplers(RCTX, 5, 1, &R.linear_clamp);
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &t->water_output_rtv, NULL);
    set_pass(k_full_rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[D3D11_SHADER_PS_WATER_COMPOSITE], NULL, NULL, R.ao.blend_opaque, NULL, t->width, t->height, NULL);
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 18, 2, none);
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    t->water_active = 0;
    return t->water_output_srv;
}

int d3d11_be_test_composed_row(d3d_device_t* dev, UINT y, uint16_t* row) {
    d3dr_target_t* t = dev->backend;
    D3D11_MAPPED_SUBRESOURCE mapped;
    if (!t || y >= t->legacy_h) return 0;
    const d3dt_rect_t box = { 0, (long)y, (long)t->legacy_w, (long)y + 1 };
    const int exact = t->sync.exact;
    apply_sync(t, tsync_present(&t->sync), NULL, READBACK_OTHER, exact);
    if (!map_target(t, 0, &box, &mapped, compose_water(t))) return 0;
    memcpy(row, (const BYTE*)mapped.pData + (size_t)y * mapped.RowPitch, (size_t)t->legacy_w * sizeof *row);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)t->staging, 0);
    return 1;
}

static void keep_last_frame(d3dr_target_t* t, ID3D11Texture2D* picture) {
    if (!R.last_frame || R.last_w != t->width || R.last_h != t->height) {
        SAFE_RELEASE(R.last_frame_srv);
        SAFE_RELEASE(R.last_frame);
        R.last_frame = make_texture(t->width, t->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                                    D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (!R.last_frame ||
            FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.last_frame, NULL, &R.last_frame_srv))) {
            SAFE_RELEASE(R.last_frame);
            return;
        }
        R.last_w = t->width;
        R.last_h = t->height;
    }
    ID3D11DeviceContext_CopyResource(RCTX, (ID3D11Resource*)R.last_frame, (ID3D11Resource*)picture);
    count_copy(t->width, t->height, FM_COPY_HISTORY_BYTES);
    R.last_legacy_w = t->legacy_w;
    R.last_legacy_h = t->legacy_h;
    R.last_valid = 1;
}

/* The process is 32-bit and not large-address-aware: 2 GB of address space for the guest image, its heaps, the
 * surfaces and the drivers. */
static void sample_address_space(void) {
    MEMORYSTATUSEX m;
    m.dwLength = sizeof m;
    if (!GlobalMemoryStatusEx(&m)) return;
    R.va_total = m.ullTotalVirtual;
    R.va_used = m.ullTotalVirtual - m.ullAvailVirtual;
    if (R.va_used > R.va_peak) R.va_peak = R.va_used;
}

static void log_address_space(void) {
    size_t reserved = 0, used = 0;
    sample_address_space();
    page_arena_usage(&reserved, &used);
    host_log("renderer", "address space %.0f MB of %.0f MB in use (peak %.0f MB); small textures share %.1f MB of "
             "arenas, %.1f MB of it in use", R.va_used / 1048576.0, R.va_total / 1048576.0, R.va_peak / 1048576.0,
             reserved / 1048576.0, used / 1048576.0);
}

static void log_metric_lines(const char* when) {
    host_log("renderer", "%s", when);
    host_log("renderer", "frames %llu (hardware %llu, DirectDraw pictures %llu)", R.frames_hw + R.frames_dib, R.frames_hw,
             R.frames_dib);
    host_log("renderer", "hardware_draw_calls %llu", R.draw_calls);
    host_log("renderer", "hardware_triangles %llu", R.triangles);
    host_log("renderer", "vertices %llu", R.vertices);
    host_log("renderer", "indices %llu", R.index_count);
    host_log("renderer", "textures_bound %llu", R.textures_bound);
    host_log("renderer", "texture_uploads %llu (textures reused from the game's earlier surfaces: %llu)",
             R.texture_uploads, R.textures_reused);
    host_log("perf-detail", "texture uploads by kind: new textures %llu (%.0f ms; their content was uploaded "
             "before, an eviction reload, %llu) | whole re-uploads of a changed texture with its mipmaps rebuilt %llu "
             "(%.0f ms) | level-0 region updates of dynamic textures %llu (%.0f ms) | mipmap chains reused from parked "
             "textures %llu", R.upload_totals[UPLOAD_FIRST].n, R.upload_totals[UPLOAD_FIRST].ms, R.uploads_seen_before,
             R.upload_totals[UPLOAD_WITH_MIPS].n, R.upload_totals[UPLOAD_WITH_MIPS].ms, R.upload_totals[UPLOAD_REGION].n,
             R.upload_totals[UPLOAD_REGION].ms, R.textures_reused);
    host_log("perf-detail", "upload cost split (whole and region): row conversion %.0f ms, alpha scan %.0f ms, "
             "mipmap build %.0f ms, UpdateSubresource %.0f ms in %llu calls (%.1f us each), change detection hash "
             "%.0f ms | uploads skipped because the rows, palette and key were what the GPU already holds: %llu "
             "(%.1f M texels)", R.upload_convert_ms, R.upload_alpha_ms, R.upload_build_ms, R.upload_update_ms,
             R.upload_update_calls, R.upload_update_calls ? 1000.0 * R.upload_update_ms / (double)R.upload_update_calls : 0.0,
             R.upload_hash_ms, R.uploads_identical, R.uploads_identical_texels / 1e6);
    host_log("renderer", "texture_memory %.1f MB (%llu textures with generated mipmaps, %llu of them dynamic: level 0 "
             "only; %.1f M mip texels built in %.0f ms)", R.texture_memory / (1024.0 * 1024.0), R.textures_mipped,
             R.textures_dynamic, R.mip_texels / 1e6, R.mip_ms);
    host_log("renderer", "texture arrays: %u pages of %u to %u slices by texture size (peak %u); draws that joined a "
             "batch with another texture %llu", R.pool_pages, POOL_SLICES, POOL_MAX_SLICES, R.pool_pages_peak,
             R.texture_joins);
    log_pool_classes();
    log_address_space();
    host_log("renderer", "depth_buffer_active = %s", R.depth_active ? "true" : "false");
    host_log("renderer", "render-target readbacks %llu, CPU overlays %llu, clears %llu", R.readbacks, R.overlays, R.clears);
    host_log("renderer", "frozen gameplay picture behind the menus: drawn on the GPU %llu times, uploaded %llu times",
             R.still_draws, R.still_uploads);
    host_log("renderer", "SelfMod entries during hardware frames: %.1f per frame",
             R.frames_hw ? (double)R.selfmod_hw / (double)R.frames_hw : 0.0);
}

static void log_state_classes(void) {
    static const char* const blends[] = { "?", "ZERO", "ONE", "SRCCOLOR", "INVSRCCOLOR", "SRCALPHA", "INVSRCALPHA",
                                          "DESTALPHA", "INVDESTALPHA", "DESTCOLOR", "INVDESTCOLOR", "SRCALPHASAT",
                                          "BOTHSRCALPHA", "BOTHINVSRCALPHA", "?", "?" };
    if (!R.class_count) return;
    host_log("d3d", "draw state classes (blended ones are the water/glass candidates):");
    for (unsigned i = 0; i < R.class_count; i++) {
        uint32_t k = R.classes[i].key;
        char blend[48];
        if (k & 0xFF) _snprintf(blend, sizeof blend - 1, "blend %s/%s", blends[(k >> 4) & 0xF], blends[k & 0xF]);
        else strcpy(blend, "opaque");
        blend[sizeof blend - 1] = 0;
        uint32_t fmt = (k >> 16) & 0xF;
        host_log("d3d", "  %-30s tex %-8s tmb %u%s%s%s%s z %s%s func %u: %llu draws, %llu triangles", blend,
                 fmt == STATE_TEX_NONE ? "none" : fmt == STATE_TEX_UNUSABLE ? "unusable" : d3dt_format_name((int)fmt),
                 (k >> 12) & 0xF, (k & (1u << 8)) ? " alphatest" : "",
                 (k & (1u << 9)) ? " fog" : "", (k & (1u << 10)) ? " specular" : "", (k & (1u << 11)) ? " flat" : "",
                 (k & (1u << 20)) ? "on" : "off", (k & (1u << 21)) ? "+write" : "", (k >> 22) & 0xF, R.classes[i].draws,
                 R.classes[i].triangles);
    }
}

static const readback_caller_t* top_caller(const perf_window_t* p) {
    const readback_caller_t* top = NULL;
    for (int i = 0; i < MAX_READBACK_CALLERS; i++)
        if (p->callers[i].count && (!top || p->callers[i].ms > top->ms)) top = &p->callers[i];
    return top;
}

static void log_readback_detail(const perf_window_t* p, const char* when) {
    char line[512];
    int n = 0;
    unsigned long long count = 0;
    double ms = 0.0;
    const readback_caller_t* top = top_caller(p);
    for (int r = 0; r < READBACK_REASON_COUNT; r++) {
        count += p->readback_n[r];
        ms += p->readback_ms[r];
        if (p->readback_n[r])
            n += _snprintf(line + n, sizeof line - 1 - n, "%s%s %llu", n ? ", " : "",
                           readback_reason_name((readback_reason_t)r) + 9, p->readback_n[r]);
    }
    line[sizeof line - 1] = 0;
    if (!count && !p->synthesized && !p->no_read_accesses && !p->front_copies && !p->composites && !p->deferred_locks)
        return;
    if (top)
        host_log("perf", "%s: readbacks %llu | %.1f MB | %.1f ms | top sub_%08X (%s %llu, %.1f ms) | %s | not read: "
                 "write-only %llu, clears recreated %llu, front copies %llu | Locks waiting for a touch %llu: "
                 "untouched %llu, touched %llu", when, count, p->readback_bytes / (1024.0 * 1024.0), ms, top->caller,
                 readback_reason_name(top->reason) + 9, top->count, top->ms, n ? line : "none", p->no_read_accesses,
                 p->synthesized, p->front_copies, p->deferred_locks, p->deferred_untouched, p->deferred_touched);
    else
        host_log("perf", "%s: readbacks 0 | not read: write-only %llu, clears recreated %llu, front copies %llu | Locks "
                 "waiting for a touch %llu: untouched %llu, touched %llu", when, p->no_read_accesses, p->synthesized,
                 p->front_copies, p->deferred_locks, p->deferred_untouched, p->deferred_touched);
}

/* What hardware frames are made of: Direct3D draws versus pixels the CPU wrote into the target. */
static void log_hybrid(const perf_window_t* p, const char* when) {
    double frames = p->frames ? (double)p->frames : 1.0;
    if (!p->draws && !p->target_accesses) return;
    host_log("perf", "%s per frame: D3D draws %.1f, triangles %.0f (terrain %.0f) | CPU accesses to the target %.2f, "
             "CPU pixels composited %.0f (black %.0f) in %.2f composites, full CPU pictures uploaded %llu | CPU polygons "
             "%.1f in %.2f Locks (%.2f taken over from a waiting Lock), box readbacks %.2f (%.0f px) | FlushBatch Locks "
             "skipped %.2f | CPU copy pixels filled %.0f, compared %.0f | text boxes %.1f | texture write-watch reads "
             "%.1f | draws joined across textures %.1f", when,
             p->draws / frames, p->triangles / frames, p->terrain_triangles / frames, p->target_accesses / frames,
             p->composited_pixels / frames,
             p->composited_black / frames, p->composites / frames, p->uploads, p->cpu_polygons / frames,
             p->cpu_polygon_locks / frames, p->cpu_polygon_adopted / frames, p->cpu_polygon_readbacks / frames,
             p->cpu_polygon_readback_pixels / frames, p->inert_locks / frames, p->filled_pixels / frames,
             p->scanned_pixels / frames, p->text_boxes / frames, p->watch_reads / frames, p->texture_joins / frames);
}

static void accumulate(perf_window_t* total, const perf_window_t* p) {
    for (int i = 0; i < PERF_COUNT; i++) {
        total->ms[i] += p->ms[i];
        total->count[i] += p->count[i];
    }
    for (int r = 0; r < READBACK_REASON_COUNT; r++) {
        total->readback_n[r] += p->readback_n[r];
        total->readback_ms[r] += p->readback_ms[r];
    }
    total->readback_bytes += p->readback_bytes;
    total->frames += p->frames;
    total->no_read_accesses += p->no_read_accesses;
    total->synthesized += p->synthesized;
    total->front_copies += p->front_copies;
    total->draws += p->draws;
    total->triangles += p->triangles;
    total->terrain_triangles += p->terrain_triangles;
    total->target_accesses += p->target_accesses;
    total->composites += p->composites;
    total->composited_pixels += p->composited_pixels;
    total->composited_black += p->composited_black;
    total->uploads += p->uploads;
    total->cpu_polygons += p->cpu_polygons;
    total->cpu_polygon_locks += p->cpu_polygon_locks;
    total->cpu_polygon_readbacks += p->cpu_polygon_readbacks;
    total->cpu_polygon_readback_pixels += p->cpu_polygon_readback_pixels;
    total->cpu_polygon_adopted += p->cpu_polygon_adopted;
    total->inert_locks += p->inert_locks;
    total->filled_pixels += p->filled_pixels;
    total->scanned_pixels += p->scanned_pixels;
    total->text_boxes += p->text_boxes;
    total->watch_reads += p->watch_reads;
    total->texture_joins += p->texture_joins;
    total->deferred_locks += p->deferred_locks;
    total->deferred_untouched += p->deferred_untouched;
    total->deferred_touched += p->deferred_touched;
    for (int i = 0; i < MAX_READBACK_CALLERS; i++) {
        const readback_caller_t* c = &p->callers[i];
        readback_caller_t* slot = c->count ? caller_slot(total->callers, c->caller, c->reason) : NULL;
        if (!slot) continue;
        slot->count += c->count;
        slot->bytes += c->bytes;
        slot->ms += c->ms;
    }
}

static void log_uploads(unsigned long long frames) {
    static const char* const kinds[3] = { "first", "whole with mipmaps", "level-0 regions" };
    unsigned long long loads, unchanged, texels, changed;
    double f = frames ? (double)frames : 1.0;
    char line[400];
    int n = 0;
    for (int k = 0; k < 3; k++)
        n += _snprintf(line + n, sizeof line - 1 - n, "%s%s %.1f (%.0f texels, %.2f ms)", k ? ", " : "", kinds[k],
                       R.uploads_by[k].n / f, R.uploads_by[k].texels / f, R.uploads_by[k].ms / f);
    line[sizeof line - 1] = 0;
    d3d_objects_load_counts(&loads, &unchanged, &texels, &changed);
    host_log("textures", "last 5 s per frame: uploads %s; Loads %.1f (unchanged %.1f), texels changed %.0f of %.0f, "
             "dynamic textures so far %llu", line, loads / f, unchanged / f, changed / f, texels / f, R.textures_dynamic);
    memset(R.uploads_by, 0, sizeof R.uploads_by);
}

static void log_perf_window(const perf_window_t* p, double seconds) {
    double frames = p->frames ? (double)p->frames : 1.0, host = 0.0;
    double frame_ms = seconds * 1000.0 / frames;
    for (int i = 0; i < PERF_COUNT; i++) host += p->ms[i];
    host_log("perf", "%s | FPS %.1f | frame %.1f ms | guest %.1f | translate %.2f | draws %.2f | uploads %.2f | "
             "readbacks %.2f | overlays %.2f | present %.2f ms per frame", d3dr_name(), p->frames / seconds, frame_ms,
             frame_ms - host / frames > 0.0 ? frame_ms - host / frames : 0.0, p->ms[PERF_TRANSLATE] / frames,
             p->ms[PERF_DRAW] / frames, p->ms[PERF_UPLOAD] / frames, p->ms[PERF_READBACK] / frames,
             p->ms[PERF_OVERLAY] / frames, p->ms[PERF_PRESENT] / frames);
    if (!R.hardware) return;
    log_readback_detail(p, "last 5 s");
    log_hybrid(p, "last 5 s");
    if (R.textures_created_window || R.textures_released_window || R.textures_parked_window ||
        R.textures_reused_window)
        host_log("textures", "last 5 s: D3D11 textures created %u, released %u, parked %u, reused %u (no upload, no "
                 "mipmaps); alive %u (peak %u), %.1f MB with their mipmaps, of them parked %u (%.1f MB), on game "
                 "device #%u", R.textures_created_window, R.textures_released_window, R.textures_parked_window,
                 R.textures_reused_window, R.textures_alive, R.textures_peak, R.texture_memory / 1048576.0,
                 s_parked_count, s_parked_bytes / 1048576.0, R.devices);
    log_uploads(p->frames);
}

static void end_perf_window(double seconds) {
    perf_window_t* p = &R.perf;
    if (R.hardware) age_parked(now_seconds());
    if (host_perf_logging()) {
        log_perf_window(p, seconds);
        guest_profile_window();
    }
    R.textures_created_window = R.textures_released_window = 0;
    R.textures_parked_window = R.textures_reused_window = 0;
    memset(R.uploads_by, 0, sizeof R.uploads_by);
    sample_address_space();
    accumulate(&R.total, p);
    memset(p, 0, sizeof *p);
}

static double cumulative_ms(int category) { return R.total.ms[category] + R.perf.ms[category]; }

/* The physics stages' share of this frame, from the guest samples since the last frame. */
static double frame_physics_ms(const unsigned* samples, unsigned slots, double* per_slot) {
    double total = 0.0;
    for (unsigned i = 0; i < slots; i++) {
        double ms = guest_profile_slot_physics(i) ? (samples[i] - R.detail.prev_samples[i]) * guest_profile_sample_ms() : 0.0;
        if (per_slot) per_slot[i] = ms;
        total += ms;
    }
    return total;
}

static double section_delta(perf_section_t section) {
    return perf_section_total_ms(section) - R.detail.prev_sections[section];
}

static void append_text(char* out, size_t size, const char* fmt, ...) {
    size_t n = strlen(out);
    va_list args;
    if (n + 1 >= size) return;
    va_start(args, fmt);
    if (_vsnprintf(out + n, size - 1 - n, fmt, args) < 0) out[size - 1] = 0;
    va_end(args);
}

/* A slow gameplay frame, from counters that only grow and the physics hooks' counts of this frame. */
static void log_slow_frame(double frame_ms) {
    const physics_counts_t* pc = &R.detail.physics;
    unsigned samples[GUEST_PROFILE_MAX_SLOTS], slots = guest_profile_slots(), order[PHYSICS_BOXES], shown = 0;
    double delta[PERF_COUNT], per_slot[GUEST_PROFILE_MAX_SLOTS], physics;
    char stages[400] = "", boxes[400] = "";
    for (int i = 0; i < PERF_COUNT; i++) delta[i] = cumulative_ms(i) - R.detail.prev_ms[i];
    if (slots > GUEST_PROFILE_MAX_SLOTS) slots = GUEST_PROFILE_MAX_SLOTS;
    guest_profile_snapshot(samples);
    physics = frame_physics_ms(samples, slots, per_slot);
    for (unsigned i = 0; i < slots; i++)
        if (per_slot[i] > 0.0) append_text(stages, sizeof stages, "%s%s %.0f", stages[0] ? ", " : "", guest_profile_slot_name(i) + 9, per_slot[i]);
    for (unsigned i = 0; i < PHYSICS_BOXES; i++) order[i] = i;
    for (unsigned a = 0; a < PHYSICS_BOXES; a++)
        for (unsigned b = a + 1; b < PHYSICS_BOXES; b++)
            if (pc->box_sub_pairs[order[b]] + pc->box_kills[order[b]] > pc->box_sub_pairs[order[a]] + pc->box_kills[order[a]]) {
                unsigned t = order[a];
                order[a] = order[b];
                order[b] = t;
            }
    for (unsigned a = 0; a < PHYSICS_BOXES && shown < 5; a++) {
        unsigned i = order[a];
        if (!pc->box_sub_pairs[i] && !pc->box_kills[i] && !pc->box_pairs[i]) break;
        append_text(boxes, sizeof boxes, "%sbox %u (%u sub-boxes, %s%s): pairs %u, sub-box pairs %u, velocity kills %u",
                    shown ? "; " : "", i, pc->box_sub_count[i], pc->box_movable[i] ? "movable" : "fixed",
                    pc->box_awake[i] ? ", awake" : "", pc->box_pairs[i], pc->box_sub_pairs[i], pc->box_kills[i]);
        shown++;
    }
    host_log("perf-detail", "slow-physics: frame %llu, %.1f ms | physics %.0f ms (2 ms samples: %s) | Anne's "
             "skeleton %.2f, dinosaurs' skeletons %.2f | CPU polygons %.2f, host translation %.2f, uploads %.2f, "
             "readbacks %.2f, CPU composite %.2f, present %.2f, SelfMod %.2f, ASSAO GPU (last) %.2f | boxes awake %u, "
             "active %u, broad-phase pairs %u, sub-box pairs %u, corner tests %u, velocity kills %u | busiest: %s",
             R.frames_hw, frame_ms, physics, stages[0] ? stages : "none", section_delta(PS_PHYSICS_HUMAN_IDOF),
             section_delta(PS_PHYSICS_ANIMAL_IDOF), section_delta(PS_CPU_POLYGONS), delta[PERF_TRANSLATE],
             delta[PERF_UPLOAD], delta[PERF_READBACK], delta[PERF_OVERLAY], delta[PERF_PRESENT],
             selfmod_total_ms() - R.detail.prev_selfmod, R.detail.assao_gpu_last, pc->awake, pc->active, pc->pairs,
             pc->sub_pairs, pc->corner_tests, pc->kills, boxes[0] ? boxes : "none");
}

static void snapshot_counters(void) {
    for (int i = 0; i < PERF_COUNT; i++) R.detail.prev_ms[i] = cumulative_ms(i);
    R.detail.prev_selfmod = selfmod_total_ms();
    R.detail.prev_selfmod_entries = selfmod_entries();
    for (int i = 0; i < PS_COUNT; i++) R.detail.prev_sections[i] = perf_section_total_ms((perf_section_t)i);
    R.detail.prev_water = R.detail.water_cpu.sum;
    R.detail.prev_rt_wait = d3d11rt_guest_wait_ms();
    guest_profile_snapshot(R.detail.prev_samples);
}

/* Where a gameplay-stable frame went; guest sections include the host work they call. With a render thread, Present
 * runs beside the guest thread: what the guest lost to it is its wait for a queue slot or an idle render thread. */
static void note_stable_breakdown(double frame_ms) {
    const int threaded = d3d11rt_threaded();
    const double rt_wait = threaded ? d3d11rt_guest_wait_ms() - R.detail.prev_rt_wait : 0.0;
    double host = 0.0, selfmod = selfmod_total_ms() - R.detail.prev_selfmod, per_slot[GUEST_PROFILE_MAX_SLOTS];
    unsigned samples[GUEST_PROFILE_MAX_SLOTS], slots = guest_profile_slots();
    if (slots > GUEST_PROFILE_MAX_SLOTS) slots = GUEST_PROFILE_MAX_SLOTS;
    guest_profile_snapshot(samples);
    perf_stat_add(&R.detail.stable_physics, frame_physics_ms(samples, slots, per_slot));
    for (unsigned i = 0; i < slots; i++) R.detail.stable_physics_slot[i] += per_slot[i];
    R.detail.stable_pairs += R.detail.physics.pairs;
    R.detail.stable_sub_pairs += R.detail.physics.sub_pairs;
    R.detail.stable_kills += R.detail.physics.kills;
    R.detail.stable_awake += R.detail.physics.awake;
    for (int i = 0; i < PERF_COUNT; i++) {
        double d = cumulative_ms(i) - R.detail.prev_ms[i];
        if (!(threaded && i == PERF_PRESENT)) host += d;
        perf_stat_add(&R.detail.stable_host[i], d);
    }
    host += rt_wait;
    if (threaded) {
        perf_stat_add(&R.detail.stable_rt_wait, rt_wait);
        R.detail.stable_threaded++;
    }
    perf_stat_add(&R.detail.stable_selfmod, selfmod);
    for (int i = 0; i < PS_COUNT; i++)
        perf_stat_add(&R.detail.stable_section[i], perf_section_total_ms((perf_section_t)i) - R.detail.prev_sections[i]);
    perf_stat_add(&R.detail.stable_rest, frame_ms - host - selfmod > 0.0 ? frame_ms - host - selfmod : 0.0);
}

static void log_breakdown_row(const char* name, const perf_stat_t* s) {
    host_log("perf-detail", "  %-58s average %6.2f ms | p95 %6.2f ms", name, perf_stat_mean(s), perf_stat_percentile(s, 0.95));
}

/* What the D3D calls cost in D3D11 batches, over the whole session. */
static const char* render_state_name(int state) {
    switch (state) {
    case D3DRENDERSTATE_ZENABLE: return "ZENABLE";
    case D3DRENDERSTATE_SHADEMODE: return "SHADEMODE";
    case D3DRENDERSTATE_ZWRITEENABLE: return "ZWRITEENABLE";
    case D3DRENDERSTATE_ALPHATESTENABLE: return "ALPHATESTENABLE";
    case D3DRENDERSTATE_SRCBLEND: return "SRCBLEND";
    case D3DRENDERSTATE_DESTBLEND: return "DESTBLEND";
    case D3DRENDERSTATE_TEXTUREMAPBLEND: return "TEXTUREMAPBLEND";
    case D3DRENDERSTATE_CULLMODE: return "CULLMODE";
    case D3DRENDERSTATE_ZFUNC: return "ZFUNC";
    case D3DRENDERSTATE_ALPHAREF: return "ALPHAREF";
    case D3DRENDERSTATE_ALPHAFUNC: return "ALPHAFUNC";
    case D3DRENDERSTATE_ALPHABLENDENABLE: return "ALPHABLENDENABLE";
    case D3DRENDERSTATE_FOGENABLE: return "FOGENABLE";
    case D3DRENDERSTATE_SPECULARENABLE: return "SPECULARENABLE";
    case D3DRENDERSTATE_FOGCOLOR: return "FOGCOLOR";
    case D3DRENDERSTATE_COLORKEYENABLE: return "COLORKEYENABLE";
    default: return "other";
    }
}

static void log_batch_breakdown(void) {
    static const char* const causes[FLUSH_CAUSES] = { "render state", "texture stage state", "viewport", "device",
                                                      "primitive type", "water/sky effect", "16 texture arrays full",
                                                      "sky draw", "CPU access (Lock/GetDC/readback)",
                                                      "GPU target sync (CPU composite)", "Clear", "EndScene",
                                                      "texture upload/release", "frame end (flip, still picture)",
                                                      "surface/device change" };
    char line[1100] = "", states[900] = "";
    unsigned long long early = 0, frames = R.frames_hw ? R.frames_hw : 1;
    int used[D3D_RENDER_STATES] = { 0 };
    for (int i = 0; i < FLUSH_CAUSES; i++) {
        early += R.detail.flushes_by[i];
        append_text(line, sizeof line, "%s%s %.1f", i ? ", " : "", causes[i], R.detail.flushes_by[i] / (double)frames);
    }
    for (int k = 0; k < 6; k++) {
        int best = -1;
        for (int i = 0; i < D3D_RENDER_STATES; i++)
            if (R.detail.flushes_by_state[i] && !used[i] && (best < 0 || R.detail.flushes_by_state[i] > R.detail.flushes_by_state[best]))
                best = i;
        if (best < 0) break;
        used[best] = 1;
        append_text(states, sizeof states, "%s%d %s %.1f (new value 0: %.1f, 1: %.1f, other: %.1f)", k ? ", " : "", best,
                    render_state_name(best), R.detail.flushes_by_state[best] / (double)frames,
                    R.detail.flush_state_value[best][0] / (double)frames,
                    R.detail.flush_state_value[best][1] / (double)frames,
                    R.detail.flush_state_value[best][2] / (double)frames);
    }
    host_log("perf-detail", "D3D batches per hardware frame: DrawPrimitive calls %.0f, D3D11 draws %.0f "
             "(%.1f calls each) | real state changes: render %.0f, stage %.1f, viewport %.1f | render state changes that "
             "kept the open batch %.1f | batches ended by: %s; other (unclassified) %.1f | render states "
             "ending most batches (D3DRENDERSTATE number, per frame): %s | CPU composites %.1f per frame, %.2f boxes "
             "each, %.1f boxes per frame sent raw", R.detail.draw_primitive_calls / (double)frames,
             R.draw_calls / (double)frames,
             R.draw_calls ? (double)R.detail.draw_primitive_calls / (double)R.draw_calls : 0.0,
             R.detail.state_changes[D3DR_CHANGE_RENDER] / (double)frames,
             R.detail.state_changes[D3DR_CHANGE_STAGE] / (double)frames,
             R.detail.state_changes[D3DR_CHANGE_VIEWPORT] / (double)frames, R.detail.batches_kept / (double)frames, line,
             R.draw_calls > early ? (R.draw_calls - early) / (double)frames : 0.0, states[0] ? states : "none",
             R.detail.composite_calls / (double)frames,
             R.detail.composite_calls ? (double)R.detail.composite_boxes / (double)R.detail.composite_calls : 0.0,
             R.detail.raw_composites / (double)frames);
}

static void log_translate_split(void) {
    double frames = R.frames_hw ? (double)R.frames_hw : 1.0;
    const double* d = R.detail.draw_ms;
    host_log("perf-detail", "DrawPrimitive translation per hardware frame (%llu calls timed of %llu, scaled): "
             "total %.2f ms = uploads inside it %.2f + batch flushes, readbacks and CPU composites inside it %.2f + translation proper %.2f | stages "
             "(nested work included): texture lookup/format/effect %.2f, batch join and array slot %.2f, vertex and "
             "index append %.2f | batches ended by full texture arrays %.1f per frame", R.detail.draw_sampled,
             (unsigned long long)R.translate_calls, d[0] / frames, d[1] / frames, d[2] / frames,
             (d[0] - d[1] - d[2] > 0.0 ? d[0] - d[1] - d[2] : 0.0) / frames, d[3] / frames, d[4] / frames, d[5] / frames,
             R.detail.texture_array_full_batches / frames);
    if (s_seam_sampled)
        host_log("perf-detail", "DrawPrimitive seam around the translation (%llu draws timed): state comparison and bookkeeping before "
                 "%.0f ns, clearing after %.0f ns per draw; the translation itself %.0f ns per draw (stages above, nested uploads and flushes "
                 "included)", s_seam_sampled, s_seam_ms[0] * 1e6 / (double)s_seam_sampled, s_seam_ms[1] * 1e6 / (double)s_seam_sampled,
                 R.detail.draw_sampled ? d[0] * 1e6 / ((double)R.detail.draw_sampled * TRANSLATE_SAMPLE) : 0.0);
}

static void log_stable_breakdown(void) {
    static const char* const host_names[PERF_COUNT] = { "host translation (D3D calls into D3D11 state)",
                                                        "D3D11 submission (draws)", "texture uploads and mipmaps",
                                                        "render-target readbacks", "CPU composite (overlays)",
                                                        "present (includes the VSync wait)" };
    const int threaded = R.detail.stable_threaded * 2u > R.detail.stable_frames;
    if (!R.detail.stable_frames) return;
    host_log("perf-detail", "gameplay-stable frame breakdown (%llu frames%s):", R.detail.stable_frames,
             threaded ? ", render thread: Present is not guest thread time" : "");
    for (int i = 0; i < PS_COUNT; i++)
        log_breakdown_row(perf_section_name((perf_section_t)i), &R.detail.stable_section[i]);
    for (int i = 0; i < PERF_COUNT; i++)
        log_breakdown_row(threaded && i == PERF_PRESENT ? "present on the render thread (beside the guest thread)"
                                                        : host_names[i],
                          &R.detail.stable_host[i]);
    if (threaded) log_breakdown_row("guest thread waiting for the render thread", &R.detail.stable_rt_wait);
    log_breakdown_row("SelfMod native spans", &R.detail.stable_selfmod);
    log_breakdown_row("ASSAO GPU (per sample)", &R.detail.assao_gpu);
    log_breakdown_row("guest and everything else (physics, scene, culling...)", &R.detail.stable_rest);
    log_batch_breakdown();
    log_translate_split();
    {
        const perf_stat_t* p = &R.detail.stable_physics;
        double frames = (double)R.detail.stable_frames;
        char stages[700] = "";
        unsigned slots = guest_profile_slots();
        if (slots > GUEST_PROFILE_MAX_SLOTS) slots = GUEST_PROFILE_MAX_SLOTS;
        for (unsigned i = 0; i < slots; i++)
            if (guest_profile_slot_physics(i) && R.detail.stable_physics_slot[i] > 0.0)
                append_text(stages, sizeof stages, "%s%s %.2f", stages[0] ? ", " : "", guest_profile_slot_name(i) + 9,
                            R.detail.stable_physics_slot[i] / frames);
        host_log("perf-detail", "physics (gameplay-stable, from 2 ms guest samples): average %.2f ms | p95 "
                 "%.2f | p99 %.2f | max %.2f | ms per frame by stage: %s | per frame: broad-phase pairs %.1f, sub-box "
                 "pairs %.1f, velocity kills %.1f, boxes awake %.1f", perf_stat_mean(p), perf_stat_percentile(p, 0.95),
                 perf_stat_percentile(p, 0.99), p->max, stages[0] ? stages : "none", R.detail.stable_pairs / frames,
                 R.detail.stable_sub_pairs / frames, R.detail.stable_kills / frames, R.detail.stable_awake / frames);
    }
}

/* Gameplay frames only: menus, loading, a new device, a long stall (Alt-Tab, F11) and the 120 frames after one do not
 * count. */
static void note_frame_time(double ms) {
    int steady = R.hardware && gameplay_now() && ms < 250.0;
    physics_counts_take(&R.detail.physics);
    perf_stat_add(&R.detail.frame, ms);
    R.detail.all_frames++;
    if (R.devices != R.detail.device_seen || !steady) {
        R.detail.device_seen = R.devices;
        R.detail.stable_run = 0;
    } else if (R.detail.stable_run < 120) {
        R.detail.stable_run++;
    }
    if (R.detail.stable_run >= 120) {
        perf_stat_add(&R.detail.stable, ms);
        R.detail.stable_frames++;
        if (ms > 20.0) R.detail.slow[0]++;
        if (ms > 25.0) R.detail.slow[1]++;
        if (ms > 33.0) R.detail.slow[2]++;
        note_stable_breakdown(ms);
        if (ms > 25.0 && R.detail.slow_logged < 24 && guest_profile_running()) {
            R.detail.slow_logged++;
            log_slow_frame(ms);
        }
    }
    snapshot_counters();
}

/* Called for every presented frame, whichever renderer drew it. */
static void d3d11_be_frame_presented(double present_ms) {
    double now = now_seconds();
    R.perf.frames++;
    R.perf.ms[PERF_PRESENT] += present_ms;
    R.perf.count[PERF_PRESENT]++;
    perf_stat_add(&R.detail.present, present_ms);
    if (R.detail.last_present != 0.0) note_frame_time((now - R.detail.last_present) * 1000.0);
    R.detail.last_present = now;
    if (R.perf_start == 0.0) R.perf_start = now;
    if (now - R.perf_start >= PERF_INTERVAL) {
        end_perf_window(now - R.perf_start);
        R.perf_start = now;
    }
}

static void log_stat(const char* name, const perf_stat_t* s, double frames, double frame_ms) {
    double per_frame = s->sum / frames;
    if (!s->n) {
        host_log("perf-detail", "%s: no samples", name);
        return;
    }
    host_log("perf-detail", "%s: %llu samples | average %.3f ms | p50 %.2f | p95 %.2f | max %.2f | %.2f ms per frame "
             "(%.1f%% of the frame)", name, s->n, perf_stat_mean(s), perf_stat_percentile(s, 0.5),
             perf_stat_percentile(s, 0.95), s->max, per_frame, frame_ms > 0.0 ? 100.0 * per_frame / frame_ms : 0.0);
}

/* One block at exit for the 4K investigation; nothing is printed per frame. */
static void log_detail(void) {
    const perf_window_t* p = &R.total;
    double frames = p->frames ? (double)p->frames : 1.0, frame_sum = R.detail.frame.sum;
    double per_frame = frame_sum / (R.detail.frame.n ? (double)R.detail.frame.n : 1.0);
    if (!R.hardware || !R.detail.frame.n) return;
    host_log("perf-detail", "frames %llu | frame time average %.2f ms (%.1f FPS) | p50 %.2f | p95 %.2f | max %.2f",
             R.detail.frame.n, per_frame, per_frame > 0.0 ? 1000.0 / per_frame : 0.0,
             perf_stat_percentile(&R.detail.frame, 0.5), perf_stat_percentile(&R.detail.frame, 0.95), R.detail.frame.max);
    host_log("perf-detail", "per frame ms (share of the %.2f ms frame): translate %.2f (%.0f%%) | draws %.2f (%.0f%%) | "
             "uploads %.2f (%.0f%%) | readbacks %.2f (%.0f%%) | overlays %.2f (%.0f%%) | present%s %.2f (%.0f%%)",
             per_frame, p->ms[PERF_TRANSLATE] / frames, 100.0 * p->ms[PERF_TRANSLATE] / frames / per_frame,
             p->ms[PERF_DRAW] / frames, 100.0 * p->ms[PERF_DRAW] / frames / per_frame, p->ms[PERF_UPLOAD] / frames,
             100.0 * p->ms[PERF_UPLOAD] / frames / per_frame, p->ms[PERF_READBACK] / frames,
             100.0 * p->ms[PERF_READBACK] / frames / per_frame, p->ms[PERF_OVERLAY] / frames,
             100.0 * p->ms[PERF_OVERLAY] / frames / per_frame,
             R.detail.stable_threaded ? " (render thread, beside the guest thread)" : "", p->ms[PERF_PRESENT] / frames,
             100.0 * p->ms[PERF_PRESENT] / frames / per_frame);
    {
        const perf_stat_t* s = &R.detail.present;
        host_log("perf-detail", "Present (includes the VSync wait): average %.2f ms | p50 %.2f | p95 %.2f | max %.2f | "
                 "%.0f%% of the frame", perf_stat_mean(s), perf_stat_percentile(s, 0.5), perf_stat_percentile(s, 0.95),
                 s->max, per_frame > 0.0 ? 100.0 * perf_stat_mean(s) / per_frame : 0.0);
    }
    if (R.detail.poly_reads || R.detail.poly_reads_skipped) {
        double n = R.detail.poly_reads ? (double)R.detail.poly_reads : 1.0;
        host_log("perf-detail", "CPU polygon readbacks: %llu (%.1f per frame), skipped as store-only %llu | average box "
                 "%.0fx%.0f = %.0f px (%.0f KB) | GPU wait + pack + Map: average %.3f ms, p95 %.2f, total %.0f ms | "
                 "copy into the CPU buffer: average %.4f ms, total %.0f ms", R.detail.poly_reads,
                 R.detail.poly_reads / frames, R.detail.poly_reads_skipped, R.detail.poly_w / n, R.detail.poly_h / n,
                 R.detail.poly_pixels / n, R.detail.poly_pixels * 2.0 / n / 1024.0, perf_stat_mean(&R.detail.poly_map),
                 perf_stat_percentile(&R.detail.poly_map, 0.95), R.detail.poly_map.sum, perf_stat_mean(&R.detail.poly_fill),
                 R.detail.poly_fill.sum);
    }
    {
        const perf_stat_t* s = &R.detail.stable;
        double mean = perf_stat_mean(s);
        host_log("perf-detail", "gameplay-stable frames (gameplay only, 120 frames after a device change or stall "
                 "skipped): %llu of %llu | average %.2f ms (%.1f FPS) | p50 %.2f | p95 %.2f | p99 %.2f | max %.2f | "
                 "over 20 ms %llu, 25 ms %llu, 33 ms %llu", R.detail.stable_frames, R.detail.all_frames, mean,
                 mean > 0.0 ? 1000.0 / mean : 0.0, perf_stat_percentile(s, 0.5), perf_stat_percentile(s, 0.95),
                 perf_stat_percentile(s, 0.99), s->max, R.detail.slow[0], R.detail.slow[1], R.detail.slow[2]);
    }
    selfmod_report(frames, per_frame);
    for (int i = 0; i < PS_COUNT; i++)
        host_log("perf-detail", "%s: %llu calls, %.1f ms, %.2f ms per frame (%.1f%% of the frame)",
                 perf_section_name((perf_section_t)i), perf_section_calls((perf_section_t)i),
                 perf_section_total_ms((perf_section_t)i), perf_section_total_ms((perf_section_t)i) / frames,
                 100.0 * perf_section_total_ms((perf_section_t)i) / frames / per_frame);
    log_stat("ASSAO CPU submission", &R.detail.assao_cpu, frames, per_frame);
    log_stat("ASSAO GPU", &R.detail.assao_gpu, frames, per_frame);
    log_stat("water scene copy/resolve CPU submission", &R.detail.water_cpu, frames, per_frame);
    log_stable_breakdown();
    dd_methods_summary(R.frames_hw);
    host_log("perf-detail", "store-only polygon skips %llu, by Lock caller: bump colour-keyed linear %llu/%llu/%llu, "
             "perspective %llu/%llu/%llu | colour-keyed linear (sub_0056F400) %llu/%llu/%llu, perspective "
             "(sub_00571A30) %llu/%llu/%llu | lit texture (sub_00567A90, sub_005B5010, sub_005B3E10) %llu/%llu/%llu | colour-keyed lit CLUT (sub_005C1FE0, sub_005705D0, sub_005C0DE0) %llu/%llu/%llu, perspective (sub_00572560, sub_005C3E00, sub_005C4930) %llu/%llu/%llu | Gouraud texture "
             "(sub_00569A20, sub_005B6E30, sub_005B7960) %llu/%llu/%llu | "
             "polygons %llu", R.detail.poly_reads_skipped,
             R.detail.skipped_by_caller[0], R.detail.skipped_by_caller[1], R.detail.skipped_by_caller[2],
             R.detail.skipped_by_caller[3], R.detail.skipped_by_caller[4], R.detail.skipped_by_caller[5],
             R.detail.skipped_by_caller[6], R.detail.skipped_by_caller[7], R.detail.skipped_by_caller[8],
             R.detail.skipped_by_caller[9], R.detail.skipped_by_caller[10], R.detail.skipped_by_caller[11],
             R.detail.skipped_by_caller[12], R.detail.skipped_by_caller[13], R.detail.skipped_by_caller[14], R.detail.skipped_by_caller[15],
             R.detail.skipped_by_caller[19], R.detail.skipped_by_caller[20], R.detail.skipped_by_caller[21],
             R.detail.skipped_by_caller[22], R.detail.skipped_by_caller[23],
             R.detail.skipped_by_caller[16], R.detail.skipped_by_caller[17], R.detail.skipped_by_caller[18],
             p->cpu_polygons);
}

static void d3d11_be_summary(void) {
    unsigned long refused_render = 0, refused_stage = 0, failed = 0;
    d3d_objects_counts(&refused_render, &refused_stage, &failed);
    accumulate(&R.total, &R.perf);
    memset(&R.perf, 0, sizeof R.perf);
    if ((R.draw_calls || R.hardware) && host_perf_logging()) {
        log_metric_lines("summary at exit:");
        log_readback_detail(&R.total, "session");
        log_detail();
        log_hybrid(&R.total, "session");
        for (int i = 0; i < MAX_READBACK_CALLERS; i++)
            if (R.total.callers[i].count)
                host_log("perf", "readback caller sub_%08X %s: %llu, %.1f MB, %.1f ms", R.total.callers[i].caller,
                         readback_reason_name(R.total.callers[i].reason), R.total.callers[i].count,
                         R.total.callers[i].bytes / (1024.0 * 1024.0), R.total.callers[i].ms);
        log_state_classes();
        host_log_perf("video", "water refraction: %llu water batches, %llu scene copies (%llu of them MSAA resolves); "
                 "enhanced sky: %llu sky batches", R.fx.water_batches, R.fx.copies, R.fx.resolves, R.fx.sky_batches);
        if (fx_water_raw()->written) {
            const fx_shift_t* sh = fx_water_shifts();
            host_log_perf("video", "water refraction: largest wave difference %.4f (%llu of %llu texels moving); shift in pixels: average %.2f, "
                     "p95 %.2f, p99 %.2f, largest %.1f (wave %.3f at %.1f m)", fx_water_abs_max(), fx_water_raw()->nonzero,
                     fx_water_raw()->written, fx_shift_mean(sh), fx_shift_percentile(sh, 0.95), fx_shift_percentile(sh, 0.99), sh->max,
                     sh->max_wave, sh->max_rhw > 0.0 ? FX_WATER_RHW_METRE / sh->max_rhw : 0.0);
        }
        host_log_perf("d3d", "CPU pixels composited over the GPU target: gameplay %llu, menus/dialogs/videos %llu; black ones "
                 "over known non-black GPU pixels: gameplay %llu, menus %llu; black ones over a capture (GPU pixels "
                 "unknown): gameplay %llu, menus %llu", R.cpu_pixels[1], R.cpu_pixels[0], R.black_over_gpu[1],
                 R.black_over_gpu[0], R.black_over_unknown[1], R.black_over_unknown[0]);
    }
    if (R.draw_calls || R.hardware) {
        if (R.unknown_count) host_log("d3d", "unknown texture formats: %u (listed above when first drawn)", R.unknown_count);
        host_log("d3d", "textures changed without Lock/Unlock: %llu", R.untracked_writes);
    }
    engine_limits_summary(R.draw_calls);
    d3d11rt_summary();
    host_log("d3d", "unsupported_render_states %lu", refused_render);
    host_log("d3d", "unsupported_texture_stage_states %lu", refused_stage);
    host_log("d3d", "failed_d3d_calls %lu", failed);
}

static int d3d11_be_flip(dd_surface_t* front, int vsync) {
    d3dr_target_t* t = NULL;
    dd_device_t* d = front->device;
    unsigned long selfmod_now;
    unsigned acts;
    int exact;
    double now;
    if (!R.hardware) return 0;
    d3d11_be_level_loaded(jpt_session_world_generation());
    settle_deferred();
    for (dd_surface_t* m = front->next; m && m != front; m = m->next)
        if (m->target) t = m->target;
    if (!t || !t->device || !d || !d->window || !target_ready(t)) return 0;
    if (R.batch_dev == t->device) flush_for(FLUSH_FRAME);
    exact = t->sync.exact;
    acts = tsync_present(&t->sync);
    t->frame_started = 0;
    if (!tsync_presents_gpu(&t->sync)) {
        /* The CPU copy is the picture: DirectDraw presents the buffer this Flip brings to the front. */
        front->front_from_gpu = 0;
        t->water_active = 0;
        t->ao_scene = 0;
        return 0;
    }
    apply_sync(t, acts, NULL, READBACK_OTHER, exact);
    ID3D11ShaderResourceView* picture = compose_water(t);
    keep_last_frame(t, picture == t->water_output_srv ? t->water_output : t->single);
    R.ao.frame = ao_frame_for(t) ? t : NULL;
    present_view(d->window, picture, t->width, t->height, R.point_clamp, &d->gamma, vsync,
                 front->display_generation);
    R.ao.frame = NULL;
    t->ao_scene = 0;
    R.ao.marking = R.ao.level != JPT_AO_OFF && assao_ready();
    d->gamma_changed = 0;
    front->front_from_gpu = !(t->sync.valid & TSYNC_CPU);
    tsync_flipped(&t->sync);
    memset(&t->dirty, 0, sizeof t->dirty);
    t->dirty_captured = 0;
    selfmod_now = selfmod_entries();
    R.selfmod_hw += selfmod_now - R.selfmod_mark;
    R.selfmod_mark = selfmod_now;
    R.frames_hw++;
    now = now_seconds();
    if (!R.first_frame_logged) {
        R.first_frame_logged = 1;
        host_log("renderer", "first hardware frame presented: %llu draw calls, %llu triangles, %llu textures bound so far",
                 R.draw_calls, R.triangles, R.textures_bound);
    } else if (host_perf_logging() && now - R.last_summary >= SUMMARY_INTERVAL) {
        R.last_summary = now;
        log_metric_lines("summary:");
        log_state_classes();
    }
    return 1;
}

void d3dr_present_dib(HWND window, const BYTE* bits, LONG pitch, const RECT* source, const DDPIXELFORMAT* format,
                      const DDGAMMARAMP* gamma, int vsync, unsigned generation) {
    UINT w = (UINT)(source->right - source->left), h = (UINT)(source->bottom - source->top), out_w, out_h;
    unsigned long selfmod_now = selfmod_entries();
    if (!ensure_device() || format->dwRGBBitCount != 16 || !w || !h) return;
    R.selfmod_mark = selfmod_now;
    if (video_hd_playing()) d3d11rt_acquire(JPT_RQ_BARRIER_EXTERNAL);
    if (video_hd_present(window, bits, pitch, source, format->dwRBitMask == 0xF800, (const uint16_t*)gamma)) {
        R.bound.valid = 0;
        return;
    }
    if (!R.screen || R.screen_w != w || R.screen_h != h) {
        SAFE_RELEASE(R.screen_srv);
        SAFE_RELEASE(R.screen);
        free(R.screen_scratch);
        R.screen_scratch = (uint32_t*)malloc((size_t)w * h * 4);
        R.screen = make_texture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
                                D3D11_CPU_ACCESS_WRITE, 1, 0);
        if (!R.screen || !R.screen_scratch ||
            FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.screen, NULL, &R.screen_srv))) {
            SAFE_RELEASE(R.screen);
            return;
        }
        R.screen_w = w;
        R.screen_h = h;
    }
    for (UINT y = 0; y < h; y++) {
        const WORD* in = (const WORD*)(bits + (size_t)(source->top + (LONG)y) * pitch) + source->left;
        uint32_t* out = R.screen_scratch + (size_t)y * w;
        if (format->dwRBitMask == 0xF800)
            for (UINT x = 0; x < w; x++) out[x] = R.rgb565_table[in[x]];
        else
            d3dt_convert_row(D3DT_FMT_XRGB1555, in, out, w, 0, 0, 0);
    }
    upload_picture(R.screen, R.screen_scratch, w, h);
#ifdef JPT_NATIVE32
    int loading_w, loading_h;
    if (loading_hd_fullscreen_layer(&loading_w, &loading_h)) {
        out_w = (UINT)loading_w;
        out_h = (UINT)loading_h;
    } else
#endif
    choose_size(w, h, &out_w, &out_h);
    R.subtitle.pending = video_subtitles_for_screen((int)w, (int)h, (int)out_w, (int)out_h);
    if (present_view(window, R.screen_srv, out_w, out_h, R.linear_clamp, gamma, vsync, generation)) R.frames_dib++;
    R.subtitle.pending = NULL;
}

static void configure_shader_cache(const jpt_win_renderer_cfg_t* cfg) {
    R.shader_cache[0] = 0;
    if (cfg->shader_cache && cfg->cache_dir && cfg->cache_dir[0])
        _snprintf(R.shader_cache, sizeof R.shader_cache - 1, "%s\\d3d11_shaders.cache", cfg->cache_dir);
}

static void d3d11_be_configure_hw(const jpt_win_renderer_cfg_t* cfg) {
    if (!cfg) return;
    d3d11_be_configure_raw(1, cfg->box_w, cfg->box_h, cfg->filter, cfg->anisotropy, cfg->msaa);
    d3d11rt_configure(cfg->threaded, cfg->frame_queue, cfg->threaded_needs_driver_lists);
    d3d11_present_set_low_latency(cfg->low_latency);
    configure_shader_cache(cfg);
}

static void d3d11_be_configure_sw(const jpt_win_renderer_cfg_t* cfg) {
    if (!cfg) return;
    d3d11_be_configure_raw(0, cfg->box_w, cfg->box_h, cfg->filter, cfg->anisotropy, cfg->msaa);
    d3d11rt_configure(0, 1, 0);
    d3d11_present_set_low_latency(cfg->low_latency);
    configure_shader_cache(cfg);
}

static int d3d11_be_startup_hw(void) {
    R.requested = 1;
    if (!d3d11_be_startup()) return 0;
    return R.hardware ? 1 : 0;
}

static int upload_terrain_mesh(const jpt_terrain_mesh_t* m) {
    D3D11_BUFFER_DESC bd;
    D3D11_SUBRESOURCE_DATA data;
    if (!R.dev || !R.terrain.vs || !m || !m->points || !m->indices || !m->point_count || !m->index_count ||
        m->point_count > 0x1000000u || m->index_count > 0x4000000u)
        return 0;
    release_terrain_mesh();
    memset(&bd, 0, sizeof bd);
    memset(&data, 0, sizeof data);
    bd.Usage = D3D11_USAGE_IMMUTABLE;
    bd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    bd.ByteWidth = m->point_count * 3u * (UINT)sizeof(float);
    data.pSysMem = m->points;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, &data, &R.terrain.vb))) return 0;
    bd.BindFlags = D3D11_BIND_INDEX_BUFFER;
    bd.ByteWidth = m->index_count * (UINT)sizeof(uint32_t);
    data.pSysMem = m->indices;
    if (FAILED(ID3D11Device_CreateBuffer(R.dev, &bd, &data, &R.terrain.ib))) {
        release_terrain_mesh();
        return 0;
    }
    R.terrain.serial = m->serial;
    R.terrain.index_count = m->index_count;
    R.terrain.bytes = (size_t)m->point_count * 12u + (size_t)m->index_count * 4u;
    host_log("d3d11", "terrain mesh in GPU buffers: %u points, %u triangles, %zu KB", m->point_count, m->index_count / 3u,
             R.terrain.bytes / 1024u);
    return 1;
}

static void store_shade_fog(const float* tables, const float* params, uint32_t count) {
    const uint32_t most = (uint32_t)(sizeof R.shade.fog_tables / sizeof R.shade.fog_tables[0]);
    int changed = 0;
    if (count > most) count = most;
    /* The host can reuse a slot for another level's table, so the contents decide, not the count. */
    for (uint32_t slot = 0; slot < count; ++slot) {
        const float* table = tables + (size_t)slot * 1024u;
        const float* param = params + (size_t)slot * 4u;
        if (slot >= R.shade.fog_count ||
            memcmp(R.shade.fog_tables[slot], table, sizeof R.shade.fog_tables[slot]) ||
            memcmp(R.shade.constants.fog_params[slot], param, sizeof R.shade.constants.fog_params[slot])) {
            memcpy(R.shade.fog_tables[slot], table, sizeof R.shade.fog_tables[slot]);
            memcpy(R.shade.constants.fog_params[slot], param, sizeof R.shade.constants.fog_params[slot]);
            changed = 1;
        }
    }
    if (R.shade.fog_count != count) changed = 1;
    if (changed) {
        R.shade.fog_count = count;
        R.shade.fog_uploaded = UINT32_MAX;
    }
}

static void terrain_mat_release(void) {
    SAFE_RELEASE(R.terrain_mat.map_srv);
    SAFE_RELEASE(R.terrain_mat.indices_srv);
    SAFE_RELEASE(R.terrain_mat.tris_srv);
    SAFE_RELEASE(R.terrain_mat.materials_srv);
    SAFE_RELEASE(R.terrain_mat.base_srv);
    SAFE_RELEASE(R.terrain_mat.light_srv);
    SAFE_RELEASE(R.terrain_mat.map);
    SAFE_RELEASE(R.terrain_mat.indices);
    SAFE_RELEASE(R.terrain_mat.tris);
    SAFE_RELEASE(R.terrain_mat.materials);
    SAFE_RELEASE(R.terrain_mat.base);
    SAFE_RELEASE(R.terrain_mat.light);
    SAFE_RELEASE(R.terrain_mat.cb);
    memset(&R.terrain_mat, 0, sizeof R.terrain_mat);
}

static ID3D11ShaderResourceView* terrain_mat_view(ID3D11Texture2D* tex, DXGI_FORMAT format, UINT levels, UINT layers, int array) {
    D3D11_SHADER_RESOURCE_VIEW_DESC desc;
    ID3D11ShaderResourceView* srv = NULL;
    memset(&desc, 0, sizeof desc);
    desc.Format = format;
    if (array) {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
        desc.Texture2DArray.MipLevels = levels;
        desc.Texture2DArray.ArraySize = layers;
    } else {
        desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        desc.Texture2D.MipLevels = levels;
    }
    if (FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)tex, &desc, &srv))) return NULL;
    return srv;
}

static int terrain_mat_texture(ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, UINT w, UINT h, DXGI_FORMAT format,
                               UINT levels, UINT layers, const void* texels, UINT row_pitch, int array) {
    *tex = array ? make_array(w, h, levels, layers) : make_texture(w, h, format, 1, D3D11_USAGE_DEFAULT,
                                                                        D3D11_BIND_SHADER_RESOURCE, 0, levels, 0);
    if (!*tex || !(*srv = terrain_mat_view(*tex, format, levels, layers, array))) return 0;
    if (texels) d3d11rt_update_subresource((ID3D11Resource*)*tex, 0, NULL, texels, row_pitch, 0, D3D11RT_DATA_TEXTURE);
    return 1;
}

static void terrain_mat_constants(const jpt_terrain_materials_t* m) {
    float c[12][4];
    memset(c, 0, sizeof c);
    c[0][0] = m->min_x;
    c[0][1] = m->min_y;
    c[0][2] = 1.0f / (m->cell * (float)m->side);
    c[0][3] = (float)m->bin_side * c[0][2];
    c[1][0] = m->base_uv[0];
    c[1][1] = m->base_uv[2];
    c[1][2] = m->base_uv[1];
    c[1][3] = m->base_uv[3];
    c[2][0] = (float)m->bin_side - 1.0f;
    c[2][1] = m->base ? 1.0f : 0.0f;
    memcpy(c + 3, m->light_rows, sizeof m->light_rows);
    update_constants(R.terrain_mat.cb, c, sizeof c);
}

static int terrain_mat_ready(const jpt_terrain_materials_t* m) {
    if (!m || !m->map || !m->indices || !m->bin_side || !m->index_rows || !m->affine || !m->light || !m->side || !m->triangles) return 0;
    if (!R.dev || !R.ps[D3D11_SHADER_PS_TERRAIN_MATERIAL] || !R.ps[D3D11_SHADER_PS_TERRAIN_MATERIAL_AO] ||
        !R.terrain_wrap || !R.terrain_clamp)
        return 0;
    if (R.terrain_mat.ready && R.terrain_mat.serial == m->serial && R.terrain_mat.side == m->side) {
        if (R.terrain_mat.revision == m->revision) return 1;
        if (R.batch_dev) flush_for(FLUSH_TEXTURE);
        if (m->dirty[2] > m->dirty[0] && m->dirty[3] > m->dirty[1]) {
            D3D11_BOX box;
            const UINT stride = 2u * m->side;
            const uint8_t* light = m->light + (size_t)m->dirty[1] * stride + (size_t)m->dirty[0] * 2u;
            box.left = m->dirty[0];
            box.top = m->dirty[1];
            box.front = 0;
            box.right = m->dirty[2] < m->side ? m->dirty[2] : m->side;
            box.bottom = m->dirty[3] < m->side ? m->dirty[3] : m->side;
            box.back = 1;
            d3d11rt_update_subresource((ID3D11Resource*)R.terrain_mat.light, 0, &box, light, stride, 0, D3D11RT_DATA_TEXTURE);
        }
        terrain_mat_constants(m);
        R.terrain_mat.revision = m->revision;
        if (m->uploaded) *m->uploaded = m->revision;
        return 1;
    }
    terrain_mat_release();
    if (R.batch_dev) flush_for(FLUSH_TEXTURE);
    if (!terrain_mat_texture(&R.terrain_mat.map, &R.terrain_mat.map_srv, m->bin_side + 1u, m->bin_side,
                             DXGI_FORMAT_R32_UINT, 1, 1, m->map, (m->bin_side + 1u) * 4u, 0) ||
        !terrain_mat_texture(&R.terrain_mat.indices, &R.terrain_mat.indices_srv, 1024, m->index_rows,
                             DXGI_FORMAT_R32_UINT, 1, 1, m->indices, 4096, 0) ||
        !terrain_mat_texture(&R.terrain_mat.tris, &R.terrain_mat.tris_srv, 4, m->triangles, DXGI_FORMAT_R32G32B32A32_FLOAT,
                             1, 1, m->affine, 4u * 4u * 4u, 0) ||
        !terrain_mat_texture(&R.terrain_mat.materials, &R.terrain_mat.materials_srv, m->material_side, m->material_side,
                             DXGI_FORMAT_B8G8R8A8_UNORM, m->material_levels, m->material_slices, NULL, 0, 1) ||
        !terrain_mat_texture(&R.terrain_mat.light, &R.terrain_mat.light_srv, m->side, m->side, DXGI_FORMAT_R8G8_UNORM, 1, 1,
                             m->light, m->side * 2u, 0))
        goto failed;
    if (m->base && m->base_side &&
        !terrain_mat_texture(&R.terrain_mat.base, &R.terrain_mat.base_srv, m->base_side, m->base_side,
                             DXGI_FORMAT_B8G8R8A8_UNORM, m->base_levels, 1, m->base, m->base_side * 4u, 0))
        goto failed;
    if (!R.terrain_mat.cb && !(R.terrain_mat.cb = make_buffer(12u * 4u * 4u, D3D11_BIND_CONSTANT_BUFFER))) goto failed;
    {
        const UINT levels = m->material_levels;
        size_t texels = 0, slice;
        for (UINT i = 0; i < levels; ++i) {
            const UINT w = m->material_side >> i ? m->material_side >> i : 1u;
            texels += (size_t)w * (size_t)w;
        }
        for (slice = 0; slice < m->material_slices; ++slice) {
            const uint32_t* chain = m->materials + slice * texels;
            uint32_t at = 0;
            for (UINT i = 0; i < levels; ++i) {
                const UINT w = m->material_side >> i ? m->material_side >> i : 1u;
                const UINT sub = i + (UINT)slice * levels;
                d3d11rt_update_subresource((ID3D11Resource*)R.terrain_mat.materials, sub, NULL, chain + at, w * 4u, 0,
                                           D3D11RT_DATA_TEXTURE);
                at += w * w;
            }
        }
        if (m->base && m->base_levels > 1) {
            /* make_array's chains upload level by level; the base came whole. */
            uint32_t at = (uint32_t)m->base_side * m->base_side;
            for (UINT i = 1; i < m->base_levels; ++i) {
                const UINT w = m->base_side >> i ? m->base_side >> i : 1u;
                d3d11rt_update_subresource((ID3D11Resource*)R.terrain_mat.base, i, NULL, m->base + at, w * 4u, 0,
                                           D3D11RT_DATA_TEXTURE);
                at += w * w;
            }
        }
    }
    terrain_mat_constants(m);
    R.terrain_mat.serial = m->serial;
    R.terrain_mat.side = m->side;
    R.terrain_mat.revision = m->revision;
    R.terrain_mat.ready = 1;
    if (m->uploaded) *m->uploaded = m->revision;
    host_log("d3d11", "terrain materials in GPU memory: %u triangles, %u materials of %u px, a %u grid",
             m->triangles, m->material_slices, m->material_side, m->side);
    return 1;
failed:
    terrain_mat_release();
    return 0;
}

/* The material pixel shader's bindings: the six views, the light rows and the sampler the light is read with. */
static void terrain_mat_bind(int mesh) {
    ID3D11ShaderResourceView* views[6];
    ID3D11PixelShader* ps;
    if (!R.terrain_mat.ready) return;
    ps = R.ps[(mesh ? D3D11_SHADER_PS_TERRAIN_MATERIAL_MESH : D3D11_SHADER_PS_TERRAIN_MATERIAL) + (R.ao.marking ? 1 : 0)];
    ID3D11DeviceContext_PSSetShader(RCTX, ps, NULL, 0);
    ID3D11DeviceContext_PSSetConstantBuffers(RCTX, 8, 1, &R.terrain_mat.cb);
    views[0] = R.terrain_mat.map_srv;
    views[1] = R.terrain_mat.indices_srv;
    views[2] = R.terrain_mat.tris_srv;
    views[3] = R.terrain_mat.materials_srv;
    views[4] = R.terrain_mat.base_srv;
    views[5] = R.terrain_mat.light_srv;
    ID3D11DeviceContext_PSSetShaderResources(RCTX, 25, 6, views);
    ID3D11DeviceContext_PSSetSamplers(RCTX, 5, 1, &R.linear_clamp);
    ID3D11DeviceContext_PSSetSamplers(RCTX, 6, 1, &R.terrain_wrap);
    ID3D11DeviceContext_PSSetSamplers(RCTX, 7, 1, &R.terrain_clamp);
    R.bound.ps = ps;
}

/* The guest's terrain fan with the world materials: its own pixel shader, the materials and light apart from it. */
static int draw_material_terrain(d3d_device_t* dev, const jpt_terrain_draw_t* d) {
    d3dr_target_t* t = dev->backend;
    const jpt_terrain_materials_t* m = d->materials;
    tl_vertex_t verts[128];
    uint32_t indices[3 * (128 - 2)];
    D3D11_VIEWPORT vp;
    D3D11_RECT sc;
    ID3D11SamplerState* samplers[D3D11_DEVICE_SAMPLER + 1];
    d3dt_draw_constants_t dc;
    UINT vb_offset, ib_offset, index_count;
    int has_depth, writes_depth;
    if (!t || !dev->in_scene || !target_ready(t) || !m || !d->fan || d->count < 3 || d->count > 128 ||
        draw_effect(dev) != EFFECT_NONE)
        return 0;
    if (!samplers_for(dev, samplers) || !terrain_mat_ready(m)) return 0;
    has_depth = dev->target->zbuffer != NULL;
    writes_depth = has_depth && dev->render[D3DRENDERSTATE_ZENABLE] != D3DZB_FALSE && dev->render[D3DRENDERSTATE_ZWRITEENABLE];
    if (R.ao.marking &&
        ao_overlay_draw(writes_depth, dev->render[D3DRENDERSTATE_ALPHABLENDENABLE], dev->render[D3DRENDERSTATE_SRCBLEND],
                        dev->render[D3DRENDERSTATE_DESTBLEND], 1, 0))
        return 0;
    for (UINT i = 0; i < d->count; ++i) {
        verts[i].x = d->fan[i].sx;
        verts[i].y = d->fan[i].sy;
        verts[i].z = d->fan[i].sz;
        verts[i].rhw = d->fan[i].rhw;
        verts[i].diffuse = d->fan[i].diffuse;
        verts[i].specular = d->fan[i].specular;
        if (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot < vertex_shade_fog.count && d->projection[4] > 0.0f &&
            d->fan[i].rhw > 0.0f) {
            const float depth = d->projection[4] / d->fan[i].rhw;
            verts[i].specular = (verts[i].specular & 0x00FFFFFFu) |
                                (uint32_t)vertex_shade_fog_alpha(depth, d->fog_slot) << 24;
        }
        verts[i].u = d->fan[i].tu;
        verts[i].v = d->fan[i].tv;
        verts[i].layer = 0;
    }
    index_count = d3dt_fan_indices(0, d->count, indices);
    count_flush(FLUSH_EFFECT);
    flush();
    if (!stream(&R.vb, &R.vb_size, &R.vb_pos, &R.vb_epoch, D3D11_BIND_VERTEX_BUFFER, verts,
                d->count * (UINT)sizeof(tl_vertex_t), &vb_offset) ||
        !stream(&R.ib, &R.ib_size, &R.ib_pos, &R.ib_epoch, D3D11_BIND_INDEX_BUFFER, indices,
                index_count * (UINT)sizeof *indices, &ib_offset))
        return 0;
    R.batch_dev = dev;
    R.batch_topology = D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST;
    R.batch_tex = NULL;
    R.batch_has_texture = 0;
    R.batch_arrays = 0;
    R.batch_effect = EFFECT_NONE;
    R.batch_water = NULL;
    R.batch_overlay = 0;
    bind_frame_constants(t);
    d3dt_draw_constants((const uint32_t*)dev->render, &dc);
    if (R.ao.marking && !writes_depth) dc.flags |= D3D11_PS_AO_CLOSED;
    if (R.debug_output) dc.flags |= D3D11_PS_DEBUG_TEXTURE << (R.debug_output - 1);
    update_constants(R.cb_draw, &dc, sizeof dc);
    R.draw_cb = dc;
    R.draw_cb_valid = 1;
    vp.TopLeftX = vp.TopLeftY = 0.0f;
    vp.Width = (float)t->width;
    vp.Height = (float)t->height;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    sc = viewport_scissor(dev, t);
    if (has_depth) note_scene_view(dev, t, &sc);
    R.bound.valid = 0;
    bind_draw_states(dev, t, has_depth, samplers, &vp, &sc);
    terrain_mat_bind(0);
    ID3D11DeviceContext_DrawIndexed(RCTX, index_count, ib_offset / (UINT)sizeof *indices,
                                   (INT)(vb_offset / (UINT)sizeof *verts));
    if (writes_depth) {
        t->ao_scene = 1;
        if (dc.flags & D3D11_PS_FOG) memcpy(t->ao_fog, dc.fog, sizeof t->ao_fog);
    }
    {
        ID3D11ShaderResourceView* none[6] = { NULL, NULL, NULL, NULL, NULL, NULL };
        ID3D11DeviceContext_PSSetShaderResources(RCTX, 25, 6, none);
    }
    R.bound.valid = 0;
    if (t->gpu_box_known) {
        const d3dt_rect_t whole = { 0, 0, (long)t->legacy_w, (long)t->legacy_h };
        gpu_box_add(t, &whole);
    }
    if (!seam_device(dev)) gpu_write(t);
    R.terrain.draws++;
    R.terrain.triangles += index_count / 3u;
    R.perf.draws++;
    R.perf.triangles += index_count / 3u;
    R.perf.terrain_triangles += index_count / 3u;
    return 1;
}

static int draw_terrain_fan(d3d_device_t* dev, const jpt_terrain_draw_t* d) {
    if (d && d->materials) return draw_material_terrain(dev, d);
    if (!dev->in_scene || !dev->backend || !d->page || d->count < 3 || d->count > 128 || draw_effect(dev) != EFFECT_NONE)
        return 0;
    d3dr_texture_t* texture = terrain_texture(d->page, d->serial);
    return texture && SUCCEEDED(draw_translate(dev, D3DT_PT_TRIANGLEFAN, 0x1C4u, d->fan, d->count, NULL, 0, texture));
}

/* The ground drawn again over a software polygon: with the states of the frame's whole mesh, after the CPU polygons
 * written so far reach the target, as texture_polygon_prepare orders a GPU polygon in a run the game holds locked. */
static int restore_terrain(d3d_device_t* dev, const jpt_terrain_draw_t* d) {
    static DWORD render[D3D_RENDER_STATES], stage[D3D_TEXTURE_STAGES][D3D_STAGE_STATES];
    d3dr_target_t* t = dev->backend;
    dd_surface_t* s = t ? t->surface : NULL;
    if (!s || R.terrain.state_dev != dev || !dev->in_scene) return 0;
    const tgpu_run_t action = tgpu_run_action(s->locked, s_polys.target == t, R.deferred == t, s_polys.captured, 1);
    if (action == TGPU_RUN_BUSY) return 0;
    if (action == TGPU_RUN_ADOPT) {
        if (!page_guard_disarm()) return 0;
        R.deferred = NULL;
        tsync_lock_untouched(&t->sync, &t->deferred);
        R.perf.cpu_polygon_adopted++;
    }
    if (R.nindices) flush_for(FLUSH_CPU_ACCESS);
    if (action == TGPU_RUN_SPLIT) flush_polygon_run(t);
    memcpy(render, dev->render, sizeof render);
    memcpy(stage, dev->stage, sizeof stage);
    memcpy(dev->render, R.terrain.render, sizeof render);
    memcpy(dev->stage, R.terrain.stage, sizeof stage);
    const int drawn = draw_terrain(dev, d);
    memcpy(dev->render, render, sizeof render);
    memcpy(dev->stage, stage, sizeof stage);
    if (action != TGPU_RUN_FRESH) begin_polygon_run(t, readback_caller());
    return drawn;
}

static int d3d11_be_draw_terrain(d3d_device_t* dev, const jpt_terrain_mesh_t* mesh, jpt_terrain_draw_t* d,
                                 const jpt_terrain_fog_t* fog) {
    if (dev && !seam_device(dev) && d && d->fan && mesh && d->serial == mesh->serial && !R.fx.sky_drawing)
        return draw_terrain_fan(dev, d);
    if (!dev || seam_device(dev) || !mesh || !d || !fog || !R.shade.cb || R.fx.sky_drawing || d->serial != mesh->serial ||
        !d->count || d->count % 3u || (uint64_t)d->first + d->count > mesh->index_count)
        return 0;
    if (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot >= fog->count) return 0;
    if (!R.terrain.vb || R.terrain.serial != mesh->serial || R.terrain.index_count != mesh->index_count) {
        if (R.batch_dev) flush_for(FLUSH_SURFACE);
        if (!upload_terrain_mesh(mesh)) return 0;
    }
    if (fog->count) store_shade_fog(fog->tables, fog->params, fog->count);
    if (d->keep_depth) return restore_terrain(dev, d);
    const int drawn = draw_terrain(dev, d);
    if (drawn && !d->first && d->count == mesh->index_count) {
        R.terrain.state_dev = dev;
        memcpy(R.terrain.render, dev->render, sizeof R.terrain.render);
        memcpy(R.terrain.stage, dev->stage, sizeof R.terrain.stage);
    }
    return drawn;
}

static int d3d11_be_startup_sw(void) {
    R.requested = 0;
    return d3d11_be_startup();
}

const jpt_win_backend_ops_t jpt_d3d11_backend_ops = {
    .id = JPT_RENDERER_D3D11,
    .key = "d3d11",
    .short_name = "D3D11",
    .hal_description = "Direct3D 11 hardware (Trespasser compatibility layer)",
    .configure = d3d11_be_configure_hw,
    .startup = d3d11_be_startup_hw,
    .hardware = d3d11_be_hardware,
    .hardware_frames = d3d11_be_hardware_frames,
    .name = d3d11_be_name,
    .scene_view = d3d11_be_scene_view,
    .render_box = d3d11_be_render_box,
    .frame_size = d3d11_be_frame_size,
    .set_debug_output = d3d11_be_set_debug_output,
    .configure_ao = d3d11_be_configure_ao,
    .configure_effects = d3d11_be_configure_effects,
    .sky_begin = d3d11_be_sky_begin,
    .sky_end = d3d11_be_sky_end,
    .summary = d3d11_be_summary,
    .device_lost = d3d11_be_device_lost,
    .attach = d3d11_be_attach,
    .detach = d3d11_be_detach,
    .begin_scene = d3d11_be_begin_scene,
    .end_scene = d3d11_be_end_scene,
    .state_will_change = d3d11_be_state_will_change,
    .state_kept_batch = d3d11_be_state_kept_batch,
    .draw = d3d11_be_draw,
    .clear = d3d11_be_clear,
    .draw_terrain = d3d11_be_draw_terrain,
    .texture_format_known = d3d11_be_texture_format_known,
    .surface_cpu_access = d3d11_be_surface_cpu_access,
    .surface_cpu_written = d3d11_be_surface_cpu_written,
    .surface_unlocked = d3d11_be_surface_unlocked,
    .surface_fill = d3d11_be_surface_fill,
    .flip = d3d11_be_flip,
    .frame_presented = d3d11_be_frame_presented,
    .surface_freed = d3d11_be_surface_freed,
    .texture_loaded = d3d11_be_texture_loaded,
    .set_ui_layer = d3d11_be_set_ui_layer,
    .set_frontend = d3d11_be_set_frontend,
    .set_frontend_pointer = d3d11_be_set_frontend_pointer,
    .frontend_failed = d3d11_be_frontend_failed,
    .frontend_release = d3d11_be_frontend_release,
    .draw_still_picture = d3d11_be_draw_still_picture,
    .text_box = d3d11_be_text_box,
    .cpu_polygon = d3d11_be_cpu_polygon,
    .cpu_polygon_done = d3d11_be_cpu_polygon_done,
    .texture_polygon_prepare = d3d11_be_texture_polygon_prepare,
    .texture_polygon = d3d11_be_texture_polygon,
    .texture_polygon_reset = d3d11_be_texture_polygon_reset,
    .texture_polygon_warm = d3d11_be_texture_polygon_warm,
    .level_loaded = d3d11_be_level_loaded,
    .lock_caller = d3d11_be_lock_caller,
    .present_adapter = d3d11_present_adapter,
    .present_frame = d3d11_present_frame,
    .present_release = d3d11_present_release,
    .present_set_vsync = d3d11_present_set_vsync,
    .present_set_graphics_card = d3d11_present_set_graphics_card,
};

const jpt_win_backend_ops_t jpt_software_backend_ops = {
    .id = JPT_RENDERER_SOFTWARE,
    .key = "software",
    .short_name = "Software",
    .hal_description = "Software renderer",
    .configure = d3d11_be_configure_sw,
    .startup = d3d11_be_startup_sw,
    .hardware = d3d11_be_hardware,
    .hardware_frames = d3d11_be_hardware_frames,
    .name = d3d11_be_name,
    .scene_view = d3d11_be_scene_view,
    .render_box = d3d11_be_render_box,
    .frame_size = d3d11_be_frame_size,
    .set_debug_output = d3d11_be_set_debug_output,
    .configure_ao = d3d11_be_configure_ao,
    .configure_effects = d3d11_be_configure_effects,
    .sky_begin = d3d11_be_sky_begin,
    .sky_end = d3d11_be_sky_end,
    .summary = d3d11_be_summary,
    .device_lost = d3d11_be_device_lost,
    .attach = d3d11_be_attach,
    .detach = d3d11_be_detach,
    .begin_scene = d3d11_be_begin_scene,
    .end_scene = d3d11_be_end_scene,
    .state_will_change = d3d11_be_state_will_change,
    .state_kept_batch = d3d11_be_state_kept_batch,
    .draw = d3d11_be_draw,
    .clear = d3d11_be_clear,
    .texture_format_known = d3d11_be_texture_format_known,
    .surface_cpu_access = d3d11_be_surface_cpu_access,
    .surface_cpu_written = d3d11_be_surface_cpu_written,
    .surface_unlocked = d3d11_be_surface_unlocked,
    .surface_fill = d3d11_be_surface_fill,
    .flip = d3d11_be_flip,
    .frame_presented = d3d11_be_frame_presented,
    .surface_freed = d3d11_be_surface_freed,
    .texture_loaded = d3d11_be_texture_loaded,
    .set_ui_layer = d3d11_be_set_ui_layer,
    .set_frontend = d3d11_be_set_frontend,
    .set_frontend_pointer = d3d11_be_set_frontend_pointer,
    .frontend_failed = d3d11_be_frontend_failed,
    .frontend_release = d3d11_be_frontend_release,
    .draw_still_picture = d3d11_be_draw_still_picture,
    .text_box = d3d11_be_text_box,
    .cpu_polygon = d3d11_be_cpu_polygon,
    .cpu_polygon_done = d3d11_be_cpu_polygon_done,
    .texture_polygon_prepare = d3d11_be_texture_polygon_prepare,
    .texture_polygon = d3d11_be_texture_polygon,
    .texture_polygon_reset = d3d11_be_texture_polygon_reset,
    .texture_polygon_warm = d3d11_be_texture_polygon_warm,
    .level_loaded = d3d11_be_level_loaded,
    .lock_caller = d3d11_be_lock_caller,
    .present_adapter = d3d11_present_adapter,
    .present_frame = d3d11_present_frame,
    .present_release = d3d11_present_release,
    .present_set_vsync = d3d11_present_set_vsync,
    .present_set_graphics_card = d3d11_present_set_graphics_card,
};

#ifdef JPT_HOST64
/* ---- the 64-bit host's seam (d3d11_seam.h) ----
 * One device of the renderer's own, on host-owned shadow objects: linux_d3d_target.c keeps the guest's surfaces and their
 * coherence, so this target never syncs with a CPU copy and its textures arrive already converted. */

#define SEAM_MAX_SIDE 16384u
#define SEAM_MAX_TEXTURE 8192u /* texture_anomaly's limit */

/* Handles carry the epoch; it never repeats within the process, across restarts of the seam either. */
static unsigned s_seam_epochs;

static void seam_log_once(int* flag, const char* what) {
    if (*flag) return;
    *flag = 1;
    host_log("d3d11", "%s", what);
}

static void seam_release_present(void) {
    SAFE_RELEASE(S.frame_srv);
    SAFE_RELEASE(S.frame_rtv);
    SAFE_RELEASE(S.frame);
    SAFE_RELEASE(S.overlay_srv);
    SAFE_RELEASE(S.overlay);
    SAFE_RELEASE(S.picture_srv);
    SAFE_RELEASE(S.picture);
    SAFE_RELEASE(S.panel_srv);
    SAFE_RELEASE(S.panel_rtv);
    SAFE_RELEASE(S.panel);
    S.frame_w = S.frame_h = S.overlay_w = S.overlay_h = S.picture_w = S.picture_h = S.panel_w = S.panel_h = 0;
    video_gpu_destroy(S.video);
    S.video = NULL;
    S.video_ctx = NULL;
}

static void seam_drop_texture(unsigned i) {
    seam_texture_t* e = S.textures[i];
    if (!e) return;
    if (e->surface.gpu_texture) destroy_texture((d3dr_texture_t*)e->surface.gpu_texture);
    free(e);
    S.textures[i] = NULL;
    if (i < S.free_hint) S.free_hint = i;
}

/* Nothing made on another device can be drawn: the host makes it again when the generation changes. */
static void seam_follow_device(void) {
    if (S.device_generation == R.generation) return;
    for (unsigned i = 0; i < S.texture_count; i++) seam_drop_texture(i);
    S.texture_count = S.free_hint = 0;
    seam_release_present();
    d3d11_be_frontend_release();
    if (S.t) S.t->frame_started = S.t->ao_scene = S.t->water_active = 0;
    S.frame_open = 0;
    S.device_generation = R.generation;
    S.epoch = ++s_seam_epochs;
}

static int seam_ready(void) {
    if (!S.active || !R.hardware || !ensure_device()) return 0;
    seam_follow_device();
    return 1;
}

static uint64_t seam_handle(unsigned i) { return ((uint64_t)S.epoch << 32) | (uint64_t)(i + 1u); }

static seam_texture_t* seam_texture(uint64_t id) {
    const unsigned i = (unsigned)(id & 0xFFFFFFFFu);
    if (!S.active || (unsigned)(id >> 32) != S.epoch || !i || i > S.texture_count) return NULL;
    return S.textures[i - 1];
}

static d3dr_texture_t* seam_gpu(const seam_texture_t* e) {
    d3dr_texture_t* t = e ? (d3dr_texture_t*)e->surface.gpu_texture : NULL;
    return t && t->generation == R.generation ? t : NULL;
}

static unsigned seam_free_slot(void) {
    for (unsigned i = S.free_hint; i < S.texture_count; i++)
        if (!S.textures[i]) return S.free_hint = i;
    if (S.texture_count == S.texture_cap) {
        const unsigned cap = S.texture_cap ? S.texture_cap * 2u : 1024u;
        seam_texture_t** grown = cap > S.texture_cap ? (seam_texture_t**)realloc(S.textures, (size_t)cap * sizeof *grown) : NULL;
        if (!grown) return UINT_MAX;
        S.textures = grown;
        S.texture_cap = cap;
    }
    S.textures[S.texture_count] = NULL;
    return S.free_hint = S.texture_count++;
}

static UINT seam_levels(const jpt_render_tex_desc_t* d) { return d->mip_levels > 1 ? d->mip_levels : 1u; }

static int seam_desc_ok(const jpt_render_tex_desc_t* d) {
    static int s_format_logged, s_pitch_logged;
    if (!d || !d->width || !d->height || d->width > SEAM_MAX_TEXTURE || d->height > SEAM_MAX_TEXTURE) return 0;
    if (d->format != JPT_TEXFMT_BGRA8888_PREPARED) {
        seam_log_once(&s_format_logged, "a texture that is not prepared BGRA8888 was refused: the host converts every texture");
        return 0;
    }
    if (d->pitch && d->pitch != d->width * 4u) {
        seam_log_once(&s_pitch_logged, "a texture with padded rows was refused: the host packs its rows");
        return 0;
    }
    return seam_levels(d) <= d3dt_mip_count(d->width, d->height);
}

/* The texture as the draw path sees a guest surface: its format, colour key and finished GPU copy, and no pixels. */
static void seam_describe(dd_surface_t* s, const jpt_render_tex_desc_t* d) {
    s->device = &S.dd;
    s->width = d->width;
    s->height = d->height;
    s->pitch = (LONG)(d->width * 4u);
    memset(&s->format, 0, sizeof s->format);
    s->format.dwSize = sizeof s->format;
    s->format.dwFlags = DDPF_RGB | (d->has_alpha ? DDPF_ALPHAPIXELS : 0);
    s->format.dwRGBBitCount = 32;
    s->format.dwRBitMask = 0x00FF0000u;
    s->format.dwGBitMask = 0x0000FF00u;
    s->format.dwBBitMask = 0x000000FFu;
    s->format.dwRGBAlphaBitMask = d->has_alpha ? 0xFF000000u : 0u;
    s->has_src_key = d->has_colorkey != 0;
    s->src_key.dwColorSpaceLowValue = d->colorkey_lo;
    s->src_key.dwColorSpaceHighValue = d->colorkey_hi;
    memset(&s->texture_dirty, 0, sizeof s->texture_dirty);
}

static d3dr_texture_t* seam_make(const jpt_render_tex_desc_t* d, int format) {
    const UINT levels = seam_levels(d);
    d3dr_texture_t* t = (d3dr_texture_t*)calloc(1, sizeof *t);
    if (!t) return NULL;
    if (d->standalone || !pool_take(t, d->width, d->height, levels)) {
        t->tex = make_texture(d->width, d->height, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_SHADER_RESOURCE, 0, levels, 0);
        if (!t->tex || !(t->srv = array_view(t->tex, levels, 1))) {
            SAFE_RELEASE(t->tex);
            free(t);
            return NULL;
        }
    }
    t->width = d->width;
    t->height = d->height;
    t->levels = levels;
    t->format = format;
    t->generation = R.generation;
    t->world = jpt_session_world_generation();
    t->bytes = d3dt_mip_chain_texels(d->width, d->height, levels) * 4;
    R.texture_memory += t->bytes;
    R.textures_alive++;
    R.textures_created_window++;
    if (R.textures_alive > R.textures_peak) R.textures_peak = R.textures_alive;
    if (levels > 1) R.textures_mipped++;
    return t;
}

static void seam_upload_all(d3dr_texture_t* t, const void* pixels) {
    const uint32_t* level = (const uint32_t*)pixels;
    int64_t start = ticks();
    settle_batch_texture(t);
    t->alpha_kind = d3dt_alpha_kind(level, (size_t)t->width * t->height);
    for (UINT i = 0; i < t->levels; i++) {
        unsigned lw, lh;
        d3dt_mip_size(t->width, t->height, i, &lw, &lh);
        d3d11rt_update_subresource(texture_resource(t), texture_subresource(t, i), NULL, level, lw * 4, 0,
                                   D3D11RT_DATA_TEXTURE);
        level += (size_t)lw * lh;
        R.upload_update_calls++;
    }
    count_upload(t->uploads ? UPLOAD_WITH_MIPS : UPLOAD_FIRST, d3dt_mip_chain_texels(t->width, t->height, t->levels), start);
    fm_count(FM_UPLOADS, 1);
    fm_count(FM_UPLOAD_BYTES, (uint64_t)d3dt_mip_chain_texels(t->width, t->height, t->levels) * 4u);
    t->uploads++;
    R.texture_uploads++;
    perf_add(PERF_UPLOAD, start);
}

static void seam_upload_box(d3dr_texture_t* t, const void* pixels, const jpt_render_rect_t* r) {
    const UINT pitch = t->width * 4u;
    const uint32_t* first = (const uint32_t*)pixels + (size_t)r->y * t->width + (size_t)r->x;
    const D3D11_BOX box = { (UINT)r->x, (UINT)r->y, 0, (UINT)r->x + r->w, (UINT)r->y + r->h, 1 };
    int64_t start = ticks();
    settle_batch_texture(t);
    d3d11rt_update_subresource(texture_resource(t), texture_subresource(t, 0), &box, first, pitch, 0, D3D11RT_DATA_TEXTURE);
    if (d3dt_format_has_alpha(t->format))
        for (uint32_t y = 0; y < r->h && t->alpha_kind != D3DT_ALPHA_BLENDED; y++)
            if (ao_texels_graded(first + (size_t)y * t->width, r->w)) t->alpha_kind = D3DT_ALPHA_BLENDED;
    R.upload_update_calls++;
    count_upload(UPLOAD_REGION, (size_t)r->w * r->h, start);
    fm_count(FM_UPLOADS, 1);
    fm_count(FM_UPLOAD_BYTES, (uint64_t)r->w * r->h * 4u);
    t->uploads++;
    R.texture_uploads++;
    perf_add(PERF_UPLOAD, start);
}

static void seam_set(DWORD* slot, int change, DWORD state, DWORD value) {
    if (*slot == value) return;
    d3d11_be_state_will_change(&S.dev, change, state, value);
    *slot = value;
}

#define SEAM_RS(name, value) seam_set(&r[D3DRENDERSTATE_##name], D3DR_CHANGE_RENDER, D3DRENDERSTATE_##name, (DWORD)(value))
#define SEAM_TSS(name, value) seam_set(&s[D3DTSS_##name], D3DR_CHANGE_STAGE, D3DTSS_##name, (DWORD)(value))

/* Only this function writes the seam device's states, so a draw whose states match the last applied ones changes none. */
static void seam_apply_state(const jpt_render_state_t* st) {
    DWORD* r = S.dev.render;
    DWORD* s = S.dev.stage[0];
    if (S.applied_valid && !memcmp(S.applied, &st->z_enable, sizeof S.applied)) return;
    memcpy(S.applied, &st->z_enable, sizeof S.applied);
    S.applied_valid = 1;
    SEAM_RS(ZENABLE, st->z_enable);
    SEAM_RS(ZWRITEENABLE, st->z_write);
    SEAM_RS(ZFUNC, st->z_func);
    SEAM_RS(ZBIAS, st->z_bias);
    SEAM_RS(ALPHABLENDENABLE, st->alpha_blend);
    SEAM_RS(SRCBLEND, st->src_blend);
    SEAM_RS(DESTBLEND, st->dst_blend);
    SEAM_RS(ALPHATESTENABLE, st->alpha_test);
    SEAM_RS(ALPHAREF, st->alpha_ref);
    SEAM_RS(ALPHAFUNC, st->alpha_func);
    SEAM_RS(FOGENABLE, st->fog_enable);
    SEAM_RS(FOGCOLOR, st->fog_color);
    SEAM_RS(SPECULARENABLE, st->specular_enable);
    SEAM_RS(SHADEMODE, st->shade_mode);
    SEAM_RS(CULLMODE, st->cull_mode);
    SEAM_RS(FILLMODE, st->fill_mode);
    SEAM_RS(COLORKEYENABLE, st->colorkey_enable);
    SEAM_RS(TEXTUREMAPBLEND, st->tex_map_blend);
    SEAM_TSS(ADDRESSU, st->tex_addr_u);
    SEAM_TSS(ADDRESSV, st->tex_addr_v);
    SEAM_TSS(MAGFILTER, st->tex_mag_filter);
    SEAM_TSS(MINFILTER, st->tex_min_filter);
    SEAM_TSS(MIPFILTER, st->tex_mip_filter);
}

#undef SEAM_RS
#undef SEAM_TSS

static D3D11_RECT seam_whole(const d3dr_target_t* t) {
    D3D11_RECT r = { 0, 0, (LONG)t->width, (LONG)t->height };
    return r;
}

static void seam_close_frame(void) {
    if (!S.frame_open) return;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_FRAME);
    if (R.fx.sky_drawing) d3d11_be_sky_end();
    if (S.t) {
        S.t->frame_started = 0;
        S.t->ao_scene = 0;
    }
    S.frame_open = 0;
}

/* The target follows the guest screen and the render box; it is resized only between frames. */
static d3dr_target_t* seam_target(uint32_t legacy_w, uint32_t legacy_h) {
    d3dr_target_t* t = S.t;
    if (!t) {
        if (!(t = (d3dr_target_t*)calloc(1, sizeof *t))) return NULL;
        t->device = &S.dev;
        t->surface = &S.target;
        tsync_attach(&t->sync);
        S.t = t;
        S.dev.backend = t;
        S.target.target = t;
    }
    if (t->legacy_w != legacy_w || t->legacy_h != legacy_h) {
        if (R.batch_dev == &S.dev) flush_for(FLUSH_SURFACE);
        release_target_resources(t);
        t->legacy_w = legacy_w;
        t->legacy_h = legacy_h;
    } else if (!S.frame_open && target_usable(t)) {
        UINT w, h;
        choose_size(legacy_w, legacy_h, &w, &h);
        if (w != t->width || h != t->height) release_target_resources(t);
    }
    S.target.width = legacy_w;
    S.target.height = legacy_h;
    S.target.pitch = (LONG)(legacy_w * 2u);
    if (!target_ready(t)) return NULL;
    if (S.scissor.right > (LONG)t->width || S.scissor.bottom > (LONG)t->height || S.scissor.right <= S.scissor.left)
        S.scissor = seam_whole(t);
    return t;
}

int d3d11_seam_start(const jpt_win_renderer_cfg_t* cfg) {
    if (S.active) return R.hardware;
    if (!cfg) return 0;
    d3d11_be_configure_hw(cfg);
    d3d11_present_set_vsync(cfg->vsync);
    d3d11_present_set_graphics_card(cfg->gpu_request ? cfg->gpu_request : "");
    d3d11_be_configure_ao(cfg->ao_level);
    d3d11_be_configure_effects(cfg->water_refraction, cfg->enhanced_sky);
    if (!d3d11_be_startup_hw()) return 0;
    memset(&S, 0, sizeof S);
    for (int i = 0; i < 256; i++) S.gamma.red[i] = S.gamma.green[i] = S.gamma.blue[i] = (WORD)(i * 257);
    S.target.device = &S.dd;
    S.target.zbuffer = &S.zbuffer;
    S.target.format.dwSize = sizeof S.target.format;
    S.target.format.dwFlags = DDPF_RGB;
    S.target.format.dwRGBBitCount = 16;
    S.target.format.dwRBitMask = 0xF800;
    S.target.format.dwGBitMask = 0x07E0;
    S.target.format.dwBBitMask = 0x001F;
    S.zbuffer.device = &S.dd;
    S.dev.dd = &S.dd;
    S.dev.target = &S.target;
    S.dev.current = &S.viewport;
    S.dev.in_scene = 1;
    S.viewport.device = &S.dev;
    S.device_generation = R.generation;
    S.epoch = ++s_seam_epochs;
    S.active = 1;
    R.devices++;
    video_gpu_prepare();
    return 1;
}

int d3d11_seam_active(void) { return S.active && R.hardware; }

void d3d11_seam_stop(void) {
    if (!S.active) return;
    seam_close_frame();
    R.batch_dev = NULL;
    R.batch_tex = NULL;
    R.nverts = R.nindices = 0;
    for (unsigned i = 0; i < S.texture_count; i++) seam_drop_texture(i);
    free(S.textures);
    seam_release_present();
    d3d11_be_frontend_release();
    if (S.t) {
        release_target_resources(S.t);
        free(S.t);
    }
    free(S.rows);
    d3d11_be_summary();
    memset(&S, 0, sizeof S);
    d3d11_present_release();
}

void d3d11_seam_set_render_box(unsigned width, unsigned height) {
    R.fixed_w = width && height ? width : 0;
    R.fixed_h = width && height ? height : 0;
}

int d3d11_seam_begin(uint32_t legacy_w, uint32_t legacy_h) {
    if (!legacy_w || !legacy_h || legacy_w > SEAM_MAX_SIDE || legacy_h > SEAM_MAX_SIDE || !seam_ready()) return 0;
    if (!seam_target(legacy_w, legacy_h)) return 0;
    if (S.frame_open) return 1;
    d3d11_be_level_loaded(jpt_session_world_generation());
    S.t->frame_started = 1;
    d3d11rt_resume();
    frame_gpu_begin();
    S.frame_open = 1;
    return 1;
}

void d3d11_seam_target_size(uint32_t* w, uint32_t* h) {
    *w = S.t ? S.t->width : 0;
    *h = S.t ? S.t->height : 0;
}

int d3d11_seam_uses_mips(void) { return d3dt_filter_uses_mips(R.filter); }

uint64_t d3d11_seam_texture_create(const jpt_render_tex_desc_t* desc, const void* pixels) {
    seam_texture_t* e;
    d3dr_texture_t* t;
    unsigned i;
    if (!pixels || !seam_desc_ok(desc) || !seam_ready()) return 0;
    if ((e = (seam_texture_t*)calloc(1, sizeof *e)) == NULL) return 0;
    seam_describe(&e->surface, desc);
    if ((t = seam_make(desc, pixelformat_texture_format(&e->surface.format))) == NULL ||
        (i = seam_free_slot()) == UINT_MAX) {
        if (t) destroy_texture(t);
        free(e);
        return 0;
    }
    fm_count(FM_GPU_TEXTURES_CREATED, 1);
    seam_upload_all(t, pixels);
    e->surface.gpu_texture = t;
    S.textures[i] = e;
    return seam_handle(i);
}

int d3d11_seam_texture_update(uint64_t id, const jpt_render_tex_desc_t* desc, const void* pixels, const jpt_render_rect_t* dirty) {
    seam_texture_t* e = seam_texture(id);
    d3dr_texture_t* t = seam_gpu(e);
    if (!t || !pixels || !seam_desc_ok(desc)) return 0;
    seam_describe(&e->surface, desc);
    if (t->width != desc->width || t->height != desc->height || t->levels != seam_levels(desc)) {
        d3dr_texture_t* made = seam_make(desc, pixelformat_texture_format(&e->surface.format));
        if (!made) return 0;
        destroy_texture(t);
        e->surface.gpu_texture = t = made;
        seam_upload_all(t, pixels);
        return 1;
    }
    t->format = pixelformat_texture_format(&e->surface.format);
    if (dirty && t->levels == 1 && dirty->x >= 0 && dirty->y >= 0 && dirty->w && dirty->h &&
        (uint64_t)(uint32_t)dirty->x + dirty->w <= t->width && (uint64_t)(uint32_t)dirty->y + dirty->h <= t->height)
        seam_upload_box(t, pixels, dirty);
    else
        seam_upload_all(t, pixels);
    return 1;
}

int d3d11_seam_texture_alive(uint64_t id) { return seam_gpu(seam_texture(id)) != NULL; }

void d3d11_seam_texture_destroy(uint64_t id) {
    if (seam_texture(id)) seam_drop_texture((unsigned)(id & 0xFFFFFFFFu) - 1u);
}

void d3d11_seam_scissor(int enabled, int32_t x, int32_t y, uint32_t w, uint32_t h) {
    D3D11_RECT r;
    if (!S.t || !S.t->width) return;
    r = seam_whole(S.t);
    if (enabled) {
        const int64_t right = (int64_t)x + w, bottom = (int64_t)y + h;
        r.left = x > 0 ? x : 0;
        r.top = y > 0 ? y : 0;
        r.right = right < r.right ? (LONG)right : r.right;
        r.bottom = bottom < r.bottom ? (LONG)bottom : r.bottom;
        if (r.right < r.left) r.right = r.left;
        if (r.bottom < r.top) r.bottom = r.top;
    }
    if (!memcmp(&r, &S.scissor, sizeof r)) return;
    d3d11_be_state_will_change(&S.dev, D3DR_CHANGE_VIEWPORT, 0, 0);
    S.scissor = r;
}

/* The draw's texture through *tex (NULL: none); 0 when the draw cannot be made. */
static int seam_draw_open(const jpt_render_state_t* st, const void* vertices, uint32_t count, seam_texture_t** tex) {
    *tex = NULL;
    if (!S.frame_open || !S.t || !target_usable(S.t) || !st || !vertices || !count || count > 0x100000u) return 0;
    if (st->has_texture && (*tex = seam_texture(st->texture_id)) != NULL && !seam_gpu(*tex)) *tex = NULL;
    return !st->has_texture || *tex;
}

static int seam_submit(const jpt_render_state_t* st, seam_texture_t* tex, int prim, DWORD fvf, const void* vertices, uint32_t count,
                       const uint16_t* indices, uint32_t index_count) {
    HRESULT hr;
    const int sampled = fm_deep() && ((R.translate_calls + 1u) & (TRANSLATE_SAMPLE - 1u)) == 0;
    int64_t t0 = 0, t1 = 0, t2 = 0;
    if (sampled) t0 = ticks();
    seam_apply_state(st);
    if (!!st->sky_mode != !!R.fx.sky_drawing) {
        if (st->sky_mode) d3d11_be_sky_begin(S.sky);
        else d3d11_be_sky_end();
    }
    S.water = st->water_mode != 0 && R.fx.waves[S.wave_slot].surface == &S.waves[S.wave_slot];
    S.shaded = st->shaded != 0 && R.shade.vs != NULL;
    S.lit = st->lit;
    S.normal = st->lit && st->normal_id ? seam_gpu(seam_texture(st->normal_id)) : NULL;
    S.dev.texture = tex ? &tex->surface : NULL;
    if (sampled) t1 = ticks();
    hr = d3d11_be_draw(&S.dev, prim, fvf, vertices, count, indices, indices ? index_count : 0);
    if (sampled) t2 = ticks();
    S.dev.texture = NULL;
    S.lit = NULL;
    S.normal = NULL;
    S.water = 0;
    S.shaded = 0;
    if (sampled) {
        s_seam_sampled++;
        s_seam_ms[0] += ticks_ms(t0, t1);
        s_seam_ms[1] += ticks_ms(t2, ticks());
    }
    return SUCCEEDED(hr);
}

int d3d11_seam_shade_ready(void) { return R.shade.vs != NULL; }

void d3d11_seam_shade_materials(const uint32_t (*materials)[4], uint32_t count) {
    const uint32_t most = (uint32_t)(sizeof R.shade.constants.materials / sizeof R.shade.constants.materials[0]);
    int changed = 0;
    if (count > most) count = most;
    for (uint32_t i = 0; i < count; ++i) {
        if (i >= R.shade.count ||
            memcmp(R.shade.constants.materials[i], materials[i], sizeof R.shade.constants.materials[0])) {
            memcpy(R.shade.constants.materials[i], materials[i], sizeof R.shade.constants.materials[0]);
            changed = 1;
        }
    }
    if (R.shade.count != count) changed = 1;
    if (changed) {
        R.shade.count = count;
        R.shade.uploaded = UINT32_MAX;
    }
}

void d3d11_seam_shade_fog(const float* tables, const float* params, uint32_t count) { store_shade_fog(tables, params, count); }

int d3d11_seam_terrain_mesh(const jpt_terrain_mesh_t* m) {
    if (!S.active) return 0;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_SURFACE);
    return upload_terrain_mesh(m);
}

int d3d11_seam_terrain_draw(const jpt_render_state_t* st, const jpt_terrain_draw_t* d) {
    seam_texture_t* tex = NULL;
    int drawn;
    if (d && d->fan) {
        if (!S.frame_open || !S.t || !target_usable(S.t) || !st || st->sky_mode || st->water_mode || st->shaded || st->lit)
            return 0;
        seam_apply_state(st);
        if (R.fx.sky_drawing) d3d11_be_sky_end();
        return draw_terrain_fan(&S.dev, d);
    }
    if (!S.frame_open || !S.t || !target_usable(S.t) || !st || !d || !R.terrain.vb || d->serial != R.terrain.serial ||
        !d->count || d->count % 3u || (uint64_t)d->first + d->count > R.terrain.index_count || st->sky_mode || st->water_mode ||
        st->shaded || st->lit || !R.shade.cb || (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot >= R.shade.fog_count))
        return 0;
    if (!d->materials && !d->page && st->has_texture && ((tex = seam_texture(st->texture_id)) == NULL || !seam_gpu(tex))) return 0;
    seam_apply_state(st);
    if (R.fx.sky_drawing) d3d11_be_sky_end();
    S.dev.texture = tex ? &tex->surface : NULL;
    drawn = draw_terrain(&S.dev, d);
    S.dev.texture = NULL;
    return drawn;
}

int d3d11_seam_mesh_draw(const jpt_render_state_t* st, const jpt_mesh_gpu_store_t* s, const jpt_mesh_gpu_draw_t* d) {
    seam_texture_t* tex = NULL;
    int drawn;
    if (!S.frame_open || !S.t || !target_usable(S.t) || !st || !s || !d || !d->index_count || d->index_count % 3u ||
        !d->instance_count || st->sky_mode || st->water_mode || st->shaded || st->lit || !R.shade.cb || !R.mesh.vs ||
        (d->fog_slot != JPT_TERRAIN_NO_FOG && d->fog_slot >= R.shade.fog_count))
        return 0;
    if (st->has_texture && ((tex = seam_texture(st->texture_id)) == NULL || !seam_gpu(tex))) return 0;
    seam_apply_state(st);
    if (R.fx.sky_drawing) d3d11_be_sky_end();
    S.dev.texture = tex ? &tex->surface : NULL;
    drawn = draw_mesh(&S.dev, s, d);
    S.dev.texture = NULL;
    return drawn;
}

int d3d11_seam_draw_guest(const jpt_render_state_t* st, int prim, uint32_t fvf, const void* vertices, uint32_t count,
                          const uint16_t* indices, uint32_t index_count) {
    seam_texture_t* tex;
    if (!seam_draw_open(st, vertices, count, &tex)) return 0;
    return seam_submit(st, tex, prim, (DWORD)fvf, vertices, count, indices, index_count);
}

int d3d11_seam_draw(const jpt_render_state_t* st, int prim, const jpt_render_vertex_t* vertices, uint32_t count,
                    const uint16_t* indices, uint32_t index_count) {
    d3dr_target_t* t = S.t;
    seam_texture_t* tex;
    jpt_render_vertex_t* legacy;
    float sx, sy;
    if (!seam_draw_open(st, vertices, count, &tex)) return 0;
    if (S.rows_cap < (size_t)count * sizeof *legacy) {
        uint32_t* grown = (uint32_t*)realloc(S.rows, (size_t)count * sizeof *legacy);
        if (!grown) return 0;
        S.rows = grown;
        S.rows_cap = (size_t)count * sizeof *legacy;
    }
    legacy = (jpt_render_vertex_t*)(void*)S.rows;
    sx = (float)t->legacy_w / (float)t->width;
    sy = (float)t->legacy_h / (float)t->height;
    for (uint32_t i = 0; i < count; i++) {
        legacy[i] = vertices[i];
        legacy[i].sx *= sx;
        legacy[i].sy *= sy;
    }
    return seam_submit(st, tex, prim, D3DFVF_XYZRHW | D3DFVF_DIFFUSE | D3DFVF_SPECULAR | D3DFVF_TEX1, legacy, count, indices,
                       index_count);
}

void d3d11_seam_clear(int color, uint32_t argb, int depth, float z) {
    d3dr_target_t* t = S.t;
    d3dt_rect_t r;
    if (!S.frame_open || !t || !target_usable(t) || (!color && !depth)) return;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_CLEAR);
    d3d11rt_resume();
    r.left = S.scissor.left;
    r.top = S.scissor.top;
    r.right = S.scissor.right;
    r.bottom = S.scissor.bottom;
    if (d3dt_rect_empty(&r)) return;
    clear_rect(t, &r, (color ? D3DCLEAR_TARGET : 0u) | (depth ? D3DCLEAR_ZBUFFER : 0u), argb, z);
    R.clears++;
}

void d3d11_seam_select_waves(uint32_t slot) { S.wave_slot = slot < FX_WAVE_TEXTURES ? slot : 0u; }

/* The slot's wave field, as wave_view fills one from a guest surface. */
void d3d11_seam_water_params(const float* waves, uint32_t w, uint32_t h) {
    const unsigned at = S.wave_slot;
    D3D11_MAPPED_SUBRESOURCE m;
    if (!waves || !w || !h || w > SEAM_MAX_SIDE || h > SEAM_MAX_SIDE || !seam_ready()) return;
    if (R.nindices && R.batch_water == &S.waves[at]) flush_for(FLUSH_TEXTURE);
    if (R.fx.waves[at].surface != &S.waves[at] || !R.fx.waves[at].tex || R.fx.waves[at].w != w || R.fx.waves[at].h != h) {
        fx_release_wave((int)at);
        R.fx.waves[at].tex = make_texture(w, h, DXGI_FORMAT_R32G32_FLOAT, 1, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE,
                                          D3D11_CPU_ACCESS_WRITE, 1, 0);
        if (!R.fx.waves[at].tex || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)R.fx.waves[at].tex,
                                                                                 NULL, &R.fx.waves[at].srv))) {
            fx_release_wave((int)at);
            return;
        }
        R.fx.waves[at].w = w;
        R.fx.waves[at].h = h;
        R.fx.waves[at].surface = &S.waves[at];
        S.waves[at].width = w;
        S.waves[at].height = h;
    }
    if (FAILED(ID3D11DeviceContext_Map(RCTX, (ID3D11Resource*)R.fx.waves[at].tex, 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    for (uint32_t y = 0; y < h; y++)
        memcpy((BYTE*)m.pData + (size_t)y * m.RowPitch, waves + (size_t)y * w * 2u, (size_t)w * 8u);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)R.fx.waves[at].tex, 0);
}

void d3d11_seam_sky_params(const float sky[5]) { memcpy(S.sky, sky, sizeof S.sky); }

void d3d11_seam_ao_params(int level, int gameplay) { S.ao_gameplay = level != JPT_AO_OFF && gameplay; }

static int seam_box(const d3dr_target_t* t, const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, d3dt_rect_t* out) {
    if (!S.frame_open || !t || !target_usable(t) || !box || t->legacy_w != legacy_w || t->legacy_h != legacy_h) return 0;
    if (box->x < 0 || box->y < 0 || !box->w || !box->h || (uint64_t)(uint32_t)box->x + box->w > legacy_w ||
        (uint64_t)(uint32_t)box->y + box->h > legacy_h)
        return 0;
    out->left = box->x;
    out->top = box->y;
    out->right = box->x + (long)box->w;
    out->bottom = box->y + (long)box->h;
    return 1;
}

int d3d11_seam_read_scene(const jpt_render_rect_t* box, uint32_t legacy_w, uint32_t legacy_h, uint16_t* out, size_t pitch_pixels) {
    d3dr_target_t* t = S.t;
    D3D11_MAPPED_SUBRESOURCE m;
    d3dt_rect_t r;
    int64_t start = ticks();
    if (!out || !seam_box(t, box, legacy_w, legacy_h, &r) || pitch_pixels < box->w) return 0;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_CPU_ACCESS);
    if (!map_target(t, 0, &r, &m, NULL)) return 0;
    for (long y = r.top; y < r.bottom; y++)
        memcpy(out + (size_t)(y - r.top) * pitch_pixels, (const BYTE*)m.pData + (size_t)y * m.RowPitch + (size_t)r.left * 2u,
               (size_t)box->w * 2u);
    ID3D11DeviceContext_Unmap(RCTX, (ID3D11Resource*)t->staging, 0);
    note_readback(READBACK_OTHER, elapsed_ms(start), (size_t)box->w * box->h * 2u);
    return 1;
}

int d3d11_seam_read_last(uint16_t* out, uint32_t w, uint32_t h, size_t pitch_pixels) {
    dd_surface_t s;
    if (!out || !w || !h || pitch_pixels < w || !seam_ready() || !R.last_valid || R.last_legacy_w != w || R.last_legacy_h != h)
        return 0;
    memset(&s, 0, sizeof s);
    s.width = w;
    s.height = h;
    s.pitch = (LONG)(pitch_pixels * 2u);
    s.bits = (BYTE*)out;
    s.format = S.target.format;
    readback_last_frame(&s);
    return 1;
}

static int seam_picture(const uint32_t* texels, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                        uint32_t legacy_h, int mode) {
    d3dr_target_t* t = S.t;
    d3dt_rect_t r;
    D3D11_BOX upload;
    int64_t start = ticks();
    if (!texels || !seam_box(t, box, legacy_w, legacy_h, &r) || pitch_pixels < box->w) return 0;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_CPU_ACCESS);
    upload.left = (UINT)r.left;
    upload.top = (UINT)r.top;
    upload.front = 0;
    upload.right = (UINT)r.right;
    upload.bottom = (UINT)r.bottom;
    upload.back = 1;
    d3d11rt_update_subresource((ID3D11Resource*)t->picture, 0, &upload, texels, (UINT)(pitch_pixels * 4u), 0,
                               D3D11RT_DATA_COMPOSITE);
    draw_picture_box(t, &r, mode);
    R.overlays++;
    if (mode == PICTURE_OPAQUE) R.perf.uploads++;
    else R.perf.composites++;
    perf_add(PERF_OVERLAY, start);
    return 1;
}

int d3d11_seam_overlay(const uint32_t* bgra, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                       uint32_t legacy_h, int opaque) {
    return seam_picture(bgra, pitch_pixels, box, legacy_w, legacy_h, opaque ? PICTURE_OPAQUE : PICTURE_WRITTEN);
}

int d3d11_seam_overlay_depth(const uint32_t* packed, size_t pitch_pixels, const jpt_render_rect_t* box, uint32_t legacy_w,
                             uint32_t legacy_h) {
    return seam_picture(packed, pitch_pixels, box, legacy_w, legacy_h, PICTURE_DEPTH);
}

unsigned d3d11_seam_generation(void) { return S.epoch; }

/* The host ordered the polygon against its CPU polygons (linux_d3d_target.c); its vertices are the target's legacy pixels. */
gpu_polygon_status_t d3d11_seam_texture_polygon_prepare(const gpu_texture_polygon_t* p) {
    d3dr_target_t* t = S.t;
    int64_t texels;
    int upload;
    s_poly.prepared = NULL;
    if (!S.frame_open || !t || !target_usable(t)) return GPU_POLYGON_NO_TARGET;
    if (p->count < 3 || p->count > POLY_MAX_VERTICES || p->origin_bytes || !poly_resources_ready() || !poly_kind_ready(p))
        return GPU_POLYGON_NO_RESOURCES;
    if ((texels = tgpu_texture_cache_find(&s_poly.textures, p->texels, p->texel_bytes, R.frames_hw, &upload)) < 0)
        return GPU_POLYGON_NO_RESOURCES;
    if (R.nindices) flush_for(FLUSH_CPU_ACCESS);
    if (poly_upload_inputs(p, texels, upload) != GPU_POLYGON_READY) return GPU_POLYGON_NO_RESOURCES;
    s_poly.prepared = t;
    return GPU_POLYGON_READY;
}

int d3d11_seam_texture_polygon(const gpu_texture_polygon_t* p) {
    d3dr_target_t* t = S.t;
    d3dt_rect_t drawn;
    float ox, oy;
    if (!S.frame_open || !t || t != s_poly.prepared || p->count < 3 || p->count > POLY_MAX_VERTICES || p->origin_bytes)
        return 0;
    s_poly.prepared = NULL;
    if (R.nindices) flush_for(FLUSH_CPU_ACCESS);
    if (!poly_upload_shade(p)) return 0;
    drawn = poly_box(p, &S.target, &ox, &oy);
    poly_draw(t, p, ox, oy, &drawn);
    return 1;
}

static int seam_layer(ID3D11Texture2D** tex, ID3D11ShaderResourceView** srv, UINT* tw, UINT* th, DXGI_FORMAT format,
                      const void* pixels, UINT w, UINT h, UINT pitch) {
    if (!*tex || *tw != w || *th != h) {
        SAFE_RELEASE(*srv);
        SAFE_RELEASE(*tex);
        *tw = *th = 0;
        *tex = make_texture(w, h, format, 1, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
        if (!*tex || FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)*tex, NULL, srv))) {
            SAFE_RELEASE(*tex);
            return 0;
        }
        *tw = w;
        *th = h;
    }
    d3d11rt_update_subresource((ID3D11Resource*)*tex, 0, NULL, pixels, pitch, 0, D3D11RT_DATA_OTHER);
    return 1;
}

static int seam_frame_target(UINT w, UINT h) {
    if (S.frame && S.frame_w == w && S.frame_h == h) return 1;
    SAFE_RELEASE(S.frame_srv);
    SAFE_RELEASE(S.frame_rtv);
    SAFE_RELEASE(S.frame);
    S.frame_w = S.frame_h = 0;
    S.frame = make_texture(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                           D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    if (!S.frame || FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)S.frame, NULL, &S.frame_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)S.frame, NULL, &S.frame_srv))) {
        SAFE_RELEASE(S.frame_rtv);
        SAFE_RELEASE(S.frame);
        return 0;
    }
    S.frame_w = w;
    S.frame_h = h;
    return 1;
}

static int seam_panel_target(UINT w, UINT h) {
    if (S.panel && S.panel_w == w && S.panel_h == h) return 1;
    SAFE_RELEASE(S.panel_srv);
    SAFE_RELEASE(S.panel_rtv);
    SAFE_RELEASE(S.panel);
    S.panel_w = S.panel_h = 0;
    S.panel = make_texture(w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 1, D3D11_USAGE_DEFAULT,
                           D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, 1, 0);
    if (!S.panel || FAILED(ID3D11Device_CreateRenderTargetView(R.dev, (ID3D11Resource*)S.panel, NULL, &S.panel_rtv)) ||
        FAILED(ID3D11Device_CreateShaderResourceView(R.dev, (ID3D11Resource*)S.panel, NULL, &S.panel_srv))) {
        SAFE_RELEASE(S.panel_rtv);
        SAFE_RELEASE(S.panel);
        return 0;
    }
    S.panel_w = w;
    S.panel_h = h;
    return 1;
}

/* Dear ImGui's blend (colour by source alpha, alpha by one) over transparent leaves premultiplied pixels, which the window
 * pass blends as the CPU overlay. */
static int seam_draw_panel(const d3d11_seam_present_t* p, UINT w, UINT h) {
    static const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    int drawn;
    if (!p->draw_panel || !w || !h || !seam_panel_target(w, h)) return 0;
    ID3D11DeviceContext_ClearRenderTargetView(RCTX, S.panel_rtv, clear);
    drawn = p->draw_panel(R.dev, RCTX, S.panel_rtv, (int)w, (int)h);
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    R.bound.valid = 0;
    return drawn;
}

static int seam_view_ok(const d3d11_seam_present_t* p) {
    return p && p->window && p->width && p->height && p->view[2] > p->view[0] && p->view[3] > p->view[1];
}

void d3d11_seam_set_gamma(const uint16_t* ramp) { memcpy(&S.gamma, ramp, sizeof S.gamma); }

/* The picture and the host's overlays go into the picture's view of the window; the bars stay black. */
static int seam_present_window(const d3d11_seam_present_t* p, ID3D11ShaderResourceView* picture, UINT w, UINT h, int shader) {
    const float rect[4] = { p->view[0] * 2.0f - 1.0f, 1.0f - p->view[1] * 2.0f, p->view[2] * 2.0f - 1.0f,
                            1.0f - p->view[3] * 2.0f };
    const float view_w = (p->view[2] - p->view[0]) * (float)p->width, view_h = (p->view[3] - p->view[1]) * (float)p->height;
    const int exact = (UINT)(view_w + 0.5f) == w && (UINT)(view_h + 0.5f) == h;
    ID3D11RenderTargetView* rtv = present_target(p->window, p->width, p->height);
    int panel;
    if (!rtv) {
        frame_gpu_end();
        return 0;
    }
    panel = seam_draw_panel(p, (UINT)(view_w + 0.5f), (UINT)(view_h + 0.5f));
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &rtv, NULL);
    R.bound.valid = 0;
    if (p->view[0] > 0.0f || p->view[1] > 0.0f || p->view[2] < 1.0f || p->view[3] < 1.0f) {
        /* Flip-model buffers keep no earlier frame: the bars are drawn every time. */
        static const float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        ID3D11DeviceContext_ClearRenderTargetView(RCTX, rtv, black);
    }
    set_pass(rect, k_full_uv, NULL, 0.0f);
    draw_pass(R.ps[shader], picture, exact ? R.point_clamp : R.linear_clamp, R.blend_none, NULL, p->width,
              p->height, NULL);
    if (p->frontend && p->frontend_w > 0 && p->frontend_h > 0) {
        RECT dirty;
        SetRect(&dirty, p->frontend_dirty[0], p->frontend_dirty[1], p->frontend_dirty[2], p->frontend_dirty[3]);
        d3d11_be_set_frontend(p->frontend, p->frontend_w, p->frontend_h, &dirty);
        draw_frontend_at(p->width, p->height, rect,
                         (UINT)(view_w + 0.5f) == (UINT)p->frontend_w && (UINT)(view_h + 0.5f) == (UINT)p->frontend_h, 0);
    }
    if (panel) {
        set_pass(rect, k_full_uv, NULL, 0.0f);
        draw_pass(R.ps[D3D11_SHADER_PS_COPY], S.panel_srv, R.point_clamp, R.blend_premultiplied, NULL, p->width, p->height, NULL);
    }
    if (p->overlay && p->overlay_w > 0 && p->overlay_h > 0 &&
        seam_layer(&S.overlay, &S.overlay_srv, &S.overlay_w, &S.overlay_h, DXGI_FORMAT_R8G8B8A8_UNORM, p->overlay,
                   (UINT)p->overlay_w, (UINT)p->overlay_h, (UINT)p->overlay_w * 4u)) {
        const int native = (UINT)p->overlay_w == (UINT)(view_w + 0.5f) && (UINT)p->overlay_h == (UINT)(view_h + 0.5f);
        set_pass(rect, k_full_uv, NULL, 0.0f);
        draw_pass(R.ps[D3D11_SHADER_PS_COPY], S.overlay_srv, native ? R.point_clamp : R.linear_clamp, R.blend_premultiplied,
                  NULL, p->width, p->height, NULL);
    }
    unbind_views();
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    R.bound.valid = 0;
    frame_gpu_end();
    return present_submit(p->vsync, 0);
}

int d3d11_seam_present_scene(const d3d11_seam_present_t* p) {
    d3dr_target_t* t = S.t;
    ID3D11ShaderResourceView* picture;
    unsigned long selfmod_now;
    int presented = 0;
    if (!seam_view_ok(p) || !S.frame_open || !t || !target_usable(t) || !window_host_frames_allowed()) return 0;
    if (R.batch_dev == &S.dev) flush_for(FLUSH_FRAME);
    if (R.fx.sky_drawing) d3d11_be_sky_end();
    frame_gpu_mark(FM_GPU_SCENE);
    picture = compose_water(t);
    frame_gpu_mark(FM_GPU_WATER);
    keep_last_frame(t, picture == t->water_output_srv ? t->water_output : t->single);
    R.ao.frame = ao_frame_for(t) ? t : NULL;
    d3d11rt_resume();
    if (seam_frame_target(t->width, t->height)) {
        update_gamma(&S.gamma);
        ID3D11DeviceContext_OMSetRenderTargets(RCTX, 1, &S.frame_rtv, NULL);
        R.bound.valid = 0;
        set_pass(k_full_rect, k_full_uv, NULL, 0.0f);
        draw_pass(R.ps[D3D11_SHADER_PS_PRESENT], picture, R.point_clamp, R.blend_none, NULL, t->width, t->height, NULL);
        frame_gpu_mark(FM_GPU_COMPOSE);
        if (R.ao.frame) apply_ambient_occlusion(R.ao.frame, S.frame_rtv, picture);
        if (jpt_geometry_enabled() && S.ao_gameplay) {
            const jpt_geometry_packet_t* geometry = jpt_geometry_consume(jpt_session_world_generation(), R.generation);
            if (draw_geometry(S.frame_rtv, t->width, t->height, geometry) == 2 && jpt_geometry_uploaded())
                host_log("geometry", "D3D11 uploaded mesh %08X, world %u (cached across frames)", geometry->mesh, geometry->world);
        }
        frame_gpu_mark(FM_GPU_AO);
        unbind_views();
        presented = seam_present_window(p, S.frame_srv, t->width, t->height, D3D11_SHADER_PS_COPY);
    } else {
        frame_gpu_end();
    }
    R.ao.frame = NULL;
    R.ao.marking = R.ao.level != JPT_AO_OFF && assao_ready();
    t->frame_started = 0;
    t->ao_scene = 0;
    t->water_active = 0;
    S.frame_open = 0;
    selfmod_now = selfmod_entries();
    R.selfmod_hw += selfmod_now - R.selfmod_mark;
    R.selfmod_mark = selfmod_now;
    if (!presented) return 0;
    R.frames_hw++;
    if (!R.first_frame_logged) {
        R.first_frame_logged = 1;
        host_log("renderer", "first hardware frame presented: %llu draw calls, %llu triangles, %llu textures bound so far",
                 R.draw_calls, R.triangles, R.textures_bound);
    } else if (host_perf_logging() && now_seconds() - R.last_summary >= SUMMARY_INTERVAL) {
        R.last_summary = now_seconds();
        log_metric_lines("summary:");
        log_state_classes();
    }
    return 1;
}

int d3d11_seam_present_picture(const d3d11_seam_present_t* p, const void* pixels, int w, int h, int pitch, int rgb565) {
    const size_t texels = (size_t)w * (size_t)h;
    const BYTE* in = (const BYTE*)pixels;
    uint32_t* rows;
    if (!seam_view_ok(p) || !pixels || w <= 0 || h <= 0 || (UINT)w > SEAM_MAX_SIDE || (UINT)h > SEAM_MAX_SIDE ||
        pitch < w * (rgb565 ? 2 : 4) || !window_host_frames_allowed() || !seam_ready())
        return 0;
    seam_close_frame();
    if (S.rows_cap < texels * 4u) {
        uint32_t* grown = (uint32_t*)realloc(S.rows, texels * 4u);
        if (!grown) return 0;
        S.rows = grown;
        S.rows_cap = texels * 4u;
    }
    rows = S.rows;
    for (int y = 0; y < h; y++, in += pitch) {
        uint32_t* out = rows + (size_t)y * (size_t)w;
        if (rgb565) {
            const uint16_t* row = (const uint16_t*)(const void*)in;
            for (int x = 0; x < w; x++) out[x] = R.rgb565_table[row[x]];
        } else {
            const uint32_t* row = (const uint32_t*)(const void*)in;
            for (int x = 0; x < w; x++) out[x] = row[x] | 0xFF000000u;
        }
    }
    d3d11rt_resume();
    if (!seam_layer(&S.picture, &S.picture_srv, &S.picture_w, &S.picture_h, DXGI_FORMAT_B8G8R8A8_UNORM, rows, (UINT)w, (UINT)h,
                    (UINT)w * 4u))
        return 0;
    frame_gpu_begin();
    update_gamma(&S.gamma);
    if (!seam_present_window(p, S.picture_srv, (UINT)w, (UINT)h, D3D11_SHADER_PS_PRESENT)) return 0;
    R.frames_dib++;
    return 1;
}

/* video_hd.c's passes (video_gpu.c) straight into the window's back buffer, as the x86 host draws them on its video surface. */
int d3d11_seam_present_video(const d3d11_seam_present_t* p, const video_gpu_frame_t* f, const vl_layout_t* layout,
                             const d3d11_seam_subtitle_t* subtitle) {
    ID3D11RenderTargetView* rtv;
    video_gpu_frame_t frame;
    int drawn = 1;
    if (!p || !p->window || !p->width || !p->height || (f && !layout) || !window_host_frames_allowed() || !seam_ready()) return 0;
    seam_close_frame();
    d3d11rt_resume();
    if (S.video && S.video_ctx != RCTX) {
        video_gpu_destroy(S.video);
        S.video = NULL;
    }
    if (!S.video) {
        if (!video_gpu_create(R.dev, RCTX, &S.video)) {
            host_log("d3d11", "HD video passes: %s", video_gpu_error());
            return 0;
        }
        S.video_ctx = RCTX;
    }
    frame_gpu_begin();
    rtv = present_target(p->window, p->width, p->height);
    if (!rtv) {
        frame_gpu_end();
        return 0;
    }
    if (f) {
        frame = *f;
        frame.gamma = (const uint16_t*)&S.gamma;
        drawn = video_gpu_draw(S.video, &frame, layout, (int)p->width, (int)p->height, rtv);
    } else {
        video_gpu_draw_black(S.video, rtv);
    }
    if (drawn && subtitle && subtitle->pixels) {
        video_subtitle_image_t image;
        image.pixels = subtitle->pixels;
        image.x = subtitle->x, image.y = subtitle->y, image.w = subtitle->w, image.h = subtitle->h;
        image.generation = subtitle->generation;
        d3dr_draw_video_subtitle(rtv, (int)p->width, (int)p->height, &image);
    }
    unbind_views();
    ID3D11DeviceContext_OMSetRenderTargets(RCTX, 0, NULL, NULL);
    R.bound.valid = 0;
    frame_gpu_end();
    if (!drawn) {
        host_log("d3d11", "HD video frame: %s", video_gpu_error());
        return 0;
    }
    if (!present_submit(p->vsync, 0)) return 0;
    R.frames_dib++;
    return 1;
}
#endif
