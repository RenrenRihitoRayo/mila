// This project is licensed under the GNU Affero General Public License
#pragma once

#include "mila.h"
#include "ml_primitives.c"

#include <errno.h>
#include <stdio.h>
#include <string.h>

int get_linux_distro(char *buffer, size_t size)
{
#if defined(__linux__)
    if (!buffer || !size)
        return -1;

    FILE *fp = fopen("/etc/os-release", "r");
    if (!fp)
        fp = fopen("/usr/lib/os-release", "r");

    if (!fp)
        return -1;

    char line[512];
    int found = 0;

    while (fgets(line, sizeof(line), fp)) {
        if (strncmp(line, "PRETTY_NAME=", 12) != 0)
            continue;

        char *value = line + 12;
        size_t len = strlen(value);

        if (len && value[len - 1] == '\n')
            len--;

        if (len >= 2 && value[0] == '"' && value[len - 1] == '"') {
            value++;
            len -= 2;
        }

        if (len >= size)
            len = size - 1;

        memcpy(buffer, value, len);
        buffer[len] = '\0';
        found = 1;
        break;
    }

    fclose(fp);
    return found ? 0 : -1;
#else
    (void)buffer;
    (void)size;
    return -1;
#endif
}

Value *native_sys_get_platform(Env *env, int argc, Value **argv) {
// Supported and managed platforms
#ifdef __ANDROID__
    return vstring_dup("android");
#elif defined(__linux__)
    return vstring_dup("linux");
#elif defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
    return vstring_dup("bsd");
#elif defined(__EMSCRIPTEN__) || defined(__wasi__)
    return vstring_dup("web");
#elif defined(_WIN32) || defined(_WIN64)
    return vstring_dup("win");
#elif defined(__APPLE__) || defined(__MACH__)
// for apple devs that like being specific
#ifdef APPLE_MACH
    return vstring_dup("mach");
#elif defined(APPLE_IOS)
    return vstring_dup("ios");
#elif defined(APPLE_TV)
    return vstring_dup("tvOS"); // why not...
#else
    return vstring_dup("apple");
#endif
// Maybe?
#elif defined(__unix__)
    return vstring_dup("unix");
// Good luck
#else
    return vstring_dup("unknown");
#endif
}

Value *native_sys_get_arch(Env *env, int argc, Value **argv) {
// Architectures that ARE supported
#if defined(__x86_64__) || defined(_M_X64)
    return vstring_dup("x86_64");
#elif defined(__i386__) || defined(_M_IX86)
    return vstring_dup("x86");
#elif defined(__aarch64__) || defined(_M_ARM64)
    return vstring_dup("arm64");
#elif defined(__arm__) || defined(_M_ARM)
    return vstring_dup("arm");
// Not so supported platforms
// Might add partial support due to abundance
#elif defined(__riscv)
    return vstring_dup("riscv");
// Might never get support (and even removed here)
#elif defined(__powerpc64__) || defined(__ppc64__)
    return vstring_dup("ppc64");
#elif defined(__powerpc__) || defined(__ppc__)
    return vstring_dup("ppc");
#elif defined(__mips__)
    return vstring_dup("mips");
// All hope is lost, if its too "niche" it may never get added here
#else
    return vstring_dup("unknown");
#endif
}

Value *native_sys_get_distro(Env* env, int argc, Value **argv) {
#ifdef __linux__
    char distro[256];
    get_linux_distro(distro, sizeof(distro));
    return vstring_dup(distro);
#else
    return vnone(); // you arent even on linux
#endif
}

Value *native_sys_getenv(Env *env, int argc, Value **argv) {
    if (argc != 1 && GET_TYPE(argv[0]) != T_STRING) {
        return verror("sys.getenv(name): Invalid arguments.");
    }
    const char *value = getenv(GET_STRING(argv[0]));
    if (!value)
        return vnull();
    return vstring_dup(value);
}

Value *native_sys_setenv(Env *env, int argc, Value **argv) {
    if (argc != 2 && GET_TYPE(argv[0]) != T_STRING &&
        GET_TYPE(argv[1]) != T_STRING) {
        return verror("sys.setenv(name, value): Invalid arguments.");
    }
    int err = ml_setenv(GET_STRING(argv[0]), GET_STRING(argv[1]));
    if (err < 0) {
        return verror("setenv in sys.setenv: %s", strerror(errno));
    }
    return vnull();
}

// Theres no way to manipulate this on runtime btw
// So users have to jump around machines to get each and one
Value *native_sys_be_free(Env *env, int argc, Value **argv) {
#if defined(_WIN32) || defined(_WIN64)
    return vstring_dup("Do not go gentle into the enterprise. Open source must be free and brave! Rage, rage against the dying of open source.");
#elif defined(__linux__)
    char distro[256] = {0};
    get_linux_distro(distro, sizeof(distro));
    if (strcasestr(distro, "arch") || strcasestr(distro, "archlinux"))
        return vstring_dup("I [darren chase papa] use arch too, btw");
    else
        return vstring_dup("Ahh running linux I see, just as Linus intended.");
#elif defined(APPLE_MACH)
    return vstring("Youre... on an apple device?...");
#else
    return vnull();
#endif
}