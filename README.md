# Welcome to MiLa

* Current version `202603.2.2`

A small embeddable scripting language.
MiLa is small, simple, and fast for general applications.

MiLa stands for Minimal Language.
It began as a small humble calculator but then quickly grew into it's own language.

## What MiLa is

* A scaffold

  MiLa is the build-a-bear of scripting.
  Directly add bash commands as builtin functions?
  Why not?
  Because of its FFI interface wrappers are easier to write.

* A Scripting Language

  Although MiLa started its origins from being a language kernel,
  it developed into being a proper programming language that follows the UNIX philosophy.

## Where can I use MiLa?

* Automation
* Scripting
* Embedding
* Tools
* Prototyping

## Builtins

There are currently 150+ builtins in MiLa
all documented, in a interpreter as small as a png.

## Size

|         Platform                |  Size  | Compiler     |  Build   |
|---------------------------------|--------|--------------|----------|
| Android (MagicOS Termux)        | 270KB  | clang 21.1.8 | release  |
| Android (MagicOS Termux)        | 185KB  | clang 21.1.8 | smallest |
| Linux 6.18.41-1-lts (Archlinux) | 292KB  | gcc 16.1.1   | release  |
| Linux 6.18.41-1-lts (Archlinux) | 164KB  | gcc 16.1.1   | smallest |
| Linux 6.18.41-1-lts (Archlinux) | 252KB  | clang 22.1.8 | release  |
| Linux 6.18.41-1-lts (Archlinux) | 192KB  | clang 22.1.8 | smallest |
| Linux 6.18.41-1-lts (Archlinux) | 1.5MB  | gcc 16.1.1   | static   |
| Linux 6.18.41-1-lts (Archlinux) | 1.5MB  | clang 22.1.8 | static   |

## Keywords (20 total)

* if
* elif
* else
* fn (5 variants)
* return
* catch (2 variants)
* set (3 variants)
* var
* alias
* const
* contextual
* sync
* object (2 variants)
* foreach
* while
* break
* continue (2 variants)
* true
* false
* null
* none

Total of 30 different constructs.
Less than most programming languages' number of keywords!
(Python3.12 has 35 keywords)

## Operators

|      Method      | Operation/Statement |
|-----------------:|:-------------------:|
|    TMethodBinop  |        a +  b       |
|    TMethodBinop  |        a -  b       |
|    TMethodBinop  |        a *  b       |
|    TMethodBinop  |        a /  b       |
|  BMethodRshift   |        a >> b       |
|  BMethodLshift   |        a << b       |
|    BMethodOr     |        a \|\| b       |
|    BMethodAnd    |        a && b       |
|  BMethodDefault  |        a ?? b       |
|  BMethodGetItem  |         a[b]        |
|  BMethodSetItem  |   set a[b] = c;     |

## Escape Sequences

|    Character    | C Equivalent |
|----------------:|:-------------|
|    \\n          |     \\n      |
|    \\f          |     \\f      |
|    \\v          |     \\v      |
|    \\t          |     \\t      |
|    \\b          |     \\b      |
|    \\r          |     \\r      |
|    \\a          |     \\a      |
|    \\xhh        |     \\xhh    |
|    \\0oo        |     \\0oo    |
|    \\Ndd        |     None     |
|    \\N{integer} |     None     |
|    \\uxxxx      |     None     |
|    \\Uxxxxxxxx  |     None     |

`\N` and `\N{integer}` accepts decimal digits.

## Primitives

MiLa defines primitives as values that are supported by the language directly.
This includes having operations that are hardcoded into the language (being supported
on the syntax level is not enough to be considered a primitive in MiLa.), or being
part of the implementation that is critical.

True Primitives in MiLa are (lowest possible level of abstraction):

* Strings

* Integer

* Float

* none

* null

* booleans

* Functions

* Opaque variants

True Primitives that are hidden from the user:

* Error values

* Control values

Second tier of abstraction:

* Dictionaries

* Lists (this is a half exception as it does have behavior the runtime itself dictates)

* Arrays

Last tier of abstraction, Non Primitves:

* User defined objects

## VIOO vs OIOO

VIOO gives the implementor as much control as possible.
OIOO gives the implementor as much convenience as possible.

VIOO is a static array of function methods which cut the dispatch to O(1).
OIOO is a dynamic object which has O(n) amortized dispatch.

VIOO tries to minimies the amount of context switches (runtime to C then back).
OIOO minimizes low level mental overhead (you still write in MiLa).

VIOO gives you access to deallocation logic.
OIOO gives you basic arithmetic overloading and boolean coercion.

VIOO is perfect for wrapping C types.
OIOO is perfect for convenient abstraction.

VIOO for speed and control.
OIOO for convenience and abstraction.

## Example

### Hello world
```MiLa
println("Hello, world!");
```

### Fibbonacci
```MiLa
fn fib(n) {
    var a = 1;
    var b = 0;
    var c = 0;
    while (n > 0) {
        set c = a + b;
        set b = a;
        set a = c;
        set n -= 1;
    }
    return b;
}

println(fib(10)); // 55
```

## Example of using MiLa (in C)

```C
// for impl otherwise use mila.h
#define ML_LIB
#include "mila/mila.c"

int main(void) {
    // set up env
    Env* e = mila_global_init();
    
    // set variables
    env_set_raw(e, "var", vint(42));
    
    // set local
    env_set_local_raw(e, "var2", vfloat(84.0));
    
    // run code
    Value* v = eval_str("println(\"Hello, world!\", var);", e);
    
    // delete a variable
    env_remove(e, "var");
    
    // Clean up
    val_release(v); 
    mila_global_deinit(e);
    return 0;
}
```

### Or with a file

```C
// for impl otherwise use mila.h
#define ML_LIB
#include "mila/mila.c"

int main(void) {
    // set up env
    Env* e = mila_global_init();
    
    run_file("some_file.mila", e);

    // Below keeps last statements value

    Value* res = run_file_keep_res("some_file.mila", e);
    val_release(res);
    
    val_release(v); 
    mila_global_deinit(e);
    return 0;
}

```

### Writing a shared library for MiLa

```C
#include <stdio.h>
#include "mila.c"

Value* hello(Env* e, int argc, Value** argv) {
    // keep in mind MiLa doesnt check argument counts
    // you the author does.
    printf("Hello from C!\n");
    return vnull();
}

// Optional init function
void _mila_lib_init(Env* e) {
    printf("Lib init!\n");
}

// Optional init function
void _mila_lib_deinit(Env* e) {
    printf("Lib cleanup!\n");
}

// You can choose between the two bellow to export functions

// Simple way (recomeded for C codebases)
const char* lib_functions[] = {
    "hello",
    NULL
};

// More stable way (for C++ code bases where name mangling may take place,
// prioritized over lib_functions)
const NativeEntry lib_function_entries[] = {
    {.name = "hello", .func = hello},
    {NULL, NULL}
};
```

## How to build

Supported: Linux, Android (Termux), macOS, BSDs and Windows (MSYS2/MinGW).
You need gcc or clang, binutils and make.
Just run `make release` or `make smallest` in MiLas's directory,
debug build is the default when just running `make`

Basically
```
git clone https://github.com/renrenrihitorayo/mila --depth=1
cd mila
make release
```

Windows (MSYS2 MinGW64 shell): `pacman -S make mingw-w64-x86_64-gcc` then `make release`.
Result is `mila.exe`. MSVC is not supported.

Use `cc=clang` to pick another compiler.

To install just run `make install` which will copy MiLa into `/usr/bin/`
(`/usr/local/bin` on macOS, `$HOME/bin` on Windows). Change with `PREFIX=...`.

Native libraries use the platform extension (`.so`, `.dylib`, `.dll`).
MiLa exposes it as `LIB_EXT`, and `ML_EXPORT` marks exported symbols in C.
MiLa integers are 64-bit on every platform (`ml_long` / `ml_ulong` in C).

## MiLa dependencies

* blr (my own readline implementation)

* libc

* libdl (if separate from libc, POSIX only)

* libpsapi (Windows only)

* pthreads (winpthreads on Windows)

* libm (if separate from libc)

