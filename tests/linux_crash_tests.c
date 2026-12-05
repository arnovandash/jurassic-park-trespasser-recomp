/* The fatal-signal report: what it names, and that a real fault in a forked child ends with the report on stderr and the signal's
 * default action (the core dump) still taken. Nothing is started that opens a window or a sound. */
#include <signal.h>
#include <stdlib.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif
#include <unistd.h>

#include "linux_crash.h"
#include "linux_log.h"
#include "linux_win32_harness.h"
#include "recomp_types.h"
#ifdef _WIN32
#include <process.h>

#include "jpt_user_data.h"
#include "temp_tree.h"
#endif

static int read_all(int fd, char* out, int cap) {
    int n = 0, r;
    while (n < cap - 1 && (r = (int)read(fd, out + n, (size_t)(cap - 1 - n))) > 0) n += r;
    out[n] = 0;
    return n;
}

static void test_report(void) {
    char text[8192];
    int fds[2];
#ifdef _WIN32
    CHECK(_pipe(fds, sizeof text, _O_BINARY) == 0, "pipe");
#else
    CHECK(pipe(fds) == 0, "pipe");
#endif
    lx_crash_set_build("0.1.4-test", "abcdef0", 1);
    lx_crash_present_stage(LX_PRESENT_RENDER_PRESENT);
    lx_crash_audio_stage(LX_AUDIO_BUFFER_LOCK);
    lx_crash_import(hle_resolve("kernel32.dll", "Sleep", 0, NULL));
    lx_crash_thread_started(0x1000, 0x00435580);
    g_ecx = 0x11223344u;
    g_edx = 0x55667788u;
    lx_crash_report(fds[1], SIGSEGV, (void*)(gm_base() + 0x123456u), (void*)0x1234);
    close(fds[1]);
    read_all(fds[0], text, sizeof text);
    close(fds[0]);
    CHECK(strstr(text, "fatal signal 11"), "the report names the signal");
    CHECK(strstr(text, "build              0.1.4-test abcdef0 (dirty)"), "the report names the build");
    CHECK(strstr(text, "guest fault va      0x123456"), "the report names the guest fault VA");
    CHECK(strstr(text, "fault mapping      "), "the report includes the fault memory mapping");
    CHECK(strstr(text, "guest ecx           0x11223344") && strstr(text, "guest edx           0x55667788"),
          "the report includes guest ecx and edx");
    CHECK(strstr(text, "RENDER_PRESENT") && strstr(text, "BUFFER_LOCK"), "the last present and audio stages");
    CHECK(strstr(text, "guest thread       0x1000 (entry 0x435580)"), "the guest thread and its entry");
    CHECK(strstr(text, "Sleep"), "the last import");
    CHECK(strstr(text, "host thread"), "the host thread");
    lx_crash_thread_ended();
    lx_crash_present_stage(LX_PRESENT_NONE);
    lx_crash_audio_stage(LX_AUDIO_NONE);
}

#ifdef _WIN32
#define STATUS_ACCESS_VIOLATION_CODE 0xC0000005u
__declspec(dllimport) unsigned __stdcall SetErrorMode(unsigned mode);

/* The child of test_real_fault: no Windows Error Reporting dialog, the report on stderr, then the fault. With a folder it logs
 * there, so the minidump is written next to that log. */
static void crash_child(const char* log_dir) {
    void (*bad)(void) = (void (*)(void))(uintptr_t)0x10;
    SetErrorMode(0x0001u | 0x0002u);
    if (log_dir) lx_log_open(log_dir, NULL);
    lx_crash_install();
    lx_crash_present_stage(LX_PRESENT_FRAME_HOOK);
    bad();
}

static int run_child(const char* self, const char* log_dir, char* text, int cap) {
    char command[1400];
    FILE* child;
    int n = 0;
    size_t r;
    snprintf(command, sizeof command, "\"\"%s\" --crash-child %s%s%s 2>&1\"", self, log_dir ? "\"" : "", log_dir ? log_dir : "",
             log_dir ? "\"" : "");
    fflush(NULL);
    child = _popen(command, "rb");
    CHECK(child != NULL, "the child starts");
    if (!child) return -1;
    while (n < cap - 1 && (r = fread(text + n, 1, (size_t)(cap - 1 - n), child)) > 0) n += (int)r;
    text[n] = 0;
    return _pclose(child);
}

typedef struct {
    const char* dir;
    char dump[600];
} find_dump_t;

static void find_dump(const char* name, int is_dir, void* user) {
    find_dump_t* f = (find_dump_t*)user;
    size_t n = strlen(name);
    if (!is_dir && n > 4 && !strcmp(name + n - 4, ".dmp")) snprintf(f->dump, sizeof f->dump, "%s/%s", f->dir, name);
}

/* A fault with a session log leaves a minidump next to it, from the x86 program's writer; nothing is sent anywhere. */
static void test_minidump(const char* self) {
    const char* tmp = getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : ".";
    char dir[512], text[8192], magic[4] = { 0 };
    find_dump_t found = { dir, { 0 } };
    FILE* f = NULL;
    snprintf(dir, sizeof dir, "%s/jpt_crash_dump_%u", tmp, (unsigned)_getpid());
    CHECK(jpt_make_dirs(dir), "the test's own folder %s", dir);
    CHECK((unsigned)run_child(self, dir, text, sizeof text) == STATUS_ACCESS_VIOLATION_CODE, "the child ends with the access violation");
    CHECK(strstr(text, "minidump: trespasser_recomp_") && strstr(text, ".dmp (next to this log)"), "the report names the dump");
    jpt_fs_list(dir, find_dump, &found);
    CHECK(found.dump[0] && (f = fopen(found.dump, "rb")) != NULL, "the dump is in the log folder");
    if (f) {
        CHECK(fread(magic, 1, 4, f) == 4 && !memcmp(magic, "MDMP", 4), "a Windows minidump");
        fclose(f);
    }
    CHECK(temp_tree_remove(dir) && !jpt_fs_exists(dir), "no residue in %s", dir);
    if (g_failures) printf("child output: [%s]\n", text);
}

static void test_real_fault(const char* self) {
    char text[8192];
    int status = run_child(self, NULL, text, sizeof text);
    CHECK((unsigned)status == STATUS_ACCESS_VIOLATION_CODE, "the child still ends with the access violation after the report");
    CHECK(strstr(text, "fatal signal 11") && strstr(text, "fault address       0x10") && strstr(text, "host rip            0x10"),
          "a call through address 0x10 reports the fault address and the host rip");
    CHECK(strstr(text, "FRAME_HOOK"), "and the present stage the child was in");
    CHECK(strstr(text, "minidump: not written (no dbghelp or no session log)"), "without a log no dump is written, and it says so");
    if (g_failures) printf("child output: [%s]\n", text);
}
#else
static void test_real_fault(void) {
    int fds[2], status = 0;
    char text[8192];
    pid_t pid;
    CHECK(pipe(fds) == 0, "pipe");
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        void (*bad)(void) = (void (*)(void))(uintptr_t)0x10;
        dup2(fds[1], 2);
        close(fds[0]);
        lx_crash_install();
        lx_crash_present_stage(LX_PRESENT_FRAME_HOOK);
        bad();
        _exit(0);
    }
    close(fds[1]);
    read_all(fds[0], text, sizeof text);
    close(fds[0]);
    waitpid(pid, &status, 0);
    CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "the child still dies of SIGSEGV after the report (default action restored)");
    CHECK(strstr(text, "fatal signal 11") && strstr(text, "fault address       0x10") && strstr(text, "host rip            0x10"),
          "a call through address 0x10 reports the fault address and the host rip");
    CHECK(strstr(text, "FRAME_HOOK"), "and the present stage the child was in");
    if (g_failures) printf("child output: [%s]\n", text);
}
#endif

int main(int argc, char** argv) {
    if (!harness_start()) return 2;
#ifdef _WIN32
    if (argc > 1 && !strcmp(argv[1], "--crash-child")) crash_child(argc > 2 ? argv[2] : NULL);
    test_report();
    test_real_fault(argv[0]);
    test_minidump(argv[0]);
#else
    (void)argc;
    (void)argv;
    test_report();
    test_real_fault();
#endif
    harness_stop();
    printf("linux_crash_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
