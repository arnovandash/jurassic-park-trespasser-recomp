#include "linux_memory.h"

#include <stdio.h>
#include <string.h>

#include "frame_metrics.h"
#include "linux_log.h"

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <psapi.h>
#elif defined(__APPLE__)
#include <mach/mach.h>
#include <sys/sysctl.h>
#endif

#define SAMPLE_MS 1000.0
#define LOG_MS 10000.0
#define LOW_CAP (2ull << 30)
#define MB (1024.0 * 1024.0)
#define GB (MB * 1024.0)

uint64_t lx_memory_cache_budget(uint64_t ram_total) {
    const uint64_t b = ram_total / 16u;
    return b < LX_CACHE_BUDGET_FLOOR ? LX_CACHE_BUDGET_FLOOR : b > LX_CACHE_BUDGET_CEILING ? LX_CACHE_BUDGET_CEILING : b;
}

int lx_memory_low(int was_low, uint64_t available, uint64_t total) {
    uint64_t enter = total / 10u;
    if (enter > LOW_CAP) enter = LOW_CAP;
    return available < (was_low ? enter + enter / 2u : enter);
}

uint64_t lx_memory_budget_now(uint64_t ram_total, int low) {
    return low ? LX_CACHE_BUDGET_FLOOR : lx_memory_cache_budget(ram_total);
}

#if !defined(_WIN32) && !defined(__APPLE__)
/* "Key:   1234 kB" lines of a /proc file; returns how many of the keys were found. */
static int read_kb(const char* path, const char* const* keys, uint64_t* out, int n) {
    char line[256];
    int found = 0;
    FILE* f = fopen(path, "r");
    if (!f) return 0;
    while (found < n && fgets(line, sizeof line, f)) {
        for (int i = 0; i < n; i++) {
            const size_t k = strlen(keys[i]);
            unsigned long long kb;
            if (strncmp(line, keys[i], k) || line[k] != ':' || sscanf(line + k + 1, "%llu", &kb) != 1) continue;
            out[i] = (uint64_t)kb * 1024u;
            found++;
            break;
        }
    }
    fclose(f);
    return found;
}
#endif

static int read_system(lx_memory_t* m) {
#if defined(_WIN32)
    MEMORYSTATUSEX ms;
    PROCESS_MEMORY_COUNTERS_EX pc;
    memset(&pc, 0, sizeof pc);
    pc.cb = sizeof pc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pc, sizeof pc)) {
        m->process = pc.WorkingSetSize;
        m->process_peak = pc.PeakWorkingSetSize;
        m->process_private = pc.PrivateUsage;
    }
    ms.dwLength = sizeof ms;
    if (!GlobalMemoryStatusEx(&ms)) return 0;
    m->ram_total = ms.ullTotalPhys;
    m->ram_available = ms.ullAvailPhys;
    return 1;
#elif defined(__APPLE__)
    /* No /proc: the process from task_info (its physical footprint is what macOS charges it, the counterpart of private),
     * RAM from hw.memsize and the VM statistics (free, inactive and purgeable pages: what can be had without swapping). */
    task_vm_info_data_t vm;
    mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
    vm_statistics64_data_t st;
    mach_msg_type_number_t st_count = HOST_VM_INFO64_COUNT;
    uint64_t total = 0;
    size_t len = sizeof total;
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&vm, &count) == KERN_SUCCESS) {
        m->process = vm.resident_size;
        m->process_peak = vm.resident_size_peak;
        m->process_private = vm.phys_footprint;
    }
    if (sysctlbyname("hw.memsize", &total, &len, NULL, 0) != 0 || !total) return 0;
    if (host_statistics64(mach_host_self(), HOST_VM_INFO64, (host_info64_t)&st, &st_count) != KERN_SUCCESS) return 0;
    m->ram_total = total;
    m->ram_available = ((uint64_t)st.free_count + st.inactive_count + st.purgeable_count) * (uint64_t)vm_kernel_page_size;
    return 1;
#else
    static const char* const k_ram[] = { "MemTotal", "MemAvailable" };
    static const char* const k_process[] = { "VmRSS", "VmHWM", "RssAnon" };
    uint64_t ram[2] = { 0, 0 }, process[3] = { 0, 0, 0 };
    read_kb("/proc/self/status", k_process, process, 3);
    m->process = process[0];
    m->process_peak = process[1];
    m->process_private = process[2];
    if (read_kb("/proc/meminfo", k_ram, ram, 2) != 2) return 0;
    m->ram_total = ram[0];
    m->ram_available = ram[1];
    return 1;
#endif
}

int lx_memory_read(lx_memory_t* out, lx_gpu_memory_fn gpu) {
    memset(out, 0, sizeof *out);
    if (gm_ready()) gm_usage(&out->guest);
    if (gpu && !gpu(&out->gpu_budget, &out->gpu_usage)) out->gpu_budget = out->gpu_usage = 0;
    return read_system(out);
}

int lx_memory_low_now(void) {
    lx_memory_t m;
    memset(&m, 0, sizeof m);
    return read_system(&m) && lx_memory_low(0, m.ram_available, m.ram_total);
}

void lx_memory_format(const lx_memory_t* m, int low, char* out, size_t cap) {
    char video[96];
    if (!cap) return;
    if (m->gpu_budget)
        snprintf(video, sizeof video, "%.0f MB used of a %.0f MB budget", m->gpu_usage / MB, m->gpu_budget / MB);
    else
        snprintf(video, sizeof video, "n/a (the renderer does not report it)");
    snprintf(out, cap, "RAM %.1f GB, %.2f GB available%s | process %.0f MB resident (peak %.0f MB), %.0f MB private | "
             "guest window %.0f MB reserved in %u regions, heap %.1f MB in %u blocks (peak %.1f MB) | video memory %s | "
             "host cache budget %.0f MB",
             m->ram_total / GB, m->ram_available / GB, low ? " (low)" : "", m->process / MB, m->process_peak / MB,
             m->process_private / MB, m->guest.reserved / MB, m->guest.regions, m->guest.heap_bytes / MB,
             m->guest.heap_blocks, m->guest.heap_peak / MB, video, lx_memory_budget_now(m->ram_total, low) / MB);
}

static struct {
    int started, low;
    double next_sample_ms, next_log_ms;
    unsigned samples, low_samples, low_entries;
    uint64_t available_min, private_peak, process_peak, reserved_peak, heap_peak, gpu_peak, gpu_budget;
} S;

void lx_memory_reset(void) { memset(&S, 0, sizeof S); }

unsigned lx_memory_samples(void) { return S.samples; }

static void note_peaks(const lx_memory_t* m, int low) {
    S.samples++;
    S.low_samples += low != 0;
    S.low_entries += low && (!S.started || !S.low);
    if (S.samples == 1 || m->ram_available < S.available_min) S.available_min = m->ram_available;
    if (m->process_private > S.private_peak) S.private_peak = m->process_private;
    if (m->process_peak > S.process_peak) S.process_peak = m->process_peak;
    if (m->guest.reserved > S.reserved_peak) S.reserved_peak = m->guest.reserved;
    if (m->guest.heap_peak > S.heap_peak) S.heap_peak = m->guest.heap_peak;
    if (m->gpu_usage > S.gpu_peak) {
        S.gpu_peak = m->gpu_usage;
        S.gpu_budget = m->gpu_budget;
    }
}

void lx_memory_frame(double now_ms, lx_gpu_memory_fn gpu) {
    lx_memory_t m;
    char line[640];
    int low;
    if (S.started && now_ms < S.next_sample_ms) return;
    S.next_sample_ms = now_ms + SAMPLE_MS;
    if (!lx_memory_read(&m, gpu)) return;
    low = lx_memory_low(S.low, m.ram_available, m.ram_total);
    fm_note_memory(low, m.ram_available / MB);
    note_peaks(&m, low);
    if (S.started && low == S.low && now_ms < S.next_log_ms) return;
    lx_memory_format(&m, low, line, sizeof line);
    lx_log("memory", "%s%s", !S.started ? "" : low != S.low ? (low ? "low memory: " : "memory no longer low: ") : "", line);
    S.started = 1;
    S.low = low;
    S.next_log_ms = now_ms + LOG_MS;
}

void lx_memory_log_summary(void) {
    char video[96];
    if (!S.samples) return;
    if (S.gpu_budget)
        snprintf(video, sizeof video, "%.0f MB (budget then %.0f MB)", S.gpu_peak / MB, S.gpu_budget / MB);
    else
        snprintf(video, sizeof video, "n/a");
    lx_log("memory", "session: %u samples, %u of them with memory low (%u times) | least RAM available %.2f GB | process "
           "peak %.0f MB resident, %.0f MB private | guest window peak %.0f MB reserved, heap peak %.1f MB | video memory "
           "peak %s", S.samples, S.low_samples, S.low_entries, S.available_min / GB, S.process_peak / MB, S.private_peak / MB, S.reserved_peak / MB, S.heap_peak / MB, video);
}
