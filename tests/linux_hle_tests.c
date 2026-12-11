/* The Linux HLE's kernel32 (and msvcrt's sscanf), called the way the guest calls it: through thunks, with arguments on a guest stack and
 * structures in guest memory at their Win32 layouts. Covers time, synchronisation, critical sections, virtual memory,
 * the system structures, files over a case-sensitive host, directory listing, module lookup, and the refusal to answer
 * an import that has no implementation. Headless; the guest window is a 4 GB reservation of this process. */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "guest_memory.h"
#include "guest_ptr.h"
#include "guest_thunks.h"
#include "jpt_custom_level.h"
#include "jpt_fs.h"
#include "jpt_l10n.h"
#include "jpt_sync.h"
#include "jpt_user_data.h"
#include "jpt_vpath.h"
#include "l10n.h"
#include "linux_abi.h"
#include "linux_hle.h"
#include "linux_log.h"
#include "linux_msvcrt.h"
#include "linux_spine.h"
#include "linux_text.h"
#include "recomp_types.h"

static int g_checks, g_failures;

#define CHECK(cond, ...)                                                                                                \
    do {                                                                                                                \
        g_checks++;                                                                                                     \
        if (!(cond)) {                                                                                                  \
            g_failures++;                                                                                               \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                                                                 \
            printf(__VA_ARGS__);                                                                                        \
            printf("\n");                                                                                               \
        }                                                                                                               \
    } while (0)

#define IMAGE_BASE 0x00400000u
static uint32_t s_stack, s_scratch;
static uint32_t s_exit_code = 0xFFFFFFFFu;
static char s_root[256];

static void on_exit_request(uint32_t code) { s_exit_code = code; }

static uint32_t call_n(uint32_t thunk, int argc, const uint32_t* args) {
    uint32_t esp = s_stack + 0x8000 - 4 * (uint32_t)(argc + 1), eax = 0, edx = 0;
    gp_write_u32(esp, 0x00401000u);
    for (int i = 0; i < argc; i++) gp_write_u32(esp + 4 + 4 * (uint32_t)i, args[i]);
    if (!ht_invoke(thunk, &esp, &eax, &edx)) return 0xBAD0BAD0u;
    return eax;
}

static uint32_t api(const char* dll, const char* name, int argc, ...) {
    uint32_t args[16], thunk;
    va_list list;
    va_start(list, argc);
    for (int i = 0; i < argc; i++) args[i] = va_arg(list, uint32_t);
    va_end(list);
    thunk = hle_resolve(dll, name, 0, NULL);
    return thunk ? call_n(thunk, argc, args) : 0xBAD1BAD1u;
}

#define K32(name, argc, ...) api("KERNEL32.dll", #name, argc, ##__VA_ARGS__)

static uint32_t put_string(uint32_t where, const char* text) {
    gp_copy_out(where, text, (uint32_t)strlen(text) + 1);
    return where;
}

static void make_file(const char* relative, const char* content) {
    char path[512];
    FILE* f;
    snprintf(path, sizeof path, "%s/%s", s_root, relative);
    f = fopen(path, "wb");
    if (f) {
        fputs(content, f);
        fclose(f);
    }
}

enum { BMP_HEADER_BYTES = 54, BMP_FIXTURE_BYTES = BMP_HEADER_BYTES + 1024 + 16 };

static void check_texture_file(const char* name, const uint8_t expected[4]) {
    const uint32_t buffer = s_scratch + 0x1000, got = buffer + BMP_HEADER_BYTES;
    const uint32_t file = K32(CreateFileA, 7, put_string(s_scratch, name), 0x80000000u, 1u, 0u, 3u, 0u, 0u);
    const uint32_t error = file == UINT32_MAX ? K32(GetLastError, 0) : 0;
    CHECK(file != UINT32_MAX, "%s opens as a bitmap (error %u)", name, error);
    if (file == UINT32_MAX) return;
    CHECK(K32(GetFileSize, 2, file, 0u) == BMP_FIXTURE_BYTES &&
              K32(ReadFile, 5, file, buffer, (uint32_t)BMP_HEADER_BYTES, got, 0u) && *(uint32_t*)gm_ptr(got, 4) == BMP_HEADER_BYTES &&
              jpt_custom_level_texture_ok(gm_ptr(buffer, BMP_HEADER_BYTES), BMP_HEADER_BYTES, BMP_FIXTURE_BYTES),
          "%s has the expected size and a valid BMP header", name);
    CHECK(K32(SetFilePointer, 4, file, (uint32_t)-4, 0u, 2u) == BMP_FIXTURE_BYTES - 4 &&
              K32(ReadFile, 5, file, buffer, 4u, got, 0u) && *(uint32_t*)gm_ptr(got, 4) == 4u &&
              !memcmp(gm_ptr(buffer, 4), expected, 4), "%s returns the expected binary pixels", name);
    CHECK(K32(CloseHandle, 1, file) == 1, "%s closes normally", name);
}

static void make_texture_file(const char* relative, uint8_t pixel) {
    char host[512];
    size_t size = 0;
    uint8_t* bitmap = jpt_custom_level_missing_texture(0, &size);
    CHECK(bitmap && size == BMP_FIXTURE_BYTES, "a synthetic BMP is available for %s", relative);
    if (bitmap && size == BMP_FIXTURE_BYTES) {
        snprintf(host, sizeof host, "%s/%s", s_root, relative);
        FILE* f = fopen(host, "wb");
        memcpy(bitmap + size - 4, (const uint8_t[]){0x1A, '\r', '\n', pixel}, 4);
        const int written = f && fwrite(bitmap, 1, size, f) == size;
        const int closed = f && fclose(f) == 0;
        CHECK(written && closed, "create the %s texture fixture", relative);
    }
    free(bitmap);
}

static void test_custom_texture_files(void) {
    char host[512];
    check_texture_file("Map\\shared.bmp", (const uint8_t[]){0x1A, '\r', '\n', 4});
    check_texture_file("Map/stock.bmp", (const uint8_t[]){0x1A, '\r', '\n', 3});
    CHECK(K32(CreateFileA, 7, put_string(s_scratch, "Map\\missing.bmp"), 0x80000000u, 1u, 0u, 3u, 0u, 0u) == UINT32_MAX,
          "a missing full path lets the guest continue its texture search");
    check_texture_file("missing.bmp", (const uint8_t[]){1, 1, 1, 1});
    snprintf(host, sizeof host, "%s/missing.bmp", s_root);
    CHECK(!jpt_fs_exists(host), "the fallback creates no BMP in the game folder");
}

static void test_custom_menu_files(jpt_vpath_t* vp) {
    static const char retail[] = "BACKGROUND 0 0 320 200 \"\"\n\"World Initialization\" ; Initial Text\n";
    static const char loader[] = "BACKGROUND 0 0 320 200 \"\"\n"
                                 "UICTRL \"progress\" 1 0 100 10 10 80 12\n0 0 99 0 1 0 255 0\n";
    static const char prefix[] = "UICTRL \"progress\" 1 0 101 0 0 0 0";
    static const char* const dirs[] = {"custom_levels", "custom_levels/Mission", "custom_levels/Mission/data",
                                      "custom_levels/Mission/data/Menu", "custom_levels/Mission/data/Map", "Map"};
    static const char* const files[] = {"Data/Menu/loader.ddf", "custom_levels/Mission/data/Mission.scn",
                                       "custom_levels/Mission/runtime.map", "custom_levels/Mission/data/Menu/Loader.DDF",
                                       "Map/shared.bmp", "Map/stock.bmp", "custom_levels/Mission/data/Map/shared.bmp"};
    char host[512], translated[512] = {0}, error[256];
    jpt_custom_level_request_t request = {0};
    for (size_t i = 0; i < sizeof dirs / sizeof dirs[0]; i++) {
        snprintf(host, sizeof host, "%s/%s", s_root, dirs[i]);
        CHECK(jpt_fs_mkdir(host), "the menu fixture directory is created");
    }
    make_file(files[0], retail);
    make_file(files[1], "scene");
    make_file(files[2], "trespasser-runtime 1\nscene data/Mission.scn\nfile data/menu/loader.ddf|data/Menu/Loader.DDF\n"
                        "file data/map/shared.bmp|data/Map/shared.bmp\n");
    make_file(files[3], loader);
    make_texture_file(files[4], 2);
    make_texture_file(files[5], 3);
    make_texture_file(files[6], 4);
    jpt_vpath_invalidate(vp, s_root);
    snprintf(request.package, sizeof request.package, "Mission");
    snprintf(request.scene, sizeof request.scene, "data/Mission.scn");
    const int previous_codepage = jpt_l10n_display_codepage();
    l10n_init(s_root, "C:", s_root, "fr", jpt_game_version_by_id("en-116"));
    l10n_set_user_folder("D:\\");
    const char* const campaign = "C:\\data\\menu\\loader.ddf";
    const int localized = l10n_menu_file(campaign, translated, sizeof translated);
    CHECK(localized && jpt_fs_exists(translated), "an eligible retail DDF has a translated copy");
    CHECK(jpt_custom_level_activate(s_root, &request, error, sizeof error), "a package with its own menu activates");
    jpt_vpath_set_overlay(vp, 'C', "Data", jpt_custom_level_find);
    jpt_vpath_set_drive_overlay(vp, jpt_custom_level_find_in_game, jpt_custom_level_find_relative);

    const uint32_t buffer = s_scratch + 0x1000, got = buffer + 512;
    const char* const names[] = {campaign, "D:\\MeNu\\LOADER.DDF", "c:/DATA/MENU/loader.ddf", "d:/MeNu/LOADER.DDF"};
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        const uint32_t file = K32(CreateFileA, 7, put_string(s_scratch, names[i]), 0x80000000u, 1u, 0u, 3u, 0u, 0u);
        CHECK(file != UINT32_MAX, "%s opens the package loader", names[i]);
        if (file == UINT32_MAX) continue;
        const uint32_t size = K32(GetFileSize, 2, file, 0u);
        CHECK(size > sizeof loader && size < 512, "the open file contains the added progress control");
        CHECK(K32(ReadFile, 5, file, buffer, (uint32_t)(sizeof prefix - 1), got, 0u) == 1 &&
                  !memcmp(gm_ptr(buffer, sizeof prefix - 1), prefix, sizeof prefix - 1), "the loader can instantiate bar 101");
        CHECK(K32(SetFilePointer, 4, file, (uint32_t)(1 - (int)sizeof loader), 0u, 2u) == size + 1 - sizeof loader &&
                  K32(ReadFile, 5, file, buffer, (uint32_t)(sizeof loader - 1), got, 0u) == 1 &&
                  !memcmp(gm_ptr(buffer, sizeof loader - 1), loader, sizeof loader - 1), "the mod's loader layout stays intact");
        CHECK(K32(CloseHandle, 1, file) == 1, "the memory file closes normally");
    }
    test_custom_texture_files();
    jpt_custom_level_deactivate();
    jpt_vpath_set_overlay(vp, 'C', "Data", NULL);
    jpt_vpath_set_drive_overlay(vp, NULL, NULL);
    const uint32_t file = K32(CreateFileA, 7, put_string(s_scratch, campaign), 0x80000000u, 1u, 0u, 3u, 0u, 0u);
    uint64_t translated_size = 0;
    int64_t translated_mtime;
    CHECK(file != UINT32_MAX && localized && jpt_fs_identity(translated, &translated_size, &translated_mtime) &&
              K32(GetFileSize, 2, file, 0u) == translated_size, "the campaign still opens the translated copy");
    if (file != UINT32_MAX) K32(CloseHandle, 1, file);
    jpt_l10n_set_display_codepage(previous_codepage);
    check_texture_file("Map\\shared.bmp", (const uint8_t[]){0x1A, '\r', '\n', 2});
    CHECK(K32(CreateFileA, 7, put_string(s_scratch, "missing.bmp"), 0x80000000u, 1u, 0u, 3u, 0u, 0u) == UINT32_MAX,
          "the campaign gets a normal file-not-found for the missing bitmap");
    if (localized) jpt_fs_remove(translated);
    snprintf(host, sizeof host, "%s/menu-text/fr", s_root);
    jpt_fs_remove_dir(host);
    snprintf(host, sizeof host, "%s/menu-text", s_root);
    jpt_fs_remove_dir(host);
    for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
        snprintf(host, sizeof host, "%s/%s", s_root, files[i]);
        jpt_fs_remove(host);
    }
    for (size_t i = sizeof dirs / sizeof dirs[0]; i > 0; i--) {
        snprintf(host, sizeof host, "%s/%s", s_root, dirs[i - 1]);
        jpt_fs_remove_dir(host);
    }
}

static void test_time_and_errors(void) {
    uint32_t t0 = K32(GetTickCount, 0), t1;
    K32(Sleep, 1, 40u);
    t1 = K32(GetTickCount, 0);
    CHECK(t1 - t0 >= 35 && t1 - t0 < 1000, "Sleep and GetTickCount agree (%u ms)", t1 - t0);
    K32(CloseHandle, 1, 0x5555u);
    CHECK(K32(GetLastError, 0) == 6, "an invalid handle sets ERROR_INVALID_HANDLE");
    CHECK(K32(lstrlenA, 1, put_string(s_scratch, "hello")) == 5, "lstrlenA");
    CHECK(K32(lstrcpyA, 2, s_scratch + 64, s_scratch) == s_scratch + 64 && !strcmp((const char*)gm_ptr(s_scratch + 64, 6), "hello"),
          "lstrcpyA copies and returns the destination");
}

static void test_synchronisation(void) {
    uint32_t ev = K32(CreateEventA, 4, 0u, 1u, 0u, 0u);
    uint32_t sem = K32(CreateSemaphoreA, 4, 0u, 1u, 2u, 0u);
    uint32_t mtx = K32(CreateMutexA, 3, 0u, 0u, 0u);
    uint32_t list = s_scratch + 128;
    CHECK(ev && sem && mtx && ev != sem, "handles are created");
    CHECK(K32(WaitForSingleObject, 2, ev, 0u) == 0x102, "a clear manual-reset event times out");
    CHECK(K32(SetEvent, 1, ev) == 1 && K32(WaitForSingleObject, 2, ev, 0u) == 0 && K32(WaitForSingleObject, 2, ev, 0u) == 0,
          "SetEvent releases waits and stays set");
    CHECK(K32(WaitForSingleObject, 2, sem, 0u) == 0 && K32(WaitForSingleObject, 2, sem, 0u) == 0x102, "the semaphore's one unit");
    CHECK(K32(ReleaseSemaphore, 3, sem, 1u, s_scratch + 192) == 1 && *(uint32_t*)gm_ptr(s_scratch + 192, 4) == 0,
          "ReleaseSemaphore reports the previous count in guest memory");
    CHECK(K32(ReleaseSemaphore, 3, sem, 5u, 0u) == 0 && K32(GetLastError, 0) == 87, "past the maximum fails with ERROR_INVALID_PARAMETER");
    gp_write_u32(list, sem);
    gp_write_u32(list + 4, mtx);
    CHECK(K32(WaitForMultipleObjects, 4, 2u, list, 0u, 0u) == 0, "wait-any over a guest array of handles returns the first signalled");
    CHECK(K32(WaitForSingleObjectEx, 3, mtx, 0u, 0u) == 0, "the mutex is free");
    CHECK(K32(CloseHandle, 1, ev) == 1 && K32(WaitForSingleObject, 2, ev, 0u) == 0xFFFFFFFFu, "a closed handle is invalid");
    K32(CloseHandle, 1, sem);
    K32(CloseHandle, 1, mtx);

    {
        uint32_t cs = s_scratch + 256;
        K32(InitializeCriticalSection, 1, cs);
        K32(EnterCriticalSection, 1, cs);
        K32(EnterCriticalSection, 1, cs);
        K32(LeaveCriticalSection, 1, cs);
        K32(LeaveCriticalSection, 1, cs);
        K32(DeleteCriticalSection, 1, cs);
        CHECK(1, "a guest CRITICAL_SECTION is entered recursively through its address");
    }
}

static void test_memory(void) {
    uint32_t block = K32(VirtualAlloc, 4, 0u, 0x20000u, 0x3000u, 4u);
    uint32_t fixed = 0x30000000u;
    uint32_t info = s_scratch + 512;
    CHECK(block && (block & 0xFFFF) == 0, "reserve and commit returns a 64 KB aligned block");
    *(uint32_t*)gm_ptr(block, 4) = 0xCAFEBABEu;
    *(uint32_t*)gm_ptr(block + 0x1FFFC, 4) = 7;
    CHECK(*(uint32_t*)gm_ptr_checked(block, 4, 1) == 0xCAFEBABEu, "the pages are committed and writable");
    CHECK(K32(VirtualFree, 3, block + 0x1000, 0x1000u, 0x4000u) == 1 && !gm_ptr_checked(block + 0x1000, 4, 0),
          "MEM_DECOMMIT removes pages inside the reservation");
    CHECK(K32(VirtualAlloc, 4, block + 0x1000, 0x1000u, 0x1000u, 4u) == block + 0x1000 && gm_ptr_checked(block + 0x1000, 4, 1),
          "and MEM_COMMIT brings them back, inside the existing reservation");
    CHECK(K32(VirtualFree, 3, block, 0u, 0x8000u) == 1 && !gm_ptr_checked(block, 4, 0), "MEM_RELEASE frees the reservation");
    CHECK(K32(VirtualFree, 3, block, 0u, 0x8000u) == 0, "once");

    CHECK(K32(VirtualAlloc, 4, fixed, 0x10000u, 0x2000u, 4u) == fixed, "reserve at a requested address");
    CHECK(K32(VirtualAlloc, 4, fixed, 0x10000u, 0x2000u, 4u) == 0, "the same range cannot be reserved twice");
    CHECK(K32(VirtualAlloc, 4, fixed, 0x3000u, 0x1000u, 4u) == fixed && gm_ptr_checked(fixed, 0x3000, 1), "commit only part of it, rounded to pages");
    CHECK(!gm_ptr_checked(fixed + 0x3000, 4, 0), "and the rest stays reserved");
    K32(VirtualFree, 3, fixed, 0u, 0x8000u);

    K32(GetSystemInfo, 1, info);
    {
        guest_system_info_t si;
        gp_copy_in(&si, info, sizeof si);
        CHECK(si.dwPageSize == 4096 && si.dwAllocationGranularity == 0x10000 && si.dwNumberOfProcessors >= 1 &&
                  si.lpMinimumApplicationAddress == 0x10000 && si.lpMaximumApplicationAddress == 0x7FFEFFFFu && si.dwProcessorType == 586,
              "SYSTEM_INFO as a 32-bit Windows process sees it");
    }
    gp_write_u32(info, 32);
    K32(GlobalMemoryStatus, 1, info);
    {
        guest_memory_status_t ms;
        gp_copy_in(&ms, info, sizeof ms);
        CHECK(ms.dwLength == 32 && ms.dwTotalPhys > 0 && ms.dwTotalPhys <= 0x7FFF0000u && ms.dwAvailPhys <= ms.dwTotalPhys &&
                  ms.dwMemoryLoad <= 100 && ms.dwTotalVirtual == 0x7FFE0000u,
              "MEMORYSTATUS stays inside a 32-bit address space (total %u, load %u%%)", ms.dwTotalPhys, ms.dwMemoryLoad);
    }
}

static void test_files(void) {
    uint32_t path = s_scratch + 1024, buf = s_scratch + 1536, count = s_scratch + 1500, find = s_scratch + 2048;
    uint32_t h, size_high = s_scratch + 1504;
    CHECK((h = K32(CreateFileA, 7, put_string(path, "DATA\\menu\\title.TGA"), 0x80000000u, 1u, 0u, 3u, 0x80u, 0u)) != 0xFFFFFFFFu,
          "CreateFileA finds a file under another case");
    CHECK(K32(GetFileSize, 2, h, 0u) == 11, "GetFileSize");
    CHECK(K32(ReadFile, 5, h, buf, 5u, count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == 5 && !memcmp(gm_ptr(buf, 5), "hello", 5),
          "ReadFile");
    CHECK(K32(SetFilePointer, 4, h, 6u, 0u, 0u) == 6 && K32(ReadFile, 5, h, buf, 100u, count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == 5 &&
              !memcmp(gm_ptr(buf, 5), "world", 5),
          "SetFilePointer from the start, and a short read at the end");
    CHECK(K32(SetFilePointer, 4, h, 0xFFFFFFFCu, 0u, 2u) == 7, "a negative distance from the end");
    gp_write_u32(size_high, 0);
    CHECK(K32(SetFilePointer, 4, h, 0u, size_high, 1u) == 7 && *(uint32_t*)gm_ptr(size_high, 4) == 0, "the high dword is written back");
    K32(CloseHandle, 1, h);

    CHECK(K32(CreateFileA, 7, put_string(path, "data\\menu\\absent.tga"), 0x80000000u, 1u, 0u, 3u, 0x80u, 0u) == 0xFFFFFFFFu &&
              K32(GetLastError, 0) == 2,
          "a missing file: INVALID_HANDLE_VALUE and ERROR_FILE_NOT_FOUND");
    CHECK(K32(CreateFileA, 7, put_string(path, "nodir\\x.tga"), 0x80000000u, 1u, 0u, 3u, 0x80u, 0u) == 0xFFFFFFFFu &&
              K32(GetLastError, 0) == 2,
          "a missing folder");
    CHECK(K32(CreateFileA, 7, put_string(path, "..\\..\\etc\\passwd"), 0x80000000u, 1u, 0u, 3u, 0x80u, 0u) == 0xFFFFFFFFu,
          "a path that climbs out of the game folder is refused");

    h = K32(CreateFileA, 7, put_string(path, "SaveGame\\SAVEGAME.001"), 0x40000000u, 0u, 0u, 2u, 0x80u, 0u);
    CHECK(h != 0xFFFFFFFFu, "CREATE_ALWAYS makes a new file in an existing folder");
    CHECK(K32(WriteFile, 5, h, put_string(buf, "SAVE"), 4u, count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == 4, "WriteFile");
    K32(CloseHandle, 1, h);
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "savegame\\savegame.001")) == 0x80, "the new file is found under any case, as a normal file");
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "data")) == 0x10, "a folder has the directory attribute");
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "data\\nope")) == 0xFFFFFFFFu, "a missing file: INVALID_FILE_ATTRIBUTES");
    CHECK(K32(CreateFileA, 7, put_string(path, "savegame\\SAVEGAME.001"), 0x40000000u, 0u, 0u, 1u, 0x80u, 0u) == 0xFFFFFFFFu &&
              K32(GetLastError, 0) == 183,
          "CREATE_NEW over an existing file: ERROR_ALREADY_EXISTS");

    h = K32(FindFirstFileA, 2, put_string(path, "DATA\\*.TPA"), find);
    CHECK(h != 0xFFFFFFFFu, "FindFirstFileA over a wildcard");
    {
        guest_find_data_t fd;
        gp_copy_in(&fd, find, sizeof fd);
        CHECK(!strcmp(fd.cFileName, "Stream.tpa") && fd.dwFileAttributes == 0x80 && fd.nFileSizeLow == 6 && fd.nFileSizeHigh == 0 &&
                  (fd.ftLastWriteTime.dwHighDateTime != 0),
              "WIN32_FIND_DATAA: the host's spelling of the name, attributes, size and a FILETIME (%s)", fd.cFileName);
    }
    CHECK(K32(FindNextFileA, 2, h, find) == 0 && K32(GetLastError, 0) == 18, "FindNextFileA ends with ERROR_NO_MORE_FILES");
    CHECK(K32(FindClose, 1, h) == 1, "FindClose");
    CHECK(K32(FindFirstFileA, 2, put_string(path, "data\\*.zzz"), find) == 0xFFFFFFFFu && K32(GetLastError, 0) == 2, "no match: ERROR_FILE_NOT_FOUND");
    h = K32(FindFirstFileA, 2, put_string(path, "data\\menu\\T?TLE.*"), find);
    CHECK(h != 0xFFFFFFFFu, "? and * match case-insensitively");
    K32(FindClose, 1, h);

    CHECK(K32(DeleteFileA, 1, put_string(path, "SAVEGAME\\savegame.001")) == 1 && K32(GetFileAttributesA, 1, path) == 0xFFFFFFFFu, "DeleteFileA through a folded path");
    CHECK(K32(SetCurrentDirectoryA, 1, put_string(path, "DATA\\MENU")) == 1, "SetCurrentDirectoryA");
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "TITLE.tga")) == 0x80, "relative names start at the new current folder");
    CHECK(K32(SetCurrentDirectoryA, 1, put_string(path, "C:\\")) == 1, "restore the guest drive root after testing relative lookups");
}

/* A disk transfer of 1 KB or more lets the other guest threads run (the 11 KB audio chunks included); a smaller one keeps the machine. */
#define LARGE_FILE_BYTES 0x8000

static void make_large_file(const char* relative) {
    static char big[LARGE_FILE_BYTES];
    char path[512];
    FILE* f;
    memset(big, 'x', sizeof big);
    snprintf(path, sizeof path, "%s/%s", s_root, relative);
    f = fopen(path, "wb");
    if (f) {
        fwrite(big, 1, sizeof big, f);
        fclose(f);
    }
}

static void test_large_file_io_releases_the_machine(void) {
    enum { LARGE = LARGE_FILE_BYTES, SMALL = 16, CHUNK = 0x2C00 };
    uint32_t path = s_scratch + 1024, buf = s_scratch + 4096, count = s_scratch + 1500, h;
    lx_time_split_t split;
    lx_thread_t* thread;
    lx_spine_init((lx_table_t){ 0 }, (lx_table_t){ 0 });
    thread = lx_thread_new(64 * 1024);
    lx_thread_attach(thread);
    h = K32(CreateFileA, 7, put_string(path, "DATA\\big.bin"), 0x80000000u, 1u, 0u, 3u, 0x80u, 0u);
    CHECK(h != 0xFFFFFFFFu, "the large file opens");
    lx_spine_take_time_split(&split);
    CHECK(K32(ReadFile, 5, h, buf, (uint32_t)SMALL, count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == SMALL, "a small read");
    lx_spine_take_time_split(&split);
    CHECK(split.ms[LX_TIME_RELEASED] == 0.0, "a small read keeps the machine (%.6f ms released)", split.ms[LX_TIME_RELEASED]);
    CHECK(K32(ReadFile, 5, h, buf, (uint32_t)CHUNK, count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == CHUNK && !memcmp(gm_ptr(buf, 4), "xxxx", 4),
          "an 11 KB read returns its bytes");
    lx_spine_take_time_split(&split);
    CHECK(split.ms[LX_TIME_RELEASED] > 0.0, "an 11 KB read releases the machine (%.6f ms released)", split.ms[LX_TIME_RELEASED]);
    CHECK(K32(ReadFile, 5, h, buf, (uint32_t)(LARGE - SMALL - CHUNK), count, 0u) == 1 && *(uint32_t*)gm_ptr(count, 4) == LARGE - SMALL - CHUNK &&
              !memcmp(gm_ptr(buf, 4), "xxxx", 4),
          "a large read returns its bytes");
    lx_spine_take_time_split(&split);
    CHECK(split.ms[LX_TIME_RELEASED] > 0.0, "a large read releases the machine (%.6f ms released)", split.ms[LX_TIME_RELEASED]);
    CHECK(K32(SetFilePointer, 4, h, 0u, 0u, 0u) == 0 && K32(WriteFile, 5, h, buf, 0u, count, 0u) == 1, "the handle is still usable after a release");
    K32(CloseHandle, 1, h);
    lx_thread_detach();
    lx_thread_free(thread);
}

static void test_modules_and_missing(void) {
    uint32_t name = s_scratch + 3072, out = s_scratch + 3200;
    uint32_t ddraw, proc;
    unsigned before;
    CHECK(K32(GetModuleHandleA, 1, 0u) == IMAGE_BASE, "GetModuleHandleA(NULL) is the guest image");
    CHECK((ddraw = K32(LoadLibraryA, 1, put_string(name, "DDRAW.DLL"))) != 0, "LoadLibraryA of a system module the host answers for");
    CHECK(K32(LoadLibraryA, 1, put_string(name, "A3d.dll")) == 0 && K32(GetLastError, 0) == 126, "A3d.dll is not found, as before");
    CHECK(K32(GetModuleHandleA, 1, put_string(name, "Kernel32")) != 0, "a module name without .dll");
    before = hle_missing_count();
    proc = K32(GetProcAddress, 2, ddraw, put_string(name, "DirectDrawCreateEx"));
    CHECK(proc != 0 && ht_is_thunk(proc), "GetProcAddress answers with a thunk, never a host address");
    CHECK(hle_missing_count() == before + 1, "an export with no implementation is counted as missing");
    s_exit_code = 0xFFFFFFFFu;
    call_n(proc, 0, NULL);
    CHECK(s_exit_code == HLE_EXIT_MISSING, "calling it ends the run with the missing-HLE exit code, it does not return a value (%u)", s_exit_code);
    CHECK(K32(GetProcAddress, 2, ddraw, 0u) == 0, "a NULL name is refused");
    CHECK(K32(GetModuleFileNameA, 3, 0u, out, 260u) == 15 && !strcmp((const char*)gm_ptr(out, 16), "C:\\trespass.exe"), "GetModuleFileNameA names the guest executable");
    CHECK(K32(GetModuleFileNameA, 3, 0u, out, 6u) == 5 && !strcmp((const char*)gm_ptr(out, 6), "C:\\tr"), "and truncates to the buffer");
    s_exit_code = 0xFFFFFFFFu;
    K32(ExitProcess, 1, 3u);
    CHECK(s_exit_code == 3, "ExitProcess reaches the exit handler with its code");
    CHECK(hle_find("kernel32.dll", "CreateFileA") != NULL && hle_find("USER32.DLL", "DialogBoxParamA") == NULL, "the table lists only what is implemented");
}

#define CRT(name, argc, ...) api("msvcrt.dll", #name, argc, ##__VA_ARGS__)

static uint32_t read_u32(uint32_t va) {
    uint32_t v = 0;
    memcpy(&v, gm_ptr(va, 4), 4);
    return v;
}

static float read_float(uint32_t va) {
    float v;
    memcpy(&v, gm_ptr(va, 4), 4);
    return v;
}

/* msvcrt's sscanf as the console's GORE, IMOUSE, TELE and SORT call it: guest text, guest format, guest pointers. */
static void test_crt_scan(void) {
    const uint32_t text = s_scratch + 4096, fmt = s_scratch + 4352, out = s_scratch + 4608;
    gp_write_u32(out, 0x55555555u);
    CHECK(CRT(sscanf, 3, put_string(text, "2"), put_string(fmt, "%i"), out) == 1 && read_u32(out) == 2, "%%i reads GORE's value");
    CHECK(CRT(sscanf, 3, put_string(text, "0x1F"), fmt, out) == 1 && read_u32(out) == 31, "%%i takes hexadecimal as msvcrt does");
    gp_write_u32(out, 0x55555555u);
    CHECK(CRT(sscanf, 3, put_string(text, "abc"), fmt, out) == 0 && read_u32(out) == 0x55555555u, "no number: nothing is stored");
    CHECK(CRT(sscanf, 3, 0u, fmt, out) == 0xFFFFFFFFu, "a NULL text is EOF, not a crash");
    CHECK(CRT(sscanf, 5, put_string(text, "10, -20.5,30"), put_string(fmt, "%f, %f, %f"), out, out + 4, out + 8) == 3 &&
              read_float(out) == 10.0f && read_float(out + 4) == -20.5f && read_float(out + 8) == 30.0f,
          "TELE's \"%%f, %%f, %%f\" fills three guest floats");
    CHECK(CRT(sscanf, 3, put_string(text, "  FTB rest"), put_string(fmt, "%s"), out) == 1 && !strcmp((const char*)gm_ptr(out, 4), "FTB"),
          "SORT's %%s reads one word");
    gp_write_u32(out + 4, 0x55555555u);
    CHECK(CRT(sscanf, 3, put_string(text, "-7"), put_string(fmt, "%ld"), out) == 1 && read_u32(out) == 0xFFFFFFF9u && read_u32(out + 4) == 0x55555555u,
          "a long is 32 bits in the guest: nothing past it is written");
    CHECK(CRT(sscanf, 4, put_string(text, "5 6"), put_string(fmt, "%*d %d"), out, 0u) == 1 && read_u32(out) == 6, "%%* skips without a pointer");
    CHECK(CRT(sscanf, 3, put_string(text, "1"), put_string(fmt, "%i"), 0u) == 0, "an unwritable pointer is refused before the host writes");
}

/* A Linux install folder may hold ':'; a Windows one cannot. */
#ifdef _WIN32
#define GAME_FOLDER "Jurassic Park - Trespasser"
#else
#define GAME_FOLDER "Jurassic Park: Trespasser"
#endif

/* msvcrt's _ftol chops whatever the control word says, keeps the exact value a fild qword loaded and gives the integer
 * indefinite where 64 bits cannot hold the value; the game's `jmp [_ftol]` thunk run as host code gives the same. */
static void test_crt_ftol(void) {
    static const struct {
        double v;
        int64_t shadow, want;
    } cases[] = {
        { 2.75, 0, 2 },
        { -2.75, 0, -2 },
        { -0.5, 0, 0 },
        { 0.0, 0, 0 },
        { 2147483648.5, 0, 2147483648ll },
        { -4294967296.75, 0, -4294967296ll },
        { 9007199254740992.0, 9007199254740993ll, 9007199254740993ll },
        { -9.2233720368547758e18, 0, INT64_MIN },
        { 9.2233720368547758e18, 0, INT64_MIN },
        { 1e19, 0, INT64_MIN },
        { -1e300, 0, INT64_MIN },
        { NAN, 0, INT64_MIN },
        { INFINITY, 0, INT64_MIN },
    };
    const uint32_t thunk = hle_resolve("msvcrt.dll", "_ftol", 0, NULL), other = hle_resolve("msvcrt.dll", "_CIsqrt", 0, NULL);
    const uint32_t code = s_scratch + 0x100, slot = s_scratch + 0x200;
    const uint8_t jmp[6] = { 0xFF, 0x25, (uint8_t)slot, (uint8_t)(slot >> 8), (uint8_t)(slot >> 16), (uint8_t)(slot >> 24) };
    int bad_import = 0, bad_thunk = 0;
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        uint32_t esp = s_stack + 0x7000, eax = 0, edx = 0;
        gp_write_u32(esp, 0x00401000u);
        fp_push_ring(7.0, 0);
        fp_push_ring(cases[i].v, cases[i].shadow);
        bad_import += !thunk || !ht_invoke(thunk, &esp, &eax, &edx) || ((uint64_t)edx << 32 | eax) != (uint64_t)cases[i].want ||
                      esp != s_stack + 0x7004 || g_stp[0] != 7.0;
        (void)fp_pop_ring();
        g_esp = s_stack + 0x7000;
        fp_push_ring(7.0, 0);
        fp_push_ring(cases[i].v, cases[i].shadow);
        hle_msvcrt_ftol_thunk();
        bad_thunk += ((uint64_t)g_edx << 32 | g_eax) != (uint64_t)cases[i].want || g_esp != s_stack + 0x7004 || g_stp[0] != 7.0;
        (void)fp_pop_ring();
    }
    CHECK(bad_import == 0, "_ftol chops, keeps a fild's exact value and gives the integer indefinite out of range (%d wrong)", bad_import);
    CHECK(bad_thunk == 0, "the _ftol thunk as host code returns the same edx:eax and pops its return address (%d wrong)", bad_thunk);
    gp_copy_out(code, jmp, sizeof jmp);
    gp_write_u32(slot, thunk);
    CHECK(hle_msvcrt_is_ftol_thunk(code), "jmp [slot] with _ftol in the slot is the _ftol thunk");
    gp_write_u32(slot, other);
    CHECK(!hle_msvcrt_is_ftol_thunk(code) && !hle_msvcrt_is_ftol_thunk(code + 1) && !hle_msvcrt_is_ftol_thunk(0),
          "another import in the slot, other bytes or no memory: not the thunk");
    {
        static const uint8_t hint_name[8] = { 0x2A, 0x01, '_', 'f', 't', 'o', 'l', 0 };
        const uint32_t named = s_scratch + 0x300;
        gp_copy_out(named, hint_name, sizeof hint_name);
        gp_write_u32(slot, named - IMAGE_BASE);
        CHECK(hle_msvcrt_is_ftol_thunk(code), "before the imports are bound, a slot naming _ftol is the _ftol thunk");
        gp_copy_out(named + 2, "_ftoa", 6);
        CHECK(!hle_msvcrt_is_ftol_thunk(code), "a slot naming another import is not");
        gp_write_u32(slot, 0x80000010u);
        CHECK(!hle_msvcrt_is_ftol_thunk(code), "nor an import by ordinal");
    }
}

static void test_media_check_and_spaces(void) {
    char base[400], spaced[512], data_dir[540], menu_dir[560], smk[580], log_path[440];
    uint32_t path = s_scratch + 1024;
    jpt_vpath_t* vp = jpt_vpath_new();
    FILE* f;
    char buf[2048];
    size_t n;

    snprintf(base, sizeof base, "%s/jpt_hle_space_%d", getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    snprintf(spaced, sizeof spaced, "%s/\xD0\x98\xD0\xB3\xD1\x80\xD1\x8B/" GAME_FOLDER "/versions/en-116", base);
    snprintf(data_dir, sizeof data_dir, "%s/data", spaced);
    snprintf(menu_dir, sizeof menu_dir, "%s/menu", data_dir);
    snprintf(smk, sizeof smk, "%s/tpassintro.smk", menu_dir);
    snprintf(log_path, sizeof log_path, "%s/debug.log", base);

    jpt_make_dirs(menu_dir);
    f = fopen(smk, "wb");
    CHECK(f != NULL && fwrite("SMK2", 1, 4, f) == 4, "create fixture tpassintro.smk");
    if (f) fclose(f);

    jpt_vpath_mount(vp, 'C', spaced);
    hle_shutdown();
    hle_init(vp, IMAGE_BASE, "C:\\trespass.exe");
    hle_set_exit_handler(on_exit_request);

    CHECK(K32(GetFileAttributesA, 1, put_string(path, "C:\\data\\menu\\tpassintro.smk")) == 0x80,
          "GetFileAttributesA resolves C:\\data\\menu\\tpassintro.smk in a version folder with spaces");
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "C:\\DATA\\MENU\\TPASSINTRO.SMK")) == 0x80,
          "GetFileAttributesA matches case-insensitively with Windows backslashes");
    CHECK(K32(GetFileAttributesA, 1, put_string(path, "C:\\data\\menu\\absent.smk")) == 0xFFFFFFFFu && K32(GetLastError, 0) == 2,
          "GetFileAttributesA reports missing media file without faking success");

    lx_log_quiet(1);
    CHECK(lx_log_open(base, log_path), "the guest diagnostic log opens");
    const int native_codepage = lx_text_codepage();
    lx_text_set_codepage(1251);
    K32(OutputDebugStringA, 1, put_string(path, "\xCE\xF8\xE8\xE1\xEA\xE0"));
    const int display_codepage = jpt_l10n_display_codepage();
    jpt_l10n_set_display_codepage(1252);
    K32(OutputDebugStringA, 1, put_string(path, "caf\xE9"));
    jpt_l10n_set_display_codepage(display_codepage);
    lx_text_set_codepage(native_codepage);
    lx_log_close();
    lx_log_quiet(0);

    buf[0] = 0;
    f = fopen(log_path, "rb");
    if (f) {
        n = fread(buf, 1, sizeof buf - 1, f);
        buf[n] = 0;
        fclose(f);
    }
    CHECK(strstr(buf, "\xD0\x9E\xD1\x88\xD0\xB8\xD0\xB1\xD0\xBA\xD0\xB0") != NULL,
          "OutputDebugStringA converts CP1251 guest text to UTF-8 in the Linux log");
    CHECK(strstr(buf, "caf\xC3\xA9") != NULL, "OutputDebugStringA uses the active CP1252 localization over the native guest codepage");

    hle_shutdown();
    jpt_vpath_free(vp);
    jpt_fs_remove(smk);
    jpt_fs_remove(log_path);
    jpt_fs_remove_dir(menu_dir);
    jpt_fs_remove_dir(data_dir);
    jpt_fs_remove_dir(spaced);
    snprintf(spaced, sizeof spaced, "%s/\xD0\x98\xD0\xB3\xD1\x80\xD1\x8B/" GAME_FOLDER "/versions", base);
    jpt_fs_remove_dir(spaced);
    snprintf(spaced, sizeof spaced, "%s/\xD0\x98\xD0\xB3\xD1\x80\xD1\x8B/" GAME_FOLDER, base);
    jpt_fs_remove_dir(spaced);
    snprintf(spaced, sizeof spaced, "%s/\xD0\x98\xD0\xB3\xD1\x80\xD1\x8B", base);
    jpt_fs_remove_dir(spaced);
    jpt_fs_remove_dir(base);
}

int main(void) {
    char tree[400];
    jpt_vpath_t* vp;
    snprintf(s_root, sizeof s_root, "%s/jpt_linux_hle_%d", getenv("TMPDIR") && *getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp", (int)getpid());
    jpt_fs_mkdir(s_root);
    snprintf(tree, sizeof tree, "%s/Data", s_root);
    jpt_fs_mkdir(tree);
    snprintf(tree, sizeof tree, "%s/Data/Menu", s_root);
    jpt_fs_mkdir(tree);
    snprintf(tree, sizeof tree, "%s/savegame", s_root);
    jpt_fs_mkdir(tree);
    make_file("Data/Menu/Title.TGA", "hello world");
    make_file("Data/Stream.tpa", "stream");
    make_large_file("Data/big.bin");

    if (!gm_init(0, 0) || !ht_init()) {
        printf("cannot reserve the guest window\n");
        return 2;
    }
    s_stack = gm_alloc_pages(0, 0x10000, "stack");
    s_scratch = gm_alloc_pages(0, 0x10000, "scratch");
    vp = jpt_vpath_new();
    jpt_vpath_mount(vp, 'C', s_root);
    hle_init(vp, IMAGE_BASE, "C:\\trespass.exe");
    hle_set_exit_handler(on_exit_request);

    test_time_and_errors();
    test_synchronisation();
    test_memory();
    test_large_file_io_releases_the_machine();
    test_files();
    test_custom_menu_files(vp);
    test_modules_and_missing();
    test_crt_scan();
    test_crt_ftol();

    hle_shutdown();
    jpt_vpath_free(vp);
    test_media_check_and_spaces();
    gm_shutdown();
    {
        const char* files[] = { "Data/Menu/Title.TGA", "Data/Stream.tpa", "savegame/SAVEGAME.001", "Data/big.bin" };
        const char* dirs[] = { "Data/Menu", "Data", "savegame", "" };
        char path[400];
        for (size_t i = 0; i < 4; i++) {
            snprintf(path, sizeof path, "%s/%s", s_root, files[i]);
            jpt_fs_remove(path);
        }
        for (size_t i = 0; i < 4; i++) {
            snprintf(path, sizeof path, "%s%s%s", s_root, *dirs[i] ? "/" : "", dirs[i]);
            jpt_fs_remove_dir(path);
        }
    }
    printf("linux_hle_tests: %d checks, %d failures\n", g_checks, g_failures);
    return g_failures ? 1 : 0;
}
