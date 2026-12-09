// This project is licensed under the GNU Affero General Public License
#pragma once

// Platform shims: Linux, Android, macOS, BSDs and Windows (MinGW/clang).

#if defined(_WIN32) && !defined(__USE_MINGW_ANSI_STDIO)
#define __USE_MINGW_ANSI_STDIO 1 // C99 printf (%zu etc.)
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#if defined(_WIN32) || defined(_WIN64)
#define ML_WIN 1
#else
#define ML_POSIX 1
#endif

#ifdef ML_WIN
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <io.h>
#include <windows.h>
#include <psapi.h>
#include <unistd.h>
#undef IS_ERROR // clashes with winerror.h
#define ML_LIB_EXT ".dll"
#define ML_EXPORT __declspec(dllexport)
#define strtok_r(s, d, p) strtok_s(s, d, p)
#include <ctype.h>

// Windows has no strcasestr
static inline char *ml_strcasestr(const char *h, const char *n) {
    size_t nl = strlen(n);
    for (; *h; h++) {
        size_t i = 0;
        while (i < nl && h[i] &&
               tolower((unsigned char)h[i]) == tolower((unsigned char)n[i]))
            i++;
        if (i == nl)
            return (char *)h;
    }
    return NULL;
}
#define strcasestr ml_strcasestr
#else
#include <sys/resource.h>
#include <unistd.h>
#ifdef __APPLE__
#define ML_LIB_EXT ".dylib"
#else
#define ML_LIB_EXT ".so"
#endif
#define ML_EXPORT __attribute__((visibility("default")))
#endif

#if defined(ML_WIN) && defined(__MINGW_PRINTF_FORMAT)
#define ML_PRINTF __MINGW_PRINTF_FORMAT
#else
#define ML_PRINTF printf
#endif

// MiLa integers are 64-bit everywhere (Windows `long` is only 32-bit)
#ifdef ML_WIN
typedef long long ml_long;
typedef unsigned long long ml_ulong;
#define ML_LD "lld"
#define ML_LU "llu"
#define ml_strtol strtoll
#else
typedef long ml_long;
typedef unsigned long ml_ulong;
#define ML_LD "ld"
#define ML_LU "lu"
#define ml_strtol strtol
#endif

// Dynamic loading
#ifndef ML_NO_DL
#ifdef ML_WIN
#define RTLD_LAZY 0
static _Thread_local char ml_dl_msg[96];
static _Thread_local int ml_dl_failed = 0;

static inline void *dlopen(const char *path, int flags) {
    (void)flags;
    void *h = (void *)LoadLibraryA(path);
    if (!h) {
        snprintf(ml_dl_msg, sizeof(ml_dl_msg), "LoadLibrary error %lu",
                 (unsigned long)GetLastError());
        ml_dl_failed = 1;
    }
    return h;
}

static inline void *dlsym(void *h, const char *name) {
    void *p = (void *)GetProcAddress((HMODULE)h, name);
    if (!p) {
        snprintf(ml_dl_msg, sizeof(ml_dl_msg), "symbol '%.60s' not found",
                 name);
        ml_dl_failed = 1;
    }
    return p;
}

static inline int dlclose(void *h) { return FreeLibrary((HMODULE)h) ? 0 : -1; }

static inline const char *dlerror(void) {
    if (!ml_dl_failed)
        return NULL;
    ml_dl_failed = 0;
    return ml_dl_msg;
}
#else
#include <dlfcn.h>
#endif
#endif // ML_NO_DL

// Sleep for microseconds
static inline void ml_sleep_us(uint64_t us) {
#ifdef ML_WIN
    Sleep((DWORD)((us + 999) / 1000));
#else
    struct timespec ts = {(time_t)(us / 1000000), (long)(us % 1000000) * 1000};
    nanosleep(&ts, NULL);
#endif
}

// Wall clock seconds since the unix epoch
static inline double ml_unix_time(void) {
#ifdef ML_WIN
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    uint64_t t = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    return (double)(t - 116444736000000000ULL) / 1e7;
#else
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

// Monotonic clock seconds
static inline double ml_monotonic_time(void) {
#ifdef ML_WIN
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
#ifdef CLOCK_MONOTONIC_RAW
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

// Peak resident memory in bytes
static inline size_t ml_mem_usage(void) {
#ifdef ML_WIN
    PROCESS_MEMORY_COUNTERS pmc;
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
    return (size_t)pmc.WorkingSetSize;
#else
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
#ifdef __APPLE__
    return (size_t)usage.ru_maxrss; // bytes on macOS
#else
    return (size_t)usage.ru_maxrss * 1024; // KB elsewhere
#endif
#endif
}

static inline int ml_setenv(const char *name, const char *value) {
#ifdef ML_WIN
    return _putenv_s(name, value);
#else
    return setenv(name, value, 1);
#endif
}

// Is the path absolute on this platform
static inline int ml_path_is_abs(const char *p) {
    if (!p || !p[0])
        return 0;
#ifdef ML_WIN
    return p[0] == '/' || p[0] == '\\' || (p[1] == ':');
#else
    return p[0] == '/';
#endif
}

// Console setup (UTF-8 + ANSI escapes on Windows, no-op elsewhere)
static inline void ml_console_init(void) {
#ifdef ML_WIN
    SetConsoleOutputCP(65001);
    DWORD mode;
    HANDLE hs[2] = {GetStdHandle(STD_OUTPUT_HANDLE),
                    GetStdHandle(STD_ERROR_HANDLE)};
    for (int i = 0; i < 2; i++)
        if (GetConsoleMode(hs[i], &mode))
            SetConsoleMode(hs[i], mode | 0x0004); // VT processing
#endif
}
