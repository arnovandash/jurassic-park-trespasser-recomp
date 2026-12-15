#define COBJMACROS
#include "d3d11_render_thread.h"

#include <stdio.h>
#include <string.h>

#include "frame_metrics.h"
#include "render_host.h"
#include "render_queue_metrics.h"

typedef struct {
    ID3D11CommandList* list;
    IDXGISwapChain* chain;
    UINT sync_interval, flags;
    int present;
    /* written by the consumer */
    HRESULT hr;
    double replay_ms;
} packet_t;

typedef char packet_fits[sizeof(packet_t) <= JPT_RQ_PAYLOAD_MAX ? 1 : -1];

static struct {
    int configured, needs_driver_lists;
    unsigned max_frames;
    ID3D11Device* dev;
    ID3D11DeviceContext* imm;
    ID3D11DeviceContext* def;
    int driver_lists, deferred_now;
    unsigned epoch;
    jpt_render_queue_t* q;
    jpt_rq_fallback_t fallback;
    jpt_rq_stats_t fed, total;
    unsigned long long snapshot_bytes, lists;
    double replay_ms;
    void (*presented)(const d3d11rt_presented_t* p);
    void (*after_frame)(ID3D11DeviceContext* immediate);
} T;

void d3d11rt_configure(int threaded, unsigned max_frames, int needs_driver_lists) {
    T.configured = threaded != 0;
    T.needs_driver_lists = needs_driver_lists != 0;
    T.max_frames = max_frames < 1u ? 1u : max_frames > JPT_RQ_MAX_FRAMES ? JPT_RQ_MAX_FRAMES : max_frames;
}

int d3d11rt_active(void) { return T.def != NULL; }
int d3d11rt_threaded(void) { return T.def && jpt_rq_threaded(T.q); }
ID3D11DeviceContext* d3d11rt_ctx(void) { return T.deferred_now ? T.def : T.imm; }
unsigned d3d11rt_epoch(void) { return T.epoch; }
void d3d11rt_on_presented(void (*fn)(const d3d11rt_presented_t* p)) { T.presented = fn; }
void d3d11rt_after_frame(void (*fn)(ID3D11DeviceContext* immediate)) { T.after_frame = fn; }

static int execute(void* user, jpt_rq_item_t* item) {
    packet_t* p = (packet_t*)item->payload;
    int64_t start = jpt_rq_now_ns(), replayed;
    (void)user;
    p->hr = S_OK;
    if (p->list) {
        ID3D11DeviceContext_ExecuteCommandList(T.imm, p->list, FALSE);
        ID3D11CommandList_Release(p->list);
        p->list = NULL;
    }
    replayed = jpt_rq_now_ns();
    p->replay_ms = (double)(replayed - start) / 1e6;
    if (p->present) {
        p->hr = IDXGISwapChain_Present(p->chain, p->sync_interval, p->flags);
        item->present_ms = (double)(jpt_rq_now_ns() - replayed) / 1e6;
        IDXGISwapChain_Release(p->chain);
        p->chain = NULL;
    }
    if (item->frame && T.after_frame) T.after_frame(T.imm);
    return JPT_RQ_OK;
}

static void complete(void* user, const jpt_rq_item_t* item) {
    const packet_t* p = (const packet_t*)item->payload;
    (void)user;
    T.replay_ms += p->replay_ms;
    fm_time(FM_T_REPLAY, p->replay_ms);
    if (p->present && T.presented) {
        d3d11rt_presented_t done;
        done.hr = p->hr;
        done.present_ms = item->present_ms;
        done.done_ns = item->done_ns;
        T.presented(&done);
    }
}

static void feed_metrics(void) {
    jpt_rq_stats_t now;
    if (!T.q) return;
    jpt_rq_get_stats(T.q, &now);
    rq_metrics_feed(&now, &T.fed);
}

int d3d11rt_start(ID3D11Device* device, ID3D11DeviceContext* immediate) {
    D3D11_FEATURE_DATA_THREADING threading;
    jpt_rq_config_t cfg;
    HRESULT hr;
    d3d11rt_stop();
    T.dev = device;
    T.imm = immediate;
    T.deferred_now = 0;
    T.epoch++;
    T.fallback = JPT_RQ_FALLBACK_DISABLED;
    if (!T.configured || !device || !immediate) return 0;
    memset(&threading, 0, sizeof threading);
    if (FAILED(ID3D11Device_CheckFeatureSupport(device, D3D11_FEATURE_THREADING, &threading, sizeof threading)))
        memset(&threading, 0, sizeof threading);
    T.driver_lists = threading.DriverCommandLists != 0;
    if (T.needs_driver_lists && !T.driver_lists) {
        T.fallback = JPT_RQ_FALLBACK_UNSUPPORTED;
        host_log("renderer", "threaded rendering off: the driver does not record command lists itself (the runtime "
                 "would emulate them, slower than rendering directly); rendering on the guest thread");
        return 0;
    }
    hr = ID3D11Device_CreateDeferredContext(device, 0, &T.def);
    if (FAILED(hr) || !T.def) {
        T.def = NULL;
        T.fallback = JPT_RQ_FALLBACK_UNSUPPORTED;
        host_log("renderer", "threaded rendering off: no deferred context (HRESULT 0x%08lX); rendering on the guest thread",
                 (unsigned long)hr);
        return 0;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.max_frames = T.max_frames;
    cfg.threaded = 1;
    cfg.execute = execute;
    cfg.complete = complete;
    T.q = jpt_rq_create(&cfg);
    if (!T.q) {
        ID3D11DeviceContext_Release(T.def);
        T.def = NULL;
        T.fallback = JPT_RQ_FALLBACK_THREAD_START;
        return 0;
    }
    jpt_rq_get_stats(T.q, &T.fed);
    T.fallback = jpt_rq_fallback(T.q);
    T.deferred_now = 1;
    T.epoch++;
    fm_set_render_thread(jpt_rq_threaded(T.q));
    host_log("renderer", "threaded rendering: %s, frame queue %u, %s command lists%s%s",
             jpt_rq_threaded(T.q) ? "render thread running" : "render thread unavailable, command lists run on the guest thread",
             T.max_frames, T.driver_lists ? "driver" : "runtime-emulated",
             T.fallback != JPT_RQ_FALLBACK_NONE ? "; " : "", T.fallback != JPT_RQ_FALLBACK_NONE ? jpt_rq_fallback_name(T.fallback) : "");
    return 1;
}

static void accumulate_total(void) {
    jpt_rq_stats_t now;
    if (!T.q) return;
    jpt_rq_get_stats(T.q, &now);
    T.total.packets += now.packets;
    T.total.frames += now.frames;
    T.total.frames_async += now.frames_async;
    T.total.frames_sync += now.frames_sync;
    T.total.inline_packets += now.inline_packets;
    T.total.failures += now.failures;
    for (int i = 0; i < JPT_RQ_BARRIER_COUNT; i++) T.total.barriers[i] += now.barriers[i];
    T.total.payload_bytes += now.payload_bytes;
    if (now.depth_high_water > T.total.depth_high_water) T.total.depth_high_water = now.depth_high_water;
    if (now.frames_high_water > T.total.frames_high_water) T.total.frames_high_water = now.frames_high_water;
    T.total.depth_samples += now.depth_samples;
    T.total.depth_sum += now.depth_sum;
    T.total.producer_wait_ms += now.producer_wait_ms;
    T.total.barrier_wait_ms += now.barrier_wait_ms;
    T.total.consumer_wait_ms += now.consumer_wait_ms;
    T.total.exec_ms += now.exec_ms;
    T.total.present_ms += now.present_ms;
    if (now.fallback != JPT_RQ_FALLBACK_NONE) T.total.fallback = now.fallback;
}

static void submit_list(int frame, IDXGISwapChain* chain, UINT sync_interval, UINT flags) {
    packet_t p;
    int64_t start = jpt_rq_now_ns();
    memset(&p, 0, sizeof p);
    if (FAILED(ID3D11DeviceContext_FinishCommandList(T.def, FALSE, &p.list))) p.list = NULL;
    fm_time(FM_T_RECORD, (double)(jpt_rq_now_ns() - start) / 1e6);
    T.lists++;
    T.epoch++;
    if (frame && chain) {
        p.present = 1;
        p.chain = chain;
        p.sync_interval = sync_interval;
        p.flags = flags;
        IDXGISwapChain_AddRef(chain);
    }
    jpt_rq_submit(T.q, &p, sizeof p, frame);
}

void d3d11rt_acquire(jpt_rq_barrier_t reason) {
    if (!T.def || !T.deferred_now) return;
    submit_list(0, NULL, 0, 0);
    T.deferred_now = 0;
    T.epoch++;
    jpt_rq_drain(T.q, reason);
}

void d3d11rt_resume(void) {
    if (!T.def || T.deferred_now) return;
    T.deferred_now = 1;
    T.epoch++;
}

int d3d11rt_present(IDXGISwapChain* chain, UINT sync_interval, UINT flags) {
    if (!T.def) return 0;
    T.deferred_now = 1;
    submit_list(1, chain, sync_interval, flags);
    fm_count(FM_REC_FRAMES, 1);
    fm_note_queue_depth(jpt_rq_pending(T.q));
    jpt_rq_poll(T.q);
    feed_metrics();
    return 1;
}

void d3d11rt_stop(void) {
    if (!T.def) return;
    d3d11rt_acquire(JPT_RQ_BARRIER_DEVICE);
    feed_metrics();
    accumulate_total();
    jpt_rq_destroy(T.q);
    T.q = NULL;
    ID3D11DeviceContext_Release(T.def);
    T.def = NULL;
    T.deferred_now = 0;
    T.epoch++;
    fm_set_render_thread(0);
}

static UINT format_bytes(DXGI_FORMAT format) {
    switch (format) {
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_A8_UNORM: return 1;
    case DXGI_FORMAT_R8G8_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_B5G6R5_UNORM:
    case DXGI_FORMAT_B5G5R5A1_UNORM:
    case DXGI_FORMAT_B4G4R4A4_UNORM: return 2;
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM: return 8;
    case DXGI_FORMAT_R32G32B32A32_FLOAT: return 16;
    default: return 4;
    }
}

/* Texel (or buffer byte) size, and for a whole-subresource update its payload. */
static UINT element_bytes(ID3D11Resource* resource, UINT subresource, size_t* whole) {
    D3D11_RESOURCE_DIMENSION dim;
    ID3D11Resource_GetType(resource, &dim);
    if (dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D) {
        D3D11_TEXTURE2D_DESC d;
        UINT bytes, mip;
        ID3D11Texture2D_GetDesc((ID3D11Texture2D*)resource, &d);
        bytes = format_bytes(d.Format);
        mip = d.MipLevels ? subresource % d.MipLevels : 0;
        if (whole) {
            UINT w = d.Width >> mip, h = d.Height >> mip;
            *whole = (size_t)(w ? w : 1) * (h ? h : 1) * bytes;
        }
        return bytes;
    }
    if (whole) {
        *whole = 0;
        if (dim == D3D11_RESOURCE_DIMENSION_BUFFER) {
            D3D11_BUFFER_DESC b;
            ID3D11Buffer_GetDesc((ID3D11Buffer*)resource, &b);
            *whole = b.ByteWidth;
        }
    }
    return 1;
}

void d3d11rt_update_subresource(ID3D11Resource* resource, UINT subresource, const D3D11_BOX* box, const void* data,
                                UINT row_pitch, UINT depth_pitch, int kind) {
    ID3D11DeviceContext* ctx = d3d11rt_ctx();
    const BYTE* src = (const BYTE*)data;
    if (T.deferred_now) {
        size_t whole = 0;
        UINT bytes = element_bytes(resource, subresource, box ? NULL : &whole);
        if (box) {
            UINT rows = box->bottom > box->top ? box->bottom - box->top : 1u;
            d3d11rt_note_snapshot((size_t)rows * (box->right - box->left) * bytes, kind);
            if (!T.driver_lists && (box->left || box->top || box->front))
                src -= (size_t)box->front * depth_pitch + (size_t)box->top * row_pitch + (size_t)box->left * bytes;
        } else {
            d3d11rt_note_snapshot(whole, kind);
        }
    }
    ID3D11DeviceContext_UpdateSubresource(ctx, resource, subresource, box, src, row_pitch, depth_pitch);
}

void d3d11rt_note_snapshot(size_t bytes, int kind) {
    static const fm_counter_t by_kind[] = { FM_REC_GEOMETRY_BYTES, FM_REC_TEXTURE_BYTES, FM_REC_COMPOSITE_BYTES,
                                            FM_REC_OTHER_BYTES };
    if (!T.deferred_now) return;
    T.snapshot_bytes += bytes;
    fm_count(FM_RT_SNAPSHOT_BYTES, bytes);
    fm_count(by_kind[kind >= 0 && kind <= D3D11RT_DATA_OTHER ? kind : D3D11RT_DATA_OTHER], bytes);
}

double d3d11rt_guest_wait_ms(void) {
    jpt_rq_stats_t now;
    double ms = T.total.producer_wait_ms + T.total.barrier_wait_ms;
    if (!T.q) return ms;
    jpt_rq_get_stats(T.q, &now);
    return ms + now.producer_wait_ms + now.barrier_wait_ms;
}

void d3d11rt_get_stats(jpt_rq_stats_t* out) {
    jpt_rq_get_stats(T.q, out);
}

void d3d11rt_summary(void) {
    jpt_rq_stats_t s;
    char barriers[256];
    size_t used = 0;
    if (!T.configured) return;
    accumulate_total();
    s = T.total;
    if (T.q) memset(&T.total, 0, sizeof T.total);
    barriers[0] = 0;
    for (int i = 0; i < JPT_RQ_BARRIER_COUNT && used < sizeof barriers; i++)
        if (s.barriers[i])
            used += (size_t)snprintf(barriers + used, sizeof barriers - used, "%s%s %llu", used ? ", " : "",
                                     jpt_rq_barrier_name((jpt_rq_barrier_t)i), s.barriers[i]);
    host_log("renderer", "threaded rendering (Direct3D 11): %llu frames, %llu on the render thread, %llu on the guest "
             "thread | %llu command lists, %.1f MB of upload data recorded into them | packets pending at any submission "
             "(frame or not, the executing one included) average %.2f, high %u | guest waited "
             "%.0f ms for a queue slot, %.0f ms for an idle render thread | frames queued at most %u | render thread busy %.0f ms (replay %.0f ms, "
             "Present %.0f ms), idle %.0f ms | idle waits by reason: %s | fallback: %s",
             s.frames, s.frames_async, s.frames_sync, T.lists, T.snapshot_bytes / 1048576.0,
             s.depth_samples ? (double)s.depth_sum / (double)s.depth_samples : 0.0, s.depth_high_water,
             s.producer_wait_ms, s.barrier_wait_ms, s.frames_high_water, s.exec_ms, T.replay_ms, s.present_ms, s.consumer_wait_ms,
             barriers[0] ? barriers : "none", jpt_rq_fallback_name(T.def ? s.fallback : T.fallback));
}
