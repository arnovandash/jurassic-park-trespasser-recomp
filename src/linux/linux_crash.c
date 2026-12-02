#include "linux_crash.h"

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include "crash_dump.h"
#elif defined(__APPLE__)
#include <execinfo.h>
#include <mach-o/dyld.h>
#include <mach-o/getsect.h>
#include <mach/mach.h>
#include <mach/mach_vm.h>
#include <pthread.h>
#include <sys/mman.h>
#include <unistd.h>
#else
#include <execinfo.h>
#include <link.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <ucontext.h>
#include <unistd.h>
#endif

#include "engine_mode.h"
#include "guest_memory.h"
#include "guest_thunks.h"
#include "linux_log.h"
#include "recomp_types.h"

#define REPORT_BYTES 4096
#define ALT_STACK_BYTES 65536
#define BACKTRACE_FRAMES 48
#define GREG_RIP 16
#define GREG_RSP 15
#define PAGE 4096
#define STACK_SCAN_BYTES 8192
#define MAX_CANDIDATES 40

static volatile uint32_t s_present_stage, s_audio_stage, s_import_va;
static volatile uintptr_t s_load_base, s_text_lo, s_text_hi;
static const char *s_build_version, *s_build_commit;
static int s_build_dirty;
static __thread uint32_t t_guest_id, t_guest_entry;

static const char* const k_present_names[] = { "none", "PRESENT_BEGIN", "TEXTURE_LOCK", "TEXTURE_UPLOAD", "RENDER_CLEAR", "RENDER_TEXTURE",
                                               "RENDER_PRESENT", "EVENT_PUMP", "FRAME_HOOK", "PRESENT_END" };
static const char* const k_audio_names[] = { "none", "AUDIO_DEVICE_OPEN", "STREAM_THREAD", "GUEST_AUDIO_THREAD", "BUFFER_LOCK", "BUFFER_UNLOCK",
                                             "DSOUND_METHOD" };

void lx_crash_set_build(const char* version, const char* commit, int dirty) {
    s_build_version = version;
    s_build_commit = commit;
    s_build_dirty = dirty != 0;
}

void lx_crash_present_stage(lx_present_stage_t stage) { __atomic_store_n(&s_present_stage, (uint32_t)stage, __ATOMIC_RELAXED); }
void lx_crash_audio_stage(lx_audio_stage_t stage) { __atomic_store_n(&s_audio_stage, (uint32_t)stage, __ATOMIC_RELAXED); }
void lx_crash_import(uint32_t thunk_va) { __atomic_store_n(&s_import_va, thunk_va, __ATOMIC_RELAXED); }
void lx_crash_thread_started(uint32_t id, uint32_t entry) { t_guest_id = id, t_guest_entry = entry; }
void lx_crash_thread_ended(void) { t_guest_id = 0, t_guest_entry = 0; }

typedef struct {
    char text[REPORT_BYTES];
    int len;
} out_t;

static void put_str(out_t* o, const char* s) {
    while (*s && o->len < REPORT_BYTES - 1) o->text[o->len++] = *s++;
}

static void put_hex(out_t* o, uint64_t v) {
    static const char digits[] = "0123456789abcdef";
    char tmp[16];
    int n = 0;
    do {
        tmp[n++] = digits[v & 15];
        v >>= 4;
    } while (v);
    put_str(o, "0x");
    while (n && o->len < REPORT_BYTES - 1) o->text[o->len++] = tmp[--n];
}

static void put_dec(out_t* o, int64_t v) {
    char tmp[21];
    int n = 0;
    uint64_t u = v < 0 ? (uint64_t)-v : (uint64_t)v;
    if (v < 0) put_str(o, "-");
    do {
        tmp[n++] = (char)(48 + u % 10);
        u /= 10;
    } while (u);
    while (n && o->len < REPORT_BYTES - 1) o->text[o->len++] = tmp[--n];
}

static const char* name_of(const char* const* names, unsigned count, uint32_t i) { return i < count ? names[i] : "?"; }

static void field(out_t* o, const char* label, uint64_t value) {
    put_str(o, "  ");
    put_str(o, label);
    put_str(o, " ");
    put_hex(o, value);
    put_str(o, "\n");
}

#ifdef _WIN32
static void put_fault_mapping(out_t* o, uintptr_t addr) {
    MEMORY_BASIC_INFORMATION m;
    if (!addr || !VirtualQuery((void*)addr, &m, sizeof m)) return;
    put_str(o, "  fault mapping      ");
    put_hex(o, (uint64_t)(uintptr_t)m.BaseAddress);
    put_str(o, "-");
    put_hex(o, (uint64_t)(uintptr_t)m.BaseAddress + m.RegionSize);
    put_str(o, " state ");
    put_hex(o, m.State);
    put_str(o, " protect ");
    put_hex(o, m.Protect);
    put_str(o, "\n");
}

static uint64_t host_thread_id(void) { return GetCurrentThreadId(); }
#elif defined(__APPLE__)
/* The Mach region holding fault_address and its protection, in the /proc/self/maps style (a Mach trap, safe in the handler). */
static void put_fault_mapping(out_t* o, uintptr_t addr) {
    mach_vm_address_t lo = addr;
    mach_vm_size_t size = 0;
    vm_region_basic_info_data_64_t info;
    mach_msg_type_number_t count = VM_REGION_BASIC_INFO_COUNT_64;
    mach_port_t object = MACH_PORT_NULL;
    if (!addr) return;
    if (mach_vm_region(mach_task_self(), &lo, &size, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&info, &count, &object) != KERN_SUCCESS ||
        (uint64_t)addr < lo || (uint64_t)addr >= lo + size)
        return;
    put_str(o, "  fault mapping      ");
    put_hex(o, lo);
    put_str(o, "-");
    put_hex(o, lo + size);
    put_str(o, (info.protection & VM_PROT_READ) ? " r" : " -");
    put_str(o, (info.protection & VM_PROT_WRITE) ? "w" : "-");
    put_str(o, (info.protection & VM_PROT_EXECUTE) ? "x" : "-");
    put_str(o, info.shared ? "s\n" : "p\n");
}

static uint64_t host_thread_id(void) {
    uint64_t tid = 0;
    pthread_threadid_np(NULL, &tid);
    return tid;
}
#else
static uint64_t host_thread_id(void) { return (uint64_t)syscall(SYS_gettid); }

static int parse_hex_word(const char* s, int len, int* pos, uint64_t* out) {
    uint64_t v = 0;
    int i = *pos, digits = 0;
    while (i < len) {
        char c = s[i];
        uint64_t d;
        if (c >= '0' && c <= '9') d = (uint64_t)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (uint64_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (uint64_t)(c - 'A' + 10);
        else break;
        v = (v << 4) | d;
        i++;
        digits++;
    }
    *pos = i;
    *out = v;
    return digits > 0;
}

/* Async-signal-safe /proc/self/maps scan for the protection flags of fault_address. */
static void put_fault_mapping(out_t* o, uintptr_t addr) {
    char buf[512], line[256];
    int fd, line_len = 0;
    ssize_t n;
    if (!addr) return;
    fd = open("/proc/self/maps", O_RDONLY);
    if (fd < 0) return;
    while ((n = read(fd, buf, sizeof buf)) > 0) {
        for (ssize_t i = 0; i < n; i++) {
            if (buf[i] != '\n') {
                if (line_len < (int)sizeof line - 1) line[line_len++] = buf[i];
                continue;
            }
            line[line_len] = 0;
            {
                int p = 0;
                uint64_t lo = 0, hi = 0;
                if (parse_hex_word(line, line_len, &p, &lo) && p < line_len && line[p++] == '-' &&
                    parse_hex_word(line, line_len, &p, &hi) && (uint64_t)addr >= lo && (uint64_t)addr < hi) {
                    put_str(o, "  fault mapping      ");
                    put_str(o, line);
                    put_str(o, "\n");
                    close(fd);
                    return;
                }
            }
            line_len = 0;
        }
    }
    close(fd);
}
#endif

static int build_report(out_t* o, int signo, int code, void* fault_address, void* host_rip) {
    uint32_t import_va = __atomic_load_n(&s_import_va, __ATOMIC_RELAXED);
    const char* import_name = import_va ? ht_name(import_va) : NULL;
    uintptr_t base = (uintptr_t)gm_base();
    uintptr_t fa = (uintptr_t)fault_address;
    o->len = 0;
    put_str(o, "\n==== trespasser_recomp fatal signal ");
    put_dec(o, signo);
    put_str(o, " si_code ");
    put_dec(o, code);
    put_str(o, "\n");
    if (s_build_version || s_build_commit) {
        put_str(o, "  build              ");
        if (s_build_version) put_str(o, s_build_version);
        if (s_build_commit) {
            put_str(o, " ");
            put_str(o, s_build_commit);
        }
        if (s_build_dirty) put_str(o, " (dirty)");
        put_str(o, "\n");
    }
    field(o, "fault address      ", (uint64_t)fa);
    field(o, "host rip           ", (uint64_t)(uintptr_t)host_rip);
    field(o, "host rip - base    ", (uint64_t)((uintptr_t)host_rip - s_load_base));
    field(o, "load base          ", (uint64_t)s_load_base);
    if (base && fa >= base && fa - base <= UINT32_MAX) {
        uint32_t gva = (uint32_t)(fa - base);
        field(o, "guest base         ", (uint64_t)base);
        field(o, "guest fault va     ", gva);
        if (engine_heaps_guard(gva))
            put_str(o, "  GUARD_PAGE_HIT: past an engine heap that was not asked for the room, a bug of the port\n");
    }
    put_fault_mapping(o, fa);
    put_str(o, "  host thread        ");
    put_dec(o, (int64_t)host_thread_id());
    put_str(o, "\n  guest thread       ");
    put_hex(o, t_guest_id);
    put_str(o, t_guest_id ? " (entry " : " (main, entry ");
    put_hex(o, t_guest_entry);
    put_str(o, ")\n");
    field(o, "guest function     ", g_cur_func);
    field(o, "guest esp          ", g_esp);
    field(o, "guest ebp          ", g_ebp);
    field(o, "guest ecx          ", g_ecx);
    field(o, "guest edx          ", g_edx);
    put_str(o, "  last import        ");
    put_hex(o, import_va);
    put_str(o, " ");
    put_str(o, import_name ? import_name : "-");
    put_str(o, "\n  present stage      ");
    put_str(o, name_of(k_present_names, sizeof k_present_names / sizeof k_present_names[0], __atomic_load_n(&s_present_stage, __ATOMIC_RELAXED)));
    put_str(o, "\n  audio stage        ");
    put_str(o, name_of(k_audio_names, sizeof k_audio_names / sizeof k_audio_names[0], __atomic_load_n(&s_audio_stage, __ATOMIC_RELAXED)));
    put_str(o, "\n  code addresses found on the stack, innermost first (tools/linux_symbolize.sh)\n");
    return o->len;
}

static void write_all(int fd, const char* p, int n) {
    while (n > 0) {
        ssize_t w = write(fd, p, (size_t)n);
        if (w <= 0) return;
        p += w;
        n -= (int)w;
    }
}

#ifdef _WIN32
static int readable(uintptr_t address, size_t bytes) {
    uintptr_t at = address, end = address + bytes;
    while (at < end) {
        MEMORY_BASIC_INFORMATION m;
        if (!VirtualQuery((void*)at, &m, sizeof m) || m.State != MEM_COMMIT || (m.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return 0;
        at = (uintptr_t)m.BaseAddress + m.RegionSize;
    }
    return 1;
}
#elif defined(__APPLE__)
/* mincore works on host pages, 16 KB on Apple Silicon. */
static int readable(uintptr_t address, size_t bytes) {
    size_t hp = (size_t)sysconf(_SC_PAGESIZE);
    char vec[STACK_SCAN_BYTES / PAGE + 2];
    uintptr_t first;
    if (hp < PAGE) hp = PAGE;
    first = address & ~(uintptr_t)(hp - 1);
    if ((address + bytes - first + hp - 1) / hp > sizeof vec) return 0;
    return mincore((const void*)first, address + bytes - first, vec) == 0;
}
#else
static int readable(uintptr_t address, size_t bytes) {
    unsigned char vec[STACK_SCAN_BYTES / PAGE + 2];
    uintptr_t first = address & ~(uintptr_t)(PAGE - 1);
    return mincore((void*)first, address + bytes - first, vec) == 0;
}
#endif

/* The words on the stack that point into the executable's code, as addresses a symbolizer can resolve. */
__attribute__((no_sanitize_address)) static int stack_candidates(out_t* o, uintptr_t sp) {
    const uintptr_t* words = (const uintptr_t*)(sp & ~(uintptr_t)7);
    int found = 0;
    o->len = 0;
    if (!readable((uintptr_t)words, STACK_SCAN_BYTES)) return 0;
    for (unsigned i = 0; i < STACK_SCAN_BYTES / sizeof *words && found < MAX_CANDIDATES; i++) {
        if (words[i] < s_text_lo || words[i] >= s_text_hi) continue;
        put_str(o, "  frame [");
        put_hex(o, words[i]);
        put_str(o, "]\n");
        found++;
    }
    return o->len;
}

static void emit(const int* fds, int count, const char* text, int n) {
    for (int i = 0; i < count; i++)
        if (fds[i] >= 0) write_all(fds[i], text, n);
}

static void emit_report(const int* fds, int count, int signo, int code, void* fault_address, void* host_rip, uintptr_t sp) {
    static out_t report, stack;
    void* frames[BACKTRACE_FRAMES];
    int n = build_report(&report, signo, code, fault_address, host_rip);
    emit(fds, count, report.text, n);
    emit(fds, count, stack.text, stack_candidates(&stack, sp));
    if ((uintptr_t)host_rip >= s_text_lo && (uintptr_t)host_rip < s_text_hi) {
#ifdef _WIN32
        int frames_found = RtlCaptureStackBackTrace(0, BACKTRACE_FRAMES, frames, NULL);
        stack.len = 0;
        for (int i = 0; i < frames_found; i++) {
            put_str(&stack, "  backtrace [");
            put_hex(&stack, (uint64_t)(uintptr_t)frames[i] - s_load_base);
            put_str(&stack, "]\n");
        }
        emit(fds, count, stack.text, stack.len);
#else
        int frames_found = backtrace(frames, BACKTRACE_FRAMES);
        for (int i = 0; i < count; i++)
            if (fds[i] >= 0) backtrace_symbols_fd(frames, frames_found, fds[i]);
#endif
    }
}

int lx_crash_report(int fd, int signo, void* fault_address, void* host_rip) {
    int local = 0;
    emit_report(&fd, 1, signo, 0, fault_address, host_rip, (uintptr_t)&local);
    return 1;
}

#ifdef _WIN32
/* The report names the signal Linux would raise; the exception code is its si_code. */
static int signal_of(DWORD code) {
    switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_STACK_OVERFLOW:
    case EXCEPTION_GUARD_PAGE: return SIGSEGV;
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION: return SIGILL;
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INVALID_OPERATION: return SIGFPE;
    default: return SIGABRT;
    }
}

static LONG WINAPI on_exception(EXCEPTION_POINTERS* e) {
    int fds[2] = { 2, lx_log_fd() };
    const EXCEPTION_RECORD* r = e ? e->ExceptionRecord : NULL;
    const CONTEXT* c = e ? e->ContextRecord : NULL;
    void* fault = r && r->NumberParameters >= 2 ? (void*)r->ExceptionInformation[1] : NULL;
    emit_report(fds, 2, r ? signal_of(r->ExceptionCode) : SIGABRT, r ? (int)r->ExceptionCode : 0, fault, c ? (void*)c->Rip : NULL,
                c ? (uintptr_t)c->Rsp : 0);
    jpt_crash_dump_write(e, GetCurrentThreadId());
    return EXCEPTION_CONTINUE_SEARCH;
}

void lx_crash_end_process(int code) {
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), (UINT)code);
}

const char* host_log_path(void) { return lx_log_path(); }

void host_log_raw(const char* text, unsigned len) {
    int fds[2] = { 2, lx_log_fd() };
    emit(fds, 2, text, (int)len);
}

static void on_abort(int signo) {
    int fds[2] = { 2, lx_log_fd() };
    int local = 0;
    emit_report(fds, 2, signo, 0, NULL, (void*)s_text_lo, (uintptr_t)&local);
}

void lx_crash_install(void) {
    const uint8_t* image = (const uint8_t*)GetModuleHandleW(NULL);
    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(image + ((const IMAGE_DOS_HEADER*)image)->e_lfanew);
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    void* warm[4];
    s_load_base = (uintptr_t)image;
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; i++, section++)
        if (section->Characteristics & IMAGE_SCN_MEM_EXECUTE) {
            s_text_lo = s_load_base + section->VirtualAddress;
            s_text_hi = s_text_lo + section->Misc.VirtualSize;
            break;
        }
    RtlCaptureStackBackTrace(0, 4, warm, NULL);
    if (!jpt_crash_dump_install()) lx_log("crash", "the minidump writer could not start: a crash leaves only the report");
    SetUnhandledExceptionFilter(on_exception);
    signal(SIGABRT, on_abort);
    lx_log("crash", "handler installed, load base 0x%llx, code 0x%llx-0x%llx", (unsigned long long)s_load_base,
           (unsigned long long)s_text_lo, (unsigned long long)s_text_hi);
}
#else
static void on_signal(int signo, siginfo_t* info, void* context) {
    const ucontext_t* uc = (const ucontext_t*)context;
    int fds[2] = { 2, lx_log_fd() };
#if defined(__APPLE__) && defined(__aarch64__)
    void* rip = uc ? (void*)(uintptr_t)uc->uc_mcontext->__ss.__pc : NULL;
    uintptr_t sp = uc ? (uintptr_t)uc->uc_mcontext->__ss.__sp : 0;
#elif defined(__APPLE__)
    void* rip = uc ? (void*)(uintptr_t)uc->uc_mcontext->__ss.__rip : NULL;
    uintptr_t sp = uc ? (uintptr_t)uc->uc_mcontext->__ss.__rsp : 0;
#else
    void* rip = uc ? (void*)uc->uc_mcontext.gregs[GREG_RIP] : NULL;
    uintptr_t sp = uc ? (uintptr_t)uc->uc_mcontext.gregs[GREG_RSP] : 0;
#endif
    emit_report(fds, 2, signo, info ? info->si_code : 0, info ? info->si_addr : NULL, rip, sp);
    if (signo == SIGABRT) raise(signo);
}

#ifdef __APPLE__
static void init_load_bounds(void) {
    const struct mach_header_64* hdr = (const struct mach_header_64*)_dyld_get_image_header(0);
    unsigned long size = 0;
    const uint8_t* text = hdr ? getsectiondata(hdr, "__TEXT", "__text", &size) : NULL;
    s_load_base = (uintptr_t)hdr;
    if (text && size) {
        s_text_lo = (uintptr_t)text;
        s_text_hi = s_text_lo + (uintptr_t)size;
    }
}
#else
static int load_base_cb(struct dl_phdr_info* info, size_t size, void* data) {
    (void)size;
    (void)data;
    s_load_base = (uintptr_t)info->dlpi_addr;
    for (int i = 0; i < info->dlpi_phnum; i++) {
        const ElfW(Phdr)* ph = &info->dlpi_phdr[i];
        if (ph->p_type == PT_LOAD && (ph->p_flags & PF_X)) {
            s_text_lo = (uintptr_t)info->dlpi_addr + ph->p_vaddr;
            s_text_hi = s_text_lo + ph->p_memsz;
        }
    }
    return 1;
}
#endif

void lx_crash_install(void) {
    static const int signals[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    void* warm[4];
    stack_t alt;
    struct sigaction sa;
#ifdef __APPLE__
    init_load_bounds();
#else
    dl_iterate_phdr(load_base_cb, NULL);
#endif
    backtrace(warm, 4);
    alt.ss_sp = malloc(ALT_STACK_BYTES);
    alt.ss_size = ALT_STACK_BYTES;
    alt.ss_flags = 0;
    if (alt.ss_sp) sigaltstack(&alt, NULL);
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (unsigned i = 0; i < sizeof signals / sizeof signals[0]; i++) sigaction(signals[i], &sa, NULL);
    lx_log("crash", "handler installed, load base 0x%lx, code 0x%lx-0x%lx", (unsigned long)s_load_base, (unsigned long)s_text_lo, (unsigned long)s_text_hi);
}
#endif
