// This project is licensed under the GNU Affero General Public License

/*
 * MiLa
 * A modern programming language
 * the smallest it can get.
 * Welcome to the MiLa Language Implementation.
 */

#include "mila.h"
#include "ml_commons.h"
#include "ml_json.c"

#include <fcntl.h>
#include <stdalign.h>
#define _GNU_SOURCE

#include "blr.c"
#include "ml_dict.c"
#include "ml_primitives.c"
#if !(defined(__GNUC__) || defined(__clang__))
#error "MiLa only supports GCC and Clang."
#endif

#include <signal.h>

#include <ctype.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <dlfcn.h>
#include <limits.h>
#include <sys/resource.h>

#ifndef RESTRICTED_BUILD
#include "ml_paths.c"
#endif

#include "ml_string.c"

#include "ml_builtins.c"

#ifndef ML_NO_THREADS
#include "ml_threading.c"
#endif

#undef MILA_PROTO

CleanupRegistry *cleanup_registry = NULL;
#ifndef ML_NO_CACHED_MODS
Value *mila_cached_modules = NULL;
#endif

#ifndef ML_NO_THREADING
#ifndef ML_NO_CACHED_MODS
pthread_mutex_t mila_cached_modules_lock = {0};
pthread_mutex_t mila_cached_modules_lock_read = {0};
#endif
pthread_mutex_t mila_search_path_lock = {0};
pthread_mutex_t mila_search_path_lock_read = {0};
#endif

const char *MILA_ERROR_NAMES[] = {
    NULL,    "SyntaxError", "PreRuntime", "Runtime",        "TypeError",
    "Fatal", "ConstError",  "Generic",    "AssertionError", "ThreadHalt",
    "Exit",
};
const char *MILA_TYPE_NAMES[] = {
    "null",     "int",    "uint",   "float",        "string",       "bool",
    "function", "native", "opaque", "owned_opaque", "env",          "return",
    "none",     "error",  "break",  "continue",     "tagged_error", "arg_end",
};
const char *MILA_OP_NAME[] = {
    "Nop",
    "TMethodBinop",
    "BMethodGetItem",
    "TMethodSetItem",
    "UMethodToString",
    "UMethodToRepr",
    "UMethodToIter",
    "UMethodStepIter",
    "UMethodStepIterInit",
    "UMethodStepIterClean",
    "UMethodToGen",
    "UMethodFree",
    "UMethodKill",
    "UMethodCopy",
};
const int MILA_OP_COUNT = sizeof(MILA_OP_NAME) / sizeof(MILA_OP_NAME[0]);
const int MILA_TYPE_COUNT = T_ARG_END;
const int MILA_ERROR_COUNT = E_THREAD_HALT;

_Thread_local double __tmp_float = 0;

static void hex(uintptr_t v) {
    char b[19] = "0x000000000000000\n";
    for (int i = 16; i >= 2; i--) {
        b[i] = "0123456789abcdef"[v & 15];
        v >>= 4;
    }
    write(2, b, 18);
}

void mila_fatal_sig_handler(int sig, siginfo_t *si, void *ctx) {
    switch (sig) {
    case SIGINT:
        write(2, "\n[interupt]\n", 13);
        _exit(sig);
    case SIGTERM:
        write(2, "\n[terminated]\n", 14);
        _exit(sig);
    }
    ucontext_t *uc = ctx;

#if __aarch64__
    uintptr_t mila_crash_pc = uc->uc_mcontext.pc;
#elif __x86_64__
    uintptr_t mila_crash_pc = uc->uc_mcontext.gregs[REG_RIP];
#else
    uintptr_t mila_crash_pc = 0;
#endif

    const char s[] = "\n[MiLa FATAL] ";
    write(2, s, sizeof(s));
    write(2, strsignal(sig), strlen(strsignal(sig)));
    write(2, "\nPC: ", 5);
    hex(mila_crash_pc);
    if (sig == SIGSEGV) {
        write(2, "\nFault: ", 8);
        hex((uintptr_t)si->si_addr);
    }
    write(2, "\n", 1);
    _exit(sig);
}

double get_unix_timestamp(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

double get_monotonic_timestamp(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

void print_memory_usage() {
    size_t memory_usage = 0;

#if defined(_WIN32) || defined(_WIN64)
    PROCESS_MEMORY_COUNTERS pmc;
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
    memory_usage = pmc.WorkingSetSize;
#else
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    memory_usage = usage.ru_maxrss * 1024;
#endif

    // Convert to appropriate unit
    double memory_usage_d = (double)memory_usage;
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit_index = 0;
    while (memory_usage_d >= 1024 && unit_index < 4) {
        memory_usage_d /= 1024;
        unit_index++;
    }

    printf("Mem usage: %.2f %s\n", memory_usage_d, units[unit_index]);
}

// Used for code blocks
char *substitute_text(const char *needle, Value *replacement,
                      const char *text) {
    if (!needle || !replacement || !text) {
        return NULL;
    }

    size_t needle_len = strlen(needle);
    char *replacement_str = as_c_string_repr(replacement);
    char *replacement_lit = as_c_string(replacement);
    size_t replacement_len = strlen(replacement_str);
    size_t replacement_len_lit = strlen(replacement_lit);

    // First pass: calculate required buffer size
    size_t result_size = 0;
    const char *p = text;

    while (*p) {
        if (*p == '"') {
            // String literal: copy everything including the quotes
            result_size++;
            p++;
            while (*p && *p != '"') {
                if (*p == '\\' && *(p + 1)) {
                    // Escape sequence: copy backslash and next char
                    result_size += 2;
                    p += 2;
                } else {
                    result_size++;
                    p++;
                }
            }
            // Copy closing quote
            if (*p == '"') {
                result_size++;
                p++;
            }
        } else if (*p == '!' && *(p + 1) == '{') {
            // !{...} block with brace counting (not nesting level counting)
            int brace_depth = 1; // Count ALL braces, not just !{ nesting
            result_size += 2;    // !{
            p += 2;

            while (*p) {
                if (*p == '{') {
                    brace_depth++;
                    result_size++;
                    p++;
                } else if (*p == '}') {
                    brace_depth--;
                    result_size++;
                    p++;
                    if (brace_depth == 0)
                        break; // Exit when all braces are closed
                } else {
                    result_size++;
                    p++;
                }
            }
        } else if (*p == '$' && *(p + 1) == '{') {
            // Potential substitution: check if it matches needle
            if (strncmp(p + 2, needle, needle_len) == 0 &&
                *(p + 2 + needle_len) == '}') {
                // It's a match! Add replacement length
                result_size += replacement_len;
                p += 2 + needle_len + 1; // Skip ${needle}
            } else if (strncmp(p + 2, needle, needle_len) == 0 &&
                       *(p + 2 + needle_len) == '!' &&
                       *(p + 3 + needle_len) == '}') {
                // It's a match! Add replacement length
                result_size += replacement_len_lit;
                p += 2 + needle_len + 2; // Skip ${needle!}
            } else {
                // Not our needle, keep the $
                result_size++;
                p++;
            }
        } else {
            result_size++;
            p++;
        }
    }

    // Allocate result buffer
    char *result = (char *)mila_malloc(result_size + 1);
    if (!result) {
        mila_free(replacement_str);
        mila_free(replacement_lit);
        return NULL;
    }

    // Second pass: build the result string
    char *out = result;
    p = text;

    while (*p) {
        if (*p == '"') {
            *out++ = *p++;
            while (*p && *p != '"') {
                if (*p == '\\' && *(p + 1)) {
                    *out++ = *p++;
                    *out++ = *p++;
                } else {
                    *out++ = *p++;
                }
            }
            if (*p == '"') {
                *out++ = *p++;
            }
        } else if (*p == '!' && *(p + 1) == '{') {
            int brace_depth = 1;
            *out++ = *p++;
            *out++ = *p++;

            while (*p) {
                if (*p == '{') {
                    brace_depth++;
                    *out++ = *p++;
                } else if (*p == '}') {
                    brace_depth--;
                    *out++ = *p++;
                    if (brace_depth == 0)
                        break;
                } else {
                    *out++ = *p++;
                }
            }
        } else if (*p == '$' && *(p + 1) == '{') {
            if (strncmp(p + 2, needle, needle_len) == 0 &&
                *(p + 2 + needle_len) == '}') {
                memcpy(out, replacement_str, replacement_len);
                out += replacement_len;
                p += 2 + needle_len + 1;
            } else if (strncmp(p + 2, needle, needle_len) == 0 &&
                       *(p + 2 + needle_len) == '!' &&
                       *(p + 3 + needle_len) == '}') {
                memcpy(out, replacement_lit, replacement_len_lit);
                out += replacement_len_lit;
                p += 2 + needle_len + 2;
            } else {
                *out++ = *p++;
            }
        } else {
            *out++ = *p++;
        }
    }
    mila_free(replacement_str);
    mila_free(replacement_lit);
    *out = '\0';
    return result;
}

#ifdef MILA_RT_DEBUG
double get_mem_usage() {
    size_t memory_usage = 0;

#if defined(_WIN32) || defined(_WIN64)
    PROCESS_MEMORY_COUNTERS pmc;
    GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc));
    memory_usage = pmc.WorkingSetSize;
#else
    struct rusage usage;
    getrusage(RUSAGE_SELF, &usage);
    memory_usage = usage.ru_maxrss * 1024;
#endif

    // Convert to appropriate unit
    double memory_usage_d = (double)memory_usage;

    return memory_usage_d;
}

const char *get_mem_usage_unit(double bytes) {
    const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit_index = 0;
    while (bytes >= 1024 && unit_index < 4) {
        bytes /= 1024;
        unit_index++;
    }
    return units[unit_index];
}

double get_mem_usage_per_unit(double bytes) {
    int unit_index = 0;
    while (bytes >= 1024 && unit_index < 4) {
        bytes /= 1024;
        unit_index++;
    }
    return bytes;
}

#endif

void print_duration(double s) {
    if (s >= 1.0) {
        printf("%.4fs", s);
    } else if (s * 1000.0 >= 1.0) {
        printf("%.4fms", s * 1000.0);
    } else if (s * 1000000.0 >= 1.0) {
        printf("%.4fus", s * 1000000.0);
    } else {
        printf("%.0fns", s * 1000000.0);
    }
}

#if defined(_WIN32) || defined(_WIN64)
unsigned long get_process_id(void) { return GetCurrentProcessId(); }
#else
unsigned long get_process_id(void) { return (unsigned long)getpid(); }
#endif

path_list *mila_search_path = NULL;

// Cleanup

CleanupRegistry *make_cleanup_registry() {
    CleanupRegistry *registry =
        (CleanupRegistry *)mila_malloc(sizeof(CleanupRegistry));
    registry->count = 0;
    registry->size = 0;
    registry->registry = NULL;
    return registry;
}

CleanupRegistryEntry *make_cleanup_entry(char *name, void (*fn)(Env *)) {
    CleanupRegistryEntry *entry =
        (CleanupRegistryEntry *)mila_malloc(sizeof(CleanupRegistryEntry));
    entry->name = mila_strdup(name);
    entry->fn = fn;
    return entry;
}

Pos get_pos(Src *s) {
    size_t line = 1 + s->line_offset, col = 0;
    for (size_t i = 0; i < s->pos && i < s->len; ++i) {
        if (s->src[i] == '\n') {
            line++;
            col = 1;
        } else {
            if (s->src[i] == '\t')
                col += 4;
            else
                col++;
        }
    }
    return (Pos){.line = line, .column = col};
}

void free_cleanup_registry(CleanupRegistry *registry) {
    for (size_t index = 0; index < registry->count; ++index) {
        mila_free(registry->registry[index]->name);
        mila_free(registry->registry[index]);
    }
    mila_free(registry->registry);
    mila_free(registry);
}

// ---------- Value representation ----------

#include <stdbool.h>
#include <stdio.h>
#include <string.h>

__attribute__((malloc, alloc_size(1),
               returns_nonnull)) void *mila_malloc(size_t size) {
    void *ptr = malloc(size);
    if (!ptr)
        return NULL;
    memset(ptr, 0, size);
    return ptr;
}
void mila_free(void *ptr_in) { free(ptr_in); }
__attribute__((malloc, alloc_size(2), returns_nonnull)) void *
mila_realloc(void *ptr, size_t size) {
    return realloc(ptr, size);
}

void float_to_string(float f, char *buf, size_t bufsize) {
    // Step 1: try %g with max precision
    snprintf(buf, bufsize, "%.10g", f); // 9 digits for float

    if (!isdigit(buf[strlen(buf) - 1]))
        return;

    // Step 2: check if there's a decimal point or exponent
    if (strchr(buf, '.') == NULL && strchr(buf, 'e') == NULL &&
        strchr(buf, 'E') == NULL) {
        // integer-looking float, force .0
        size_t len = strlen(buf);
        if (len + 2 < bufsize) { // enough room for ".0\0"
            buf[len] = '.';
            buf[len + 1] = '0';
            buf[len + 2] = '\0';
        }
    }
}

FunctionV *functionv_copy(const FunctionV *src) {
    if (!src)
        abort();

    FunctionV *dst = mila_malloc(sizeof(FunctionV));
    if (!dst)
        abort();

    dst->params = NULL;
    dst->defaults = NULL;
    dst->types = NULL;
    dst->contextuals = NULL;
    dst->body_src = NULL;
    dst->name = NULL;
    dst->closure = env_new(NULL);

    Env *e = src->closure;

    Var *v = e->vars;
    while (v) {
        Var *nx = v->next;
        env_set(dst->closure, v->name, v->value);
        v = nx;
    }
    v = e->contextual_vars;
    while (v) {
        Var *nx = v->next;
        env_set_contextual(dst->closure, v->name, v->value);
        v = nx;
    }

    if (src->params) {
        size_t n = 0;
        while (src->params[n])
            n++;

        dst->params = mila_malloc((n + 1) * sizeof(char *));
        if (!dst->params) {
            return NULL;
        }

        for (size_t i = 0; i < n; i++) {
            dst->params[i] = mila_strdup(src->params[i]);
            if (!dst->params[i]) {
                return NULL;
            }
        }
        dst->params[n] = NULL;
    }

    if (src->types) {
        size_t n = 0;
        while (src->params[n])
            n++;

        dst->types = mila_malloc((n + 1) * sizeof(char *));
        if (!dst->types) {
            return NULL;
        }

        for (size_t i = 0; i < n; i++) {
            dst->types[i] = mila_strdup(src->types[i]);
        }
        dst->types[n] = NULL;
    }

    if (src->defaults) {
        size_t n = 0;
        while (src->params[n])
            n++;

        dst->defaults = mila_malloc((n + 1) * sizeof(char *));
        if (!dst->defaults) {
            return NULL;
        }

        for (size_t i = 0; i < n; i++) {
            dst->defaults[i] = mila_strdup(src->defaults[i]);
        }
        dst->defaults[n] = NULL;
    }

    if (src->contextuals) {
        size_t n = 0;
        while (src->contextuals[n])
            n++;

        dst->contextuals = mila_malloc((n + 1) * sizeof(char *));
        if (!dst->contextuals) {
            return NULL;
        }

        for (size_t i = 0; i < n; i++) {
            dst->contextuals[i] = mila_strdup(src->contextuals[i]);
            if (!dst->contextuals[i]) {
                return NULL;
            }
        }
        dst->contextuals[n] = NULL;
    }

    if (src->body_src) {
        dst->body_src = mila_strdup(src->body_src);
        if (!dst->body_src) {
            return NULL;
        }
    }

    if (src->name) {
        dst->name = mila_strdup(src->name);
    }

    return dst;
}

NativeFunctionV *nativefn_copy(const NativeFunctionV *src) {
    if (!src)
        return NULL;

    NativeFunctionV *dst = mila_malloc(sizeof(NativeFunctionV));
    if (!dst)
        return NULL;

    dst->fn = src->fn;
    dst->name = NULL;

    if (src->name) {
        dst->name = mila_strdup(src->name);
        if (!dst->name) {
            mila_free(dst);
            return NULL;
        }
    }

    return dst;
}

Value *_copy(Value *src) {
    Value *copy = mila_malloc(sizeof(Value));
    if (!copy)
        return NULL;

    /* Copy structure layout */
    copy->type = src->type;
    copy->refcount = 1;
    copy->type_name = mila_strdup(src->type_name);
    copy->method_table = src->method_table;
    copy->owns_table = 0;

    /* Deep copy based on type */
    switch (src->type) {
    case T_STRING:
        /* Strings: duplicate the string buffer */
        copy->v = (void *)mila_strdup(GET_STRING(src));
        break;
    case T_INT:
        memcpy(&copy->v, &src->v, sizeof(long));
        break;
    case T_UINT:
        memcpy(&copy->v, &src->v, sizeof(unsigned long));
        break;
    case T_FLOAT:
        memcpy(&copy->v, &src->v, sizeof(double));
        break;
    case T_FUNCTION:
        copy->v = (void *)functionv_copy(GET_FUNCTION(src));
        break;
    case T_NATIVE:
        copy->v = (void *)nativefn_copy(GET_NATIVE(src));
        break;
    case T_BOOL:
        copy->v = src->v;
        break;
    case T_OWNED_OPAQUE:
    case T_OPAQUE:
        copy->v = src->v;
        break;
    default:
        copy->v = NULL;
        val_release(copy);
        return verror("type %s does not support copying", GET_TYPENAME(src));
    }

    return copy;
}

Value *val_copy(Value *src) {
    if (!src)
        return vnull();
    if (src->method_table && src->method_table[UMethodCopy])
        return ((unary_method)src->method_table[UMethodCopy])(src);

    return _copy(src);
}

Value *val_new(ValueType t) {
    Value *p = (Value *)mila_malloc(sizeof(Value));
    p->type = t;
    p->refcount = 1;
    p->type_name = NULL;
    p->method_table = NULL;
    p->owns_table = 1;
    p->v = NULL;
#ifdef MILA_DEBUG
    printf("  ++ %s raw type allocated!\n     pointer: %p\n", GET_TYPENAME(p),
           p);
#endif
    return p;
}

void val_allocate_table(Value *v) {
    v->method_table =
        (MethodTable *)mila_malloc(sizeof(MethodTable) * MethodTotalCount);
    memset(v->method_table, 0, sizeof(MethodTable) * MethodTotalCount);
}

MethodTable *val_make_table(void) {
    MethodTable *t =
        (MethodTable *)mila_malloc(sizeof(MethodTable) * MethodTotalCount);
    memset(t, 0, sizeof(MethodTable) * MethodTotalCount);
    return t;
}

void val_set_table(Value *v, MethodTable *t) {
    v->owns_table = 0;
    v->method_table = t;
}

FN_UNUSED void val_set_method(Value *v, MethodType t, void *func) {
    v->method_table[t] = func;
}

FN_UNUSED void val_set_method_table(MethodTable *v, MethodType t, void *func) {
    v[t] = func;
}

// Helpers to create typed values or check their truthiness

FN_UNUSED int is_truthy(Value *value) {
    if (!value)
        return 0;
    switch (GET_TYPE(value)) {
    case T_INT:
        return GET_INTEGER(value) ? 1 : 0;
    case T_FLOAT: {
        return GET_FLOAT(value) ? 1 : 0;
    }
    case T_UINT:
        return GET_UINTEGER(value) ? 1 : 0;
    case T_BOOL:
        return GET_BOOL(value) ? 1 : 0;
    case T_STRING:
        return strlen(GET_STRING(value)) ? 1 : 0;
    case T_FUNCTION:
    case T_NATIVE:
        return 1;
    case T_OPAQUE: {
        if (value->type_name && strcmp(value->type_name, "dict") == 0) {
#ifdef MILA_DEBUG
            printf("  ?? Recieved candidate for overloading!\n  `");
            print_value(value);
            puts("`");
#endif
            Value *fn =
                dict_get_str((Dict *)GET_OPAQUE(value), OVERLOAD_TO_BOOL);
            if (fn) {
                Value *tmp =
                    call_function_with(NULL, fn, val_retain(value), NULL);
                int res = is_truthy(tmp);
                val_release(tmp);
                return res;
            }
        } else if (value->type_name && strcmp(value->type_name, "list") == 0) {
            return ((LinkedList *)GET_OPAQUE(value))->size;
        }
        return GET_OPAQUE(value) ? 1 : 0;
    case T_ERROR:
    case T_TAGGED_ERROR:
    case T_RETURN:
    case T_BREAK:
    case T_CONTINUE:
        return 1;
    } break;
    default:;
    }
    return 0;
}

static const char *find_close(const char *p, char close) {
    while (*p) {
        if (*p == '\\' && *(p + 1)) {
            p += 2;
            continue;
        }
        if (*p == close)
            return p;
        p++;
    }
    return NULL;
}

static int set_match(const char *start, const char *end, char c) {
    const char *p = start;
    while (p < end) {
        char lo;
        if (*p == '\\' && p + 1 < end) {
            lo = *(p + 1);
            p += 2;
        } else {
            lo = *p;
            p++;
        }

        if (p < end && *p == '-' && p + 1 < end) {
            char hi;
            p++;
            if (*p == '\\' && p + 1 < end) {
                hi = *(p + 1);
                p += 2;
            } else {
                hi = *p;
                p++;
            }
            if (c >= lo && c <= hi)
                return 1;
        } else {
            if (c == lo)
                return 1;
        }
    }
    return 0;
}

static int do_match(const char *p, const char *s) {
    if (*p == '\0')
        return *s == '\0';

    if (*p == '\\') {
        p++;
        if (*p == '\0')
            return 0;
        if (*s == '\0' || *s != *p)
            return 0;
        return do_match(p + 1, s + 1);
    }

    if (*p == '?') {
        if (*s == '\0')
            return 0;
        return do_match(p + 1, s + 1);
    }

    if (*p == '*') {
        const char *rest = p + 1;
        const char *cur = s;
        while (1) {
            if (do_match(rest, cur))
                return 1;
            if (*cur == '\0')
                return 0;
            cur++;
        }
    }

    if (*p == '[') {
        const char *close = find_close(p + 1, ']');
        if (!close) {
            if (*s != '[')
                return 0;
            return do_match(p + 1, s + 1);
        }
        if (*s == '\0' || !set_match(p + 1, close, *s))
            return 0;
        return do_match(close + 1, s + 1);
    }

    if (*p == '{') {
        const char *close = find_close(p + 1, '}');
        if (!close) {
            if (*s != '{')
                return 0;
            return do_match(p + 1, s + 1);
        }
        const char *cur = s;
        if (*cur == '\0' || !set_match(p + 1, close, *cur))
            return 0;
        cur++;
        while (1) {
            if (do_match(close + 1, cur))
                return 1;
            if (*cur == '\0' || !set_match(p + 1, close, *cur))
                return 0;
            cur++;
        }
    }

    if (*s == '\0' || *s != *p)
        return 0;
    return do_match(p + 1, s + 1);
}

int match(const char *pattern, const char *str) {
    return do_match(pattern, str);
}

static const char *match_end(const char *p, const char *s) {
    if (*p == '\0')
        return s;

    if (*p == '\\') {
        p++;
        if (*p == '\0' || *s == '\0' || *s != *p)
            return NULL;
        return match_end(p + 1, s + 1);
    }

    if (*p == '?') {
        if (*s == '\0')
            return NULL;
        return match_end(p + 1, s + 1);
    }

    if (*p == '*') {
        const char *rest = p + 1;
        const char *cur = s;
        while (1) {
            const char *r = match_end(rest, cur);
            if (r)
                return r;
            if (*cur == '\0')
                return NULL;
            cur++;
        }
    }

    if (*p == '[') {
        const char *close = find_close(p + 1, ']');
        if (!close) {
            if (*s != '[')
                return NULL;
            return match_end(p + 1, s + 1);
        }
        if (*s == '\0' || !set_match(p + 1, close, *s))
            return NULL;
        return match_end(close + 1, s + 1);
    }

    if (*p == '{') {
        const char *close = find_close(p + 1, '}');
        if (!close) {
            if (*s != '{')
                return NULL;
            return match_end(p + 1, s + 1);
        }
        const char *cur = s;
        if (*cur == '\0' || !set_match(p + 1, close, *cur))
            return NULL;
        cur++;
        while (1) {
            const char *r = match_end(close + 1, cur);
            if (r)
                return r;
            if (*cur == '\0' || !set_match(p + 1, close, *cur))
                return NULL;
            cur++;
        }
    }

    if (*s == '\0' || *s != *p)
        return NULL;
    return match_end(p + 1, s + 1);
}

int find_match(const char *pattern, const char *str, const char **out_start,
               size_t *out_len) {
    const char *s = str;
    while (1) {
        const char *end = match_end(pattern, s);
        if (end) {
            *out_start = s;
            *out_len = (size_t)(end - s);
            return 1;
        }
        if (*s == '\0')
            break;
        s++;
    }
    return 0;
}

typedef struct {
    char *buf;
    size_t len;
    size_t cap;
} strbuf;

static void sb_init(strbuf *b) {
    b->cap = 16;
    b->buf = mila_malloc(b->cap);
    b->len = 0;
    b->buf[0] = '\0';
}

static void sb_append(strbuf *b, const char *data, size_t n) {
    if (b->len + n + 1 > b->cap) {
        while (b->len + n + 1 > b->cap)
            b->cap *= 2;
        b->buf = realloc(b->buf, b->cap);
    }
    memcpy(b->buf + b->len, data, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

char *replace_dollar(const char *rep, const char *input) {
    if (!input || !rep)
        return NULL;
    char *out = NULL;
    const char *p = input;
    while (1) {
        const char *dollar = strchr(p, '$');
        if (dollar) {
            size_t chunk_len = dollar - p;
            if (chunk_len > 0) {
                malloc_sprintf(&out, "%.*s", (int)chunk_len, p);
            }
        } else {
            malloc_sprintf(&out, "%s", p);
            break;
        }
        size_t bs = 0;
        const char *j = dollar;
        while (j > input && *(j - 1) == '\\') {
            bs++;
            j--;
        }
        if (bs % 2 == 0) {
            malloc_sprintf(&out, "%s", rep);
        } else {
            malloc_sprintf(&out, "%c", '$');
        }
        p = dollar + 1;
    }
    if (!out)
        malloc_sprintf(&out, "");
    return out;
}

char *mapped_replace_match(const char *pattern, const char *str,
                           const char *replacement, int count) {
    strbuf out;
    sb_init(&out);
    size_t rep_len = strlen(replacement);
    const char *cursor = str;
    int done = 0;

    while (count == -1 || done < count) {
        const char *m_start, *m_end;
        size_t m_len;
        if (!find_match(pattern, cursor, &m_start, &m_len))
            break;
        m_end = m_start + m_len;

        sb_append(&out, cursor, (size_t)(m_start - cursor));
        sb_append(&out, replacement, rep_len);

        if (m_len == 0) {
            if (*m_end == '\0') {
                cursor = m_end;
                done++;
                break;
            }
            sb_append(&out, m_end, 1);
            cursor = m_end + 1;
        } else {
            cursor = m_end;
        }
        done++;
        if (*cursor == '\0')
            break;
    }

    sb_append(&out, cursor, strlen(cursor));
    return out.buf;
}

static int find_match_greedy(const char *pattern, const char *str,
                             const char **out_start, size_t *out_len);
/* like find_match but returns index of first match, -1 if none, out_len
 * optional */
long find_match_index(const char *pattern, const char *str, size_t *out_len) {
    const char *start;
    size_t len;
    if (!find_match_greedy(pattern, str, &start, &len))
        return -1;
    if (out_len)
        *out_len = len;
    return (long)(start - str);
}

/* greedy version of match_end: * and {} consume max chars, backtrack only if
 * needed */
static const char *greedy_match_end(const char *p, const char *s) {
    if (*p == '\0')
        return s;

    if (*p == '\\') {
        p++;
        if (*p == '\0' || *s == '\0' || *s != *p)
            return NULL;
        return greedy_match_end(p + 1, s + 1);
    }

    if (*p == '?') {
        if (*s == '\0')
            return NULL;
        return greedy_match_end(p + 1, s + 1);
    }

    if (*p == '*') {
        const char *rest = p + 1;
        const char *cur = s + strlen(s);
        while (cur >= s) {
            const char *r = greedy_match_end(rest, cur);
            if (r)
                return r;
            if (cur == s)
                break;
            cur--;
        }
        return NULL;
    }

    if (*p == '[') {
        const char *close = find_close(p + 1, ']');
        if (!close) {
            if (*s != '[')
                return NULL;
            return greedy_match_end(p + 1, s + 1);
        }
        if (*s == '\0' || !set_match(p + 1, close, *s))
            return NULL;
        return greedy_match_end(close + 1, s + 1);
    }

    if (*p == '{') {
        const char *close = find_close(p + 1, '}');
        if (!close) {
            if (*s != '{')
                return NULL;
            return greedy_match_end(p + 1, s + 1);
        }
        const char *run_end = s;
        while (*run_end && set_match(p + 1, close, *run_end))
            run_end++;
        if (run_end == s)
            return NULL;
        const char *cur = run_end;
        while (cur > s) {
            const char *r = greedy_match_end(close + 1, cur);
            if (r)
                return r;
            cur--;
        }
        return NULL;
    }

    if (*s == '\0' || *s != *p)
        return NULL;
    return greedy_match_end(p + 1, s + 1);
}

/* find leftmost longest substring of str matching pattern */
static int find_match_greedy(const char *pattern, const char *str,
                             const char **out_start, size_t *out_len) {
    const char *s = str;
    while (1) {
        const char *end = greedy_match_end(pattern, s);
        if (end) {
            *out_start = s;
            *out_len = (size_t)(end - s);
            return 1;
        }
        if (*s == '\0')
            break;
        s++;
    }
    return 0;
}

/* replace up to count full matches (-1 = replace all), caller must free result
 */
char *replace_match(const char *pattern, const char *str,
                    const char *replacement, int count) {
    strbuf out;
    sb_init(&out);
    const char *cursor = str;
    int done = 0;

    while (count == -1 || done < count) {
        const char *m_start, *m_end;
        size_t m_len;
        if (!find_match_greedy(pattern, cursor, &m_start, &m_len))
            break;
        m_end = m_start + m_len;

        sb_append(&out, cursor, (size_t)(m_start - cursor));
        char *cursor_tmp = NULL;
        malloc_sprintf(&cursor_tmp, "%.*s", m_len, m_start);
        char *tmp = replace_dollar(cursor_tmp, replacement);
        sb_append(&out, tmp, strlen(tmp));
        mila_free(tmp);
        mila_free(cursor_tmp);

        if (m_len == 0) {
            if (*m_end == '\0') {
                cursor = m_end;
                done++;
                break;
            }
            sb_append(&out, m_end, 1);
            cursor = m_end + 1;
        } else {
            cursor = m_end;
        }
        done++;
        if (*cursor == '\0')
            break;
    }

    sb_append(&out, cursor, strlen(cursor));
    return out.buf;
}

Value *vnull() { return val_new(T_NULL); }
Value *vnone() { return val_new(T_NONE); }
Value *vbreak() { return val_new(T_BREAK); }
Value *vcontinue() { return val_new(T_CONTINUE); }
Value *vcontinue_step(unsigned long steps) {
    Value *v = val_new(T_CONTINUE);
    v->v = (void *)steps;
    return v;
}
Value *vbreak_step(unsigned long steps) {
    Value *v = val_new(T_CONTINUE);
    v->v = (void *)steps;
    return v;
}

__attribute__((format(printf, 2, 3))) Value *vtagged_error(ErrorType err,
                                                           char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    // First pass: find length
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        va_end(ap);
        return NULL;
    }

    char *buf = mila_malloc(len + 1);
    if (!buf) {
        va_end(ap);
        Value *v = val_new(T_ERROR);
        v->v = (void *)mila_strdup("verror could not allocate memory!");
        return v;
    }

    vsnprintf(buf, len + 1, fmt, ap);
    va_end(ap);
    Value *v = val_new(T_TAGGED_ERROR);
    v->v = mila_malloc(sizeof(TaggedError));
    ((TaggedError *)v->v)->message = buf;
    ((TaggedError *)v->v)->type = err;
    ((TaggedError *)v->v)->pos = (Pos){0, 0};
    ((TaggedError *)v->v)->return_code = -1;
    return v;
}

__attribute__((format(printf, 1, 2))) Value *verror(char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    // First pass: find length
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        va_end(ap);
        return NULL;
    }

    char *buf = mila_malloc(len + 1);
    if (!buf) {
        va_end(ap);
        Value *v = val_new(T_ERROR);
        v->v = (void *)mila_strdup("verror could not allocate memory!");
        return v;
    }

    vsnprintf(buf, len + 1, fmt, ap);
    va_end(ap);
    Value *v = val_new(T_ERROR);
    v->v = (void *)buf;
    return v;
}

__attribute__((format(printf, 3, 4))) Value *
vtagged_error_pos(Pos pos, ErrorType err, char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    // First pass: find length
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        va_end(ap);
        return NULL;
    }

    char *buf = mila_malloc(len + 1);
    if (!buf) {
        va_end(ap);
        Value *v = val_new(T_ERROR);
        v->v = (void *)mila_strdup("verror could not allocate memory!");
        return v;
    }

    vsnprintf(buf, len + 1, fmt, ap);
    va_end(ap);
    Value *v = val_new(T_TAGGED_ERROR);
    v->v = mila_malloc(sizeof(TaggedError));
    ((TaggedError *)v->v)->pos = pos;
    ((TaggedError *)v->v)->message = buf;
    ((TaggedError *)v->v)->type = err;
    ((TaggedError *)v->v)->return_code = -1;
    return v;
}

__attribute__((format(printf, 3, 4))) Value *
vtagged_coded_error(ErrorType err, int ret_code, char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    // First pass: find length
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        va_end(ap);
        return NULL;
    }

    char *buf = mila_malloc(len + 1);
    if (!buf) {
        va_end(ap);
        Value *v = val_new(T_ERROR);
        v->v = (void *)mila_strdup("verror could not allocate memory!");
        return v;
    }

    vsnprintf(buf, len + 1, fmt, ap);
    va_end(ap);
    Value *v = val_new(T_TAGGED_ERROR);
    v->v = mila_malloc(sizeof(TaggedError));
    ((TaggedError *)v->v)->message = buf;
    ((TaggedError *)v->v)->type = err;
    ((TaggedError *)v->v)->return_code = ret_code;
    return v;
}

__attribute__((format(printf, 1, 2))) Value *vstring_fmt(char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    // First pass: find length
    va_list ap_copy;
    va_copy(ap_copy, ap);
    int len = vsnprintf(NULL, 0, fmt, ap_copy);
    va_end(ap_copy);

    if (len < 0) {
        va_end(ap);
        return NULL;
    }

    char *buf = mila_malloc(len + 1);
    if (!buf) {
        va_end(ap);
        Value *v = val_new(T_ERROR);
        v->v = (void *)mila_strdup("vstring_fmt could not allocate memory!");
        return v;
    }

    vsnprintf(buf, len + 1, fmt, ap);
    va_end(ap);
    Value *v = val_new(T_STRING);
    v->v = (void *)buf;
    return v;
}

Value *vint(long x) {
    Value *v = val_new(T_INT);
    v->v = (void *)x;
    memcpy(&(v->v), &x, sizeof(long));

    return v;
}

Value *vuint(unsigned long x) {
    Value *v = val_new(T_UINT);
    memcpy(&(v->v), &x, sizeof(unsigned long));
    return v;
}

Value *vfloat(double f) {
    Value *v = val_new(T_FLOAT);
    memcpy(&(v->v), &f, sizeof(double));
    return v;
}

Value *vbool(int b) {
    Value *v = val_new(T_BOOL);
    v->v = (void *)(b ? 1L : 0L);
    return v;
}

Value *vstring_dup(const char *restrict s) {
    Value *v = val_new(T_STRING);
    v->v = (void *)mila_strdup(s ? s : "");
    return v;
}

Value *vstring_take(char *s) {
    Value *v = val_new(T_STRING);
    v->v = (void *)s;
    return v;
}

MethodTable *venv_mtable = NULL;

Value *venv_set_item(Value *self, Value *name, Value *item) {
    Env *env = (Env *)GET_OPAQUE(self);
    env_set_local(env, GET_STRING(name), item);
    return NULL;
}

Value *venv_get_item(Value *self, Value *name) {
    Env *env = (Env *)GET_OPAQUE(self);
    Value *v = env_get(env, GET_STRING(name));
    return v;
}

Value *venv_repr(Value *self) {
    return vstring_fmt("<env:%p>", GET_OPAQUE(self));
}

Value *venv(Env *e) {
    Value *v = val_new(T_ENV);
    v->v = (void *)e;

    if (!venv_mtable) {
        venv_mtable = val_make_table();
        val_set_method_table(venv_mtable, TMethodSetItem, venv_set_item);
        val_set_method_table(venv_mtable, BMethodGetItem, venv_get_item);
        val_set_method_table(venv_mtable, UMethodToRepr, venv_repr);
    }
    val_set_table(v, venv_mtable);

    return v;
}

// String
Value *vstring_slice(const char *restrict src, size_t start, size_t len) {
    size_t n = strlen(src);
    if (start > n)
        return verror("Out of bounds string slice!");

    if (start + len > n)
        len = n - start;

    char *buf = mila_malloc(len + 1);
    if (!buf)
        return vnull();

    memcpy(buf, src + start, len);
    buf[len] = '\0';

    return vstring_take(buf);
}

Value *vstring_index(const char *restrict src, size_t index) {
    size_t n = strlen(src);
    if (index >= n)
        return vnull();

    char *buf = mila_malloc(sizeof(char) * 2);
    if (!buf)
        return vnull();

    buf[0] = src[index];
    buf[1] = '\0';

    return vstring_take(buf);
}

Value *vstring_replace(const char *restrict src, const char *restrict needle,
                       const char *restrict replacement) {
    if (!*needle)
        return vstring_dup(src); // can't match empty substring

    size_t src_len = strlen(src);
    size_t n_len = strlen(needle);
    size_t r_len = strlen(replacement);

    // Count occurrences
    size_t count = 0;
    const char *p = src;
    while ((p = strstr(p, needle))) {
        count++;
        p += n_len;
    }

    // Allocate output buffer
    size_t new_len = src_len + count * (r_len - n_len);
    char *buf = mila_malloc(new_len + 1);
    if (!buf)
        return vnull();

    // Build replacement
    char *out = buf;
    p = src;

    while (1) {
        const char *match = strstr(p, needle);
        if (!match) {
            strcpy(out, p);
            break;
        }

        size_t seg = match - p;
        memcpy(out, p, seg);
        out += seg;

        memcpy(out, replacement, r_len);
        out += r_len;

        p = match + n_len;
    }

    return vstring_take(buf);
}
Value *vowned_opaque(void *p) {
    Value *v = val_new(T_OWNED_OPAQUE);
    v->v = (void *)p;
    return v;
}
Value *vopaque(void *p) {
    Value *v = val_new(T_OPAQUE);
    v->v = (void *)p;
    return v;
}
Value *vopaque_extra(void *p, VPrinter dis, const char *type_name) {
    Value *v = vopaque(p);
    if (dis && v) {
        val_allocate_table(v);
        val_set_method(v, UMethodToString, dis);
    }
    v->type_name = mila_strdup(type_name);
    return v;
}
Value *vowned_opaque_extra(void *p, VPrinter dis, const char *type_name) {
    Value *v = vowned_opaque(p);
    if (dis && v) {
        val_allocate_table(v);
        val_set_method(v, UMethodToString, dis);
    }
    v->type_name = mila_strdup(type_name);
    return v;
}
Value *vnative(NativeFn fn, const char *name) {
    Value *v = val_new(T_NATIVE);
    NativeFunctionV *native_function =
        (NativeFunctionV *)mila_malloc(sizeof(NativeFunctionV));
    native_function->fn = fn;
    native_function->name = name ? mila_strdup(name) : NULL;
    v->v = (void *)native_function;
    return v;
}
// vfunction creation
Value *vfunction(FunctionParameters *params, char *return_type,
                 char **contextuals, Env *closure, char *body_src) {
    Value *v = val_new(T_FUNCTION);
    FunctionV *function = (FunctionV *)mila_malloc(sizeof(FunctionV));
    if (params) {
        function->params = params->params;
        function->defaults = params->defaults;
        function->types = params->types;
        for (size_t i = 0; function->params[i]; ++i)
            function->argc++;
    } else {
        function->params = NULL;
        function->defaults = NULL;
        function->types = NULL;
        function->argc = 0;
    }
    function->contextuals = contextuals;
    function->body_src = body_src;
    function->closure = closure;
    function->name = NULL;
    v->v = (void *)function;
    return v;
}

FN_UNUSED Value *vtruthy(Value *value) { return vbool(is_truthy(value)); }

int malloc_sprintf(char **strp, const char *fmt, ...) {
    if (!strp)
        return -1;

    va_list args;
    va_start(args, fmt);

    va_list args_copy;
    va_copy(args_copy, args);
    int add_size = vsnprintf(NULL, 0, fmt, args_copy);
    va_end(args_copy);

    if (add_size < 0) {
        va_end(args);
        return -1;
    }

    // If *strp is NULL, treat it as empty string
    size_t old_len = 0;
    if (*strp) {
        // We trust the caller has either a valid string or NULL.
        old_len = strlen(*strp);
    }

    char *newbuf =
        (char *)mila_realloc(*strp ? *strp : NULL, old_len + add_size + 1);
    if (!newbuf) {
        va_end(args);
        return -1;
    }

    *strp = newbuf;

    if (vsnprintf(*strp + old_len, add_size + 1, fmt, args) < 0) {
        va_end(args);
        return -1;
    }

    va_end(args);
    return (int)(old_len + add_size);
}

Value *to_string(Value *v) {
    char *s = as_c_string(v);
    return vstring_take(s);
}

char *as_c_string(Value *v) {
    char *buffer = NULL;
    if (!v) {
        return mila_strdup("?null?");
    }
    if (v->refcount == ML_WEAK_REF_TRIGGER) {
        malloc_sprintf(&buffer, "<weakref %p>", v->v);
        return buffer;
    }
    if (v->method_table && v->method_table[UMethodToString]) {
        Value *str = ((unary_method)v->method_table[UMethodToString])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        return res;
    }
    if (v->method_table && v->method_table[UMethodToRepr]) {
        Value *str = ((unary_method)v->method_table[UMethodToRepr])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        return res;
    }
    switch (v->type) {
    case T_NULL:
        malloc_sprintf(&buffer, "null");
        break;
    case T_NONE:
        malloc_sprintf(&buffer, "none");
        break;
    case T_ERROR:
        malloc_sprintf(&buffer, "<error:%s>", GET_ERROR_MESSAGE(v));
        break;
    case T_TAGGED_ERROR:
        malloc_sprintf(&buffer, "<error[%s]:%s>", GET_ERROR_TYPENAME(v),
                       GET_TAGGED_ERROR_MESSAGE(v));
        break;

    case T_INT:
        malloc_sprintf(&buffer, "%ld", GET_INTEGER(v));
        break;
    case T_FLOAT: {
        char buf[MAX_NUMBER_DIGITS] = {0};
        float_to_string(GET_FLOAT(v), buf, sizeof(buf));
        malloc_sprintf(&buffer, "%s", buf);
        break;
    }
    case T_STRING:
        malloc_sprintf(&buffer, "%s", GET_STRING(v) ? GET_STRING(v) : "");
        break;
    case T_BOOL:
        malloc_sprintf(&buffer, "%s", GET_BOOL(v) ? "true" : "false");
        break;
    case T_FUNCTION: {
        char *args = mila_strdup("");
        for (int i = 0; GET_FUNCTION(v)->params[i]; ++i) {
            malloc_sprintf(&args, "%s", GET_FUNCTION(v)->params[i]);
            if (GET_FUNCTION(v)->defaults[i]) {
                malloc_sprintf(&args, "=%s", GET_FUNCTION(v)->defaults[i]);
            }
            if (GET_FUNCTION(v)->params[i + 1]) {
                malloc_sprintf(&args, ",");
            }
        }
        malloc_sprintf(&buffer, "<function:%s(%s) at %p>",
                       GET_FUNCTION(v)->name ? GET_FUNCTION(v)->name
                                             : "[lambda]",
                       args, GET_FUNCTION(v));
        mila_free(args);
    } break;
    case T_NATIVE:
        malloc_sprintf(&buffer, "<native:%s at %p>",
                       GET_NATIVE(v)->name ? GET_NATIVE(v)->name : "???",
                       GET_NATIVE(v)->fn);
        break;
    case T_OPAQUE:
        if (v->type_name)
            malloc_sprintf(&buffer, "<opaque:%p %s>", v->v, v->type_name);
        else
            malloc_sprintf(&buffer, "<opaque:%p>", v->v);
        break;
    case T_OWNED_OPAQUE:
        if (v->type_name)
            malloc_sprintf(&buffer, "<owned opaque:%p %s>", v->v, v->type_name);
        else
            malloc_sprintf(&buffer, "<owned opaque:%p>", v->v);
        break;
    case T_UINT:
        malloc_sprintf(&buffer, "%luu", GET_UINTEGER(v));
        break;
    case T_RETURN: {
        char *str = as_c_string_repr((Value *)v->v);
        malloc_sprintf(&buffer, "<return:%s>", str);
        mila_free(str);
    } break;
    default:
        malloc_sprintf(&buffer, "???");
    }
    return buffer;
}

char *as_c_string_repr(Value *v) {
    char *buffer = NULL;
    if (!v) {
        return mila_strdup("cnull");
    }
    if (v->refcount == ML_WEAK_REF_TRIGGER) {
        malloc_sprintf(&buffer, "<weakref %p>", v->v);
        return buffer;
    }
    if (v->method_table && v->method_table[UMethodToRepr]) {
        Value *str = ((unary_method)v->method_table[UMethodToRepr])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        return res;
    }
    if (v->method_table && v->method_table[UMethodToString]) {
        Value *str = ((unary_method)v->method_table[UMethodToString])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        return res;
    }
    switch (v->type) {
    case T_STRING:
        malloc_sprintf(&buffer, "\"");
        uint8_t *text = (uint8_t *)GET_STRING(v);
        size_t len = strlen(GET_STRING(v));
        for (size_t i = 0; i < len; ++i) {
            switch (text[i]) {
            case '\a':
                malloc_sprintf(&buffer, "\\a");
                break;
            case '\t':
                malloc_sprintf(&buffer, "\\t");
                break;
            case '\n':
                malloc_sprintf(&buffer, "\\n");
                break;
            case '\b':
                malloc_sprintf(&buffer, "\\b");
                break;
            case '\v':
                malloc_sprintf(&buffer, "\\v");
                break;
            case '\f':
                malloc_sprintf(&buffer, "\\f");
                break;
            case '\r':
                malloc_sprintf(&buffer, "\\r");
                break;
            case '"':
                malloc_sprintf(&buffer, "\\\"");
                break;
            default:
                if (isprint(text[i]))
                    malloc_sprintf(&buffer, "%c", text[i]);
                else
                    malloc_sprintf(&buffer, "\\x%02x", text[i]);
            }
        }
        malloc_sprintf(&buffer, "\"");
        break;
    default: {
        char *tmp = as_c_string(v);
        malloc_sprintf(&buffer, "%s", tmp);
        mila_free(tmp);
    }
    }
    return buffer;
}

int raw_print_value_repr(Value *v);

int raw_print_value(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    if (v->refcount == ML_WEAK_REF_TRIGGER)
        return printf("<weakref %p>", v->v);
    switch (v->type) {
    case T_NULL:
        return printf("null");
    case T_NONE:
        return printf("none");
    case T_ERROR:
        return printf("<error:%s>", GET_ERROR_MESSAGE(v));
    case T_TAGGED_ERROR:
        return printf("<error[%s]:%s>", GET_ERROR_TYPENAME(v),
                      GET_TAGGED_ERROR_MESSAGE(v));

    case T_INT:
        return printf("%ld", GET_INTEGER(v));
    case T_FLOAT: {
        char buf[MAX_NUMBER_DIGITS] = {0};
        float_to_string(GET_FLOAT(v), buf, sizeof(buf));
        return printf("%s", buf);
    }
    case T_STRING:
        return printf("%s", GET_STRING(v) ? GET_STRING(v) : "");
    case T_BOOL:
        return printf("%s", v->v ? "true" : "false");
    case T_FUNCTION: {
        char *args = mila_strdup("");
        for (int i = 0; GET_FUNCTION(v)->params[i]; ++i) {
            malloc_sprintf(&args, "%s", GET_FUNCTION(v)->params[i]);
            if (GET_FUNCTION(v)->defaults[i]) {
                malloc_sprintf(&args, "=%s", GET_FUNCTION(v)->defaults[i]);
            }
            if (GET_FUNCTION(v)->params[i + 1]) {
                malloc_sprintf(&args, ",");
            }
        }
        int i =
            printf("<function:%s(%s) at %p>",
                   GET_FUNCTION(v)->name ? GET_FUNCTION(v)->name : "[lambda]",
                   args, GET_FUNCTION(v));
        mila_free(args);
        return i;
    }
    case T_NATIVE:
        return printf("<native:%s at %p>",
                      GET_NATIVE(v)->name ? GET_NATIVE(v)->name : "???",
                      GET_NATIVE(v)->fn);
    case T_OPAQUE:
        if (v->type_name)
            return printf("<opaque:%p %s>", v->v, v->type_name);
        else
            return printf("<opaque:%p>", v->v);
    case T_OWNED_OPAQUE:
        if (v->type_name)
            return printf("<owned opaque:%p %s>", v->v, v->type_name);
        else
            return printf("<owned opaque:%p>", v->v);
    case T_UINT:
        return printf("%luu", GET_UINTEGER(v));
    case T_RETURN: {
        return printf("<return:");
        raw_print_value((Value *)v->v);
        return printf(">");
    }
    default:
        return printf("???");
    }
}

int raw_print_value_repr(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    if (v->refcount == ML_WEAK_REF_TRIGGER)
        return printf("<weakref %p>", v->v);
    switch (v->type) {
    case T_STRING:;
        int first = printf("\"");
        uint8_t *text = (uint8_t *)GET_STRING(v);
        size_t len = strlen(GET_STRING(v));
        for (size_t i = 0; i < len; ++i) {
            switch (text[i]) {
            case '\a':
                first += printf("\\a");
                break;
            case '\t':
                first += printf("\\t");
                break;
            case '\n':
                first += printf("\\n");
                break;
            case '\b':
                first += printf("\\b");
                break;
            case '\v':
                first += printf("\\v");
                break;
            case '\f':
                first += printf("\\f");
                break;
            case '\r':
                first += printf("\\r");
                break;
            case '"':
                first += printf("\\\"");
                break;
            default:
                if (isprint(text[i]))
                    first += printf("%c", text[i]);
                else
                    first += printf("\\x%02x", text[i]);
                break;
            }
        }
        return first + printf("\"");
    default: {
        return raw_print_value(v);
    }
    }
}

char *as_c_string_raw(Value *v) {
    char *buffer = NULL;
    if (!v) {
        return mila_strdup("?null?");
    }
    if (v->refcount == ML_WEAK_REF_TRIGGER) {
        malloc_sprintf(&buffer, "<weakref %p>", v->v);
        return buffer;
    }
    switch (v->type) {
    case T_NULL:
        malloc_sprintf(&buffer, "null");
        break;
    case T_NONE:
        malloc_sprintf(&buffer, "none");
        break;
    case T_ERROR:
        malloc_sprintf(&buffer, "<error:%s>", GET_ERROR_MESSAGE(v));
        break;

    case T_INT:
        malloc_sprintf(&buffer, "%ld", GET_INTEGER(v));
        break;
    case T_FLOAT: {
        char buf[MAX_NUMBER_DIGITS] = {0};
        float_to_string(GET_FLOAT(v), buf, sizeof(buf));
        malloc_sprintf(&buffer, "%s", buf);
        break;
    }
    case T_STRING:
        malloc_sprintf(&buffer, "%s", GET_STRING(v) ? GET_STRING(v) : "");
        break;
    case T_BOOL:
        malloc_sprintf(&buffer, "%s", v->v ? "true" : "false");
        break;
    case T_FUNCTION:
        malloc_sprintf(&buffer, "<function:%s at %p>",
                       GET_FUNCTION(v)->name ? GET_FUNCTION(v)->name
                                             : "[lambda]",
                       GET_FUNCTION(v));
        break;
    case T_NATIVE:
        malloc_sprintf(&buffer, "<native:%s at %p>",
                       GET_NATIVE(v)->name ? GET_NATIVE(v)->name : "???",
                       GET_NATIVE(v)->fn);
        break;
    case T_OPAQUE:
        if (v->type_name)
            malloc_sprintf(&buffer, "<opaque:%p %s>", v->v, v->type_name);
        else
            malloc_sprintf(&buffer, "<opaque:%p>", v->v);
        break;
    case T_OWNED_OPAQUE:
        if (v->type_name)
            malloc_sprintf(&buffer, "<owned opaque:%p %s>", v->v, v->type_name);
        else
            malloc_sprintf(&buffer, "<owned opaque:%p>", v->v);
        break;
    case T_UINT:
        malloc_sprintf(&buffer, "%lu", GET_UINTEGER(v));
        malloc_sprintf(&buffer, "u");
        break;
    case T_RETURN: {
        char *str = as_c_string_repr_raw((Value *)v->v);
        malloc_sprintf(&buffer, "<return:%s>", str);
        mila_free(str);
    } break;
    default:
        malloc_sprintf(&buffer, "???");
    }
    return buffer;
}

char *as_c_string_repr_raw(Value *v) {
    char *buffer = NULL;
    if (!v) {
        return mila_strdup("?null?");
    }
    switch (v->type) {
    case T_STRING:
        malloc_sprintf(&buffer, "\"");
        uint8_t *text = (uint8_t *)GET_STRING(v);
        size_t len = strlen(GET_STRING(v));
        for (size_t i = 0; i < len; ++i) {
            switch (text[i]) {
            case '\a':
                malloc_sprintf(&buffer, "\\a");
                break;
            case '\t':
                malloc_sprintf(&buffer, "\\t");
                break;
            case '\n':
                malloc_sprintf(&buffer, "\\n");
                break;
            case '\b':
                malloc_sprintf(&buffer, "\\b");
                break;
            case '\v':
                malloc_sprintf(&buffer, "\\v");
                break;
            case '\f':
                malloc_sprintf(&buffer, "\\f");
                break;
            case '\r':
                malloc_sprintf(&buffer, "\\r");
                break;
            case '"':
                malloc_sprintf(&buffer, "\\\"");
                break;
            default:
                if (isprint(text[i]))
                    malloc_sprintf(&buffer, "%c", text[i]);
                else
                    malloc_sprintf(&buffer, "\\x%02x", text[i]);
            }
        }
        malloc_sprintf(&buffer, "\"");
        break;
    default: {
        char *tmp = as_c_string_raw(v);
        malloc_sprintf(&buffer, "%s", tmp);
        mila_free(tmp);
    }
    }
    return buffer;
}

// print value (for debug / native print)
int print_value(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    if (v->type_name && strcmp(v->type_name, "dict") == 0) {
        Value *fn = dict_get_str((Dict *)GET_OPAQUE(v), ":display");
        if (fn) {
            Value *res = call_function_with(NULL, fn, val_retain(v), NULL);
            if (IS_ERROR(res)) // NOTE: we cant really pass any error info in
                               // here, GL to my future self here
                print_error(res);
            val_release(res);
            fflush(stdout);
            return 0;
        }
    }
    if (v->method_table && v->method_table[UMethodToString]) {
        Value *str = ((unary_method)v->method_table[UMethodToString])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        int i = printf("%s", res);
        mila_free(res);
        return i;
    }
    if (v->method_table && v->method_table[UMethodToRepr]) {
        Value *str = ((unary_method)v->method_table[UMethodToRepr])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        int i = printf("%s", res);
        mila_free(res);
        return i;
    }
    return raw_print_value(v);
}

int print_value_repr(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    if (v->type_name && strcmp(v->type_name, "dict") == 0) {
        Value *fn = dict_get_str((Dict *)GET_OPAQUE(v), ":display");
        if (fn) {
            Value *res = call_function_with(NULL, fn, val_retain(v), NULL);
            if (IS_ERROR(res))
                print_error(res);
            val_release(res);
            fflush(stdout);
            return 0;
        }
    }
    if (v->method_table && v->method_table[UMethodToRepr]) {
        Value *str = ((unary_method)v->method_table[UMethodToRepr])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        int i = printf("%s", res);
        mila_free(res);
        return i;
    }
    if (v->method_table && v->method_table[UMethodToString]) {
        Value *str = ((unary_method)v->method_table[UMethodToString])(v);
        char *res = mila_strdup(GET_STRING(str));
        val_kill(str);
        int i = printf("%s", res);
        mila_free(res);
        return i;
    }
    return raw_print_value_repr(v);
}

int print_value_debug(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    char *txt = as_c_string_repr_raw(v);
    int i = printf("%s", txt);
    mila_free(txt);
    printf(" (%i)\n", v->refcount);
    return i;
}

int print_value_debug_plus(Value *v) {
    if (!v) {
        return printf("?null?");
    }
    char *txt = as_c_string_repr(v);
    int i = printf("%s", txt);
    mila_free(txt);
    printf(" (%i)\n", v->refcount);
    return i;
}

Value *val_retain(Value *v) {
#ifdef MILA_DEBUG
    if (v->refcount != ML_WEAK_REF_TRIGGER)
        printf("  ?? val_retain: %p\n     type: %s\n     refcount ++%i -> %i\n "
               "    "
               "value: ",
               v, GET_TYPENAME(v), v->refcount, v->refcount + 1);
    else
        printf(
            "  ?? val_retain: %p\n     type: %s\n     ignored (weak ref)\n     "
            "value: ",
            v, GET_TYPENAME(v));
    print_value_repr(v);
    puts("");
#endif
    if (!v)
        return NULL;
    if (v->refcount == ML_WEAK_REF_TRIGGER)
        return v;
    v->refcount++;
    if (v->refcount >= ML_MAX_REFS) {
        fprintf(stderr, "MAXIMUM REF COUNTS REACHED FOR VALUE: ");
        print_value_debug(v);
        abort();
    }
    return v;
}

void val_kill_incomplete(Value *v);

// release
Value* val_release(Value *v) {
    if (!v)
        return NULL;
#ifdef MILA_DEBUG
    if (v->refcount != ML_WEAK_REF_TRIGGER)
        printf("  -- val_release: %p\n     type: %s\n     refcount --%i -> "
               "%i\n     "
               "%s\n     value: ",
               v, GET_TYPENAME(v), v->refcount, v->refcount - 1,
               v->refcount - 1 <= 0 ? "will be freed after" : "will survive");
    else
        printf("  -- val_release: %p\n     type: %s\n     refcount none (weak "
               "ref)\n     "
               "will survive as long as strong ref exists\n     value: ",
               v, GET_TYPENAME(v));
    print_value_repr(v);
    puts("");
#endif
    if (v->refcount == ML_WEAK_REF_TRIGGER)
        return NULL;
    v->refcount--;
    if (v->refcount <= 0) {
        if (v->method_table && v->method_table[UMethodFree]) {
            ((unary_method)v->method_table[UMethodFree])(v);
            goto cleanup;
        }
        // mila_free internals
        if (v->type == T_STRING && GET_STRING(v))
            mila_free(GET_STRING(v));
        else if (v->type == T_ERROR && GET_ERROR_MESSAGE(v))
            mila_free(GET_ERROR_MESSAGE(v));
        else if (v->type == T_TAGGED_ERROR && GET_TAGGED_ERROR(v)->message)
            mila_free(GET_TAGGED_ERROR(v)->message);
        else if (v->type == T_FUNCTION) {
            if (GET_FUNCTION(v)->params) {
                char **p = GET_FUNCTION(v)->params;
                for (int i = 0; p[i]; ++i)
                    mila_free(p[i]);
                mila_free(p);
            }
            if (GET_FUNCTION(v)->defaults) {
                char **p = GET_FUNCTION(v)->defaults;
                for (int i = 0; i < GET_FUNCTION(v)->argc; ++i)
                    mila_free(p[i]);
                mila_free(p);
            }
            if (GET_FUNCTION(v)->types) {
                char **p = GET_FUNCTION(v)->types;
                for (int i = 0; i < GET_FUNCTION(v)->argc; ++i)
                    mila_free(p[i]);
                mila_free(p);
            }
            if (GET_FUNCTION(v)->contextuals) {
                char **p = GET_FUNCTION(v)->contextuals;
                for (int i = 0; p[i]; ++i)
                    mila_free(p[i]);
                mila_free(p);
            }
            if (GET_FUNCTION(v)->body_src)
                mila_free(GET_FUNCTION(v)->body_src);
            if (GET_FUNCTION(v)->name)
                mila_free(GET_FUNCTION(v)->name);
            env_free(GET_FUNCTION(v)->closure);
            mila_free(GET_FUNCTION(v));
        } else if (v->type == T_NATIVE) {
            if (GET_NATIVE(v)->name)
                mila_free(GET_NATIVE(v)->name);
            mila_free(GET_NATIVE(v));
        } else if (v->type == T_OWNED_OPAQUE) {
            if (v->v)
                mila_free(v->v);
        }
    cleanup:;
        if (v->type_name)
            mila_free(v->type_name);
        if (v->method_table && v->owns_table)
            mila_free(v->method_table);
        switch (GET_TYPE(v)) {
        case T_CONTINUE:
        case T_BREAK:
        case T_ERROR:
        case T_RETURN:
        case T_FUNCTION:
        case T_NATIVE:
        case T_OPAQUE:
        case T_OWNED_OPAQUE:
        case T_NONE:
        case T_NULL:
        case T_BOOL:
        case T_STRING:
        case T_ENV:
        case T_FLOAT:
        case T_INT:
        case T_UINT:
            break;
        default:
            mila_free(v->v);
        }
        mila_free(v);
        return NULL;
    }
    return v;
}

void val_kill(Value *v) {
    if (!v)
        return;
#ifdef MILA_DEBUG
    printf("  -- val_kill: %p\n     type: %s\n     refcount %i -> 0 (forced)\n "
           "    "
           "%s\n     value: ",
           v, GET_TYPENAME(v), v->refcount,
           v->refcount - 1 <= 0 ? "will be freed after" : "will survive");
    print_value_repr(v);
    puts("");
#endif
    if (v->method_table && v->method_table[UMethodKill]) {
        ((unary_method)v->method_table[UMethodKill])(v);
        goto cleanup;
    }
    if (v->method_table && v->method_table[UMethodFree]) {
        ((unary_method)v->method_table[UMethodFree])(v);
        goto cleanup;
    }
    // mila_free internals
    if (v->type == T_STRING && GET_STRING(v))
        mila_free(GET_STRING(v));
    if (v->type == T_ERROR && GET_ERROR_MESSAGE(v))
        mila_free(GET_ERROR_MESSAGE(v));
    if (v->type == T_TAGGED_ERROR && GET_TAGGED_ERROR(v)->message)
        mila_free(GET_TAGGED_ERROR(v)->message);
    if (v->type == T_FUNCTION) {
        if (GET_FUNCTION(v)->params) {
            char **p = GET_FUNCTION(v)->params;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->defaults) {
            char **p = GET_FUNCTION(v)->defaults;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->types) {
            char **p = GET_FUNCTION(v)->types;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->contextuals) {
            char **p = GET_FUNCTION(v)->contextuals;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->body_src)
            mila_free(GET_FUNCTION(v)->body_src);
        if (GET_FUNCTION(v)->name)
            mila_free(GET_FUNCTION(v)->name);
        env_free(GET_FUNCTION(v)->closure);
        mila_free(GET_FUNCTION(v));
    }
    if (v->type == T_NATIVE) {
        if (GET_NATIVE(v)->name)
            mila_free(GET_NATIVE(v)->name);
        mila_free(GET_NATIVE(v));
    }
    if (v->type == T_RETURN) {
        val_kill((Value *)v->v);
    }
cleanup:;
    mila_free(v->type_name);
    if (v->method_table && v->owns_table)
        mila_free(v->method_table);
    switch (GET_TYPE(v)) {
    case T_CONTINUE:
    case T_BREAK:
        mila_free(v->v);
        break;
    case T_FUNCTION:
    case T_NATIVE:
    case T_BOOL:
    case T_OPAQUE:
    case T_NONE:
    case T_NULL:
    case T_ERROR:
    case T_RETURN:
    case T_STRING:
    case T_FLOAT:
    case T_INT:
    case T_UINT:
        break;
    default:
        if (v->v)
            mila_free(v->v);
    }
    mila_free(v);
}

void val_kill_incomplete(Value *v) {
    if (!v)
        return;
#ifdef MILA_DEBUG
    printf("  -- val_kill_incomplete: %p\n     type: %s\n     refcount %i -> 0 "
           "(forced)\n     %s\n     value: ",
           v, GET_TYPENAME(v), v->refcount,
           v->refcount - 1 <= 0 ? "will be freed after" : "will survive");
    print_value_repr(v);
    puts("");
#endif
    if (v->method_table && v->method_table[UMethodKill]) {
        ((unary_method)v->method_table[UMethodKill])(v);
        goto cleanup;
    }
    if (v->method_table && v->method_table[UMethodFree]) {
        ((unary_method)v->method_table[UMethodFree])(v);
        goto cleanup;
    }
    // mila_free internals
    if (v->type == T_STRING && GET_STRING(v))
        mila_free(GET_STRING(v));
    if (v->type == T_ERROR && GET_ERROR_MESSAGE(v))
        mila_free(GET_ERROR_MESSAGE(v));
    if (v->type == T_TAGGED_ERROR && GET_TAGGED_ERROR(v)->message)
        mila_free(GET_TAGGED_ERROR(v)->message);
    if (v->type == T_FUNCTION) {
        if (GET_FUNCTION(v)->params) {
            char **p = GET_FUNCTION(v)->params;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->contextuals) {
            char **p = GET_FUNCTION(v)->contextuals;
            for (int i = 0; p[i]; ++i)
                mila_free(p[i]);
            mila_free(p);
        }
        if (GET_FUNCTION(v)->body_src)
            mila_free(GET_FUNCTION(v)->body_src);
        if (GET_FUNCTION(v)->name)
            mila_free(GET_FUNCTION(v)->name);
        env_free(GET_FUNCTION(v)->closure);
        mila_free(GET_FUNCTION(v));
    }
    if (v->type == T_NATIVE) {
        if (GET_NATIVE(v)->name)
            mila_free(GET_NATIVE(v)->name);
        mila_free(GET_NATIVE(v));
    }
    if (v->type == T_RETURN) {
        val_kill((Value *)v->v);
    }
    if (is_numeric(v)) {
        mila_free(v->v);
    }
cleanup:;
    mila_free(v->type_name);
    v->type_name = NULL;
    if (v->method_table && v->owns_table) {
        mila_free(v->method_table);
        v->method_table = NULL;
    }
    v->v = NULL;
}

// Environment (simple linked list of frames + variables)

Env *env_new(Env *parent) {
    Env *e = mila_malloc(sizeof(Env));
    e->vars = NULL;
    e->contextual_vars = NULL;
    e->parent = parent;
    return e;
}

int env_check(Env *stack, Env *to_check) {
    for (Env *cur = stack; cur; cur = cur->parent) {
        if (cur == to_check)
            return 1;
    }
    return 0;
}

int env_hoist(Env *stack, Env *to_check) {
    for (Env *cur = stack, *prev = stack->parent, *next = stack->parent->parent;
         cur; prev = cur, cur = cur->parent, next = cur->parent) {
        if (cur == to_check) {
            prev->parent = next;
            break;
        }
    }
    to_check->parent = stack;
    return 1;
}

void env_copy(Env *dest, Env *src) {
    if (!src || !dest)
        return;
    Var *v = src->vars;
    while (v) {
        Var *nx = v->next;
        env_set_local(dest, v->name, v->value);
        v = nx;
    }
}

void env_free(Env *e) {
    if (!e)
        return;
    Var *v = e->vars;
    while (v) {
        Var *nx = v->next;
        mila_free(v->name);
        val_release(v->value);
        if (v->type_string)
            mila_free(v->type_string);
        mila_free(v);
        v = nx;
    }
    v = e->contextual_vars;
    while (v) {
        Var *nx = v->next;
        mila_free(v->name);
        mila_free(v);
        v = nx;
    }
    mila_free(e);
}

void env_dump(Env *e) {
    if (!e)
        return;
    Var *v = e->vars;
    while (v) {
        Var *nx = v->next;
        if (!v->value) {
            printf("'%s' dangling!\n", v->name);
            v = nx;
            continue;
        }
        if (v->value) {
            char *res = as_c_string_repr(v->value);
            printf("%s = %s (%i)\n", v->name, res, v->value->refcount);
            mila_free(res);
        }
        v = nx;
    }
    v = e->contextual_vars;
    while (v) {
        Var *nx = v->next;
        if (!v->value) {
            printf("%s dangling\n", v->name);
            v = nx;
            continue;
        }
        if (v->value) {
            char *res = as_c_string_repr(v->value);
            printf("%s = %s (%i)\n", v->name, res, v->value->refcount);
            mila_free(res);
        }
        v = nx;
    }
}

void env_kill(Env *e) {
    if (!e)
        return;
    Var *v = e->vars;
    while (v) {
        Var *nx = v->next;
        mila_free(v->name);
        val_kill(v->value);
        mila_free(v->type_string);
        mila_free(v);
        v = nx;
    }
    v = e->contextual_vars;
    while (v) {
        Var *nx = v->next;
        mila_free(v->name);
        mila_free(v);
        v = nx;
    }
    mila_free(e);
}

char *env_get_type(Env *e, const char *name) {
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                return v->type_string;
            }
        }
    }
    return NULL;
}

int env_set_type(Env *e, const char *name, const char *type) {
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                if (v->type_string)
                    mila_free(v->type_string);
                v->type_string = mila_strdup(type);
                return 1;
            }
        }
    }
    return 0;
}

int env_set_local_type(Env *e, const char *name, const char *type) {
    for (Var *v = e->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->type_string)
                mila_free(v->type_string);
            v->type_string = mila_strdup(type);
            return 1;
        }
    }
    return 0;
}

Value *env_get(Env *e, const char *name) {
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                return v->value;
            }
        }
    }
    return NULL;
}

Value *env_get_contextual(Env *e, const char *name) {
    if (!(e && e->contextual_vars))
        return NULL;
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->contextual_vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                return v->value;
            }
        }
    }
    return NULL;
}

int env_set_local_contextual(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->contextual_vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            v->value = val;
            return 0;
        }
    }
    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->next = e->contextual_vars;
    e->contextual_vars = nv;
    return 1;
}

int env_set_contextual(Env *e, const char *name, Value *val) {
    // assign to nearest visible frame that contains name, else set local
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->contextual_vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                v->value = val;
                return 0;
            }
        }
    }
    // not found, set locally
    env_set_local_contextual(e, name, val);
    return 1;
}

int env_set_local_raw_contextual(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->contextual_vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->flag & VAR_CONST)
                return 1;
            v->value = val;
            return 0; // found
        }
    }
    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->value = val;
    nv->flag = VAR_NORM;
    nv->next = e->contextual_vars;
    e->contextual_vars = nv;
    return 1; // not found
}

int env_set_raw_contextual(Env *e, const char *name, Value *val) {
    // assign to nearest visible frame that contains name, else set local
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->contextual_vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                v->value = val;
                return 0;
            }
        }
    }
    // not found, set locally
    return env_set_local_raw_contextual(e, name, val);
}

int env_set_local(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->flag & VAR_CONST)
                return 1;
            val_release(v->value);
            v->value = val_retain(val);
            return 0;
        }
    }

    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->value = val_retain(val);
    nv->flag = VAR_NORM;
    nv->next = e->vars;
    e->vars = nv;
    return 0;
}

int env_set_local_const(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->flag & VAR_CONST)
                return 1;
            val_release(v->value);
            v->value = val_retain(val);
            return 0;
        }
    }

    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->value = val_retain(val);
    nv->flag = VAR_CONST;
    nv->type_string = NULL;
    nv->next = e->vars;
    e->vars = nv;
    return 0;
}

int env_set(Env *e, const char *name, Value *val) {
    // assign to nearest visible frame that contains name, else set local
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                if (v->flag & VAR_CONST)
                    return 1;
                val_release(v->value);
                v->value = val_retain(val);
                return 0;
            }
        }
    }
    // not found, set locally
    return env_set_local(e, name, val);
}

int env_set_local_raw(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->flag & VAR_CONST)
                return 1;
            val_release(v->value);
            v->value = val;
            return 0;
        }
    }
    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->value = val;
    nv->type_string = NULL;
    nv->flag = VAR_NORM;
    nv->next = e->vars;
    e->vars = nv;
    return 0;
}

int env_set_raw(Env *e, const char *name, Value *val) {
    // assign to nearest visible frame that contains name, else set local
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                if (v->flag & VAR_CONST)
                    return 1;
                val_release(v->value);
                v->value = val;
                return 0;
            }
        }
    }
    // not found, set locally
    return env_set_local_raw(e, name, val);
}

int env_set_local_raw_const(Env *e, const char *name, Value *val) {
    // set or create in current frame
    for (Var *v = e->vars; v; v = v->next) {
        if (strcmp(v->name, name) == 0) {
            if (v->flag & VAR_CONST)
                return 1;
            val_release(v->value);
            v->value = val;
            return 0;
        }
    }
    Var *nv = mila_malloc(sizeof(Var));
    nv->name = mila_strdup(name);
    nv->flag = VAR_CONST;
    nv->value = val;
    nv->next = e->vars;
    nv->type_string = NULL;
    e->vars = nv;
    return 0;
}

int env_set_raw_const(Env *e, const char *name, Value *val) {
    // assign to nearest visible frame that contains name, else set local
    for (Env *cur = e; cur; cur = cur->parent) {
        for (Var *v = cur->vars; v; v = v->next) {
            if (strcmp(v->name, name) == 0) {
                if (v->flag & VAR_CONST)
                    return 1;
                val_release(v->value);
                v->value = val;
                return 0;
            }
        }
    }
    // not found, set locally
    return env_set_local_raw_const(e, name, val);
}

int env_remove(Env *env, const char *name) {
    if (!env || !env->vars)
        return 1;

    Var *prev = NULL;
    Var *cur = env->vars;

    while (cur) {
        if (strcmp(cur->name, name) == 0) {
            if (prev)
                prev->next = cur->next;
            else
                env->vars = cur->next;
            mila_free(cur->name);
            if (cur->type_string)
                mila_free(cur->type_string);
            mila_free(cur);
            return 0;
        }

        prev = cur;
        cur = cur->next;
    }
    return 1;
}

int env_remove_contextual(Env *env, const char *name) {
    if (!env || !env->contextual_vars)
        return 1;

    Var *prev = NULL;
    Var *cur = env->contextual_vars;

    while (cur) {
        if (strcmp(cur->name, name) == 0) {
            if (prev)
                prev->next = cur->next;
            else
                env->contextual_vars = cur->next;
            mila_free(cur->name);
            mila_free(cur);
            return 0;
        }

        prev = cur;
        cur = cur->next;
    }
    return 1;
}

#ifndef ML_NO_DL

int load_library(Env *env, const char *libpath) {
    int fail = 1;
    void *lib = dlopen(libpath, RTLD_LAZY);
    if (!lib) {
        fprintf(stderr, "dlopen('%s') failed: %s\n", libpath, dlerror());
        return -1;
    }

    dlerror();
    int (*init_func)(Env *) = dlsym(lib, "_mila_lib_init");
    const char *err = dlerror();
    if (!err) {
        fail = 0;
        if (init_func(env)) {
            fprintf(stderr, "dlopen('%s') failed: _mila_lib_init returned non-zero", libpath);
            return -1;
        }
    }
    void (*deinit_func)(Env *) = dlsym(lib, "_mila_lib_deinit");
    err = dlerror();
    if (!err) {
        fail = 0;
        char *name = NULL;
        malloc_sprintf(&name, "%s:_mila_lib_deinit", libpath);
        CleanupRegistryEntry *entry = make_cleanup_entry(name, deinit_func);
        da_append(cleanup_registry, entry);
        mila_free(name);
    }

    const NativeEntry *entries =
        (const NativeEntry *)dlsym(lib, "lib_function_entries");

    err = dlerror();
    if (!err) {
        for (size_t i = 0; entries[i].name && entries[i].func; i++) {
            env_register_native(env, entries[i].name, entries[i].func);
        }
        return 0;
    }

    const char *const *names = (const char *const *)dlsym(lib, "lib_functions");

    err = dlerror();
    if (!err) {
        for (size_t i = 0; names[i] != NULL; i++) {
            dlerror();
            void *f = dlsym(lib, names[i]);
            const char *err2 = dlerror();
            if (err2) {
                fprintf(stderr, "Warning: '%s' not found in '%s'\n", names[i],
                        libpath);
                continue;
            }
            env_register_native(env, names[i], f);
        }
        return 0;
    }

    if (!fail)
        return 0;

    fprintf(stderr,
            "dlsym 'lib_functions' error: %s\nMust have a simple 'const char* "
            "lib_functions' and list the function names (last item must be "
            "NULL)\nor also 'const NativeEntry lib_function_entries[]' which "
            "takes in (NativeEntry){.name, .func} with the last item being "
            "(NativeEntry){NULL, NULL}\n",
            err);
    dlclose(lib);
    return -2;
}

int load_library_noisy(Env *env, const char *libpath) {
    int fail = 1;
    void *lib = dlopen(libpath, RTLD_LAZY);
    if (!lib) {
        fprintf(stderr, "dlopen('%s') failed: %s\n", libpath, dlerror());
        return -1;
    }

    dlerror();
    int (*init_func)(Env *) = dlsym(lib, "_mila_lib_init");
    const char *err = dlerror();
    if (!err) {
        fail = 0;
        char *name = NULL;
        malloc_sprintf(&name, "%s:_mila_lib_init", libpath);
        printf("Loaded init: %s\n", name);
        mila_free(name);
        if (init_func(env)) {
            printf("Init failed for: %s\n", name);
            return -1;
        }
    }
    void (*deinit_func)(Env *) = dlsym(lib, "_mila_lib_deinit");
    err = dlerror();
    if (!err) {
        fail = 0;
        char *name = NULL;
        malloc_sprintf(&name, "%s:_mila_lib_deinit", libpath);
        printf("Loaded cleanup: %s\n", name);
        CleanupRegistryEntry *entry = make_cleanup_entry(name, deinit_func);
        da_append(cleanup_registry, entry);
        mila_free(name);
    }

    const NativeEntry *entries =
        (const NativeEntry *)dlsym(lib, "lib_function_entries");

    err = dlerror();
    if (!err) {
        for (size_t i = 0; entries[i].name && entries[i].func; i++) {
            fprintf(stderr, "from lib_function_entries, Loaded symbol '%s'\n",
                    entries[i].name);
            env_register_native(env, entries[i].name, entries[i].func);
        }
        return 0;
    }

    const char *const *names = (const char *const *)dlsym(lib, "lib_functions");

    err = dlerror();
    if (!err) {
        for (size_t i = 0; names[i] != NULL; i++) {
            dlerror();
            void *f = dlsym(lib, names[i]);
            const char *err2 = dlerror();
            if (err2) {
                fprintf(stderr, "Warning: '%s' not found in '%s'\n", names[i],
                        libpath);
                continue;
            }
            fprintf(stderr, "from lib_functions, Loaded symbol '%s'\n",
                    names[i]);
            env_register_native(env, names[i], f);
        }
        return 0;
    }

    if (!fail)
        return 0;

    fprintf(stderr,
            "dlsym 'lib_functions' error: %s\nMust have a simple 'const char* "
            "lib_functions' and list the function names (last item must be "
            "NULL)\nor also 'const NativeEntry lib_function_entries[]' which "
            "takes in (NativeEntry){.name, .func} with the last item being "
            "(NativeEntry){NULL, NULL}\n",
            err);
    dlclose(lib);
    return -2;
}

#endif // ML_NO_DL

// helper to bind native into environment with a name
void env_register_native(Env *env, const char *name, NativeFn fn) {
    Value *nv = vnative(fn, name);
    env_set_local_raw(env, name, nv);
}

// ---------- Parser/Evaluator that directly reads source and evaluates (no
// separate lexer) ----------

Src *src_new(const char *s) {
    Src *S = mila_malloc(sizeof(Src));
    S->len = strlen(s);
    S->src = mila_strdup(s);
    S->pos = 0;
    S->line_offset = 0;
    return S;
}
void src_free(Src *s) {
    if (!s)
        return;
    mila_free(s->src);
    mila_free(s);
}

// helpers
char src_peek(Src *s) { return s->pos < s->len ? s->src[s->pos] : '\0'; }
char src_get(Src *s) {
    char c = s->pos < s->len ? s->src[s->pos++] : '\0';
    return c;
}
int src_eof(Src *s) { return s->pos >= s->len; }

void skip_block(Src *s) {
    skip_ws(s);
    // body is block; extract substring from '{' to matching '}'
    if (src_peek(s) != '{') {
        return;
    }
    int depth = 0;
    size_t i = s->pos;
    for (; i < s->len; ++i) {
        char ch = s->src[i];
        if (ch == '{')
            depth++;
        else if (ch == '}') {
            depth--;
            if (depth == 0) {
                i++;
                break;
            }
        } else if (ch == '"') {
            val_release(parse_string(s));
        } else if (ch == '/' && src_peek(s) == '/') {
            // skip comments
            i++;
            while (i < s->len && s->src[i] != '\n')
                i++;
        }
        if (ch == '/' && s->pos + 1 < s->len && s->src[s->pos + 1] == '*') {
            // block comment
            src_get(s);
            src_get(s);
            while (!src_eof(s)) {
                char a = src_get(s);
                if (a == '*' && src_peek(s) == '/') {
                    src_get(s);
                    break;
                }
            }
            continue;
        }
    }
    if (i > s->len)
        i = s->len;
    s->pos = i;
}

void skip_ws(Src *s) {
    for (;;) {
        char c = src_peek(s);
        if (c == '\0')
            return;
        if (isspace((unsigned char)c)) {
            src_get(s);
            continue;
        }
        if (c == '/' && s->pos + 1 < s->len && s->src[s->pos + 1] == '/') {
            // line comment
            src_get(s);
            src_get(s);
            while (!src_eof(s) && src_get(s) != '\n') {
            }
            continue;
        }
        if (c == '/' && s->pos + 1 < s->len && s->src[s->pos + 1] == '*') {
            // block comment
            src_get(s);
            src_get(s);
            while (!src_eof(s)) {
                char a = src_get(s);
                if (a == '*' && src_peek(s) == '/') {
                    src_get(s);
                    break;
                }
            }
            continue;
        }
        break;
    }
}

int match_char(Src *s, char c) {
    skip_ws(s);
    if (src_peek(s) == c) {
        src_get(s);
        return 1;
    }
    return 0;
}

// Return type: const char* (NULL = success, non-NULL = error message)
const char *skip_parse_expr_prec(Src *s, int min_prec);

const char *skip_fn_call_args(Src *s) {
    if (!match_char(s, '('))
        return ERR_EXPECTED_PAREN;
    skip_ws(s);
    if (match_char(s, ')'))
        return ERR_SUCCESS;

    for (;;) {
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;

        skip_ws(s);
        if (match_char(s, ',')) {
            skip_ws(s);
            continue;
        }
        if (match_char(s, ')'))
            return ERR_SUCCESS;
        return ERR_EXPECTED_COMMA;
    }
}

const char *skip_parse_block(Src *s) {
    if (!match_char(s, '{'))
        return ERR_EXPECTED_BRACE;
    size_t start = s->pos;
    while (!src_eof(s)) {
        skip_ws(s);
        if (match_char(s, '}'))
            return ERR_SUCCESS;
        const char *err = skip_parse_statement(s);
        if (err)
            return err;
    }
    s->pos = start;
    return ERR_BLOCK_UNCLOSED;
}

const char *skip_primary(Src *s) {
    skip_ws(s);
    char c = src_peek(s);

    // Numbers
    if (isdigit((unsigned char)c) ||
        ((c == '-' || c == '+') && s->pos + 1 < s->len &&
         isdigit((unsigned char)s->src[s->pos + 1]))) {
        if (c == '-' || c == '+')
            src_get(s);
        while (isdigit((unsigned char)src_peek(s)) || src_peek(s) == '.' ||
               src_peek(s) == 'x' || src_peek(s) == 'X' ||
               isxdigit((unsigned char)src_peek(s)))
            src_get(s);
        if (src_peek(s) == 'u' || src_peek(s) == 'U')
            src_get(s);
        return ERR_SUCCESS;
    }

    // Strings
    if (c == '"') {
        src_get(s);
        while (!src_eof(s)) {
            char ch = src_get(s);
            if (ch == '"')
                return ERR_SUCCESS;
            if (ch == '\\')
                src_get(s);
        }
        return ERR_STRING_UNCLOSED;
    }

    // Lists/dicts with element validation
    if (c == '[') {
        src_get(s);
        match_char(s, '@');
        if (src_peek(s) != ']') {
            for (;;) {
                const char *err = skip_parse_expr_prec(s, 1);
                if (err)
                    return err;
                skip_ws(s);
                if (match_char(s, ',') || match_char(s, '=')) {
                    skip_ws(s);
                    continue;
                }
                if (match_char(s, ']')) {
                    break;
                }
                return ERR_BRACKET_UNCLOSED;
            }
            if (src_peek(s) == '[') {
                const char *err;
                while (src_peek(s) == '[') {
                    src_get(s);
                    err = skip_parse_expr_prec(s, 1);
                    if (err)
                        return err;
                    if (!match_char(s, ']'))
                        return ERR_BRACKET_UNCLOSED;
                }
                return ERR_SUCCESS;
            }
            return ERR_SUCCESS;
        } else {
            src_get(s);
            return ERR_SUCCESS;
        }
    }

    // Parenthesized expressions
    if (c == '(') {
        src_get(s);
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        skip_ws(s);
        if (!match_char(s, ')'))
            return ERR_PAREN_UNCLOSED;

        // Function call on expression
        if (src_peek(s) == '(') {
            return skip_fn_call_args(s);
        }

        // Subscripts on expression
        if (src_peek(s) == '[') {
            while (src_peek(s) == '[') {
                src_get(s);
                err = skip_parse_expr_prec(s, 1);
                if (err)
                    return err;
                if (!match_char(s, ']'))
                    return ERR_BRACKET_UNCLOSED;
            }
        }
        return ERR_SUCCESS;
    }

    // Blocks
    if (c == '{')
        return skip_parse_block(s);

    // Dedent blocks
    if (c == '!' && s->pos + 1 < s->len && s->src[s->pos + 1] == '{') {
        src_get(s);
        return skip_parse_block(s);
    }

    if (c == '!') {
        src_get(s);
        return skip_parse_expr(s);
    }

    // Function literals - validate body recursively
    if (is_keyword_at(s, "fn")) {
        s->pos += 2;
        FunctionParameters *params = parse_param_list(s);
        if (!params)
            return ERR_INVALID_PARAM_LIST;
        for (int i = 0; params->params[i]; i++) {
            mila_free(params->params[i]);
            if (params->defaults[i])
                mila_free(params->defaults[i]);
            if (params->types[i])
                mila_free(params->types[i]);
        }
        mila_free(params->params);
        mila_free(params->defaults);
        mila_free(params->types);
        mila_free(params);

        char **ctx = parse_context_list(s);
        if (ctx) {
            for (int i = 0; ctx[i]; i++)
                mila_free(ctx[i]);
            mila_free(ctx);
        }

        if (match_char(s, ':')) {
            char **closure = parse_context_list(s);
            if (closure) {
                for (int i = 0; closure[i]; i++)
                    mila_free(closure[i]);
                mila_free(closure);
            }
        }

        if (is_keyword_at(s, "->")) {
            s->pos += 2;
            skip_ws(s);
            if (src_peek(s) == '"')
                val_release(parse_string(s));
        }

        return skip_parse_block(s);
    }

    // Identifiers with potential calls/subscripts/methods
    if (is_ident_start(c)) {
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        mila_free(id);

        skip_ws(s);

        // Function call - validate all arguments
        if (src_peek(s) == '(') {
            return skip_fn_call_args(s);
        }

        // Subscripts
        while (src_peek(s) == '[') {
            src_get(s);
            const char *err = skip_parse_expr_prec(s, 1);
            if (err)
                return err;
            if (!match_char(s, ']'))
                return ERR_BRACKET_UNCLOSED;
        }

        return ERR_SUCCESS;
    }
    if (src_eof(s))
        return ERR_SUCCESS;
    else
        return ERR_INVALID_EXPR;
}

const char *skip_parse_expr_prec(Src *s, int min_prec) {
    const char *err = skip_primary(s);
    if (err)
        return err;

    for (;;) {
        int saved_pos = s->pos;
        skip_ws(s);
        char a = src_peek(s);
        if (a == '\0')
            return ERR_SUCCESS;

        MethodType op = parse_op(s);
        if (op == BMethodCallMethod) {
        method_start:;
            char *method = parse_ident(s);
            if (!method) {
                return ERR_EXPECTED_COLON;
            }
            if (src_peek(s) != '(') {
                mila_free(method);
                return ERR_EXPECTED_PAREN;
            }
            // parse args
            src_get(s); // consume '('
            skip_ws(s);

            // handle (value)(...) calls
            if (src_peek(s) != ')') {
                for (;;) {
                    const char *a = skip_parse_expr_prec(s, 1);
                    if (a) {
                        mila_free(method);
                        return a;
                    }
                    if (match_char(s, ','))
                        continue;
                    if (match_char(s, ')'))
                        break;
                    mila_free(method);
                    return ERR_INVALID_FN_CALL;
                }
            } else {
                // empty
                src_get(s); // consume ')'
            }
            // callp
            mila_free(method);
            if (src_peek(s) == ':') {
                src_get(s);
                goto method_start;
            }
            continue;
        } else if (op == BMethodCallNamespaceFunction) {
        namespace_fn_start:;
            char *namespaced_function = parse_ident(s);
            if (!namespaced_function) {
                return ERR_EXPECTED_COLON;
            }
            if (src_peek(s) == '?') {
                src_get(s);
                mila_free(namespaced_function);
                continue;
            } else if (src_peek(s) != '(') {
                mila_free(namespaced_function);
                return ERR_EXPECTED_PAREN;
            }
            // parse args
            src_get(s); // consume '('
            skip_ws(s);

            // handle (value)(...) calls
            if (src_peek(s) != ')') {
                for (;;) {
                    const char *a = skip_parse_expr_prec(s, 1);
                    if (a) {
                        mila_free(namespaced_function);
                        return a;
                    }
                    if (match_char(s, ','))
                        continue;
                    if (match_char(s, ')'))
                        break;
                    mila_free(namespaced_function);
                    return ERR_INVALID_FN_CALL;
                }
            } else {
                // empty
                src_get(s); // consume ')'
            }
            // callp
            mila_free(namespaced_function);
            if (src_peek(s) == ':') {
                src_get(s);
                goto namespace_fn_start;
            }
            continue;
        } else if (op == BReadAttribute) {
            char *attribute = parse_ident(s);
            if (!attribute)
                return ERR_INVALID_IDENT;
            mila_free(attribute);
            continue;
        }
        int prec = precedence_of(op);

        if (op == MethodNone) {
            s->pos = saved_pos;
            return ERR_SUCCESS;
        }

        if (prec < min_prec) {
            s->pos = saved_pos;
            return ERR_SUCCESS;
        }

        err = skip_parse_expr_prec(s, prec + 1);
        if (err)
            return err;
    }
}

const char *skip_parse_expr(Src *s) { return skip_parse_expr_prec(s, 1); }

const char *skip_parse_statement(Src *s) {
    skip_ws(s);
    if (is_keyword_at(s, "var")) {
        s->pos += 3;
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        mila_free(id);
        if (match_char(s, ':')) {
            skip_ws(s);
            if (src_peek(s) != '"')
                return ERR_EXPECTED_TYPE_ANNOTATION;
            val_release(parse_string(s));
        }
        if (match_char(s, '=')) {
            const char *err = skip_parse_expr_prec(s, 1);
            if (err)
                return err;
        }
        return match_char(s, ';') ? ERR_SUCCESS : ERR_EXPECTED_SEMICOLON;
    }

    if (is_keyword_at(s, "const")) {
        s->pos += 5;
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        mila_free(id);
        if (match_char(s, ':')) {
            skip_ws(s);
            if (src_peek(s) != '"')
                return ERR_EXPECTED_TYPE_ANNOTATION;
            val_release(parse_string(s));
        }
        if (match_char(s, '=')) {
            const char *err = skip_parse_expr_prec(s, 1);
            if (err)
                return err;
        }
        return match_char(s, ';') ? ERR_SUCCESS : ERR_EXPECTED_SEMICOLON;
    }

    if (is_keyword_at(s, "set")) {
        s->pos += 3;
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        mila_free(id);
        while (match_char(s, '[')) {
            const char *err = skip_parse_expr_prec(s, 1);
            if (err)
                return err;
            if (!match_char(s, ']'))
                return ERR_BRACKET_UNCLOSED;
        }
        skip_ws(s);
        if (src_peek(s) == '+' || src_peek(s) == '-' || src_peek(s) == '*' ||
            src_peek(s) == '/' || src_peek(s) == '%')
            src_get(s);
        if (!match_char(s, '='))
            return ERR_EXPECTED_EQUALS;
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        match_char(s, ';');
        return ERR_SUCCESS;
    }

    if (is_keyword_at(s, "sync")) {
        s->pos += strlen("sync");
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        if (match_char(s, '=')) {
            const char *err = skip_parse_expr_prec(s, 0);
            if (err)
                return err;
        }
        mila_free(id);
        match_char(s, ';');
        return ERR_SUCCESS;
    }

    if (is_keyword_at(s, "return")) {
        s->pos += 6;
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        return match_char(s, ';') ? ERR_SUCCESS : ERR_EXPECTED_SEMICOLON;
    }

    if (is_keyword_at(s, "alias")) {
        s->pos += strlen("alias");
        char *from = parse_ident(s);
        match_char(s, ':');
        const char *to = skip_parse_expr_prec(s, 0);
        if (to)
            return to;
        mila_free(from);
        return match_char(s, ';') ? ERR_SUCCESS : ERR_EXPECTED_SEMICOLON;
    }

    if (is_keyword_at(s, "if")) {
        s->pos += 2;
        if (!match_char(s, '('))
            return ERR_EXPECTED_PAREN;
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        if (!match_char(s, ')'))
            return ERR_PAREN_UNCLOSED;
        if (match_char(s, '{')) {
            s->pos--;
            err = skip_parse_block(s);
            if (err)
                return err;
        } else {
            err = skip_parse_statement(s);
            if (err)
                return err;
        }
        while (is_keyword_at(s, "elif")) {
            s->pos += 4;
            if (!match_char(s, '('))
                return ERR_EXPECTED_PAREN;
            err = skip_parse_expr_prec(s, 1);
            if (err)
                return err;
            if (!match_char(s, ')'))
                return ERR_PAREN_UNCLOSED;
            if (match_char(s, '{')) {
                s->pos--;
                err = skip_parse_block(s);
                if (err)
                    return err;
            } else {
                err = skip_parse_statement(s);
                if (err)
                    return err;
            }
        }
        if (is_keyword_at(s, "else")) {
            s->pos += 4;
            if (match_char(s, '{')) {
                s->pos--;
                err = skip_parse_block(s);
                if (err)
                    return err;
            } else {
                err = skip_parse_statement(s);
                if (err)
                    return err;
            }
        }
        return ERR_SUCCESS;
    }

    if (is_keyword_at(s, "while")) {
        s->pos += 5;
        if (!match_char(s, '('))
            return ERR_EXPECTED_PAREN;
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        if (!match_char(s, ')'))
            return ERR_PAREN_UNCLOSED;
        if (match_char(s, '{')) {
            s->pos--;
            return skip_parse_block(s);
        }
        return skip_parse_statement(s);
    }

    if (is_keyword_at(s, "foreach")) {
        s->pos += 7;
        char *id = parse_ident(s);
        if (!id)
            return ERR_INVALID_IDENT;
        mila_free(id);
        if (!match_char(s, ':'))
            return ERR_EXPECTED_COLON;
        const char *err = skip_parse_expr_prec(s, 1);
        if (err)
            return err;
        if (match_char(s, '{')) {
            s->pos--;
            return skip_parse_block(s);
        }
        return skip_parse_statement(s);
    }

    if (is_keyword_at(s, "fn")) {
        s->pos += 2;
        char *name = parse_ident(s);
        if (!name)
            return ERR_INVALID_IDENT;
        mila_free(name);
        FunctionParameters *params = parse_param_list(s);
        if (!params)
            return ERR_INVALID_PARAM_LIST;
        for (int i = 0; params->params[i]; i++) {
            mila_free(params->params[i]);
            if (params->defaults[i])
                mila_free(params->defaults[i]);
            if (params->types[i])
                mila_free(params->types[i]);
        }
        mila_free(params->params);
        mila_free(params->defaults);
        mila_free(params->types);
        mila_free(params);

        char **ctx = parse_context_list(s);
        if (ctx) {
            for (int i = 0; ctx[i]; i++)
                mila_free(ctx[i]);
            mila_free(ctx);
        }

        if (match_char(s, ':')) {
            char **closure = parse_context_list(s);
            if (closure) {
                for (int i = 0; closure[i]; i++)
                    mila_free(closure[i]);
                mila_free(closure);
            }
        }

        if (is_keyword_at(s, "->")) {
            s->pos += 2;
            skip_ws(s);
            if (src_peek(s) == '"')
                val_release(parse_string(s));
        }

        if (match_char(s, '{')) {
            s->pos--;
            return skip_parse_block(s);
        }
        return skip_parse_statement(s);
    }

    if (is_keyword_at(s, "object")) {
        s->pos += 6;
        char *name = parse_ident(s);
        if (!name)
            return ERR_INVALID_IDENT;
        mila_free(name);
        if (is_keyword_at(s, "with")) {
            s->pos += 4;
            char *obj = parse_ident(s);
            if (!obj)
                return ERR_INVALID_IDENT;
            mila_free(obj);
        }
        return skip_parse_block(s);
    }

    if (is_keyword_at(s, "catch")) {
        s->pos += 5;
        char *cid = parse_ident(s);
        if (!cid)
            return ERR_INVALID_IDENT;
        mila_free(cid);
        return skip_parse_block(s);
    }

    if (src_peek(s) == '{') {
        return skip_parse_block(s);
    }

    if (src_peek(s) == '@') {
        src_get(s); // consume '@'

        // Parse the function identifier
        char *id = parse_ident(s);
        if (!id) {
            return ERR_INVALID_IDENT;
        }
        mila_free(id);

        // Parse arguments until semicolon
        const char *err = ERR_SUCCESS;
        while ((err == ERR_SUCCESS) && !match_char(s, ';')) {
            skip_ws(s);
            if (src_peek(s) == '\0') {
                return ERR_EXPECTED_SEMICOLON;
            }
            if (src_peek(s) == '{') {
                err = skip_parse_block(s);
                match_char(s, '}');
            } else {
                err = skip_parse_expr(s);
            }
        }
        return ERR_SUCCESS;
    }

    const char *err = skip_parse_expr_prec(s, 1);
    if (err)
        return err;
    match_char(s, ';');
    return ERR_SUCCESS;
}

const char *skip_parse_source(Src *s) {
    // Skip shebang: #!/path/to/mila
    if (src_peek(s) == '#') {
        src_get(s);
        if (src_get(s) != '!')
            return "Invalid shebang";
        while (!src_eof(s) && src_get(s) != '\n')
            ;
    }

    skip_ws(s);

    // Parse optional main function: !fn(args) -> "type" { body }
    if (src_peek(s) == '!') {
        src_get(s);
        if (is_keyword_at(s, "fn")) {
            s->pos += 2;
            FunctionParameters *fnp = parse_param_list(s);
            if (!fnp)
                return ERR_INVALID_PARAM_LIST;
            for (int i = 0; fnp->params[i]; i++) {
                mila_free(fnp->params[i]);
                if (fnp->defaults[i])
                    mila_free(fnp->defaults[i]);
                if (fnp->types[i])
                    mila_free(fnp->types[i]);
            }
            mila_free(fnp->params);
            mila_free(fnp->defaults);
            mila_free(fnp->types);
            mila_free(fnp);

            // Optional return type annotation
            if (is_keyword_at(s, "->")) {
                s->pos += 2;
                skip_ws(s);
                if (src_peek(s) != '"')
                    return ERR_EXPECTED_TYPE_ANNOTATION;
                val_release(parse_string(s));
            }
        }
    }

    while (!src_eof(s)) {
        const char *err = skip_parse_statement(s);
        if (err)
            return err;
    }
    return ERR_SUCCESS;
}

int syn_check(Src *s) {
    const char *err = skip_parse_source(s);
    if (err) {
        size_t line = 1, col = 1;
        size_t line_start = 0;

        for (size_t i = 0; i < s->pos && i < s->len; ++i) {
            if (s->src[i] == '\n') {
                line++;
                line_start = i + 1;
                col = 1;
            } else {
                col++;
            }
        }

        size_t line_end = line_start;
        while (line_end < s->len && s->src[line_end] != '\n')
            line_end++;

        fprintf(stderr, "Syntax Error at line %zu, column %zu:\n", line, col);
        fprintf(stderr, "  %s\n", err);
        fprintf(stderr, "  `");
        for (size_t i = line_start; i < line_end; ++i)
            fprintf(stderr, "%c", s->src[i]);
        fprintf(stderr, "`\n  ");
        for (size_t i = 1; i < col - 1; ++i)
            fprintf(stderr, " ");
        fprintf(stderr, "^\n");
        return 1;
    } else {
        fprintf(stderr, "Success!\n");
        return 0;
    }
}

int is_ident_start(char c) {
    return isalpha((unsigned char)c) || c == '_' || c == '.' || c == '\'';
}

char *parse_ident_string(Src *s) {
    skip_ws(s);
    if (src_peek(s) != '\'')
        return NULL;
    src_get(s); // consume opening "

    size_t cap = 256;
    size_t len = 0;
    char *buf = mila_malloc(cap);
    if (!buf)
        return NULL;

    while (!src_eof(s)) {
        char c = src_get(s);
        if (c == '\'')
            break;

        // Grow buffer if needed
        if (len + 1 >= cap) {
            cap = cap + (int)(cap * 0.3); // grow by 30%
            char *tmp = mila_realloc(buf, cap);
            if (!tmp) {
                mila_free(buf);
                return NULL;
            }
            buf = tmp;
        }
        buf[len++] = c;
    }

    // shrink to exact size
    char *res = mila_realloc(buf, len + 1);
    if (!res)
        res = buf; // if mila_realloc fails, keep original buffer

    res[len] = '\0';
    return res;
}

// parse identifier
char *parse_ident(Src *s) {
    skip_ws(s);
    int st = s->pos;
    char c = src_peek(s);

    if (c == '\'')
        return parse_ident_string(s);

    if (!is_ident_start(c))
        return NULL;
    src_get(s);
    while (isalnum((unsigned char)src_peek(s)) || src_peek(s) == '_' ||
           src_peek(s) == '.')
        src_get(s);
    int en = s->pos;
    int n = en - st;
    char *res = mila_malloc(n + 1);
    memcpy(res, s->src + st, n);
    res[n] = 0;

    return res;
}

char *i128toa(__int128 value) {
    char tmp[50]; // enough to hold 128-bit decimal
    int i = 0;

    int neg = value < 0;
    unsigned __int128 v = neg ? -value : value;

    // Convert digits backwards
    do {
        tmp[i++] = '0' + (v % 10);
        v /= 10;
    } while (v != 0);

    if (neg)
        tmp[i++] = '-';

    // Allocate string
    char *str = mila_malloc(i + 1);
    if (!str)
        return NULL;

    // Reverse into allocated string
    for (int j = 0; j < i; j++) {
        str[j] = tmp[i - j - 1];
    }
    str[i] = '\0';

    return str;
}

__int128 atoi128(char *s) {
    while (isspace(*s))
        s++;

    int sign = 1;
    if (*s == '-') {
        sign = -1;
        s++;
    } else if (*s == '+')
        s++;

    __int128 result = 0;

    while (*s) {
        if (*s < '0' || *s > '9')
            break;

        int digit = *s - '0';
        result = result * 10 + digit;

        s++;
    }

    return sign * result;
}

// parse number (int or float)
Value *parse_number(Src *s) {
    int st = s->pos;
    _Bool seen_dot = 0;
    _Bool is_unsigned = 0;
    char base = 10;
    if (src_peek(s) == '-') {
        src_get(s);
    }
    // either normal number or hex
    while (isdigit((unsigned char)src_peek(s)) || src_peek(s) == '.' ||
           src_peek(s) == 'x' || src_peek(s) == 'X' ||
           isxdigit((unsigned char)src_peek(s))) {
        if (src_peek(s) == '.') {
            if (seen_dot || base == 16) // cant have hex literal have decimal
                                        // points (that would be cool though)
            {
                break;
            }
            seen_dot = 1;
        } else if (src_peek(s) == 'x' || src_peek(s) == 'X') {
            if (base == 16 || seen_dot) {
                break;
            }
            base = 16;
        }
        src_get(s);
    }

    if (src_peek(s) == 'u' || src_peek(s) == 'U') {
        is_unsigned = 1;
        src_get(s);
    }

    int en = s->pos;
    char tmp[MAX_NUMBER_DIGITS];
    uint64_t len = en - st;
    if (len <= 0)
        return NULL;

    if (len < (int)sizeof(tmp)) {
        memcpy(tmp, s->src + st, len);
        tmp[len] = 0;
        if (seen_dot) {
            double f = atof(tmp);
            return vfloat(f);
        } else {
            long i = strtol(tmp, NULL, base);
            return is_unsigned ? vuint(i > 0 ? i : -i) : vint(i);
        }
    } else {
        char number[len + 1];
        sprintf(number, "%.*s", (int)len, s->src + en);
        fprintf(stderr, "%s is too big to fit in long!", s->src + st);
        abort();
    }
    return vint(0);
}

char *strip(char *str) {
    char *s = str;
    int len = strlen(str);
    while (isspace(*s))
        s++;
    while (isspace(*(s + len - 1)))
        len--;
    char *final = (char *)malloc(sizeof(char) * len + 1);
    strncpy(final, s, len);
    return final;
}

char *dedent(char *str) {
    if (str == NULL) {
        return NULL;
    }
    size_t len = strlen(str);
    if (len == 0) {
        return mila_malloc(1 * sizeof(char)); // Return empty string
    }
    // Find the minimum indentation (leading spaces/tabs on non-empty lines)
    size_t min_indent = SIZE_MAX;
    size_t i = 0;
    while (i < len) {
        size_t line_indent = 0;
        while (i < len && (str[i] == ' ' || str[i] == '\t')) {
            line_indent++;
            i++;
        }
        if (i < len && str[i] != '\n' && str[i] != '\r') {
            if (line_indent < min_indent) {
                min_indent = line_indent;
            }
        }
        while (i < len && str[i] != '\n') {
            i++;
        }
        if (i < len && str[i] == '\n') {
            i++;
        }
    }
    if (min_indent == SIZE_MAX) {
        min_indent = 0;
    }
    char *result = mila_malloc(len + 1);
    if (result == NULL) {
        return NULL;
    }
    size_t result_pos = 0;
    i = 0;
    while (i < len) {
        size_t spaces_to_skip = 0;
        while (spaces_to_skip < min_indent && i < len &&
               (str[i] == ' ' || str[i] == '\t')) {
            spaces_to_skip++;
            i++;
        }
        while (i < len && str[i] != '\n') {
            result[result_pos++] = str[i++];
        }
        if (i < len && str[i] == '\n') {
            result[result_pos++] = str[i++];
        }
    }
    result[result_pos] = '\0';
    return result;
}

char *indent(const char *text, int level) {
    char *out = mila_malloc(1);
    char *copy = mila_strdup(text);
    char *s, *line;

    size_t n = 0;
    out[0] = 0;

    for (line = strtok_r(copy, "\n", &s); line;
         line = strtok_r(NULL, "\n", &s)) {
        out = mila_realloc(out, n + level + strlen(line) + 2);
        memset(out + n, ' ', level);
        n += level;
        strcpy(out + n, line);
        n += strlen(line);
        out[n++] = '\n';
    }
    mila_free(copy);
    out[n] = 0;
    return out;
}

// parse string literal (double quotes)
Value *parse_string(Src *s) {
    s->pos++;
    char do_dedent = 0;
    size_t cap = 256;
    size_t len = 0;
    char *buf = mila_malloc(cap);
    if (!buf)
        return verror("Allocation failure");
    while (!src_eof(s)) {
        char b = 0;
        unsigned char c = src_get(s);
        if (c == '"')
            break;
        if (c == '\\') {
            char n = src_get(s);
            switch (n) {
            case 'n':
                c = '\n';
                break;
            case 'b':
                c = '\b';
                break;
            case 't':
                c = '\t';
                break;
            case 'r':
                c = '\r';
                break;
            case 'f':
                c = '\f';
                break;
            case 'v':
                c = '\v';
                break;
            case 'a':
                c = '\a';
                break;
            case '\\':
                c = '\\';
                break;
            case 'N': {
                if (src_peek(s) == '{') {
                    src_get(s);
                    char text[MILA_N_ESCAPE_DIGITS + 1] = "";
                    int offset = 0;
                    while (src_peek(s) != '}')
                        text[offset++] = src_get(s);
                    src_get(s);
                    uint32_t cp = atoi(text);
                    if (!cp) {
                        mila_free(buf);
                        return verror("NULL BYTE ISNT SUPPORTED.");
                    }
                    if (cp < 0x80) {
                        c = (char)cp;
                    } else if (cp < 0x800) {
                        if (len + 2 >= cap) {
                            cap = cap + (int)(cap * 0.3);
                            char *tmp = mila_realloc(buf, cap);
                            if (!tmp) {
                                mila_free(buf);
                                return verror("Allocation failure!");
                            }
                            buf = tmp;
                        }
                        buf[len++] = 0xC0 | (cp >> 6);
                        buf[len++] = 0x80 | (cp & 0x3F);
                        continue;
                    } else if (cp < 0x10000) {
                        if (len + 3 >= cap) {
                            cap = cap + (int)(cap * 0.3);
                            char *tmp = mila_realloc(buf, cap);
                            if (!tmp) {
                                mila_free(buf);
                                return verror("Allocation failure!");
                            }
                            buf = tmp;
                        }
                        buf[len++] = 0xE0 | (cp >> 12);
                        buf[len++] = 0x80 | ((cp >> 6) & 0x3F);
                        buf[len++] = 0x80 | (cp & 0x3F);
                        continue;
                    } else {
                        if (len + 4 >= cap) {
                            cap = cap + (int)(cap * 0.3);
                            char *tmp = mila_realloc(buf, cap);
                            if (!tmp) {
                                mila_free(buf);
                                return verror("Allocation failure!");
                            }
                            buf = tmp;
                        }
                        buf[len++] = 0xF0 | (cp >> 18);
                        buf[len++] = 0x80 | ((cp >> 12) & 0x3F);
                        buf[len++] = 0x80 | ((cp >> 6) & 0x3F);
                        buf[len++] = 0x80 | (cp & 0x3F);
                        continue;
                    }
                } else {
                    char code[3] = {src_get(s), src_get(s), 0};
                    c = atoi(code);
                    if (!c) {
                        mila_free(buf);
                        return verror("NULL BYTE ISNT SUPPORTED.");
                    }
                }
            } break;
            case 'x': { // \xhh (hex) escape codes
                char code[3] = {src_get(s), src_get(s), 0};
                c = strtol(code, NULL, 16);
                if (!c) {
                    mila_free(buf);
                    return verror("NULL BYTE ISNT SUPPORTED.");
                }
            } break;
            case 'u': { // \uXXXX (16-bit unicode)
                char code[5] = {src_get(s), src_get(s), src_get(s), src_get(s),
                                0};
                uint32_t cp = strtol(code, NULL, 16);
                if (!cp) {
                    mila_free(buf);
                    return verror("NULL BYTE ISNT SUPPORTED.");
                }
                if (cp < 0x80) {
                    c = cp;
                } else if (cp < 0x800) {
                    if (len + 2 >= cap) {
                        cap = cap + (int)(cap * 0.3);
                        char *tmp = mila_realloc(buf, cap);
                        if (!tmp) {
                            mila_free(buf);
                            return verror("Allocation failure!");
                        }
                        buf = tmp;
                    }
                    buf[len++] = 0xC0 | (cp >> 6);
                    buf[len++] = 0x80 | (cp & 0x3F);
                    c = 0; // mark as already added
                } else {
                    if (len + 3 >= cap) {
                        cap = cap + (int)(cap * 0.3);
                        char *tmp = mila_realloc(buf, cap);
                        if (!tmp) {
                            mila_free(buf);
                            return verror("Allocation failure!");
                        }
                        buf = tmp;
                    }
                    buf[len++] = 0xE0 | (cp >> 12);
                    buf[len++] = 0x80 | ((cp >> 6) & 0x3F);
                    buf[len++] = 0x80 | (cp & 0x3F);
                    c = 0;
                }
            } break;
            case 'U': { // \UXXXXXXXX (32-bit unicode)
                char code[9] = {src_get(s), src_get(s), src_get(s),
                                src_get(s), src_get(s), src_get(s),
                                src_get(s), src_get(s), 0};
                uint32_t cp = strtol(code, NULL, 16);
                if (!cp) {
                    mila_free(buf);
                    return verror("NULL BYTE ISNT SUPPORTED.");
                }
                if (cp < 0x80) {
                    c = cp;
                } else if (cp < 0x800) {
                    if (len + 2 >= cap) {
                        cap = cap + (int)(cap * 0.3);
                        char *tmp = mila_realloc(buf, cap);
                        if (!tmp) {
                            mila_free(buf);
                            return verror("Allocation failure!");
                        }
                        buf = tmp;
                    }
                    buf[len++] = 0xC0 | (cp >> 6);
                    buf[len++] = 0x80 | (cp & 0x3F);
                    c = 0;
                } else if (cp < 0x10000) {
                    if (len + 3 >= cap) {
                        cap = cap + (int)(cap * 0.3);
                        char *tmp = mila_realloc(buf, cap);
                        if (!tmp) {
                            mila_free(buf);
                            return verror("Allocation failure!");
                        }
                        buf = tmp;
                    }
                    buf[len++] = 0xE0 | (cp >> 12);
                    buf[len++] = 0x80 | ((cp >> 6) & 0x3F);
                    buf[len++] = 0x80 | (cp & 0x3F);
                    c = 0;
                } else {
                    if (len + 4 >= cap) {
                        cap = cap + (int)(cap * 0.3);
                        char *tmp = mila_realloc(buf, cap);
                        if (!tmp) {
                            mila_free(buf);
                            return verror("Allocation failure!");
                        }
                        buf = tmp;
                    }
                    buf[len++] = 0xF0 | (cp >> 18);
                    buf[len++] = 0x80 | ((cp >> 12) & 0x3F);
                    buf[len++] = 0x80 | ((cp >> 6) & 0x3F);
                    buf[len++] = 0x80 | (cp & 0x3F);
                    c = 0;
                }
            } break;
            case '0': { // \0oo (octal) escape codes
                char code[3] = {src_get(s), src_get(s), 0};
                c = strtol(code, NULL, 8);
                if (!c) {
                    mila_free(buf);
                    return verror("NULL BYTE ISNT SUPPORTED.");
                }
            } break;
            case '\n': {
                c = src_get(s);
                if (c == '"')
                    b = 1;
            } break;
            default:
                c = n;
                break;
            }
        }
        if (b)
            break;
        // Grow buffer if needed
        if (len + 1 >= cap) {
            cap = cap + (int)(cap * 0.3); // grow by 30%
            char *tmp = mila_realloc(buf, cap);
            if (!tmp) {
                mila_free(buf);
                return verror("Allocation failure!");
            }
            buf = tmp;
        }
        if (c)
            buf[len++] = (unsigned char)c;
    }
    if (src_peek(s) == '!') {
        src_get(s);
        do_dedent = 1;
    }
    // shrink to exact size
    char *res = mila_realloc(buf, len + 1);
    if (!res)
        res = buf; // if mila_realloc fails, keep original buffer
    res[len] = '\0';
    Value *str = vstring_take(!do_dedent ? res : dedent(res));
    if (do_dedent)
        mila_free(res);
    return str;
}

void src_advance_by(Src *s, size_t amount) { s->pos += amount; }

// parse function literal: fn(a,b){ ... }
int is_keyword_at(Src *s, const char *kw) {
    skip_ws(s);
    int p = s->pos;
    size_t klen = strlen(kw);
    if (p + klen > s->len)
        return 0;
    if (strncmp(s->src + p, kw, klen) == 0) {
        char after = s->src[p + klen];
        if (after != '_' && (after == '\0' || isspace((unsigned char)after) ||
                             (!isalnum(after))))
            return 1;
    }
    return 0;
}

char *dup_substr(Src *s, int a, int b) {
    int n = b - a;
    char *r = mila_malloc(n + 1);
    memcpy(r, s->src + a, n);
    r[n] = 0;
    return r;
}

// parse comma-separated identifiers (for parameters)
FunctionParameters *parse_param_list(Src *s) {
    skip_ws(s);
    FunctionParameters *fnp =
        (FunctionParameters *)mila_malloc(sizeof(FunctionParameters));
    if (!match_char(s, '(')) {
        char **p = mila_malloc(sizeof(char *));
        char **t = mila_malloc(sizeof(char *));
        char **d = mila_malloc(sizeof(char *));
        p[0] = NULL;
        t[0] = NULL;
        d[0] = NULL;
        fnp->params = p;
        fnp->types = t;
        fnp->defaults = d;
        return fnp;
    }
    skip_ws(s);
    // empty
    char *buffer = NULL;
    fnp->count = 0;
    if (match_char(s, ')')) {
        char **p = mila_malloc(sizeof(char *));
        char **t = mila_malloc(sizeof(char *));
        char **d = mila_malloc(sizeof(char *));
        p[0] = NULL;
        t[0] = NULL;
        d[0] = NULL;
        fnp->params = p;
        fnp->types = t;
        fnp->defaults = d;
        return fnp;
    }
    // read identifiers
    char **arr = NULL;
    char **typ = NULL;
    char **def = NULL;
    int cnt = 0;
    char *type_string = NULL;
    for (;;) {
        char *id = parse_ident(s);
        if (!id) {
            // error
            // cleanup
            for (int i = 0; i < cnt; i++)
                mila_free(arr[i]);
            mila_free(arr);
            for (int i = 0; i < cnt; i++)
                mila_free(typ[i]);
            mila_free(typ);
            for (int i = 0; i < cnt; i++)
                mila_free(def[i]);
            mila_free(def);
            return NULL;
        }
        if (match_char(s, ':')) {
            skip_ws(s);
            Value *type = parse_string(s);
            if (type)
                type_string = mila_strdup(GET_STRING(type));
            else
                type_string = NULL;
            val_release(type);
        } else {
            type_string = NULL;
        }
        if (match_char(s, '=')) {
            size_t old_pos = s->pos;
            skip_parse_expr(s);
            size_t new_pos = s->pos;
            size_t len = new_pos - old_pos + 1;
            buffer = (char *)mila_malloc(sizeof(char) * len);
            strncpy(buffer, s->src + old_pos, len);
            buffer[len - 1] = '\0';
        } else
            buffer = NULL;
        arr = mila_realloc(arr, sizeof(char *) * (cnt + 2));
        def = mila_realloc(def, sizeof(char *) * (cnt + 2));
        typ = mila_realloc(typ, sizeof(char *) * (cnt + 2));
        arr[cnt++] = id;
        def[cnt - 1] = buffer;
        typ[cnt - 1] = type_string;
        arr[cnt] = NULL;
        def[cnt] = NULL;
        typ[cnt] = NULL;
        if (match_char(s, ','))
            continue;
        if (match_char(s, ')'))
            break;
        return NULL;
    }
    fnp->params = arr;
    fnp->types = typ;
    fnp->defaults = def;
    fnp->count = cnt;
    return fnp;
}

char **parse_context_list(Src *s) {
    skip_ws(s);
    if (!match_char(s, '['))
        return NULL;
    skip_ws(s);
    // empty
    if (match_char(s, ']')) {
        char **p = mila_malloc(sizeof(char *));
        p[0] = NULL;
        return p;
    }
    // read identifiers
    char **arr = NULL;
    int cnt = 0;
    for (;;) {
        char *id = parse_ident(s);
        if (!id) {
            // error
            // cleanup
            for (int i = 0; i < cnt; i++)
                mila_free(arr[i]);
            mila_free(arr);
            return NULL;
        }
        arr = mila_realloc(arr, sizeof(char *) * (cnt + 2));
        arr[cnt++] = id;
        arr[cnt] = NULL;
        if (match_char(s, ','))
            continue;
        if (match_char(s, ']'))
            break;
        // error -> break
        break;
    }
    return arr;
}

Value *parse_subscript(Src *s, Env *e) {
    if (!match_char(s, '[')) {
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Subscript was expected!");
    }
    Value *res = eval_expr(s, e);
    if (!src_peek(s)) {
        val_release(res);
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Subscript got unexpected EOF.");
    }
    if (!match_char(s, ']')) {
        val_release(res);
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Closing square bracket was expected!");
    }
    return res;
}

// parse block: {...}
Value *eval_block(Src *s, Env *env) {
    if (!match_char(s, '{')) {
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Expected a block!");
    }
    // new local frame
    Env *frame = env_new(env);
    Value *last = vnull(); // last expression value
    while (1) {
        skip_ws(s);
        if (src_peek(s) == '\0')
            break;
        if (match_char(s, '}'))
            break;
        val_release(last);
        Value *st = eval_statement(s, frame);
        last = st;

        if (IS_ERROR(st)) {
            env_free(frame);
            return st;
        }
        if (IS_CONTROL(st)) {
            env_free(frame);
            if (st->type == T_RETURN)
                return st;
            HANDLE_CONTROL(st);
        }
    }
    env_free(frame);
    return last;
}

Value *eval_block_raw(Src *s, Env *frame) {
    if (!match_char(s, '{')) {
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Block was expected!");
    }
    // new local frame
    Value *last = vnull(); // last expression value
    while (1) {
        skip_ws(s);
        if (src_peek(s) == '\0')
            break;
        if (match_char(s, '}'))
            break;
        Value *st = eval_statement(s, frame);
        val_release(last);
        last = st;

        if (IS_ERROR(st)) {
            return st;
        }
        if (IS_CONTROL(st)) {
            if (st->type == T_RETURN)
                return st;
            HANDLE_CONTROL(st);
        }
    }
    return last;
}

// now we need eval_primary, function call, member? only call expressions and
// binary ops evaluate primary

Value *call_function_with(Env *env, Value *fnval, Value *first, ...) {
    va_list ap;
    size_t count = 0;

    /* First pass: count */
    va_start(ap, first);
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        count++;
    }
    va_end(ap);

    /* Allocate array (+1 if you want NULL terminator preserved) */
    Value **args = mila_malloc((count + 1) * sizeof(Value *));
    if (!args)
        return NULL;

    /* Second pass: fill */
    va_start(ap, first);
    size_t i = 0;
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        args[i++] = v;
    }
    va_end(ap);

    if (!fnval) {
        for (size_t i = 0; i < count; i++)
            val_release(args[i]);
        mila_free(args);
        return vtagged_error(E_RUNTIME, "Function is NULL!");
    }

    Value *res = call_function(fnval, env, count, args);
    for (size_t i = 0; i < count; ++i)
        val_release(args[i]);
    mila_free(args);
    return res;
}

Value *call_native_with(Env *env, NativeFn fnval, Value *first, ...) {
    va_list ap;
    size_t count = 0;

    /* First pass: count */
    va_start(ap, first);
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        count++;
    }
    va_end(ap);

    /* Allocate array (+1 if you want NULL terminator preserved) */
    Value **args = mila_malloc((count + 1) * sizeof(Value *));
    if (!args)
        return NULL;

    /* Second pass: fill */
    va_start(ap, first);
    size_t i = 0;
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        args[i++] = v;
    }
    va_end(ap);

    if (!fnval) {
        for (size_t i = 0; i < count; i++)
            val_release(args[i]);
        mila_free(args);
        return vtagged_error(E_RUNTIME, "Function is NULL!");
    }

    Value *res = fnval(env, count, args);
    for (size_t i = 0; i < count; ++i)
        val_release(args[i]);
    mila_free(args);
    return res;
}

Value *call_function_str(Env *env, const char *fnname, Value *first, ...) {
    va_list ap;
    size_t count = 0;

    /* First pass: count */
    va_start(ap, first);
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        count++;
    }
    va_end(ap);

    /* Allocate array (+1 if you want NULL terminator preserved) */
    Value **args = mila_malloc((count + 1) * sizeof(Value *));
    if (!args)
        return NULL;

    /* Second pass: fill */
    va_start(ap, first);
    size_t i = 0;
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        args[i++] = v;
    }
    va_end(ap);

    Value *fnval = env_get(env, fnname);
    if (!fnval) {
        for (size_t i = 0; i < count; i++)
            val_release(args[i]);
        mila_free(args);
        return vtagged_error(E_RUNTIME, "Function %s does not exist!", fnname);
    }

    Value *res = call_function(fnval, env, count, args);
    for (size_t i = 0; i < count; ++i)
        val_release(args[i]);
    mila_free(args);
    return res;
}

Value **make_args(Value *first, ...) {
    va_list ap;
    size_t count = 0;

    /* First pass: count */
    va_start(ap, first);
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        count++;
    }
    va_end(ap);

    Value **args = mila_malloc((count) * sizeof(Value *));
    if (!args)
        return NULL;

    /* Second pass: fill */
    va_start(ap, first);
    size_t i = 0;
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        args[i++] = v;
    }
    va_end(ap);
    return args;
}

Value *make_list(Value *first, ...) {
    va_list ap;
    Value *lst = call_native_with(NULL, native_list_new, NULL);
    if (!lst)
        return NULL;
    va_start(ap, first);
    for (Value *item = first; item != NULL; item = va_arg(ap, Value *)) {
        val_release(call_native_with(NULL, native_list_append, val_retain(lst),
                                     item, NULL));
    }
    va_end(ap);
    return lst;
}

Value *make_dict(Value *first, ...) {
    va_list ap;
    size_t count = 0;

    va_start(ap, first);
    for (Value *v = first; v != NULL; v = va_arg(ap, Value *)) {
        count++;
    }
    if ((count - 1) % 2 == 0) {
        return NULL;
    }
    va_end(ap);

    Value *d = call_native_with(NULL, native_new_dict, NULL);
    if (!d)
        return NULL;
    va_start(ap, first);
    for (Value *name = first; name != NULL; name = va_arg(ap, Value *)) {
        val_release(call_native_with(NULL, native_set_dict, val_retain(d), name,
                                     va_arg(ap, Value *) /* value */, NULL));
    }
    va_end(ap);
    return d;
}

Value *call_function(Value *fnval, Env *env, int argc, Value **argv) {
    if (!fnval)
        return vtagged_error(E_RUNTIME, "Function is NULL!");
    if (fnval->type == T_NATIVE) {
        for (int t = 0; t < argc; ++t)
            if (GET_TYPE(argv[t]) == T_ERROR)
                return argv[t];
        Value *result = GET_NATIVE(fnval)->fn(env, argc, argv);
        return result;
    } else if (fnval->type == T_FUNCTION) {
        // create new environment with closure as parent
        Env *frame = NULL;
        if (GET_FUNCTION(fnval)->closure &&
            !env_check(env, GET_FUNCTION(fnval)->closure)) {
            GET_FUNCTION(fnval)->closure->parent = env;
            frame = env_new(GET_FUNCTION(fnval)->closure);
        } else {
            frame = env_new(env);
        }
        // bind params
        char **p = GET_FUNCTION(fnval)->params;
        int i = 0;

        for (; p && p[i]; ++i) {
            // if fewer args provided, bind null
            Value *a = (i < argc) ? argv[i] : NULL;
            if (a && GET_TYPE(a) == T_ERROR) {
                return a;
            }
            if (a == NULL) {
                size_t j = argc;
                for (; GET_FUNCTION(fnval)->defaults[j]; ++j) {
                    env_set_local_raw(
                        frame, strncmp("...", p[j], 3) != 0 ? p[j] : p[j] + 3,
                        eval_str(GET_FUNCTION(fnval)->defaults[j], frame));
                }
                i = j;
                break;
            }
            if (strncmp("...", p[i], 3) == 0) {
                Value *list = call_function_str(env, "list", NULL);
                env_set_local_raw(frame, p[i] + 3, list);
                val_release(call_function_str(
                    env, "list.append", val_retain(list), val_retain(a), NULL));
                for (i++; i < argc; ++i) {
                    val_release(call_function_str(env, "list.append",
                                                  val_retain(list),
                                                  val_retain(argv[i]), NULL));
                }
                break;
            } else {
                env_set_local(frame, p[i], a);
            }
        }
        // cursed
        int limit = GET_FUNCTION(fnval)->argc;

        for (int j = i; j < limit; ++j) {
            if (strncmp("...", p[j], 3) == 0)
                env_set_local_raw(frame, p[j] + 3, vnull());
            else
                env_set_local_raw(frame, p[j], vnull());
        }
        // set contextual values
        p = GET_FUNCTION(fnval)->contextuals;
        i = 0;
        for (; p && p[i]; ++i) {
            char *name = mila_strdup(p[i]);
            int is_optional = 0;
            if (name[strlen(name) - 1] == '?') {
                is_optional = 1;
                name[strlen(name) - 1] = 0;
            }
            Value *a = env_get_contextual(env, name);
            if (!is_optional && a == NULL) {
                env_free(frame);
                Value *res = vtagged_error(
                    E_RUNTIME, "Function %s requires the contextual value `%s`",
                    GET_FUNCTION(fnval)->name ? GET_FUNCTION(fnval)->name
                                              : "[lambda]",
                    name);
                mila_free(name);
                return res;
            } else if (a)
                env_set_local(frame, name, a);
            mila_free(name);
        }
        // Evaluate body: note body_src contains the body text e.g., "{ ... }"
        Src *child = src_new(GET_FUNCTION(fnval)->body_src);
        child->line_offset = GET_FUNCTION(fnval)->line - 1;
        // position should start at 0 for the body; body is a block (starts with
        // '{') Evaluate block using the new frame
        Value *res = eval_source(child, frame);
        Pos pos = get_pos(child);
        src_free(child);
        env_free(frame);
        if (IS_ERROR_TAGGED(res))
            GET_TAGGED_ERROR(res)->pos.line = pos.line;
        if (GET_TYPE(res) == T_RETURN) {
            Value *v = (Value *)GET_OPAQUE(res);
            val_release(res);
            return v;
        }
        return res;
    } else {
        // not callable
        char *repr = as_c_string_repr_raw(fnval);
        Value *res = vtagged_error(
            E_TYPE_ERROR, "Attempt to call non-callable value (%s)", repr);
        mila_free(repr);
        return res;
    }
    return vnull();
}

// parse expression with precedence:
// We'll implement: primary, unary, multiplicative(*,/), additive(+,-),
// comparison (<,>,<=,>=,==,!=), logical (&&,||)

// parse primary: numbers, strings, identifiers (variables or function calls),
// parentheses, function literal
Value *eval_primary(Src *s, Env *env) {
    skip_ws(s);
    Pos expr_pos = get_pos(s);
    char c = src_peek(s);
    if (c == '\0')
        return vnull();
    // number
    if (isdigit((unsigned char)c) ||
        ((c == '+' || c == '-') &&
         isdigit((unsigned char)s->src[s->pos + 1])) ||
        (c == '0' && (s->src[s->pos + 1] == 'x' || s->src[s->pos + 1] == 'X') &&
         isxdigit((unsigned char)s->src[s->pos + 2]))) {
        return parse_number(s);
    }
    if (c == '"') {
        return parse_string(s);
    }
    if (c == '[') {
        size_t start = s->pos;
        src_get(s);
        char is_dict = match_char(s, '@');
        Value **args = NULL;
        Value *result = NULL;
        int argc = 0, cap = 0;
        skip_ws(s);
        if (src_peek(s) != ']') {
            if (!is_dict) {
                Value *list = call_native_with(env, native_list_new, NULL);
                for (;;) {
                    if (is_keyword_at(s, "...")) {
                        s->pos += 3;
                        Value *a = eval_expr(s, env);
                        Value **vl = ll_to_iter((LinkedList *)a->v);
                        unsigned long vl_len = GET_UINTEGER(vl[0]);
                        for (unsigned long i = 1; i < vl_len; i++) {
                            val_release(call_native_with(
                                env, native_list_append, val_retain(list),
                                vl[i], NULL));
                        }
                    } else {
                        Value *a = eval_expr(s, env);
                        if (IS_ERROR(a)) {
                            val_release(list);
                            return a;
                        }
                        val_release(call_native_with(env, native_list_append,
                                                     val_retain(list), a,
                                                     NULL));
                    }
                    size_t safe_end = s->pos;
                    if (match_char(s, ','))
                        continue;
                    if (match_char(s, ']'))
                        break;
                    val_release(list);
                    if (match_char(s, '=')) {
                        return vtagged_error_pos(
                            get_pos(s), E_SYNTAX_ERROR,
                            "Did not expect stray '=' in a list, did you mean "
                            "`[@ ...]` and not `[...]`?\nAt `%.*s`",
                            (int)(s->pos - start), s->src + start);
                    }
                    int k = 1;
                    while (k) {
                        if (src_peek(s) == '[')
                            k++;
                        if (src_peek(s) == ']')
                            k--;
                        if (!src_peek(s)) {
                            s->pos = safe_end;
                            break;
                        }
                        s->pos++;
                    }
                    size_t end = s->pos;
                    int len = end - start;
                    return vtagged_error_pos(
                        get_pos(s), E_SYNTAX_ERROR,
                        "Expected a comma or closing bracket!\nAt `%.*s`", len,
                        s->src + start);
                }
                result = list;
            } else {
                for (;;) {
                    Value *a = eval_expr(s, env);
                    if (IS_ERROR(a)) {
                        mila_free(args);
                        return a;
                    }
                    if (argc >= cap) {
                        cap = argc ? argc + (int)(argc * 0.5) : 10;
                        args = mila_realloc(args, sizeof(Value *) * cap);
                    }
                    args[argc++] = a;
                    skip_ws(s);
                    size_t safe_end = s->pos;
                    if (match_char(s, ','))
                        continue;
                    if (match_char(s, '='))
                        continue;
                    if (match_char(s, ']'))
                        break;
                    for (int i = 0; i < argc; ++i)
                        val_release(args[i]);
                    mila_free(args);
                    int k = 1;
                    while (k) {
                        if (src_peek(s) == '[')
                            k++;
                        if (src_peek(s) == ']')
                            k--;
                        if (!src_peek(s)) {
                            s->pos = safe_end;
                            break;
                        }
                        s->pos++;
                    }
                    size_t end = s->pos;
                    int len = end - start;
                    return vtagged_error_pos(
                        get_pos(s), E_SYNTAX_ERROR, "Expected a%s!\nAt `%.*s`",
                        is_dict && argc % 2 ? "n equal sign"
                                            : " comma or a closing bracket",
                        len, s->src + start);
                }
                Value *dict = native_new_dict(env, argc, args);
                for (int i = 0; i < argc; ++i)
                    val_release(args[i]);
                mila_free(args);
                result = dict;
            }
        } else {
            src_get(s);
            result = is_dict ? make_dict(NULL) : make_list(NULL);
        }
        // indexing right after dict/list literal
        if (src_peek(s) == '[') {
            Value *obj = result;
            if (!obj) {
                Value *ret = vtagged_error_pos(
                    get_pos(s), E_RUNTIME,
                    "cannot be subscripted as it is not defined");
                return ret;
            }
            // Handle chained subscripts: (expr)[x][y][z]
            while (src_peek(s) == '[') {
                Value *index = parse_subscript(s, env);
                if (!obj) {
                    val_release(index);
                    Value *ret = vtagged_error_pos(
                        get_pos(s), E_RUNTIME,
                        "cannot be subscripted as it is not defined");
                    return ret;
                }
                if (IS_ERROR(index)) {
                    val_release(obj);
                    return index;
                }
                if (GET_METHOD(obj, BMethodGetItem)) {
                    Value *res =
                        ((binary_method)GET_METHOD(obj, BMethodGetItem))(obj,
                                                                         index);
                    val_release(index);
                    Value *tmp = val_retain(res);
                    val_release(obj);
                    obj = tmp;
                } else {
                    val_release(index);
                    val_release(obj);
                    return vtagged_error_pos(
                        get_pos(s), E_TYPE_ERROR,
                        "Type %s does not support BMethodGetItem!",
                        GET_TYPENAME(obj));
                }
            }
            return obj;
        } else {
            return result;
        }
    }
    // parentheses
    if (c == '(') {
        size_t start = s->pos;
        src_get(s); // consume '('
        Value *expr = eval_expr(s, env);
        if (IS_ERROR(expr))
            return expr;
        skip_ws(s);
        if (src_peek(s) == ')') {
            src_get(s);
        } else {
            int len = s->pos - start;
            const char *expr_src = s->src + start;
            val_release(expr);
            if (match_char(s, ',')) {
                return vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Expected a closing parentheses but got comma, did you "
                    "expect a tuple? MiLa does not support tuples.\nAt `%.*s`",
                    len + 1, expr_src);
            } else {
                return vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Expected a closing parentheses.\nAt `%.*s`", len,
                    expr_src);
            }
        }

        if (src_peek(s) == '(') {
            if (GET_TYPE(expr) != T_FUNCTION && GET_TYPE(expr) != T_NATIVE) {
                val_release(expr);
                return vtagged_error_pos(
                    get_pos(s), E_RUNTIME,
                    "The value in the expression was not callable!");
            }
            // parse args
            src_get(s); // consume '('
            // parse comma separated expressions
            Value **args = NULL;
            int argc = 0;
            skip_ws(s);
            if (src_peek(s) != ')') {
                for (;;) {
                    Value *a = eval_expr(s, env);
                    if (IS_ERROR(a)) {
                        val_release(expr);
                        for (int i = 0; i < argc; i++)
                            val_release(args[i]);
                        mila_free(args);
                        return a;
                    }
                    args = mila_realloc(args, sizeof(Value *) * (argc + 1));
                    args[argc++] = a;
                    if (match_char(s, ','))
                        continue;
                    size_t safe_end = s->pos;
                    if (match_char(s, ')'))
                        break;
                    val_release(expr);
                    for (int i = 0; i < argc; i++)
                        val_release(args[i]);
                    mila_free(args);
                    int k = 1;
                    while (k) {
                        if (src_peek(s) == '(')
                            k++;
                        if (src_peek(s) == ')')
                            k--;
                        if (!src_peek(s)) {
                            s->pos = safe_end;
                            break;
                        }
                        s->pos++;
                    }
                    size_t end = s->pos;
                    int len = end - start + 1;
                    return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                             "Expected a comma or closing "
                                             "parenthesis!\nAt call `%.*s`",
                                             len, s->src + start);
                }
            } else {
                // empty
                src_get(s); // consume ')'
            }
            // callp
            Value *res = call_function(expr, env, argc, args);
            for (int i = 0; i < argc; i++)
                val_release(args[i]);
            mila_free(args);
            if (GET_TYPE(res) == T_RETURN) {
                Value *tmp = (Value *)res->v;
                val_release(res);
                val_release(expr);
                return tmp;
            }
            if (IS_ERROR(res) && !IS_FATAL(res)) {
                char *error = mila_strdup("");
                ErrorType type = E_NO_ERROR;
                if (IS_ERROR_TAGGED(res)) {
                    char *text = NULL;
                    if (GET_TYPE(expr) == T_FUNCTION) {
                        malloc_sprintf(
                            &error,
                            "Error calling function '%s' (defined "
                            "in line %zu)\nError in function was in "
                            "line %zu\n%s",
                            GET_FUNCTION(expr)->name, GET_FUNCTION(expr)->line,
                            GET_TAGGED_ERROR(res)->pos.line,
                            text = indent(GET_ERROR_MESSAGE(res), 2));
                        mila_free(text);
                        type = GET_TAGGED_ERROR(res)->type;
                    } else {
                        malloc_sprintf(
                            &error,
                            "Error calling function '%s' (native at %p) at "
                            "line %zu col %zu\n%s",
                            GET_NATIVE(expr)->name, GET_NATIVE(expr)->fn,
                            expr_pos.line, expr_pos.column,
                            text = indent(GET_ERROR_MESSAGE(res), 2));
                        mila_free(text);
                        type = GET_TAGGED_ERROR(res)->type;
                    }
                } else {
                    char *text = NULL;
                    if (GET_TYPE(expr) == T_FUNCTION)
                        malloc_sprintf(
                            &error,
                            "Error calling function '%s' (defined in "
                            "line %zu) in line %zu column %zu\n%s",
                            GET_FUNCTION(expr)->name, GET_FUNCTION(expr)->line,
                            expr_pos.line, expr_pos.column,
                            text = indent(GET_ERROR_MESSAGE(res), 2));
                    else
                        malloc_sprintf(
                            &error,
                            "Error calling function '%s' (native at "
                            " %p) in line %zu column %zu\n%s",
                            GET_NATIVE(expr)->name, GET_NATIVE(expr)->fn,
                            expr_pos.line, expr_pos.column,
                            text = indent(GET_ERROR_MESSAGE(res), 2));
                    mila_free(text);
                }
                int return_code = 0;
                if (type != E_NO_ERROR) {
                    return_code = GET_TAGGED_ERROR(res)->return_code;
                }
                val_release(res);
                Value *res;
                if (type == E_NO_ERROR)
                    res = verror("%s", error);
                else {
                    res = vtagged_coded_error(type, return_code, "%s", error);
                }
                mila_free(error);
                val_release(expr);
                return res;
            }
            val_release(expr);
            return res;
        } else if (src_peek(s) == '[') {
            Value *obj = expr;

            if (!obj) {
                Value *ret = vtagged_error_pos(
                    get_pos(s), E_RUNTIME,
                    "cannot be subscripted as it is not defined");
                return ret;
            }

            // Handle chained subscripts: (expr)[x][y][z]
            while (src_peek(s) == '[') {
                Value *index = parse_subscript(s, env);
                if (IS_ERROR(index)) {
                    val_release(obj);
                    return index;
                }

                if (GET_METHOD(obj, BMethodGetItem)) {
                    Value *res =
                        ((binary_method)GET_METHOD(obj, BMethodGetItem))(obj,
                                                                         index);
                    val_release(index);
                    Value *tmp = val_retain(res);
                    val_release(obj);
                    obj = tmp;
                } else {
                    val_release(index);
                    Value *res = vtagged_error_pos(
                        get_pos(s), E_TYPE_ERROR,
                        "Type %s does not support BMethodGetItem! You "
                        "subscripted an expression, were you expecting a "
                        "tuple? MiLa does not have tuples.",
                        GET_TYPENAME(obj));
                    val_release(obj);
                    return res;
                }
            }

            return obj;
        }
        return expr;
    }
    if (c == '{') {
        Value *v = eval_block(s, env);
        match_char(s, '}');
        return v;
    }
    if (c == '!' && s->src[s->pos + 1] == '{') {
        src_get(s); // consume '!'
        size_t start = s->pos + 1;
        skip_block(s);
        size_t end = s->pos - 1; // avoid the closing }
        char *buffer = (char *)mila_malloc(sizeof(char) * (end - start) + 1);
        memcpy(buffer, s->src + start, end - start);
        Value *res = vstring_take(dedent(buffer));
        mila_free(buffer);
        return res;
    }
    if (c == '!') {
        src_get(s);
        Value *v = eval_expr(s, env);
        if (IS_ERROR(v))
            return v;
        Value *res = vbool(!is_truthy(v));
        val_release(v);
        return res;
    }
    // function literal (lambda)
    if (is_keyword_at(s, "fn")) {
        // consume keyword
        Pos fn_pos = get_pos(s);
        s->pos += strlen("fn");
        // parse params
        FunctionParameters *params = parse_param_list(s);
        char **contextuals = parse_context_list(s);
        char **names;
        char *ret = NULL;
        Env *closure = env_new(NULL);
        if (match_char(s, ':')) {
            // parse closure bindings
            names = parse_context_list(s); // reused parse_context_list
            for (int i = 0; names[i]; ++i) {
                env_set_local(closure, names[i], env_get(env, names[i]));
                mila_free(names[i]);
            }
            mila_free(names);
        }
        if (is_keyword_at(s, "->")) {
            s->pos += 2;
            skip_ws(s);
            int start = (int)s->pos;
            if (src_peek(s) == '"') {
                Value *ret_type = parse_string(s);
                ret = mila_strdup(GET_STRING(ret_type));
                val_kill(ret_type);
            } else {
                env_free(closure);
                for (int i = 0; params->params[i]; ++i) {
                    mila_free(params->params[i]);
                    mila_free(params->defaults[i]);
                    mila_free(params->types[i]);
                }
                mila_free(params->params);
                mila_free(params->defaults);
                mila_free(params->types);
                mila_free(params);

                while ((!strchr(".!: ", src_peek(s))) || isalnum(src_peek(s))) {
                    src_get(s);
                }
                int len = s->pos - start;
                const char *error = s->src + start;

                return vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Expected a string literal for the return type. Got "
                    "`%.*s`, maybe you meant `\"%.*s\"`",
                    len, error, len, error);
            }
        }
        skip_ws(s);
        // body is block; extract substring from '{' to matching '}'
        size_t start = s->pos + 1;
        size_t i = s->pos;
        if (src_peek(s) == '{') {
            int depth = 0;
            // find matching brace (we will copy out body)
            for (; i < s->len; ++i) {
                char ch = s->src[i];
                if (ch == '{')
                    depth++;
                else if (ch == '}') {
                    depth--;
                    if (depth == 0) {
                        i++;
                        break;
                    }
                } else if (ch == '"') {
                    // skip string literal
                    i++;
                    while (i < s->len && s->src[i] != '"') {
                        if (s->src[i] == '\\' && i + 1 < s->len)
                            i += 2;
                        else
                            i++;
                    }
                }
            }
        } else {
            start--;
            const char *err = skip_parse_statement(s);
            if (err) {
                env_free(closure);
                for (int i = 0; params->params[i]; ++i) {
                    mila_free(params->params[i]);
                    mila_free(params->defaults[i]);
                    mila_free(params->types[i]);
                }
                mila_free(params->params);
                mila_free(params->defaults);
                mila_free(params->types);
                mila_free(params);
                return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                         "Error when parsing lambda body: %s",
                                         err);
            }
            i = s->pos;
        }
        if (i > s->len)
            i = s->len;
        int blen = i - start;
        char *body = mila_malloc(blen);
        memcpy(body, s->src + start, blen - 1);
        body[blen - 1] = 0;
        s->pos = i;
        // create function value with closure get_line_pos(s) current env
        Value *fn = vfunction(params, ret, contextuals, closure, body);
        mila_free(params);
        GET_FUNCTION(fn)->name = mila_strdup("[lambda]");
        GET_FUNCTION(fn)->line = fn_pos.line;
        return fn;
    }
    // identifier or keyword like 'null', 'true', 'false', or bare native name
    if (is_ident_start(c)) {
        size_t start = s->pos;
        char *id = parse_ident(s);
        if (!id)
            return vnull();
        // keywords
        if (strcmp(id, "null") == 0) {
            mila_free(id);
            return vnull();
        }
        if (strcmp(id, "none") == 0) {
            mila_free(id);
            return vnone();
        }
        if (strcmp(id, "true") == 0) {
            mila_free(id);
            return vbool(1);
        }
        if (strcmp(id, "false") == 0) {
            mila_free(id);
            return vbool(0);
        }
        if (strcmp(id, ".env") == 0) {
            mila_free(id);
            return venv(env);
        }
        // look ahead: function call? subscript?
        // FIXME: MEMORY LEAK WHEN FUNCTION CALL HAS A SYNTAX ERROR
        skip_ws(s);
        if (src_peek(s) == '(') {
            // parse args
            src_get(s); // consume '('
            // parse comma separated expressions
            Value **args = NULL;
            int argc = 0;
            skip_ws(s);

            // handle value(...) calls
            if (src_peek(s) != ')') {
                for (;;) {
                    Value *a = eval_expr(s, env);
                    if (IS_ERROR(a)) {
                        mila_free(id);
                        for (int i = 0; i < argc; i++)
                            val_release(args[i]);
                        mila_free(args);
                        return a;
                    }
                    args = mila_realloc(args, sizeof(Value *) * (argc + 1));
                    args[argc++] = a;
                    size_t safe_end = s->pos;
                    if (match_char(s, ','))
                        continue;
                    if (match_char(s, ')'))
                        break;
                    mila_free(id);
                    for (int i = 0; i < argc; i++)
                        val_release(args[i]);
                    mila_free(args);

                    int k = 1;
                    while (k) {
                        if (src_peek(s) == '(')
                            k++;
                        if (src_peek(s) == ')')
                            k--;
                        if (!src_peek(s)) {
                            s->pos = safe_end;
                            break;
                        }
                        s->pos++;
                    }
                    size_t end = s->pos;
                    int len = end - start + 1;
                    return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                             "Expected a comma or closing "
                                             "parenthesis!\nAt call `%.*s`",
                                             len, s->src + start);
                }
            } else {
                // empty
                src_get(s); // consume ')'
            }
            // get callee (id)
            Value *callee = env_get(env, id);
            if (!callee) {
                Value *res = vtagged_error_pos(get_pos(s), E_RUNTIME,
                                               "Undefined function '%s'", id);
                mila_free(id);
                // release args
                for (int i = 0; i < argc; i++)
                    val_release(args[i]);
                mila_free(args);
                return res;
            }
            // callp
#ifdef MILA_DEBUG
            if (GET_TYPE(callee) == T_FUNCTION)
                printf("  ?? Call to %s\n", GET_FUNCTION(callee)->name);
            else
                printf("  ?? Call to %s\n", GET_NATIVE(callee)->name);
#endif
            Value *res = call_function(callee, env, argc, args);
            for (int i = 0; i < argc; i++)
                val_release(args[i]);
            mila_free(args);
            if (IS_ERROR(res) && !IS_FATAL(res)) {
                char *error = mila_strdup("");
                ErrorType type = E_NO_ERROR;
                if (IS_ERROR_TAGGED(res)) {
                    char *text = NULL;
                    if (GET_TYPE(callee) == T_FUNCTION) {
                        malloc_sprintf(&error,
                                       "Error calling function '%s' (defined "
                                       "in line %zu)\nError in function was in "
                                       "line %zu column %zu\n%s",
                                       id, GET_FUNCTION(callee)->line,
                                       GET_TAGGED_ERROR(res)->pos.line,
                                       GET_TAGGED_ERROR(res)->pos.column,
                                       text =
                                           indent(GET_ERROR_MESSAGE(res), 2));
                        mila_free(text);
                        type = GET_TAGGED_ERROR(res)->type;
                    } else {
                        malloc_sprintf(&error,
                                       "Error calling function '%s' (native at "
                                       "%p) at line %zu col %zu\n%s",
                                       id, GET_NATIVE(callee)->fn,
                                       expr_pos.line, expr_pos.column,
                                       text =
                                           indent(GET_ERROR_MESSAGE(res), 2));
                        mila_free(text);
                        type = GET_TAGGED_ERROR(res)->type;
                    }
                } else {
                    char *text = NULL;
                    if (GET_TYPE(callee) == T_FUNCTION)
                        malloc_sprintf(
                            &error,
                            "Error calling function '%s' (defined in "
                            "line %zu) in line %zu column %zu\n%s",
                            id, GET_FUNCTION(callee)->line, expr_pos.line,
                            expr_pos.column,
                            text = indent(GET_ERROR_MESSAGE(res), 2));
                    else
                        malloc_sprintf(&error,
                                       "Error calling function '%s' (native at "
                                       " %p) in line %zu column %zu\n%s",
                                       id, GET_NATIVE(callee)->fn,
                                       expr_pos.line, expr_pos.column,
                                       text =
                                           indent(GET_ERROR_MESSAGE(res), 2));
                    mila_free(text);
                }
                int return_code = 0;
                if (type != E_NO_ERROR) {
                    return_code = GET_TAGGED_ERROR(res)->return_code;
                }
                val_release(res);
                Value *res;
                if (type == E_NO_ERROR)
                    res = verror("%s", error);
                else {
                    res = vtagged_coded_error(type, return_code, "%s", error);
                }
                mila_free(error);
                mila_free(id);
                return res;
            }
            mila_free(id);
            return res;
        } else if (src_peek(s) == '[') {
            Value *obj = env_get(env, id);
            if (!obj) {
                Value *ret = vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "%s cannot be subscripted as it is not defined", id);
                mila_free(id);
                return ret;
            }
            mila_free(id);

            // Handle chained subscripts: (expr)[x][y][z]
            while (src_peek(s) == '[') {
                Value *index = parse_subscript(s, env);

                if (!obj) {
                    val_release(index);
                    Value *ret = vtagged_error_pos(
                        get_pos(s), E_SYNTAX_ERROR,
                        "cannot be subscripted as it is not defined");
                    return ret;
                }

                if (IS_ERROR(index)) {
                    return index;
                }

                if (obj->method_table && obj->method_table[BMethodGetItem]) {
                    Value *res =
                        ((binary_method)obj->method_table[BMethodGetItem])(
                            obj, index);
                    val_release(index);
                    Value *tmp = res;
                    // val_release(obj);
                    obj = tmp;
                } else {
                    val_release(index);
                    Value *res = vtagged_error_pos(
                        get_pos(s), E_SYNTAX_ERROR,
                        "Type %s does not support BMethodGetItem!",
                        GET_TYPENAME(obj));
                    return res;
                }
            }

            return val_retain(obj);
        } else if (src_peek(s) == '=') {
            // guard against `id = value` syntax
            size_t pos = s->pos;
            src_get(s);
            if (isspace(src_peek(s))) {
                Value *res = vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "You tried setting a variable `%s` but we dont support the "
                    "syntax `%s = ...`.\nYou may have tried to do a comparison "
                    "in which the correct syntax is `%s == ...`,\nbut if you "
                    "were indeed setting `%s` then do so by `{set %s = ...}`",
                    id, id, id, id, id);
                mila_free(id);
                return res;
            }
            s->pos = pos;

            // variable lookup
            Value *vv = env_get(env, id);
#ifdef MILA_DEBUG
            printf("  ?? read %s\n", id);
#endif
            mila_free(id);
            if (!vv) {
                // undefined variable -> null
                return vnull();
            }
            val_retain(vv);
            return vv;
        } else {
            // variable lookup
            Value *vv = env_get(env, id);
#ifdef MILA_DEBUG
            printf("  ?? read %s\n", id);
#endif
            mila_free(id);
            if (!vv) {
                // undefined variable -> null
                return vnull();
            }
            val_retain(vv);
            return vv;
        }
        mila_free(id);
    }
    // fallback
    return vnull();
}

// helper to convert numeric types and do arithmetic
int is_numeric(Value *v) {
    return v && (v->type == T_INT || v->type == T_FLOAT || v->type == T_UINT);
}

double to_double(Value *v) {
    if (!v)
        return 0.0;
    if (v->type == T_INT) {
        long x;
        memcpy(&x, &(v->v), sizeof(long));
        return (double)x;
    }
    if (v->type == T_FLOAT) {
        double x;
        memcpy(&x, &(v->v), sizeof(double));
        return x;
    }
    if (v->type == T_UINT) {
        unsigned long x;
        memcpy(&x, &(v->v), sizeof(unsigned long));
        return (double)x;
    }
    if (v->type == T_BOOL) {
        unsigned long x;
        memcpy(&x, &(v->v), sizeof(unsigned long));
        return x;
    }
    return 0.0;
}

unsigned long to_uint(Value *v) {
    if (!v)
        return 0.0;
    if (v->type == T_INT) {
        long x;
        memcpy(&x, &(v->v), sizeof(long));
        return (unsigned long)x;
    }
    if (v->type == T_FLOAT) {
        double x;
        memcpy(&x, &(v->v), sizeof(double));
        return (unsigned long)x;
    }
    if (v->type == T_UINT)
        return GET_UINTEGER(v);
    if (v->type == T_BOOL) {
        unsigned long x;
        memcpy(&x, &(v->v), sizeof(unsigned long));
        return x;
    }
    return 0.0;
}

FN_UNUSED long to_int(Value *v) {
    if (!v)
        return 0;
    if (v->type == T_INT) {
        long x;
        memcpy(&x, &(v->v), sizeof(long));
        return x;
    }
    if (v->type == T_FLOAT) {
        double x;
        memcpy(&x, &(v->v), sizeof(double));
        return (long)x;
    }
    if (v->type == T_UINT) {
        unsigned long x;
        memcpy(&x, &(v->v), sizeof(unsigned long));
        return (long)x;
    }
    if (v->type == T_BOOL)
        return (long)(v->v);
    return 0;
}

// binary ops
Value *binary_op(Value *a, MethodType op, Value *b) {
    if (a->method_table && a->method_table[TMethodBinop]) {
        Value *res = ((trinary_method)a->method_table[op])(a, vint(op), b);
        if (res != NULL)
            return res;
    }
    if (BMethodDefault == op) {
        if (is_truthy(a)) {
            return val_retain(a);
        } else {
            return val_retain(b);
        }
    } else if (BMethodOr == op) {
        int res = is_truthy(a) || is_truthy(b);
        return vbool(res);
    } else if (BMethodAnd == op) {
        int res = is_truthy(a) && is_truthy(b);
        return vbool(res);
    } else if (is_numeric(a) && is_numeric(b)) {
        if (a->type == T_UINT || b->type == T_UINT)
        // treat both numbers as unsigned.
        {
            unsigned long ia = to_uint(a), ib = to_uint(b);
            if (op == BMethodAdd)
                return vuint(ia + ib);
            if (op == BMethodSub)
                return vuint(ia - ib);
            if (op == BMethodMul)
                return vuint(ia * ib);
            if (op == BMethodDiv)
                return vuint(ia / ib);
            if (op == BMethodLess)
                return vbool(ia < ib);
            if (op == BMethodGreat)
                return vbool(ia > ib);
            if (op == BMethodLE)
                return vbool(ia <= ib);
            if (op == BMethodGE)
                return vbool(ia >= ib);
            if (op == BMethodEq)
                return vbool(ia == ib);
            if (op == BMethodNe)
                return vbool(ia != ib);
            if (op == BMethodLShift)
                return vuint(ia << ib);
            if (op == BMethodRShift)
                return vuint(ia >> ib);
            if (op == BMethodMod)
                return vuint(ia % ib);
            return vnull();
        }
        // numeric arithmetic
        else if (a->type == T_FLOAT || b->type == T_FLOAT) {
            double ra = to_double(a), rb = to_double(b);
            if (op == BMethodAdd)
                return vfloat(ra + rb);
            if (op == BMethodSub)
                return vfloat(ra - rb);
            if (op == BMethodMul)
                return vfloat(ra * rb);
            if (op == BMethodDiv)
                return vfloat(ra / rb);
            if (op == BMethodLess)
                return vbool(ra < rb);
            if (op == BMethodGreat)
                return vbool(ra > rb);
            if (op == BMethodLE)
                return vbool(ra <= rb);
            if (op == BMethodGE)
                return vbool(ra >= rb);
            if (op == BMethodEq)
                return vbool(ra == rb);
            if (op == BMethodNe)
                return vbool(ra != rb);
            return vnull();
        } else {
            long ia = to_int(a), ib = to_int(b);
            if (op == BMethodAdd)
                return vint(ia + ib);
            if (op == BMethodSub)
                return vint(ia - ib);
            if (op == BMethodMul)
                return vint(ia * ib);
            if (op == BMethodDiv)
                return vfloat((double)ia / (double)ib);
            if (op == BMethodLess)
                return vbool(ia < ib);
            if (op == BMethodGreat)
                return vbool(ia > ib);
            if (op == BMethodLE)
                return vbool(ia <= ib);
            if (op == BMethodGE)
                return vbool(ia >= ib);
            if (op == BMethodEq)
                return vbool(ia == ib);
            if (op == BMethodNe)
                return vbool(ia != ib);
            if (op == BMethodLShift)
                return vint(ia << ib);
            if (op == BMethodRShift)
                return vint(ia >> ib);
            if (op == BMethodMod)
                return vint(ia % ib);
            return vnull();
        }
    }
    if (strcmp(GET_TYPENAME(a), "list") == 0 &&
        strcmp(GET_TYPENAME(b), "list") == 0) {
        if (!(op == BMethodGreat || op == BMethodLess || op == BMethodEq ||
              op == BMethodNe || op == BMethodGE || op == BMethodLE))
            return vnull();
        LinkedList *ll_a = GET_OPAQUE(a), *ll_b = GET_OPAQUE(b);
        int res = 0; // -1 if less, 0 if equal, 1 if greater than
        Value **list_a = ll_to_iter(ll_a);
        Value **list_b = ll_to_iter(ll_b);

        // Find last index (essentianlly the length)
        size_t last_a = 0, last_b = 0;
        for (; list_a[last_a]; ++last_a)
            ;
        for (; list_b[last_b]; ++last_b)
            ;

        // Compare the two lists
        // Compare by length
        if (last_a > last_b) {
            res = 1;
            goto end;
        }
        if (last_a < last_b) {
            res = -1;
            goto end;
        }

        // Compare by items
        if (op == BMethodEq) {
            res = 0;
            for (size_t index = 0; index < last_a; ++index) {
                Value *truth = binary_op(list_a[index], op, list_b[index]);
                if (!is_truthy(truth)) {
                    res = 1;
                    val_release(truth);
                    break;
                }
                val_release(truth);
            }
            goto end;
        } else if (op == BMethodNe) {
            res = 1;
            for (size_t index = 0; index < last_a; ++index) {
                Value *truth = binary_op(list_a[index], op, list_b[index]);
                if (!is_truthy(truth)) {
                    res = 0;
                    val_release(truth);
                    break;
                }
                val_release(truth);
            }
            goto end;
        } else {
            for (size_t index = 0; index < last_a; ++index) {
                if (!is_numeric(list_a[index]) || !is_numeric(list_b[index])) {
                    char *item_repr = as_c_string_repr(
                        !is_numeric(list_a[index]) ? list_a[index]
                                                   : list_b[index]);
                    Value *msg = vtagged_error(
                        E_TYPE_ERROR,
                        "Item %s is not numeric but was used in list "
                        "numerical comparison!",
                        item_repr);
                    mila_free(item_repr);
                    // Clean up
                    for (size_t i_a = 0; list_a[i_a]; ++i_a)
                        val_release(list_a[i_a]);
                    for (size_t i_b = 0; list_b[i_b]; ++i_b)
                        val_release(list_b[i_b]);
                    mila_free(list_a);
                    mila_free(list_b);
                    return msg;
                }
                double d_a = to_double(list_a[index]);
                double d_b = to_double(list_b[index]);
                if (d_a > d_b) {
                    res = 1;
                    break;
                }
                if (d_a < d_b) {
                    res = -1;
                    break;
                }
            }
        }

    end:

        // Clean up
        for (size_t i_a = 0; list_a[i_a]; ++i_a)
            val_release(list_a[i_a]);
        for (size_t i_b = 0; list_b[i_b]; ++i_b)
            val_release(list_b[i_b]);
        mila_free(list_a);
        mila_free(list_b);

        switch (op) {
        case BMethodLess:
            return res == -1 ? vbool(1) : vbool(0);
        case BMethodGreat:
            return res == 1 ? vbool(1) : vbool(0);
        case BMethodLE:
            return res == -1 || res == 0 ? vbool(1) : vbool(0);
        case BMethodGE:
            return res == 1 || res == 0 ? vbool(1) : vbool(0);
        case BMethodEq:
            return res == 0 ? vbool(1) : vbool(0);
        case BMethodNe:
            return res != 0 ? vbool(1) : vbool(0);
        default:
            return vbool(0);
        }
    } else if (BMethodEq == op) {
        if (!a || !b)
            return vbool(0);
        if (a->type == T_STRING && b->type == T_STRING)
            return vbool(strcmp(GET_STRING(a), GET_STRING(b)) == 0);
        else if (a->type == T_NONE || a->type == T_NULL || b->type == T_NONE ||
                 b->type == T_NULL)
            return vbool(a->type == b->type);
        else if (a->type == T_OPAQUE && b->type == T_OPAQUE)
            return vbool(GET_OPAQUE(a) == GET_OPAQUE(b));
        else if (a->type == T_OPAQUE && b->type == T_INT)
            return vbool(GET_OPAQUE(a) == (void *)GET_INTEGER(b));
        else if (a->type == T_OPAQUE && b->type == T_UINT)
            return vbool(GET_OPAQUE(a) == (void *)GET_UINTEGER(b));
        else if (b->type == T_OPAQUE && a->type == T_INT)
            return vbool(GET_OPAQUE(a) == (void *)GET_INTEGER(a));
        else if (b->type == T_OPAQUE && a->type == T_UINT)
            return vbool(GET_OPAQUE(b) == (void *)GET_UINTEGER(a));
        // fallback pointer equality (document this!!!)
        return vbool(a == b);
    } else if (BMethodNe == op) {
        Value *eq = binary_op(a, BMethodEq, b);
        eq->v = (void *)(eq->v ? 0L : 1L);
        return eq;
    }
    // string concatenation for '+'
    else if (op == BMethodAdd && a->type == T_STRING && b->type == T_STRING) {
        size_t la = strlen(GET_STRING(a)), lb = strlen(GET_STRING(b));
        char *buf = mila_malloc(la + lb + 1);
        memcpy(buf, GET_STRING(a), la);
        memcpy(buf + la, GET_STRING(b), lb);
        buf[la + lb] = 0;
        return vstring_take(buf);
    } else if (op == BMethodAdd && a->type == T_STRING) {
        size_t la = strlen(GET_STRING(a));
        char *stringyfied = as_c_string(b);
        if (stringyfied) {
            char *buf = mila_malloc(la + strlen(stringyfied) + 1);
            if (!buf)
                return vtagged_error(E_RUNTIME,
                                     "Failed to allocate for string concat! "
                                     "Size of %zu (\\0 included)",
                                     la + strlen(stringyfied) + 1);
            strcpy(buf, GET_STRING(a));
            strcat(buf, stringyfied);
            mila_free(stringyfied);
            return vstring_take(buf);
        }
        return vnull();
    } else if (op == BMethodAdd && b->type == T_STRING) {
        size_t la = strlen(GET_STRING(b));
        char *stringyfied = as_c_string(a);
        if (stringyfied) {
            char *buf = mila_malloc(la + strlen(stringyfied) + 1);
            if (!buf)
                return vtagged_error(E_RUNTIME,
                                     "Failed to allocate for string concat! "
                                     "Size of %zu (\\0 included)",
                                     la + strlen(stringyfied) + 1);
            strcpy(buf, stringyfied);
            strcat(buf, GET_STRING(b));
            mila_free(stringyfied);
            return vstring_take(buf);
        }
        return vnull();
    } else if (b->type == T_STRING && a->type == T_STRING &&
               op == BMethodGlob) {
        char *string, *pattern;
        string = GET_STRING(a);
        pattern = GET_STRING(b);
        if (match(pattern, string))
            return vbool(1);
        else
            return vbool(0);
    }
    if (a->type_name && strcmp(a->type_name, "dict") == 0) {
        return binary_op_objects(NULL, 1, a, op, b);
    }
    if (b->type_name && strcmp(b->type_name, "dict") == 0) {
        return binary_op_objects(NULL, 0, b, op, a);
    }
    return vnull();
}

Value *binary_op_objects(Env *env, char right, Value *a, MethodType op,
                         Value *b) {
    if (a->type_name && strcmp(a->type_name, "dict") != 0) {
        char *repr = as_c_string_repr(a);
        Value *err = vtagged_error(
            E_TYPE_ERROR,
            "%s\n of type %s does not support runtime overloading!", repr,
            GET_TYPENAME(a));
        mila_free(repr);
        return err;
    }
    const char *method = NULL;
    switch (op) {
    case BMethodAdd:
        method = right ? OVERLOAD_ADD : OVERLOAD_R_ADD;
        break;
    case BMethodSub:
        method = right ? OVERLOAD_SUB : OVERLOAD_R_SUB;
        break;
    case BMethodMul:
        method = right ? OVERLOAD_MUL : OVERLOAD_R_MUL;
        break;
    case BMethodDiv:
        method = right ? OVERLOAD_DIV : OVERLOAD_R_DIV;
        break;
    case BMethodMod:
        method = right ? OVERLOAD_MOD : OVERLOAD_R_MOD;
        break;
    case BMethodEq:
        method = right ? OVERLOAD_EQ : OVERLOAD_R_EQ;
        break;
    case BMethodNe:
        method = right ? OVERLOAD_NE : OVERLOAD_R_NE;
        break;
    case BMethodLess:
        method = right ? OVERLOAD_LE : OVERLOAD_R_LE;
        break;
    case BMethodGreat:
        method = right ? OVERLOAD_GE : OVERLOAD_R_GE;
        break;
    case BMethodLE:
        method = right ? OVERLOAD_LE : OVERLOAD_R_LE;
        break;
    case BMethodGE:
        method = right ? OVERLOAD_GE : OVERLOAD_R_GE;
        break;
    case BMethodLShift:
        method = right ? OVERLOAD_LSHIFT : OVERLOAD_R_LSHIFT;
        break;
    case BMethodRShift:
        method = right ? OVERLOAD_RSHIFT : OVERLOAD_R_RSHIFT;
        break;
    default:;
    }
    if (!method)
        return vnull();
    Value *fn = dict_get_str((Dict *)a->v, method);
    if (fn)
        return call_function_with(env, fn, val_retain(a), val_retain(b), NULL);
    return vnull();
}

// evaluate expression with precedence climbing
int precedence_of(MethodType op) {
    if (BMethodOr == op)
        return 1;
    if (BMethodAnd == op)
        return 2;
    if (BMethodDefault == op)
        return 3;
    if (BMethodEq == op || BMethodNe == op)
        return 4;
    if (BMethodLShift == op || BMethodRShift == op)
        return 5;
    if (BMethodLE == op || BMethodGE == op || BMethodLess == op ||
        BMethodGreat == op)
        return 6;
    if (BMethodAdd == op || BMethodSub == op)
        return 7;
    if (BMethodMod == op || BMethodMul == op || BMethodDiv == op)
        return 8;
    if (BMethodGlob == op)
        return 9;
    return 0;
}

MethodType parse_op(Src *s) {
    skip_ws(s);
    char a = src_peek(s);
    if (a == '\0')
        return -1;
    char b = s->src[s->pos + 1];
    if (a == '|' && b == '|') {
        s->pos += 2;
        return BMethodOr;
    }
    if (a == '&' && b == '&') {
        s->pos += 2;
        return BMethodAnd;
    }
    if (a == '=' && b == '=') {
        s->pos += 2;
        return BMethodEq;
    }
    if (a == '!' && b == '=') {
        s->pos += 2;
        return BMethodNe;
    }
    if (a == '<' && b == '=') {
        s->pos += 2;
        return BMethodLE;
    }
    if (a == '>' && b == '=') {
        s->pos += 2;
        return BMethodGE;
    }
    if (a == '>' && b == '>') {
        s->pos += 2;
        return BMethodRShift;
    }
    if (a == '<' && b == '<') {
        s->pos += 2;
        return BMethodLShift;
    }
    if (a == '?' && b == '?') {
        s->pos += 2;
        return BMethodDefault;
    }
    if (a == '=' && b == '>') {
        s->pos += 2;
        return BMethodGlob;
    }
    if (a == ':' && b == '?') {
        s->pos += 2;
        return BReadAttribute;
    }
    if (a == ':' && b == ':') {
        s->pos += 2;
        return BMethodCallNamespaceFunction;
    }
    // single-char ops
    s->pos++;
    switch (a) {
    case '+':
        return BMethodAdd;
    case '-':
        return BMethodSub;
    case '*':
        return BMethodMul;
    case '/':
        return BMethodDiv;
    case '%':
        return BMethodMod;
    case '<':
        return BMethodLess;
    case '>':
        return BMethodGreat;
    case ':':
        return BMethodCallMethod;
    }
    s->pos--;
    return MethodNone;
}

Value *handle_method_call(Src *s, Env *env, Value *obj) {
    Pos expr_pos = get_pos(s);
    size_t start = s->pos;
    char *method = parse_ident(s);
    if (!method) {
        val_release(obj);
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Expected identifier after ':'");
    }
    if (strcmp(GET_TYPENAME(obj), "dict") != 0) {
        char *str = as_c_string_repr(obj);
        Value *res = vtagged_error_pos(get_pos(s), E_TYPE_ERROR,
                                       "Object from a method call (for %s) was "
                                       "not a dictionary but was %s (%s)",
                                       method, GET_TYPENAME(obj), str);
        mila_free(method);
        val_release(obj);
        mila_free(str);
        return res;
    }
    if (src_peek(s) != '(') {
        val_release(obj);
        Value *res = vtagged_error_pos(
            get_pos(s), E_SYNTAX_ERROR,
            "Malformed method call! If you meant to access `%s` as an "
            "attribute, use indexing syntax: `[\"%s\"]`.",
            method, method);
        mila_free(method);
        return res;
    }
    Value *function = dict_get_str((Dict *)GET_OPAQUE(obj), method);
    if (!function) {
        val_release(obj);
        Value *res =
            vtagged_error_pos(get_pos(s), E_RUNTIME,
                              "Method %s does not exist in object", method);
        mila_free(method);
        return res;
    }
    if (GET_TYPE(function) != T_FUNCTION && GET_TYPE(function) != T_NATIVE) {
        val_release(obj);
        Value *res =
            vtagged_error_pos(get_pos(s), E_RUNTIME,
                              "Method function %s is not a callable!",
                              method);
        mila_free(method);
        return res;
    }
    // parse args
    src_get(s); // consume '('
    // parse comma separated expressions
    Value **args =
        mila_malloc(sizeof(Value *) * (GET_FUNCTION(function)->argc + 1));
    int cap = GET_FUNCTION(function)->argc + 1;
    args[0] = val_retain(obj);
    int argc = 1;
    skip_ws(s);

    // handle (value)(...) calls
    if (src_peek(s) != ')') {
        for (;;) {
            Value *a = eval_expr(s, env);
            if (IS_ERROR(a)) {
                for (int i = 0; i < GET_FUNCTION(function)->argc; i++)
                    val_release(args[i]);
                mila_free(args);
                return a;
            }
            if (argc >= cap) {
                args = realloc(args, sizeof(Value *) * (cap * 2));
            }
            args[argc++] = a;
            if (match_char(s, ','))
                continue;
            if (match_char(s, ')'))
                break;
            for (int i = 0; i < GET_FUNCTION(function)->argc; i++)
                val_release(args[i]);
            mila_free(args);
            int k = 1;
            while (k) {
                if (src_peek(s) == '(')
                    k++;
                if (src_peek(s) == ')')
                    k--;
                s->pos++;
            }
            size_t end = s->pos;
            int len = end - start + 1;
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Expected a comma or closing "
                                     "parenthesis!\nAt call `%.*s`",
                                     len, s->src + start);
        }
    } else {
        // empty
        src_get(s); // consume ')'
    }
    // callp
    Value *res = call_function(function, env, argc, args);
    for (int i = 0; i < argc; i++)
        val_release(args[i]);
    mila_free(args);
    val_release(obj);
    if (IS_ERROR(res) && !IS_FATAL(res)) {
        char *error = NULL;
        ErrorType type = E_NO_ERROR;
        if (IS_ERROR_TAGGED(res)) {
            char *text = NULL;
            if (GET_TYPE(function) == T_FUNCTION) {
                malloc_sprintf(&error,
                               "Error calling method '%s' (defined "
                               "in line %zu)\nError in method was in "
                               "line %zu column %zu\n%s",
                               method, GET_FUNCTION(function)->line,
                               GET_TAGGED_ERROR(res)->pos.line,
                               GET_TAGGED_ERROR(res)->pos.column,
                               text = indent(GET_ERROR_MESSAGE(res), 2));
                mila_free(text);
                type = GET_TAGGED_ERROR(res)->type;
            } else {
                malloc_sprintf(&error,
                               "Error calling method '%s' (native at %p) at "
                               "line %zu col %zu\n%s",
                               method, GET_NATIVE(function)->fn, expr_pos.line,
                               expr_pos.column,
                               text = indent(GET_ERROR_MESSAGE(res), 2));
                mila_free(text);
                type = GET_TAGGED_ERROR(res)->type;
            }
        } else {
            char *text = NULL;
            if (GET_TYPE(function) == T_FUNCTION)
                malloc_sprintf(&error,
                               "Error calling method '%s' (defined in "
                               "line %zu) in line %zu column %zu\n%s",
                               method, GET_FUNCTION(function)->line,
                               expr_pos.line, expr_pos.column,
                               text = indent(GET_ERROR_MESSAGE(res), 2));
            else
                malloc_sprintf(&error,
                               "Error calling method '%s' (native at "
                               " %zu) in line %zu column %zu\n%s",
                               method, GET_NATIVE(function)->fn, expr_pos.line,
                               expr_pos.column,
                               text = indent(GET_ERROR_MESSAGE(res), 2));
            mila_free(text);
        }
        int return_code = 0;
        if (type != E_NO_ERROR) {
            return_code = GET_TAGGED_ERROR(res)->return_code;
        }
        val_release(res);
        Value *res;
        if (type == E_NO_ERROR)
            res = verror("%s", error);
        else
            res = vtagged_coded_error(type, return_code, "%s", error);
        mila_free(error);
        mila_free(method);
        return res;
    }

    mila_free(method);

    if (src_peek(s) == ':') {
        src_get(s);
        if (src_peek(s) == '?') {
            src_get(s);
            obj = res;
            return handle_attribute_read(s, env, obj);
        } else if (src_peek(s) == ':') {
            src_get(s);
            obj = res;
            return handle_namespaced_call(s, env, obj);
        }
        obj = res;
        return handle_method_call(s, env, obj);
    }
    return res;
}

Value *handle_namespaced_call(Src *s, Env *env, Value *obj) {
    Pos expr_pos = get_pos(s);
    size_t start = s->pos;
    char *namespaced_function = parse_ident(s);
    if (!namespaced_function) {
        val_release(obj);
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Expected identifier after ':'");
    }
    if (strcmp(GET_TYPENAME(obj), "dict") != 0) {
        char *str = as_c_string_repr(obj);
        Value *res = vtagged_error_pos(
            get_pos(s), E_TYPE_ERROR,
            "Object from a namespaced function call (for %s) was not a "
            "dictionary but was %s (%s)",
            namespaced_function, GET_TYPENAME(obj), str);
        mila_free(namespaced_function);
        val_release(obj);
        mila_free(str);
        return res;
    }
    Value *function =
        dict_get_str((Dict *)GET_OPAQUE(obj), namespaced_function);
    if (src_peek(s) != '(') {
        val_release(obj);
        Value *res = vtagged_error_pos(
            get_pos(s), E_SYNTAX_ERROR,
            "Malformed namespaced function call! If you meant to access `%s` "
            "as an attribute, use the indexing syntax: `[\"%s\"]`",
            namespaced_function, namespaced_function);
        mila_free(namespaced_function);
        return res;
    }
    if (!function) {
        val_release(obj);
        Value *res =
            vtagged_error_pos(get_pos(s), E_RUNTIME,
                              "Namespaced function %s does not exist in object",
                              namespaced_function);
        mila_free(namespaced_function);
        return res;
    }
    if (GET_TYPE(function) != T_FUNCTION && GET_TYPE(function) != T_NATIVE) {
        val_release(obj);
        Value *res =
            vtagged_error_pos(get_pos(s), E_RUNTIME,
                              "Namespaced function %s is not a callable!",
                              namespaced_function);
        mila_free(namespaced_function);
        return res;
    }
    // parse args
    src_get(s); // consume '('
    // parse comma separated expressions
    Value **args =
        mila_malloc(sizeof(Value *) * (GET_FUNCTION(function)->argc));
    int cap = GET_FUNCTION(function)->argc;
    int argc = 0;
    skip_ws(s);

    // handle (value)(...) calls
    if (src_peek(s) != ')') {
        for (;;) {
            Value *a = eval_expr(s, env);
            if (IS_ERROR(a)) {
                for (int i = 0; i < argc; i++)
                    val_release(args[i]);
                mila_free(args);
                return a;
            }
            if (argc >= cap) {
                args = realloc(args, sizeof(Value *) * (cap * 2));
            }
            args[argc++] = a;
            if (match_char(s, ','))
                continue;
            if (match_char(s, ')'))
                break;
            for (int i = 0; i < argc; i++)
                val_release(args[i]);
            mila_free(args);
            int k = 1;
            while (k) {
                if (src_peek(s) == '(')
                    k++;
                if (src_peek(s) == ')')
                    k--;
                s->pos++;
            }
            size_t end = s->pos;
            int len = end - start + 1;
            return vtagged_error(E_SYNTAX_ERROR,
                                 "Expected a comma or closing "
                                 "parenthesis!\nAt call `%.*s`",
                                 len, s->src + start);
        }
    } else if (src_peek(s) == ')') {
        // empty
        src_get(s); // consume ')'
    }
    // callp
    Value *res = call_function(function, env, argc, args);
    for (int i = 0; i < argc; i++)
        val_release(args[i]);
    mila_free(args);
    val_release(obj);

    if (IS_ERROR(res) && !IS_FATAL(res)) {
        char *error = NULL;
        ErrorType type = E_NO_ERROR;
        if (IS_ERROR_TAGGED(res)) {
            char *text = NULL;
            if (GET_TYPE(function) == T_FUNCTION) {
                malloc_sprintf(
                    &error,
                    "Error calling namespaced function '%s' (defined "
                    "in line %zu)\nError in namespaced function was in "
                    "line %zu column %zu\n%s",
                    namespaced_function, GET_FUNCTION(function)->line,
                    GET_TAGGED_ERROR(res)->pos.line,
                    GET_TAGGED_ERROR(res)->pos.column,
                    text = indent(GET_ERROR_MESSAGE(res), 2));
                mila_free(text);
                type = GET_TAGGED_ERROR(res)->type;
            } else {
                malloc_sprintf(&error,
                               "Error calling namespaced function '%s' (native "
                               "at %p) at line %zu col %zu\n%s",
                               namespaced_function, GET_NATIVE(function)->fn,
                               expr_pos.line, expr_pos.column,
                               text = indent(GET_ERROR_MESSAGE(res), 2));
                mila_free(text);
                type = GET_TAGGED_ERROR(res)->type;
            }
        } else {
            char *text = NULL;
            if (GET_TYPE(function) == T_FUNCTION)
                malloc_sprintf(
                    &error,
                    "Error calling namespaced function '%s' (defined in "
                    "line %zu) in line %zu column %zu\n%s",
                    namespaced_function, GET_FUNCTION(function)->line,
                    expr_pos.line, expr_pos.column,
                    text = indent(GET_ERROR_MESSAGE(res), 2));
            else
                malloc_sprintf(
                    &error,
                    "Error calling namespaced function '%s' (native at "
                    " %zu) in line %zu column %zu\n%s",
                    namespaced_function, GET_NATIVE(function)->fn,
                    expr_pos.line, expr_pos.column,
                    text = indent(GET_ERROR_MESSAGE(res), 2));
            mila_free(text);
        }
        int return_code = 0;
        if (type != E_NO_ERROR) {
            return_code = GET_TAGGED_ERROR(res)->return_code;
        }
        val_release(res);
        Value *res;
        if (type == E_NO_ERROR)
            res = verror("%s", error);
        else
            res = vtagged_coded_error(type, return_code, "%s", error);
        mila_free(error);
        mila_free(namespaced_function);
        return res;
    }

    mila_free(namespaced_function);
    if (src_peek(s) == ':') {
        src_get(s);
        if (src_peek(s) == '?') {
            src_get(s);
            obj = res;
            return handle_attribute_read(s, env, obj);
        } else if (src_peek(s) == ':') {
            src_get(s);
            obj = res;
            return handle_namespaced_call(s, env, obj);
        }
        obj = res;
        return handle_method_call(s, env, obj);
    }
    return res;
}

Value *handle_attribute_read(Src *s, Env *env, Value *obj) {
    char *attribute = parse_ident(s);
    if (!attribute) {
        val_release(obj);
        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                 "Expected identifier after '?'");
    }
    if (strcmp(GET_TYPENAME(obj), "dict") != 0) {
        char *str = as_c_string_repr(obj);
        Value *res = vtagged_error_pos(
            get_pos(s), E_TYPE_ERROR,
            "Object from an attribute read (for %s) was not a "
            "dictionary but was %s (%s)",
            attribute, GET_TYPENAME(obj), str);
        mila_free(attribute);
        val_release(obj);
        mila_free(str);
        return res;
    }
    Value *attribute_value =
        dict_get_str((Dict *)GET_OPAQUE(obj), attribute);
    if (!attribute_value) {
        val_release(obj);
        Value *res =
            vtagged_error_pos(get_pos(s), E_RUNTIME,
                              "Attribute %s does not exist in object",
                              attribute);
        mila_free(attribute);
        return res;
    }
    val_retain(attribute_value);
    val_release(obj);
    mila_free(attribute);
    if (src_peek(s) == ':') {
        src_get(s);
        if (src_peek(s) == '?') {
            src_get(s);
            obj = attribute_value;
            return handle_attribute_read(s, env, obj);
        } else if (src_peek(s) == ':') {
            src_get(s);
            obj = attribute_value;
            return handle_namespaced_call(s, env, obj);
        }
        obj = attribute_value;
        return handle_method_call(s, env, obj);
    }
    return attribute_value;
}

Value *eval_expr_prec(Src *s, Env *env, int min_prec) {
    skip_ws(s);
    Value *lhs = eval_primary(s, env);
    if (!lhs)
        return vnull();
    if (IS_ERROR(lhs))
        return lhs;
    for (;;) {
        int saved_pos = s->pos;
        MethodType op = parse_op(s);
        if (op == MethodNone) {
            s->pos = saved_pos;
            return lhs;
        } else if (op == BMethodCallMethod) {
            return handle_method_call(s, env, lhs);
        } else if (op == BMethodCallNamespaceFunction) {
            return handle_namespaced_call(s, env, lhs);
        } else if (op == BReadAttribute) {
            return handle_attribute_read(s, env, lhs);
        }
        int prec = precedence_of(op);
        if (prec < min_prec) {
            s->pos = saved_pos;
            break;
        }
        // handle right associativity? none needed
        int next_min = prec + 1;

        // Logical operators must not evaluate an unnecessary RHS.
        if ((op == BMethodAnd && !is_truthy(lhs)) ||
            (op == BMethodOr && is_truthy(lhs))) {
            const char *err = skip_parse_expr_prec(s, next_min);
            if (err) {
                val_release(lhs);
                return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                         "%s", (char *)err);
            }

            int result = (op == BMethodOr);
            val_release(lhs);
            lhs = vbool(result);
            continue;
        }

        Value *rhs = eval_expr_prec(s, env, next_min);
        if (IS_ERROR(rhs)) {
            val_release(lhs);
            return rhs;
        }
        Value *newlhs = binary_op(lhs, op, rhs);
        val_release(lhs);
        val_release(rhs);
        lhs = newlhs;
    }
    return lhs;
}

Value *eval_expr(Src *s, Env *env) { return eval_expr_prec(s, env, 1); }

const char *clean_elif_chain(Src *s) {
    const char *tmp = ERR_SUCCESS;
    while (is_keyword_at(s, "elif")) {
        s->pos += strlen("elif");
        if (match_char(s, '('))
            if ((tmp = skip_parse_expr(s)))
                return tmp;
        match_char(s, ')');
        if (match_char(s, '{')) {
            s->pos--;
            if ((tmp = skip_parse_block(s)))
                return tmp;
        }
    }
    if (is_keyword_at(s, "else")) {
        s->pos += strlen("else");
        if (match_char(s, '{')) {
            s->pos--;
            if ((tmp = skip_parse_block(s)))
                return tmp;
        }
    }
    return tmp;
}

Value *eval_statement(Src *s, Env *env) {
    if (is_keyword_at(s, "set")) {
        s->pos += strlen("set");
        char *id = parse_ident(s);
        if (!id)
            return vtagged_error_pos(
                get_pos(s), E_SYNTAX_ERROR,
                "Invalid set statement. Expected a name.\nIf you have set a "
                "variable with the name `set`,\nusing it in contexts where we "
                "expect `set` to be the set statement can cause problems,\nuse "
                "`(set)` to make it clear");
        Value *v = NULL;
        MethodType mt = MethodNone;
        skip_ws(s);
#ifdef MILA_DEBUG
        printf("  ?? Setting %s\n", id);
#endif
        // Check if this is a subscripted assignment
        if (src_peek(s) == '[') {
            // Handle nested subscripts: set a[x][y][z] = value
            Value *obj = env_get(env, id);

            if (!obj) {
                Value *ret = vtagged_error_pos(
                    get_pos(s), E_TYPE_ERROR,
                    "%s cannot be subscripted as it is not defined", id);
                mila_free(id);
                return ret;
            }

            val_retain(obj);

            // Collect all subscript indices
            Value **indices = NULL;
            int num_indices = 0;
#ifdef MILA_DEBUG
            char *_debug_buffer = NULL;
            malloc_sprintf(&_debug_buffer, "  ?? Specifically: %s", id);
#endif
            while (src_peek(s) == '[') {
                Value *index = parse_subscript(s, env);
                indices =
                    mila_realloc(indices, sizeof(Value *) * (num_indices + 1));
                indices[num_indices++] = index;
#ifdef MILA_DEBUG
                malloc_sprintf(&_debug_buffer, "[");
                char *_tmp = as_c_string_repr(index);
                malloc_sprintf(&_debug_buffer, "%s", _tmp);
                mila_free(_tmp);
                malloc_sprintf(&_debug_buffer, "]");
#endif
            }
#ifdef MILA_DEBUG
            printf("%s\n", _debug_buffer);
            mila_free(_debug_buffer);
#endif
            src_get(s); // get closing ']'
            skip_ws(s);

            // Parse the assignment or statement
            switch (src_peek(s)) {
            case '+':
                mt = BMethodAdd;
                break;
            case '-':
                mt = BMethodSub;
                break;
            case '*':
                mt = BMethodMul;
                break;
            case '/':
                mt = BMethodDiv;
                break;
            case '%':
                mt = BMethodMod;
                break;
            }
            if (mt != MethodNone)
                s->pos++;

            if (__builtin_expect(!!match_char(s, '='), 1)) {
                v = eval_expr(s, env);

                if (mt != MethodNone) {
                    // Traverse to the parent object (all but the last index)
                    Value *parent = obj;
                    for (int i = 0; i < num_indices - 1; i++) {
                        if (parent->method_table &&
                            parent->method_table[BMethodGetItem]) {
                            Value *res =
                                ((binary_method)
                                     parent->method_table[BMethodGetItem])(
                                    parent, indices[i]);
                            // val_release(parent);
                            parent = res;

                            if (!parent) {
                                Value *ret = vtagged_error_pos(
                                    get_pos(s), E_RUNTIME,
                                    "cannot be subscripted at level %d", i + 1);
                                for (int j = 0; j < num_indices; j++)
                                    val_release(indices[j]);
                                mila_free(indices);
                                val_release(obj);
                                val_release(v);
                                mila_free(id);
                                return ret;
                            }
                        } else {
                            Value *ret =
                                vtagged_error_pos(get_pos(s), E_TYPE_ERROR,
                                                  "Type %s does not support "
                                                  "subscripting at level %d!",
                                                  GET_TYPENAME(parent), i + 1);
                            for (int j = 0; j < num_indices; j++)
                                val_release(indices[j]);
                            mila_free(indices);
                            val_release(obj);
                            val_release(parent);
                            val_release(v);
                            mila_free(id);
                            return ret;
                        }
                    }

                    // Set the final item using the last index
                    Value *last_index = indices[num_indices - 1];
                    if (parent->method_table &&
                        parent->method_table[TMethodSetItem]) {
                        Value *inplace =
                            ((binary_method)
                                 parent->method_table[BMethodGetItem])(
                                parent, val_retain(last_index));
                        val_release(obj);
                        Value *result = binary_op(inplace, mt, v);
                        ((trinary_method)parent->method_table[TMethodSetItem])(
                            parent, last_index, result);
                        for (int i = 0; i < num_indices; i++)
                            val_release(indices[i]);
                        val_release(last_index);
                        mila_free(indices);
                        val_release(v);
                        mila_free(id);
                        match_char(s, ';');
                        return result;
                    } else {
                        Value *ret = vtagged_error_pos(
                            get_pos(s), E_TYPE_ERROR,
                            "Type %s does not support item assignment!",
                            GET_TYPENAME(parent));
                        for (int i = 0; i < num_indices; i++)
                            val_release(indices[i]);
                        mila_free(indices);
                        val_release(obj);
                        val_release(parent);
                        val_release(v);
                        mila_free(id);
                        return ret;
                    }
                }
            } else if (match_char(s, '=')) {
                v = eval_expr(s, env);
                match_char(s, ';');
            } else if (match_char(s, ':')) {
                v = eval_statement(s, env);
            } else {
                for (int i = 0; i < num_indices; i++)
                    val_release(indices[i]);
                mila_free(indices);
                val_release(obj);
                mila_free(id);
                return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                         "Expected = or : after subscripts!");
            }

            if (v && v->type == T_RETURN) {
                Value *tmp = v;
                v = (Value *)tmp->v;
                val_release(tmp);
            }

            // Traverse to the parent object (all but the last index)
            Value *parent = obj;
            for (int i = 0; i < num_indices - 1; i++) {
                if (parent->method_table &&
                    parent->method_table[BMethodGetItem]) {
                    Value *res =
                        ((binary_method)parent->method_table[BMethodGetItem])(
                            parent, indices[i]);
                    // val_release(parent);
                    parent = res;

                    if (!parent) {
                        Value *ret = vtagged_error_pos(
                            get_pos(s), E_RUNTIME,
                            "cannot be subscripted at level %d", i + 1);
                        for (int j = 0; j < num_indices; j++)
                            val_release(indices[j]);
                        mila_free(indices);
                        val_release(obj);
                        val_release(v);
                        mila_free(id);
                        return ret;
                    }
                } else {
                    Value *ret = vtagged_error_pos(
                        get_pos(s), E_TYPE_ERROR,
                        "Type %s does not support subscripting at level %d!",
                        GET_TYPENAME(parent), i + 1);
                    for (int j = 0; j < num_indices; j++)
                        val_release(indices[j]);
                    mila_free(indices);
                    val_release(obj);
                    val_release(parent);
                    val_release(v);
                    mila_free(id);
                    return ret;
                }
            }

            // Set the final item using the last index
            Value *last_index = indices[num_indices - 1];
            if (parent->method_table && parent->method_table[TMethodSetItem]) {
                Value *res =
                    ((trinary_method)parent->method_table[TMethodSetItem])(
                        parent, last_index, v);

                for (int i = 0; i < num_indices; i++)
                    val_release(indices[i]);
                mila_free(indices);
                val_release(obj);
                // val_release(parent);
                val_release(v);
                mila_free(id);
                return val_retain(res);
            } else {
                Value *ret = vtagged_error_pos(
                    get_pos(s), E_TYPE_ERROR,
                    "Type %s does not support item assignment!",
                    GET_TYPENAME(parent));

                for (int i = 0; i < num_indices; i++)
                    val_release(indices[i]);
                mila_free(indices);
                val_release(obj);
                val_release(parent);
                val_release(v);
                mila_free(id);
                return ret;
            }
        }

        switch (src_peek(s)) {
        case '+':
            mt = BMethodAdd;
            break;
        case '-':
            mt = BMethodSub;
            break;
        case '*':
            mt = BMethodMul;
            break;
        case '/':
            mt = BMethodDiv;
            break;
        case '%':
            mt = BMethodMod;
            break;
        }
        if (mt != MethodNone)
            s->pos++;
        if (match_char(s, '=')) {
            v = eval_expr(s, env);
            Value *res = v;
            if (mt != MethodNone) {
                Value *inplace = env_get(env, id);
                if (!inplace) {
                    Value *err =
                        vtagged_error_pos(get_pos(s), E_RUNTIME,
                                          "Variable %s doesnt exist and yet "
                                          "inplace operator was used!",
                                          id);
                    mila_free(id);
                    val_release(v);
                    return err;
                }
                if (env_set(env, id, res = binary_op(inplace, mt, v))) {
                    val_release(v);
                    return vtagged_error_pos(
                        get_pos(s), E_CONST_ERROR,
                        "Tried to set a constant value: '%s'", id);
                }
                val_release(v);
            } else {
                if (env_set(env, id, v)) {
                    val_release(v);
                    return vtagged_error_pos(
                        get_pos(s), E_CONST_ERROR,
                        "Tried to set a constant value: '%s'", id);
                }
            }
            if (!env_get_type(env, id))
                env_set_type(env, id, "any");
            mila_free(id);
            match_char(s, ';');
            return res;
        } else {
            Value *res =
                vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                  "Expected a proper set statement! For `%s`, "
                                  "its missing the assignment part.",
                                  id);
            mila_free(id);
            return res;
        }
        abort(); // UNREACHABLE
    }
    if (is_keyword_at(s, "var")) {
        s->pos += strlen("var");
        char *id = parse_ident(s);
        char *type_string = NULL;
        // check for type hints
        if (match_char(s, ':')) {
            skip_ws(s);
            Value *type = parse_string(s);
            type_string = mila_strdup(GET_STRING(type));
            val_release(type);
        }
        if (!id)
            return vtagged_error_pos(
                get_pos(s), E_SYNTAX_ERROR,
                "Invalid var statement. Expected a name.\nIf you have set a "
                "variable with the name `var`,\nusing it in contexts where we "
                "expect `var` to be the var statement can cause problems,\nuse "
                "`(var)` to make it clear");
#ifdef MILA_DEBUG
        printf("  ?? Assigning %s\n", id);
#endif
        if (match_char(s, ';')) {
            // declare none
            Value *r = vnone();
            if (env_set_local_raw(env, id, r)) {
                Value *res =
                    vtagged_error_pos(get_pos(s), E_CONST_ERROR,
                                      "Tried to set constant value: '%s'", id);
                mila_free(id);
                val_release(r);
                return res;
            }
            mila_free(id);
            return vnull();
        }
        Value *v = NULL;
        if (match_char(s, '=')) {
            v = eval_expr(s, env);
            match_char(s, ';');
        } else {
            Value *res;
            res = vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                    "Expected a proper var statement! For "
                                    "`%s`, its missing the assignment part.",
                                    id);
            mila_free(type_string);
            mila_free(id);
            return res;
        }

        if (v && v->type == T_RETURN) {
            Value *tmp = v;
            v = (Value *)tmp->v;
            val_release(tmp);
        } else if (v && v->type == T_FUNCTION && !GET_FUNCTION(v)->name) {
            GET_FUNCTION(v)->name = mila_strdup(id);
        }

        if (env_set_local(env, id, v)) {
            Value *res =
                vtagged_error_pos(get_pos(s), E_CONST_ERROR,
                                  "Tried to set constant value '%s'", id);
            val_release(v);
            mila_free(id);
            return res;
        }
        env_set_local_type(env, id, type_string ? type_string : "any");
        if (type_string)
            mila_free(type_string);
        mila_free(id);
        return v;
    }
    if (is_keyword_at(s, "const")) {
        s->pos += strlen("const");
        char *id = parse_ident(s);
        char *type_string = NULL;
        // check for type hints
        if (match_char(s, ':')) {
            skip_ws(s);
            Value *type = parse_string(s);
            type_string = mila_strdup(GET_STRING(type));
            val_release(type); // ignore for now
        }
        if (!id)
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Invalid const statement.");
#ifdef MILA_DEBUG
        printf("  ?? Assigning %s\n", id);
#endif
        if (match_char(s, ';')) {
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Constant statement must have a value!");
        }
        Value *v = NULL;
        if (match_char(s, '=')) {
            v = eval_expr(s, env);
            match_char(s, ';');
        } else if (match_char(s, ':')) {
            v = eval_statement(s, env);
        } else {
            mila_free(id);
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Expected a proper const statement!");
        }

        if (v && v->type == T_RETURN) {
            Value *tmp = v;
            v = (Value *)tmp->v;
            val_release(tmp);
        } else if (v && v->type == T_FUNCTION && !GET_FUNCTION(v)->name) {
            GET_FUNCTION(v)->name = mila_strdup(id);
        }

        if (env_set_local_const(env, id, v)) {
            mila_free(type_string);
            Value *res =
                vtagged_error_pos(get_pos(s), E_CONST_ERROR,
                                  "Tried to set constant value '%s'", id);
            mila_free(id);
            val_release(v);
            return res;
        }
        env_set_local_type(env, id, type_string ? type_string : "any");
        if (type_string)
            mila_free(type_string);
        mila_free(id);
        return v;
    }
    if (is_keyword_at(s, "contextual")) {
        s->pos += strlen("contextual");
        char *id = parse_ident(s);
        if (!id)
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Invalid contextual statement.");
        Value *a = env_get(env, id);
        if (!a) {
            Value *res = vtagged_error_pos(
                get_pos(s), E_RUNTIME,
                "Variable `%s` cannot become contextual as it doesnt exist!",
                id);
            mila_free(id);
            return res;
        }
        if (is_keyword_at(s, "as")) {
            s->pos += 2;
            char *alias = parse_ident(s);
            if (!alias) {
                Value *res = vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Aliased contextual `%s` is incomplete", id);
                mila_free(id);
                return res;
            }
            mila_free(id);
            id = alias;
        }
        env_set_raw_contextual(env, id, a);
        mila_free(id);
        match_char(s, ';');
        return vnull();
    }
    if (is_keyword_at(s, "sync")) {
        s->pos += strlen("sync");
        char *id = parse_ident(s);
        if (!id)
            return vtagged_error_pos(get_pos(s), E_RUNTIME,
                                     "Invalid sync statement.");
        Value *a = env_get(env, id);
        if (!a) {
            Value *res = vtagged_error_pos(
                get_pos(s), E_RUNTIME,
                "Variable `%s` cannot be synced as it doesnt exist!", id);
            mila_free(id);
            return res;
        }
        Value *val = NULL;
        if (match_char(s, '=')) {
            val = eval_expr(s, env);
            match_char(s, ';');
        }
#ifdef ML_USE_REF_UINT
        unsigned int
#else
        unsigned short
#endif
            refcount = a->refcount;
        val_kill_incomplete(a);
        memcpy(a, val, sizeof(Value));
        a->refcount = refcount;
        size_t size = sizeof(void *);
        if (GET_TYPE(val) == T_TAGGED_ERROR) {
            size = sizeof(TaggedError);
        }
        memcpy(a->v, val->v, size);
        val->v = NULL;
        val_release(val);
        mila_free(id);
        return vnull();
    }
    if (is_keyword_at(s, "forget")) {
        s->pos += strlen("forget");
        skip_ws(s);
        if (src_peek(s) == '[') {
            char **names = parse_context_list(s);
            for (int i = 0; names[i]; ++i) {
                // env_set_local_raw_contextual(env, names[i], NULL);
                env_remove_contextual(env, names[i]);
                mila_free(names[i]);
            }
            mila_free(names);
            return vnull();
        }
        char *id = parse_ident(s);

        val_release(env_get(env, id));
        env_remove(env, id);

        mila_free(id);

        match_char(s, ';');
        return vnull();
    }
    if (is_keyword_at(s, "return")) {
        s->pos += strlen("return");
        Value *v = eval_expr(s, env);
        match_char(s, ';');
        // wrap as return value: create T_RETURN whose opaque pointer contains
        // the actual Value*
        Value *r = val_new(T_RETURN);
        r->v = (void *)v;
        return r;
    }
    if (is_keyword_at(s, "alias")) {
        s->pos += strlen("alias");
        char *from = parse_ident(s);
        match_char(s, ':');
        Value *to = eval_expr(s, env);
        env_set_local(env, GET_STRING(to), env_get(env, from));
        val_release(to);
        mila_free(from);
        return vnull();
    }
    if (is_keyword_at(s, "if")) {
        s->pos += strlen("if");
        if (match_char(s, '(')) {
            Value *cond = eval_expr(s, env);
            if (IS_ERROR(cond))
                return cond;
            match_char(s, ')');
            int truth = is_truthy(cond);
            val_release(cond);
            if (truth) {
                Value *res = NULL;
                if (match_char(s, '{')) {
                    s->pos--;
                    res = eval_block_raw(s, env);
                }
                const char *syn_err = ERR_SUCCESS;
                if ((syn_err = clean_elif_chain(s))) {
                    val_release(res);
                    return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR, "%s",
                                             syn_err);
                }
                return res;
            } else {
                // skip then clause
                if (match_char(s, '{')) {
                    s->pos--;
                    const char *syn_err = skip_parse_block(s);
                    if (syn_err) {
                        return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                                 "%s", syn_err);
                    }
                }
                // check elifs
                while (is_keyword_at(s, "elif")) {
                    s->pos += strlen("elif");
                    if (match_char(s, '(')) {
                        Value *cond = eval_expr(s, env);
                        if (IS_ERROR(cond))
                            return cond;
                        match_char(s, ')');
                        if (is_truthy(cond)) {
                            val_release(cond);
                            Value *res = NULL;
                            if (match_char(s, '{')) {
                                s->pos--;
                                res = eval_block_raw(s, env);
                            }
                            clean_elif_chain(s);
                            return res;
                        } else {
                            // skip elif then clause
                            val_release(cond);
                            if (match_char(s, '{')) {
                                s->pos--;
                                skip_parse_block(s);
                            } else {
                                skip_parse_statement(s);
                            }
                        }
                    }
                }
                // run else if it exists
                if (is_keyword_at(s, "else")) {
                    s->pos += strlen("else");
                    Value *res = NULL;
                    if (match_char(s, '{')) {
                        s->pos--;
                        res = eval_block_raw(s, env);
                    } else
                        res = eval_statement(s, env);
                    // check for return propagation
                    return res;
                }
            }
        }
        return vnull();
    }
    if (is_keyword_at(s, "while")) {
        s->pos += strlen("while");
        if (match_char(s, '(')) {
            s->pos--;
            uint64_t cond_start_pos = s->pos;
            skip_parse_expr(s);
            s->pos--;
            if (!match_char(s, ')'))
                return vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "while: Expected condition to close with a parenthesis!");
            uint64_t body_start_pos = s->pos;
            skip_block(s);
            uint64_t body_end_pos = s->pos;
            Value *bod = vnull();

            // we execute the loop until the condition is false or a
            // control-flow statement is hit
            while (1) {
                // Reset position to condition start for re-evaluation
                s->pos = cond_start_pos;

                // Re-evaluate condition
                Value *cond = eval_expr(s, env);
                if (IS_ERROR(cond)) {
                    val_release(bod);
                    return cond;
                } else if (!is_truthy(cond)) {
                    val_release(cond);
                    if (GET_TYPE(bod) == T_RETURN) {
                        return bod;
                    }
                    val_release(bod);
                    s->pos = body_end_pos;
                    return vnull();
                }
                val_release(cond);
                // reset the position to the start of the body for execution
                s->pos = body_start_pos;
                val_release(bod);
                bod = eval_block(s, env);

                // --- Handle body result ---
                switch (GET_TYPE(bod)) {
                case T_BREAK: {
                    s->pos = body_end_pos;
                    val_release(bod);
                    return vnull();
                } break;
                case T_CONTINUE: {
                    s->pos = cond_start_pos;
                    val_release(bod);
                    continue;
                } break;
                case T_RETURN: {
                    s->pos = body_end_pos;
                    return bod;
                } break;
                case T_TAGGED_ERROR:
                    GET_TAGGED_ERROR(bod)->pos.line--;
                    [[fallthrough]];
                case T_ERROR: {
                    s->pos = body_end_pos;
                    return bod;
                } break;
                default:;
                }
            }
            return bod;
        }
        return vtagged_error_pos(
            get_pos(s), E_SYNTAX_ERROR,
            "While loops condition must be wrapped in parenthesis!");
    }

    if (is_keyword_at(s, "break")) {
        s->pos += strlen("break");
        if (!match_char(s, ';')) {
            Value *n = eval_expr(s, env);
            Value *res = NULL;
            if (GET_UINTEGER(n) == 1)
                res = vbreak();
            else
                res = vbreak_step(GET_UINTEGER(n));
            val_release(n);
            return res;
        }
        return vbreak();
    }
    if (is_keyword_at(s, "continue")) {
        s->pos += strlen("continue");
        if (!match_char(s, ';')) {
            Value *n = eval_expr(s, env);
            match_char(s, ';');
            Value *res = vcontinue_step(GET_UINTEGER(n));
            val_release(n);
            return res;
        }
        return vcontinue();
    }
    if (is_keyword_at(s, "foreach")) {
        s->pos += strlen("foreach");
        skip_ws(s);
        char *id = parse_ident(s);
        if (!id)
            return vnull();

        if (!match_char(s, ':')) {
            mila_free(id);
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Foreach lacking ':'");
        }
        Value *iter_obj = eval_expr(s, env);
        if (IS_ERROR(iter_obj)) {
            mila_free(id);
            return iter_obj;
        }
        Value **value = NULL;

        if (iter_obj->method_table &&
            iter_obj->method_table[UMethodStepIterInit] &&
            iter_obj->method_table[UMethodStepIter] &&
            iter_obj->method_table[UMethodStepIterClean]) {
            // Cleaner path, actual iterables
            void *iter_state =
                ((unary_method)iter_obj->method_table[UMethodStepIterInit])(
                    iter_obj);
            if (!iter_state) {
                mila_free(id);
                return vtagged_error_pos(
                    get_pos(s), E_RUNTIME,
                    "Iterable initialization returned C null!");
            }

            skip_ws(s);
            uint64_t body_start_pos = s->pos;
            skip_block(s);
            uint64_t body_end_pos = s->pos;
            Value *bod = NULL;

            while (1) {
                Value *v =
                    ((unary_method)iter_obj->method_table[UMethodStepIter])(
                        iter_state);
                if (!v) {
                    s->pos = body_end_pos;
                    mila_free(id);
                    ((unary_method)iter_obj
                         ->method_table[UMethodStepIterClean])(iter_state);
                    val_release(iter_obj);
                    return vnull();
                }
                // reset the position to the start of the body for execution
                s->pos = body_start_pos;
                Env *frame = env_new(env);

                env_set_local_raw(frame, id, v);
                bod = eval_block_raw(s, frame);
                // val_release(v);
                // env_remove(frame, id);
                env_free(frame);
                // --- Handle body result ---
                switch (GET_TYPE(bod)) {
                case T_BREAK: {
                    s->pos = body_end_pos;
                    unsigned long level = bod->v ? GET_UINTEGER(bod) : 1;
                    val_release(bod);
                    mila_free(value);
                    mila_free(id);
                    ((unary_method)iter_obj
                         ->method_table[UMethodStepIterClean])(iter_state);
                    val_release(iter_obj);
                    return level <= 1 ? vnull() : vbreak_step(level - 1);
                }
                case T_CONTINUE: {
                    s->pos = body_start_pos;
                    if (bod) {
                        for (unsigned long steps =
                                 (bod->v ? GET_UINTEGER(bod) : 1) - 1;
                             steps > 0; steps--) {
                            Value *v =
                                ((unary_method)
                                     iter_obj->method_table[UMethodStepIter])(
                                    iter_state);
                            if (!v) {
                                s->pos = body_end_pos;
                                mila_free(id);
                                ((unary_method)iter_obj
                                     ->method_table[UMethodStepIterClean])(
                                    iter_state);
                                val_release(iter_obj);
                                val_release(bod);
                                return vnull();
                            }
                            val_release(v);
                        }
                        val_release(bod);
                    }
                    continue;
                }
                case T_RETURN: {
                    s->pos = body_end_pos;
                    mila_free(value);
                    mila_free(id);
                    ((unary_method)iter_obj
                         ->method_table[UMethodStepIterClean])(iter_state);
                    val_release(iter_obj);
                    return bod;
                }
                case T_TAGGED_ERROR:
                    GET_TAGGED_ERROR(bod)->pos.line--;
                    [[fallthrough]];
                case T_ERROR: {
                    s->pos = body_end_pos;
                    mila_free(value);
                    mila_free(id);
                    ((unary_method)iter_obj
                         ->method_table[UMethodStepIterClean])(iter_state);
                    val_release(iter_obj);
                    return bod;
                }
                default:;
                }

                val_release(bod);
            }
            s->pos = body_end_pos;
            mila_free(id);
            mila_free(value);
        } else if (iter_obj->method_table &&
                   iter_obj->method_table[UMethodToIter]) {
            // Messier flat array "iterators"
            Value *iter_instance =
                ((unary_method)iter_obj->method_table[UMethodToIter])(iter_obj);
            if (IS_ERROR(iter_instance)) {
                mila_free(id);
                return iter_instance;
            }
            if (!iter_instance) {
                mila_free(id);
                return vtagged_error_pos(get_pos(s), E_RUNTIME,
                                         "Iterable is cnull!");
            }
            value = (Value **)iter_instance->v;
            if (!value) {
                mila_free(id);
                return vtagged_error_pos(get_pos(s), E_RUNTIME,
                                         "Value returned null!");
            }
            val_kill(iter_instance);

            skip_ws(s);
            val_release(iter_obj);

            uint64_t body_start_pos = s->pos;
            skip_block(s);
            uint64_t body_end_pos = s->pos;
            Value *bod = NULL;

            // we execute the loop until the condition is false or a
            // control-flow statement is hit
            unsigned long max = GET_UINTEGER(value[0]);
            size_t i = 1;
            Value *v = value[i];
            for (; i < max; v = value[++i]) {
                // reset the position to the start of the body for execution
                s->pos = body_start_pos;
                Env *frame = env_new(env);

                env_set_local_raw(frame, id, v);
                bod = eval_block_raw(s, frame);
                val_release(v);
                env_remove(frame, id);

                env_free(frame);
                // --- Handle body result ---
                switch (GET_TYPE(bod)) {
                case T_BREAK: {
                    s->pos = body_end_pos;
                    for (; value[i]; ++i)
                        val_release(value[i]);
                    unsigned long level = bod->v ? GET_UINTEGER(bod) : 1;
                    val_release(bod);
                    mila_free(value);
                    mila_free(id);
                    return level <= 1 ? vnull() : vbreak_step(level - 1);
                }
                case T_CONTINUE: {
                    s->pos = body_start_pos;
                    if (bod) {
                        if (bod->v)
                            i += GET_UINTEGER(bod) - 1;
                        val_release(bod);
                    }
                    continue;
                }
                case T_RETURN: {
                    s->pos = body_end_pos;
                    for (; value[i]; ++i)
                        val_release(value[i]);
                    mila_free(value);
                    mila_free(id);
                    val_release(value[0]);
                    return bod;
                }
                case T_TAGGED_ERROR:
                    GET_TAGGED_ERROR(bod)->pos.line--;
                    [[fallthrough]];
                case T_ERROR: {
                    s->pos = body_end_pos;
                    for (; value[i]; ++i)
                        val_release(value[i]);
                    mila_free(value);
                    mila_free(id);
                    val_release(value[0]);
                    return bod;
                }
                default:;
                }
                val_release(bod);
            }
            s->pos = body_end_pos;
            mila_free(id);
            mila_free(value);
            val_release(value[0]);
        } else {
            mila_free(id);
            Value *err =
                vtagged_error_pos(get_pos(s), E_TYPE_ERROR,
                                  "Type %s does not implement UMethodToIter",
                                  GET_TYPENAME(iter_obj));
            val_release(iter_obj);
            return err;
        }
        return vnull();
    }
    if (is_keyword_at(s, "catch")) {
        s->pos += strlen("catch");
        char *id = parse_ident(s);
        size_t start = s->pos;
        skip_parse_block(s);
        size_t end = s->pos;
        s->pos = start;
        Value *res = eval_block_raw(s, env);
        if (id)
            if (env_set_local_raw(env, id, vnone())) {
                val_release(res);
                Value *res = vtagged_error_pos(
                    get_pos(s), E_CONST_ERROR,
                    "id %s for error capture was a constant!", id);
                mila_free(id);
                return res;
            }
        if (IS_ERROR(res) && !IS_FATAL(res)) {
            if (id) {
                if (IS_ERROR_TAGGED(res)) {
                    Value *msg = vstring_dup(GET_TAGGED_ERROR(res)->message);
                    Value *type = vstring_dup(GET_ERROR_TYPENAME(res));
                    Value *e_id, *e_msg;
                    Value *dict = make_dict(
                        vstring_dup("error"), type, vstring_dup("error_id"),
                        e_id = vint(GET_ERROR_TYPE(res)),
                        vstring_dup("message"), e_msg = msg, NULL);
                    val_release(res);
                    val_release(e_id);
                    val_release(e_msg);
                    val_release(type);
                    env_set_local(env, id, dict);
                    mila_free(id);
                    s->pos = end;
                    return dict;
                } else {
                    Value *msg = vstring_dup(GET_ERROR_MESSAGE(res));
                    Value *e_name, *e_id, *e_msg;
                    Value *dict = make_dict(
                        vstring_dup("error"), e_name = vstring_dup("Generic"),
                        vstring_dup("error_id"), e_id = vint(E_GENERIC),
                        vstring_dup("message"), e_msg = msg, NULL);
                    val_release(e_name);
                    val_release(e_id);
                    val_release(e_msg);
                    val_release(res);
                    env_set_local(env, id, dict);
                    mila_free(id);
                    s->pos = end;
                    return dict;
                }
            }
        } else {
            return res; // do not catch fatal
        }

        s->pos = end;
        mila_free(id);
        return res;
    }
    // function statement
    if (is_keyword_at(s, "fn")) {
        // consume keyword
        Pos fn_pos = get_pos(s);
        s->pos += strlen("fn");
        char *name = parse_ident(s);
        char *type_string = NULL;
        if (!name)
            return vtagged_error_pos(
                get_pos(s), E_SYNTAX_ERROR,
                "Function needs a name! Maybe you accidentally put a lambda "
                "where a statement function would be?\nFix would be to wrap "
                "the lambda in parenthesis.");
        FunctionParameters *params = parse_param_list(s);
        char **contextuals = parse_context_list(s);
        char **names;
        Env *closure = env_new(NULL);
        if (match_char(s, ':')) {
            // parse closure bindings
            names = parse_context_list(s);
            for (int i = 0; names[i]; ++i) {
                env_set_local(closure, names[i], env_get(env, names[i]));
                mila_free(names[i]);
            }
            mila_free(names);
        }
        if (is_keyword_at(s, "->")) {
            s->pos += 2;
            skip_ws(s);
            int start = (int)s->pos;
            if (src_peek(s) == '"') {
                Value *ret_type = parse_string(s);
                type_string = mila_strdup(GET_STRING(ret_type));
                val_kill(ret_type);
            } else {
                env_free(closure);
                for (int i = 0; params->params[i]; ++i) {
                    mila_free(params->params[i]);
                    mila_free(params->defaults[i]);
                    mila_free(params->types[i]);
                }
                mila_free(type_string);
                mila_free(params->params);
                mila_free(params->defaults);
                mila_free(params->types);
                mila_free(params);
                mila_free(name);

                while ((!strchr(".!: ", src_peek(s))) || isalnum(src_peek(s))) {
                    src_get(s);
                }
                int len = s->pos - start;
                const char *error = s->src + start;

                return vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Expected a string literal for the return type. Got "
                    "`%.*s`, maybe you meant `\"%.*s\"`",
                    len, error, len, error);
            }
        }
        skip_ws(s);
        // body is block; extract substring from '{' to matching '}'
        int depth = 0;
        size_t start = s->pos + 1;
        size_t i = s->pos;
        if (src_peek(s) == '{') {
            // find matching brace (we will copy out body)
            for (; i < s->len; ++i) {
                char ch = s->src[i];
                if (ch == '{')
                    depth++;
                else if (ch == '}') {
                    depth--;
                    if (depth == 0) {
                        i++;
                        break;
                    }
                } else if (ch == '"') {
                    // skip string literal
                    i++;
                    while (i < s->len && s->src[i] != '"') {
                        if (s->src[i] == '\\' && i + 1 < s->len)
                            i += 2;
                        else
                            i++;
                    }
                }
            }
        }
        if (i > s->len)
            i = s->len;
        int blen = i - start;
        char *body = mila_malloc(blen + 1);
        memcpy(body, s->src + start, blen - 1);
        body[blen] = 0;
        s->pos = i;
        // create function value with closure get_line_pos(s) current env
        Value *fn = vfunction(params, type_string, contextuals, closure, body);
        if (!GET_FUNCTION(fn)->name)
            GET_FUNCTION(fn)->name = mila_strdup(name);
        GET_FUNCTION(fn)->line = fn_pos.line;
        if (env_set_local(env, name, fn)) {
            env_free(closure);
            for (int i = 0; params->params[i]; ++i) {
                mila_free(params->params[i]);
                mila_free(params->defaults[i]);
                mila_free(params->types[i]);
            }
            mila_free(name);
            mila_free(type_string);
            mila_free(params->params);
            mila_free(params->defaults);
            mila_free(params->types);
            mila_free(params);
            return vtagged_error_pos(get_pos(s), E_CONST_ERROR,
                                     "Function %s overwrote a const variable!",
                                     name);
        }
        env_set_local_type(env, name, type_string);
        mila_free(type_string);
        mila_free(name);
        mila_free(params);
        return fn;
    }
    if (is_keyword_at(s, "object")) {
        s->pos += strlen("object");
        char *name = parse_ident(s);
        if (!name) {
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "Expected object to have a name!");
        }
        Value *obj = NULL;
        if (!is_keyword_at(s, "with"))
            obj = call_native_with(env, native_new_dict, NULL);
        else {
            s->pos += strlen("with");
            char *obj_name = parse_ident(s);
            if (!obj_name) {
                Value *res = vtagged_error_pos(
                    get_pos(s), E_SYNTAX_ERROR,
                    "Expected a name after `with` for object `%s`", name);
                mila_free(name);
                return res;
            }
            Value *with_obj = env_get(env, obj_name);
            if (!with_obj) {
                Value *res = vtagged_error_pos(
                    get_pos(s), E_RUNTIME,
                    "Cannot build on top of variable `%s` as it doesnt exist!",
                    obj_name);
                mila_free(obj_name);
                mila_free(name);
                return res;
            } else if (IS_ERROR(obj))
                return obj;
            obj = val_copy(with_obj);
            dict_set_str((Dict *)GET_OPAQUE(obj), "_super", with_obj);
            mila_free(obj_name);
        }
        if (IS_ERROR(obj)) {
            mila_free(name);
            return obj;
        }
        Env *class_env = env_new(env);
        env_set_local_raw(env, name, obj);
        Value *res = eval_block_raw(s, class_env);
        if (IS_ERROR(res)) {
            env_free(class_env);
            mila_free(name);
            val_release(obj);
            env_remove(env, name);
            return res;
        } else
            val_release(res);

        for (Var *v = class_env->vars; v; v = v->next) {
            Value *name = vstring_dup(v->name);
            dict_set((Dict *)obj->v, name, v->value);
            val_release(name);
        }

        mila_free(name);
        env_free(class_env);
        return val_retain(obj);
    }
    skip_ws(s);
    // block
    if (src_peek(s) == '{') {
        Env *frame = env_new(env);
        Value *res = eval_block(s, frame);
        env_free(frame);
        return res;
    }
    if (src_peek(s) == '@') {
        src_get(s);
        char *id = parse_ident(s);
        if (!id)
            return vtagged_error_pos(get_pos(s), E_SYNTAX_ERROR,
                                     "RT-Statement requires identifier!");
        Value *fn = env_get(env, id);
        if (GET_TYPE(fn) != T_FUNCTION) {
            char *str = as_c_string_repr(fn);
            Value *res = vtagged_error_pos(
                get_pos(s), E_TYPE_ERROR,
                "RT-Statement must call a function but got %s (%s)",
                GET_TYPENAME(fn), str);
            mila_free(str);
            mila_free(id);
            return res;
        }

        FunctionV *fn_v = GET_FUNCTION(fn);
        struct {
            void **items;
            size_t size, count;
        } args = {};
        int i = 0;
        for (; fn_v->types[i]; i++) {
            char *type = fn_v->types[i];
            if (strcmp(type, "@expr") == 0) {
                skip_ws(s);
                size_t start = s->pos;
                skip_parse_expr(s);
                size_t end = s->pos;
                char *block = NULL;
                malloc_sprintf(&block, "%.*s", end - start, s->src + start);
                da_append(&args, vstring_take(block));
            } else if (strcmp(type, "@expr-run") == 0) {
                Value *expr = eval_expr(s, env);
                da_append(&args, expr);
            } else if (strcmp(type, "@block") == 0 && match_char(s, '{')) {
                s->pos--;
                size_t start = s->pos;
                skip_parse_block(s);
                size_t end = s->pos;
                char *block = NULL;
                malloc_sprintf(&block, "%.*s", end - start - 2,
                               s->src + start + 1);
                da_append(&args, vstring_take(block));
            } else if (strcmp(type, "@block-run") == 0 && match_char(s, '{')) {
                s->pos--;
                Value *block = eval_block(s, env);
                match_char(s, '}');
                if (IS_ERROR(block)) {
                    for (size_t i = 0; i < args.count; ++i) {
                        val_release(args.items[i]);
                    }
                    mila_free(id);
                    return block;
                }
                if (GET_TYPE(block) == T_RETURN) {
                    Value *res = (Value *)block->v;
                    val_release(block);
                    da_append(&args, res);
                    continue;
                }
                da_append(&args, block);
            } else if (strcmp(type, "@id") == 0) {
                char *id = parse_ident(s);
                if (!id)
                    id = mila_strdup("invalid!");
                da_append(&args, vstring_take(id));
            } else {
                return vtagged_error_pos(get_pos(s), E_TYPE_ERROR,
                                         "Invalid type %s", type);
            }
        }
        Value *res = call_function(fn, env, args.count, (Value **)(args.items));
        for (size_t i = 0; i < args.count; ++i) {
            val_release(args.items[i]);
        }
        mila_free(args.items);
        mila_free(id);
        return res;
    }
    // expression statement
    Value *e = eval_expr(s, env);
    match_char(s, ';');
    return e;
}

int match_types(Value **args, ...) {
    va_list types;
    va_start(types, args);
    ValueType current;
    for (int i = 0; (current = va_arg(types, int)) != T_ARG_END; i++)
        if (current != args[i]->type)
            goto f;

    va_end(types);
    return 1;
f:
    va_end(types);
    return 0;
}

// top-level eval of source - runs sequential statements in global env
Value *eval_source(Src *s, Env *env) {
    Value *last = vnull();
    while (!src_eof(s)) {
        if (src_eof(s))
            break;
        Value *st = eval_statement(s, env);
        if (GET_TYPE(st) == T_NULL) {
            val_release(st);
            continue;
        }
        val_release(last);
        last = st;
        if (last) {
            if (IS_ERROR(last)) {
                Pos last_pos = get_pos(s);
                char *err = GET_ERROR_MESSAGE(last);
                ErrorType err_t = GET_ERROR_TYPE(last);
                char *text = NULL;
                Value *ret = vtagged_coded_error(
                    err_t,
                    IS_ERROR_TAGGED(last) ? GET_TAGGED_ERROR(last)->return_code
                                          : -1,
                    "Error in line %zu column %zu\n%s", last_pos.line,
                    last_pos.column, text = indent(err, 2));
                val_release(last);
                mila_free(text);
                return ret;
            } else if (last->type == T_RETURN) {
                Value *res = (Value *)last->v;
                val_release(last);
                return res;
            }
        }
    }
    return last;
}

Value *eval_str(char *src, Env *env) {
    Src *S = src_new(src);
    Value *res = eval_source(S, env);
    if (IS_ERROR(res)) {
        Pos last_pos = get_pos(S);
        char *err = GET_ERROR_MESSAGE(res);
        ErrorType err_t = GET_ERROR_TYPE(res);
        char *text = NULL;
        Value *ret = vtagged_coded_error(
            err_t,
            IS_ERROR_TAGGED(res) ? GET_TAGGED_ERROR(res)->return_code : -1,
            "Error in line %zu column %zu\n%s", last_pos.line, last_pos.column,
            text = indent(err, 2));
        src_free(S);
        val_release(res);
        mila_free(text);
        return ret;
    }
    src_free(S);
    return res;
}

Value *eval_source_filed(const char *filename, Src *s, Env *env) {
    Value *last = vnull();
    while (!src_eof(s)) {
        if (src_eof(s))
            break;
        Value *st = eval_statement(s, env);
        if (GET_TYPE(st) == T_NULL) {
            val_release(st);
            continue;
        }
        val_release(last);
        last = st;
        if (last) {
            if (IS_ERROR(last)) {
                Pos last_pos = get_pos(s);
                char *err = GET_ERROR_MESSAGE(last);
                ErrorType err_t = GET_ERROR_TYPE(last);
                char *text = NULL;
                Value *ret = vtagged_coded_error(
                    err_t,
                    IS_ERROR_TAGGED(last) ? GET_TAGGED_ERROR(last)->return_code
                                          : -1,
                    "Error in %s:%zu:%zu\n%s", filename, last_pos.line,
                    last_pos.column, text = indent(err, 2));
                val_release(last);
                mila_free(text);
                return ret;
            } else if (last->type == T_RETURN) {
                Value *res = (Value *)last->v;
                val_release(last);
                return res;
            }
        }
    }
    return last;
}

Value *eval_str_filed(const char *filename, char *src, Env *env) {
    Src *S = src_new(src);
    Value *res = eval_source(S, env);
    if (IS_ERROR(res)) {
        Pos last_pos = get_pos(S);
        char *err = GET_ERROR_MESSAGE(res);
        ErrorType err_t = GET_ERROR_TYPE(res);
        char *text = NULL;
        Value *ret = vtagged_coded_error(
            err_t,
            IS_ERROR_TAGGED(res) ? GET_TAGGED_ERROR(res)->return_code : -1,
            "Error in %s:%zu:%zu\n%s", filename, last_pos.line, last_pos.column,
            text = indent(err, 2));
        val_release(res);
        mila_free(text);
        return ret;
    }
    src_free(S);
    return res;
}

void print_error(Value *v) {
    if (v->type == T_TAGGED_ERROR) {
        if (GET_TAGGED_ERROR(v)->type == E_EXIT) {
            if (GET_TAGGED_ERROR(v)->return_code != -1 &&
                GET_TAGGED_ERROR(v)->return_code != 0)
                fprintf(stderr, "\n== Recieved Exit Signal [%d] ==\n%s\n",
                        GET_TAGGED_ERROR(v)->return_code,
                        GET_TAGGED_ERROR_MESSAGE(v));
            return;
        }
        if (GET_TAGGED_ERROR(v)->type == E_THREAD_HALT)
            return;
        if (IS_FATAL(v))
            fprintf(stderr, "\n== FATAL ERROR [%s] ==\n%s\n",
                    GET_ERROR_TYPENAME(v), GET_TAGGED_ERROR(v)->message);
        else
            fprintf(stderr, "\n== Error [%s] ==\n%s\n", GET_ERROR_TYPENAME(v),
                    GET_TAGGED_ERROR(v)->message);
    } else if (v->type == T_ERROR) {
        fprintf(stderr, "\n== Error ==\n%s\n", GET_ERROR_MESSAGE(v));
    }
}

int run_file(char *name, Env *env) {
#ifndef RESTRICTED_BUILD
    char *loc_dir = path_dirname_alloc(name);
    env_set_local_raw(env, "__name__", vstring_take(path_basename_alloc(name)));
    env_set_local_raw(env, "__path__", vstring_dup(name));
    env_set_local_raw(env, "__dir_path__", vstring_dup(loc_dir));
    path_list_add_top(mila_search_path, loc_dir);
#endif
    char *src_text = NULL;
    FILE *f = fopen(name, "rb");
    if (!f) {
        fprintf(stderr, "Cannot open %s\n", name);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src_text = mila_malloc(size + 1);
    fread(src_text, 1, size, f);
    src_text[size] = 0;
    fclose(f);
    Src *S = src_new(src_text);
    Value *res = eval_source_filed(name, S, env);
    val_release(res);
    src_free(S);
    mila_free(src_text);
#ifndef RESTRICTED_BUILD
    path_list_remove(mila_search_path, loc_dir);
    mila_free(loc_dir);
#endif
    return 0;
}

Value *run_file_keep_res(char *name, Env *env) {
#ifndef RESTRICTED_BUILD
    char *loc_dir = path_dirname_alloc(name);
    env_set_local_raw(env, "__name__", vstring_take(path_basename_alloc(name)));
    env_set_local_raw(env, "__path__", vstring_dup(name));
    env_set_local_raw(env, "__dir_path__", vstring_dup(loc_dir));
    path_list_add_top(mila_search_path, loc_dir);
#endif
    char *src_text = NULL;
    FILE *f = fopen(name, "rb");
    if (!f) {
        return verror("Cannot open %s\n  Cause: %s", name, strerror(errno));
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src_text = mila_malloc(size + 1);
    fread(src_text, 1, size, f);
    src_text[size] = 0;
    fclose(f);
    Src *S = src_new(src_text);
    Value *res = eval_source_filed(name, S, env);
    src_free(S);
    mila_free(src_text);
#ifndef RESTRICTED_BUILD
    path_list_remove(mila_search_path, loc_dir);
    mila_free(loc_dir);
#endif
    return res;
}

int invoke_file(char *name, Env *env) {
#ifndef RESTRICTED_BUILD
    char *_loc_dir = path_dirname_alloc(name);
    char *cwd = path_get_cwd();
    char *loc_dir = NULL;
    if (_loc_dir[0] != '/')
        loc_dir = path_join_alloc(cwd, _loc_dir, NULL);
    else
        loc_dir = _loc_dir;
    mila_free(_loc_dir);
    mila_free(cwd);
    env_set_local_raw(env, "__name__", vstring_take(path_basename_alloc(name)));
    env_set_local_raw(env, "__path__", vstring_dup(name));
    env_set_local_raw(env, "__dir_path__", vstring_dup(loc_dir));
    path_list_add_top(mila_search_path, loc_dir);

    char *setup_name = path_list_find(mila_search_path, "init.setup-mila");
    if (setup_name) {
        Env *setup_env = env_new(env);

        env_set_raw(setup_env, "setup_for",
                    call_native_with(env, native_new_dict, vstring_dup("name"),
                                     vstring_take(path_basename_alloc(name)),
                                     vstring_dup("id_name"),
                                     vstring_take(path_basename_id_alloc(name)),
                                     vstring_dup("path"), vstring_dup(name),
                                     vstring_dup("dir_path"),
                                     vstring_dup(loc_dir), NULL));

        Value *setup_res = run_file_keep_res(setup_name, setup_env);
        env_free(setup_env);
        if (IS_ERROR(setup_res)) {
            Value *err = verror("Setup file %s returned %s", setup_name,
                                GET_TAGGED_ERROR_MESSAGE(setup_res));
            mila_free(setup_name);
            print_error(err);
            val_release(setup_res);
            path_list_remove(mila_search_path, loc_dir);
            mila_free(loc_dir);
            return 1;
        }
        mila_free(setup_name);
        val_release(setup_res);
    }
#endif
    char *src_text = NULL;
    FILE *f = fopen(name, "rb");
    if (!f) {
        fprintf(stderr, "Cannot open %s\n", name);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src_text = mila_malloc(size + 1);
    fread(src_text, 1, size, f);
    src_text[size] = 0;
    fclose(f);
    Src *S = src_new(src_text);
    Value *res = eval_source_filed(name, S, env);
    val_release(res);
    src_free(S);
    mila_free(src_text);
#ifndef RESTRICTED_BUILD
    path_list_remove(mila_search_path, loc_dir);
    mila_free(loc_dir);
#endif
    return 0;
}

Value *invoke_main_file(char *name, Env *env, int argc, char *argv[]) {
#ifndef RESTRICTED_BUILD
    char *_loc_dir = path_dirname_alloc(name);
    char *cwd = path_get_cwd();
    char *loc_dir = NULL;
    if (_loc_dir[0] != '/') {
        loc_dir = path_join_alloc(cwd, _loc_dir, NULL);
        mila_free(_loc_dir);
    } else
        loc_dir = _loc_dir;
    mila_free(cwd);
    env_set_local_raw(env, "__name__", vstring_take(path_basename_alloc(name)));
    env_set_local_raw(env, "__path__", vstring_dup(name));
    env_set_local_raw(env, "__dir_path__", vstring_dup(loc_dir));
    path_list_add_top(mila_search_path, loc_dir);

    char *setup_name = path_list_find(mila_search_path, "init.setup-mila");
    if (setup_name) {
        Env *setup_env = env_new(env);

        env_set_raw(setup_env, "setup_for",
                    call_native_with(env, native_new_dict, vstring_dup("name"),
                                     vstring_take(path_basename_alloc(name)),
                                     vstring_dup("id_name"),
                                     vstring_take(path_basename_id_alloc(name)),
                                     vstring_dup("path"), vstring_dup(name),
                                     vstring_dup("dir_path"),
                                     vstring_dup(loc_dir), NULL));

        Value *setup_res = run_file_keep_res(setup_name, setup_env);
        env_free(setup_env);
        mila_free(setup_name);
        if (IS_ERROR(setup_res)) {
            path_list_remove(mila_search_path, loc_dir);
            mila_free(loc_dir);
            return setup_res;
        }
        val_release(setup_res);
    }
#endif
    char *src_text = NULL;
    FILE *f = fopen(name, "rb");
    if (!f) {
        return verror("Cannot open %s\n  Cause: %s", name, strerror(errno));
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src_text = mila_malloc(size + 1);
    fread(src_text, 1, size, f);
    src_text[size] = 0;
    fclose(f);
    Src *S = src_new(src_text);

    // no comments
    if (src_peek(S) == '#') {
        src_get(S);
        if (!match_char(S, '!'))
            return vtagged_error_pos(get_pos(S), E_SYNTAX_ERROR,
                                     "Invalid shebang!");
        while (src_peek(S) != '\n')
            src_get(S);
    }

    skip_ws(S);
    if (src_peek(S) == '!') {
        src_get(S);
        if (is_keyword_at(S, "fn")) {
            S->pos += 2;
            FunctionParameters *fnp = parse_param_list(S);
            for (int i = 1; i < argc && fnp->params[i]; ++i) {
                env_set_raw(env, fnp->params[i], vstring_dup(argv[i]));
                if (strncmp("...", fnp->params[i], 3) == 0) {
                    Value *list = call_native_with(env, native_list_new, NULL);
                    env_set_local_raw(env, fnp->params[i] + 3, list);
                    val_release(call_native_with(env, native_list_append,
                                                 val_retain(list),
                                                 vstring_dup(argv[i]), NULL));
                    for (i++; i < argc; ++i) {
                        val_release(call_native_with(
                            env, native_list_append, val_retain(list),
                            vstring_dup(argv[i]), NULL));
                    }
                    break;
                } else {
                    env_set_local_raw(env, fnp->params[i],
                                      vstring_dup(argv[i]));
                }
            }
            size_t pass = argc; // 1 because of argc
            for (size_t i = argc; i < fnp->count && fnp->defaults[i]; ++i) {
                if (strncmp("...", fnp->params[i], 3) == 0) {
                    env_set_raw(env, fnp->params[i] + 3,
                                eval_str(fnp->defaults[i], env));
                } else {
                    env_set_raw(env, fnp->params[i],
                                eval_str(fnp->defaults[i], env));
                }
                pass++;
            }
            pass--;
            for (size_t i = 1 + pass; i < fnp->count && fnp->params[i]; ++i) {
                if (strncmp("...", fnp->params[i], 3) == 0)
                    env_set_raw(env, fnp->params[i] + 3,
                                vnull()); // avoid passing through to upper env
                else
                    env_set_raw(env, fnp->params[i],
                                vnull()); // avoid passing through to upper env
            }
            for (size_t i = 0; i < fnp->count; ++i) {
                if (fnp->defaults[i])
                    mila_free(fnp->defaults[i]);
                if (fnp->types[i])
                    mila_free(fnp->types[i]);
                mila_free(fnp->params[i]);
            }
            mila_free(fnp->params);
            mila_free(fnp->defaults);
            mila_free(fnp->types);
            mila_free(fnp);

            if (is_keyword_at(S, "->")) {
                S->pos += 2;
                skip_ws(S);
                if (!match_char(S, '"')) {
                    src_free(S);
                    mila_free(src_text);
#ifndef RESTRICTED_BUILD
                    path_list_remove(mila_search_path, loc_dir);
                    mila_free(loc_dir);
#endif
                    return vtagged_error_pos(get_pos(S), E_SYNTAX_ERROR,
                                             "Expected string annotation!");
                }
                S->pos--; // parse_string expects openning quote
                val_release(parse_string(S));
            }
        }
    }

    Value *res = eval_source_filed(name, S, env);
    src_free(S);
    mila_free(src_text);
#ifndef RESTRICTED_BUILD
    path_list_remove(mila_search_path, loc_dir);
    mila_free(loc_dir);
#endif
    return res;
}

Value *invoke_file_keep_res(char *name, Env *env) {
#ifndef RESTRICTED_BUILD
    char *_loc_dir = path_dirname_alloc(name);
    char *cwd = path_get_cwd();
    char *loc_dir = NULL;
    if (_loc_dir[0] != '/')
        loc_dir = path_join_alloc(cwd, _loc_dir, NULL);
    else
        loc_dir = _loc_dir;
    mila_free(_loc_dir);
    mila_free(cwd);
    env_set_local_raw(env, "__name__", vstring_take(path_basename_alloc(name)));
    env_set_local_raw(env, "__path__", vstring_dup(name));
    env_set_local_raw(env, "__dir_path__", vstring_dup(loc_dir));
    path_list_add_top(mila_search_path, loc_dir);

    char *setup_name = path_list_find(mila_search_path, "init.setup-mila");
    if (setup_name) {
        Env *setup_env = env_new(env);

        env_set_raw(setup_env, "setup_for",
                    call_native_with(env, native_new_dict, vstring_dup("name"),
                                     vstring_take(path_basename_alloc(name)),
                                     vstring_dup("id_name"),
                                     vstring_take(path_basename_id_alloc(name)),
                                     vstring_dup("path"), vstring_dup(name),
                                     vstring_dup("dir_path"),
                                     vstring_dup(loc_dir), NULL));

        Value *setup_res = run_file_keep_res(setup_name, setup_env);
        env_free(setup_env);
        mila_free(setup_name);
        if (IS_ERROR(setup_res)) {
            path_list_remove(mila_search_path, loc_dir);
            mila_free(loc_dir);
            return setup_res;
        }
        val_release(setup_res);
    }
#endif
    char *src_text = NULL;
    FILE *f = fopen(name, "rb");
    if (!f) {
        return verror("Cannot open %s\n  Cause: %s", name, strerror(errno));
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    src_text = mila_malloc(size + 1);
    fread(src_text, 1, size, f);
    src_text[size] = 0;
    fclose(f);
    Src *S = src_new(src_text);
    Value *res = eval_source_filed(name, S, env);
    src_free(S);
    mila_free(src_text);
#ifndef RESTRICTED_BUILD
    path_list_remove(mila_search_path, loc_dir);
    mila_free(loc_dir);
#endif
    return res;
}

int needs_more(const char *src) {
    int parens = 0, braces = 0;
    int in_string = 0;

    for (const char *p = src; *p; p++) {
        if (*p == '"' && (p == src || *(p - 1) != '\\')) {
            in_string = !in_string; // toggle string state
        } else if (!in_string) {
            if (*p == '(')
                parens++;
            else if (*p == ')')
                parens--;
            else if (*p == '{')
                braces++;
            else if (*p == '}')
                braces--;
        }
    }

    // if inside a string or any unbalanced delimiter, we need more input
    return in_string || parens > 0 || braces > 0;
}

Env *mila_global_init(void) {
    if (!cleanup_registry) {
        cleanup_registry = make_cleanup_registry();
    } else {
        fprintf(stderr, "mila_global_init called more than once.\n");
        abort();
    }
    Env *g = env_new(NULL);
    env_register_builtins(g);
#ifndef ML_NO_THREADING
    pthread_mutex_init(&mila_search_path_lock, NULL);
    pthread_mutex_init(&mila_search_path_lock_read, NULL);
#endif
#ifndef ML_NO_CACHED_MODS
    if (!mila_cached_modules) {
#ifndef ML_NO_THREADING
        pthread_mutex_init(&mila_cached_modules_lock, NULL);
        pthread_mutex_init(&mila_cached_modules_lock_read, NULL);
#endif
        mila_cached_modules = make_dict(NULL);
        val_set_table(mila_cached_modules, dict_meta);
    } else {
        fprintf(stderr, "mila_global_init called more than once.\n");
        abort();
    }
#endif

    env_set(g, "__modules", mila_cached_modules);

    struct sigaction sa = {0};
    sa.sa_sigaction = mila_fatal_sig_handler; // the function from last message
    sa.sa_flags = SA_SIGINFO | SA_RESTART;    // SA_SIGINFO = get ucontext
    sigemptyset(&sa.sa_mask);

#ifndef ML_NO_SIGNAL
    sigaction(SIGINT, &sa, NULL);  // keyboard interrupt
    sigaction(SIGSEGV, &sa, NULL); // segfault
    sigaction(SIGFPE, &sa, NULL);  // div by 0
    sigaction(SIGABRT, &sa, NULL); // assert/abort
    sigaction(SIGILL, &sa, NULL);  // illegal instruction
#endif

    return g;
}

Env *mila_init(void) {
    Env *g = env_new(NULL);
    env_register_builtins(g);
    env_set(g, "__modules", mila_cached_modules);
    return g;
}

void mila_deinit(Env *g) { env_free(g); }

void mila_global_deinit(Env *g) {
    // we might handle stuff here
    if (cleanup_registry) {
        for (size_t index = 0; index < cleanup_registry->count; ++index) {
            cleanup_registry->registry[index]->fn(g);
        }
        free_cleanup_registry(cleanup_registry);
        cleanup_registry = NULL;
#ifndef ML_NO_THREADING
        pthread_mutex_destroy(&mila_search_path_lock);
        pthread_mutex_destroy(&mila_search_path_lock_read);
#endif
#ifndef ML_NO_CACHED_MODS
        if (mila_cached_modules) {
#ifndef ML_NO_THREADING
            pthread_mutex_destroy(&mila_cached_modules_lock);
            pthread_mutex_destroy(&mila_cached_modules_lock_read);
#endif
            val_release(mila_cached_modules);
        }
#endif
    } else {
        fprintf(stderr, "mila_global_init wasnt called.\n");
        abort();
    }
    env_free(g);
#ifndef ML_NO_THREADING
    mila_threads_cleanup();
#endif
    env_builtins_deinit();
    path_list_free(mila_search_path);
}

void print_primitive(char *text) {
#if defined(_WIN32) || defined(_WIN64)
    _exit(1);
#else
    write(STDOUT_FILENO, text, strlen(text));
#endif
}

void handle_signal(int signal) {
    // mila_global_deinit(NULL);
    _exit(signal);
}

const char *poem = "0906-15d-yeliah\n\n"
                   "People Suffer\n"
                   "looking for a paradise,\n"
                   "in a world built to suffer\n"
                   "with only a promise of paradise.\n\n"
                   "Byace fovras, was estan vis et'?\n"
                   "Bya arci et', that will never change.\n";

#ifndef ML_NO_MAIN
int main(int argc, char **argv) {
    char *src_text = NULL;
    if (argc == 2) {
        if (strcmp(argv[1], "--info") == 0) {
            printf("MiLa %ld.%ld.%ld - Info\n\n"
                   "C types (type, byte size, byte alignment):\n"
                   "         char %2lu %2lu\n"
                   "        short %2lu %2lu\n"
                   "          int %2lu %2lu\n"
                   "         long %2lu %2lu\n"
                   "       double %2lu %2lu\n"
                   "        void* %2lu %2lu\n"
                   "        Value %2lu %2lu\n"
                   "    ValueType %2lu %2lu\n"
                   "  TaggedError %2lu %2lu\n"
                   "\nVariable size (metadata):\n"
                   "  %lu Bytes for primitive types\n"
                   "  %lu Bytes for types with Value Instance Operator "
                   "Overloading\n"
                   "Estimated memory:\n"
                   "  t * %lu + n * 40 Bytes\n"
                   "  n = # of values\n"
                   "  t = # of types\n"
                   "Max num digits (asuming long support):\n"
                   "  %i\n",
                   MILA_EDITION, MILA_VERSION, MILA_PATCH, sizeof(char),
                   alignof(char), sizeof(short), alignof(short), sizeof(int),
                   alignof(int), sizeof(long), alignof(long), sizeof(double),
                   alignof(double), sizeof(void *), alignof(void *),
                   sizeof(Value), alignof(Value), sizeof(ValueType),
                   alignof(ValueType), sizeof(TaggedError),
                   alignof(TaggedError), sizeof(Value),
                   sizeof(Value) + sizeof(MethodTable) * MethodTotalCount,
                   sizeof(MethodTable) * MethodTotalCount, MAX_NUMBER_DIGITS);
            return 0;
        } else if (strcmp(argv[1], "--version") == 0 ||
                   strcmp(argv[1], "-v") == 0) {
            printf("MiLa %ld.%ld.%ld\n", MILA_EDITION, MILA_VERSION,
                   MILA_PATCH);
            return 0;
        } else if (strcmp(argv[1], "--dry") == 0) {
            Env *g = mila_global_init();

            mila_search_path = path_list_new();
            char *cwd = path_get_cwd();
            if (!cwd)
                fprintf(stderr,
                        "current working directory was not determined.");
            else
                path_list_add(mila_search_path, cwd);

            path_list_add(mila_search_path, "~/.local/mila");

            val_release(eval_str("println(\"Hello, world!\");", g));
            mila_free(cwd);
            mila_global_deinit(g);
            return 0;
        } else if (strcmp(argv[1], "--help") == 0 ||
                   strcmp(argv[1], "-h") == 0) {
            printf(
                "MiLa %ld.%ld.%ld\n"
                "  --info         = For internal info as well as version info\n"
                "  --check [file] = Syntactically check the file\n"
                "  -r [code]      = Run code then exit.\n"
                "  --dry          = Dry run. Init, hello world, deinit, then "
                "exit.\n"
                "  --version | -v = Prints version\n"
                "  --help    | -h = Prints this list\n",
                MILA_EDITION, MILA_VERSION, MILA_PATCH);
            return 0;
        } else if (strcmp(argv[1], "--poem") == 0) {
            printf("%s", poem);
            return 0;
        }
    } else if (argc == 3) {
        if (strcmp(argv[1], "--check") == 0) {
            fprintf(stderr, "Syntax Checker - IN PROGRESS\n");
            FILE *f = fopen(argv[2], "rb");
            if (!f) {
                fprintf(stderr, "Cannot open %s: Missing or not a file.\n",
                        argv[1]);
                return 1;
            }
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            src_text = mila_malloc(size + 1);
            fread(src_text, 1, size, f);
            src_text[size] = 0;
            fclose(f);
            Src *S = src_new(src_text);
            int err = syn_check(S);
            src_free(S);
            mila_free(src_text);
            return err;
        }
    }
    if (argc >= 3) {
        if (strcmp(argv[1], "-r") == 0) {
            Env *g = mila_global_init();

            mila_search_path = path_list_new();
            char *cwd = path_get_cwd();
            if (!cwd)
                fprintf(stderr,
                        "current working directory was not determined.");
            else
                path_list_add(mila_search_path, cwd);

            path_list_add(mila_search_path, "~/.local/mila");

            env_set_raw(g, "argc", vint(argc - 2));
            Value *list = call_native_with(g, native_list_new, NULL);
            for (int i = 2; i < argc; i++) {
                Value *str = vstring_dup(argv[i]);
                val_release(call_native_with(g, native_list_append,
                                             val_retain(list), str, NULL));
            }
            env_set_raw(g, "argv", list);
            env_set_raw(g, "__argv", vopaque(argv));
            mila_free(cwd);
            int return_code = 0;

            Src *s = src_new(argv[2]);
            Value *res = eval_source(s, g);
            if (IS_ERROR(res)) {
                print_error(res);
                return_code = 1;
            }

            if (GET_TYPE(res) == T_TAGGED_ERROR) {
                switch (GET_TAGGED_ERROR(res)->type) {
                case E_EXIT: {
                    if (GET_TAGGED_ERROR(res)->return_code == -1) {
                        return_code = E_EXIT;
                    } else {
                        return_code = GET_TAGGED_ERROR(res)->return_code;
                    }
                } break;
                default:
                    return_code = GET_TAGGED_ERROR(res)->type;
                    break;
                }
            }

            // cleanup
            val_release(res);

            mila_free(src_text);

            src_free(s);

            mila_global_deinit(g);
            return return_code;
        }
    }

    Env *g = mila_global_init();

    mila_search_path = path_list_new();
    char *cwd = path_get_cwd();
    if (!cwd)
        fprintf(stderr, "current working directory was not determined.");
    else
        path_list_add(mila_search_path, cwd);

    path_list_add(mila_search_path, "~/.local/mila");

    if (argc >= 2 && strcmp(argv[1], "--") != 0) {
        FILE *f = fopen(argv[1], "rb");
        if (!f) {
            fprintf(stderr, "Cannot open %s: Missing or not a file.\n",
                    argv[1]);
            mila_free(cwd);
            env_kill(g);
            return 1;
        }

        env_set_raw(g, "argc", vint(argc - 1));
        Value *list = make_list(NULL);
        for (int i = 1; i < argc; i++) {
            Value *str = vstring_dup(argv[i]);
            val_release(call_native_with(g, native_list_append,
                                         val_retain(list), str, NULL));
        }
        env_set_raw(g, "argv", list);
        env_set_raw(g, "__argv", vopaque(argv));
        char filename[2048];
        if (argv[1][0] != '/')
            path_join(filename, sizeof(filename), 2, cwd, argv[1]);
        else
            strcpy(filename, argv[1]);
        mila_free(cwd);
        int return_code = 0;

        Value *res = invoke_main_file(filename, g, argc, argv);
        if (IS_ERROR(res)) {
            print_error(res);
            return_code = 1;
        }

        if (GET_TYPE(res) == T_TAGGED_ERROR) {
            switch (GET_TAGGED_ERROR(res)->type) {
            case E_EXIT: {
                if (GET_TAGGED_ERROR(res)->return_code == -1) {
                    return_code = E_EXIT;
                } else {
                    return_code = GET_TAGGED_ERROR(res)->return_code;
                }
            } break;
            default:
                return_code = GET_TAGGED_ERROR(res)->type;
                break;
            }
        }

        // cleanup
        val_release(res);
        mila_free(src_text);
        mila_global_deinit(g);
        return return_code;
    } else {
        mila_free(cwd);
        if (argc > 1 && strcmp(argv[1], "--") == 0) {
            Value *list = call_native_with(g, native_list_new, NULL);
            for (int i = 2; i < argc; i++) {
                Value *str = vstring_dup(argv[i]);
                val_release(call_native_with(g, native_list_append,
                                             val_retain(list), vint(i - 2), str,
                                             NULL));
            }
            env_set_raw(g, "argv", list);
        }

        printf("|\\_/| Harry the Hare welcomes you to the\n(@w@) MiLa REPL\n");
        printf("Running MiLa '%s'\n",
               GET_STRING(env_get(g, "__mila_codename"))
                   ? GET_STRING(env_get(g, "__mila_codename"))
                   : "???");

        printf("Edition %ld version %ld (full %ld.%ld.%ld)\n", MILA_EDITION,
               MILA_VERSION, MILA_EDITION, MILA_VERSION, MILA_PATCH);

        BlrHistory hist;
        if (blr_history_init(&hist, 100)) {
            perror("blr_history_init");
            return 1;
        }

        char buffer[2048]; // accumulated snippet
        buffer[0] = 0;

        printf(">>> ");
        fflush(stdout);

        char *line = NULL;
        char *ps = ">>> ";
        while ((line = blr_rec_read(ps, &hist)) != NULL) {
            // append line to buffer
            strcat(buffer, line);
            mila_free(line);
            fflush(stdout);

            // debugging
            if (strncmp(buffer, ".mempro", 7) == 0) {
                FILE *f = fopen("/proc/self/status", "r");
                char line[256];

                while (fgets(line, sizeof(line), f)) {
                    if (strncmp(line, "VmRSS:", 6) == 0 ||
                        strncmp(line, "VmData:", 7) == 0 ||
                        strncmp(line, "VmStack:", 8) == 0 ||
                        strncmp(line, "VmExe:", 6) == 0 ||
                        strncmp(line, "VmStk:", 6) == 0) {
                        printf("%s", line);
                    }
                }
                fclose(f);
                printf(">>> ");
                fflush(stdout);
                buffer[0] = 0;
                continue;
            }
#ifndef ML_NO_DL
            else if (strncmp(buffer, ".load", 5) == 0) {
                char *file = path_list_find(mila_search_path, buffer + 6);
                if (!file || load_library_noisy(g, file))
                    printf("Library loading went wrong!\n");
                else
                    mila_free(file);
                printf(">>> ");
                buffer[0] = 0;
                continue;
            }
#endif // ML_NO_DL
            else if (strncmp(buffer, ".mem", 4) == 0) {
                print_memory_usage();
                buffer[0] = 0;
                printf(">>> ");
                fflush(stdout);
                continue;
            } else if (strncmp(buffer, ".quit", 5) == 0) {
                break;
            }

            // check if expression is syntactically complete
            if (!needs_more(buffer)) {
                double start_time = get_unix_timestamp();
                // evaluate accumulated buffer
                Src *S = src_new(buffer);
                Value *res = eval_source(S, g);
                double end_time = get_unix_timestamp();

                if (is_truthy(env_get(g, "__check_time"))) {
                    printf("  ?? took ");
                    print_duration(end_time - start_time);
                    puts("");
                }

                if (GET_TYPE(res) != T_NULL && !IS_ERROR(res)) {
                    if (buffer[strlen(buffer) - 1] != ';') {
                        printf("  : ");
                        print_value_repr(res);
                        putchar('\n');
                    }
                } else {
                    print_error(res);
                    if (IS_ERROR_TAGGED(res) && GET_ERROR_TYPE(res) == E_EXIT) {
                        int code = 0;
                        if (GET_TAGGED_ERROR(res)->return_code == -1) {
                            code = E_EXIT;
                        } else {
                            code = GET_TAGGED_ERROR(res)->return_code;
                        }
                        src_free(S);
                        val_release(res);
                        blr_history_free(&hist);
                        mila_threads_cleanup();
                        mila_deinit(g);
                        path_list_free(mila_search_path);
                        return code;
                    }
                }

                val_release(res);
                src_free(S);

                // clear buffer
                buffer[0] = 0;

                ps = ">>> ";
                fflush(stdout);
            } else {
                // prompt for continuation
                ps = "... ";
                fflush(stdout);
            }
        }
        blr_history_free(&hist);
        mila_global_deinit(g);
    }
    return 0;
}
#endif // ML_NO_MAIN