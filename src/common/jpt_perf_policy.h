/* What the performance optimizations turn on for the chosen renderer (both hosts). Command-line overrides
 * (-1: not given) win over the policy for controlled comparisons. */
#ifndef JPT_PERF_POLICY_H
#define JPT_PERF_POLICY_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int requested; /* 1 unless the command line turned them off */
    int renderer;  /* jpt_renderer_t as configured; auto resolves to the platform default */
    int is_windows;
    int force_threaded, force_low_latency, force_shader_cache, force_bindless;
    int force_frame_queue; /* 1 or 2; -1 not given */
} jpt_perf_request_t;

typedef struct {
    int threaded;
    int threaded_needs_driver_lists; /* Direct3D 11: the policy's render thread only with native command lists */
    unsigned frame_queue;
    int low_latency;
    int shader_cache; /* persistent Direct3D 11 shader and Vulkan pipeline caches */
    int bindless;     /* Vulkan descriptor indexing, when the device has it */
    int workers;      /* parallel shader compilation and pipeline prewarming */
} jpt_perf_policy_t;

void jpt_perf_policy_decide(const jpt_perf_request_t* in, jpt_perf_policy_t* out);
/* One log line: requested state, effective values and where each came from. */
void jpt_perf_policy_describe(const jpt_perf_request_t* in, const jpt_perf_policy_t* p, char* out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
