cc ?= gcc
files = *.[ch] headers/*
files_web = $(files) ./addon/ml_web.c ./addon/ml_web.h ./addon/ml_socket.c ./addon/http/http.c ./addon/http/http.h
targets_web = ./build/web/mila.wasm ./build/web/mila.js

# Platform detection (Linux, Android, macOS, BSD, Windows via MSYS2/MinGW)
ifeq ($(OS),Windows_NT)
  target_os := windows
else
  target_os := $(shell uname -s 2>/dev/null)
endif

EXE =
STRIP ?= strip
SUDO ?= sudo
PREFIX ?= /usr
ASAN = -fsanitize=address
PTHREAD = -pthread
LDGC = -Wl,-s -Wl,--gc-sections
MARCH = -march=native
LIBEXT = .so
SHARED = -shared -fPIC
syslibs =

ifeq ($(target_os),windows)
  EXE = .exe
  LIBEXT = .dll
  SHARED = -shared
  ASAN =
  SUDO =
  PREFIX ?= $(HOME)
  syslibs = -lpsapi
else ifeq ($(target_os),Darwin)
  LIBEXT = .dylib
  SHARED = -dynamiclib -fPIC
  LDGC = -Wl,-dead_strip
  MARCH =
  PREFIX = /usr/local
else ifeq ($(target_os),Linux)
  syslibs = -ldl
endif

bin = mila$(EXE)

libraries ?= -lm $(syslibs) $(PTHREAD)
eflags ?=
cflags_debug = -Wextra -Wall -Wno-nonnull\
         -Wno-unused-parameter -Wno-enum-compare -Wno-enum-conversion -std=c11\
         $(eflags) -Iheaders
cflags_generic = -Wextra -Wall -Wno-nonnull\
         -Wno-unused-parameter -Wno-enum-compare -Wno-enum-conversion -std=c11\
         $(eflags) -Iheaders -Wno-overflow -flto -ffunction-sections -fdata-sections $(LDGC)\
         -fno-stack-protector
cflags = $(cflags_generic) $(MARCH)
cflags_lib = -Wextra -Wall -Wno-nonnull\
         -Wno-unused-parameter -Wno-enum-compare -Wno-enum-conversion -std=c11\
         $(eflags) -Iheaders -Wno-overflow -DML_NO_MAIN

.PHONY: web

all: $(files)
	$(cc) $(eflags) $(cflags_debug) -O0 -o $(bin) mila.c $(ASAN) -g -Iheaders $(libraries)

# dont include asan, compile with debug logging
debug: $(files)
	$(cc) $(cflags_debug) -O0 -o $(bin) mila.c -g -D MILA_DEBUG $(libraries)

debug-asan: $(files)
	$(cc) $(cflags_debug) -O0 -o $(bin) mila.c -g -D MILA_DEBUG $(ASAN) $(libraries)

lib: $(files)
	$(cc) $(cflags_lib) -O3 $(SHARED) mila.c -o libmila$(LIBEXT) $(libraries)

lib-debug: $(files)
	$(cc) $(cflags_lib) -O0 $(SHARED) mila.c -o libmila$(LIBEXT) $(ASAN) $(libraries)

libstatic: $(files)
	$(cc) $(cflags_lib) -O3 -c mila.c -o mila.so -DML_NO_DL
	ar rcs libmila.a mila.so

libstatic-debug: $(files)
	$(cc) $(cflags_lib) -O0 -g -c mila.c -o mila.so -DML_NO_DL
	ar rcs libmila.a mila.so

test:
	$(cc) -o test.o0.mila -O0 mila.c $(cflags) $(libraries)
	$(cc) -o test.o3.mila -O3 mila.c $(cflags) $(libraries)
	$(cc) -o test.os.mila -Os mila.c $(cflags) $(libraries)

	$(cc) -o test.s.o0.mila -O0 mila.c $(cflags) $(libraries)
	$(STRIP) test.s.o0.mila
	$(cc) -o test.s.o3.mila -O3 mila.c $(cflags) $(libraries)
	$(STRIP) test.s.o0.mila
	$(cc) -o test.s.os.mila -Os mila.c $(cflags) $(libraries)
	$(STRIP) test.s.os.mila

	@printf "\nMiLa -O0 build\n"
	@ls -lh test.o0.mila
	@time ./test.o0.mila -r "println(\"Hello, world!\");"
	@printf "\nMiLa -O3 build\n"
	@ls -lh test.o3.mila
	@time ./test.o3.mila -r "println(\"Hello, world!\");"
	@printf "\nMiLa -Os build\n"
	@ls -lh test.os.mila
	@time ./test.os.mila -r "println(\"Hello, world!\");"

	@printf "\nMiLa -O0 build stripped\n"
	@ls -lh test.s.o0.mila
	@time ./test.s.o0.mila -r "println(\"Hello, world!\");"
	@printf "\nMiLa -O3 build stripped\n"
	@ls -lh test.s.o3.mila
	@time ./test.s.o3.mila -r "println(\"Hello, world!\");"
	@printf "\nMiLa -Os build stripped\n"
	@ls -lh test.s.os.mila
	@time ./test.s.os.mila -r "println(\"Hello, world!\");"

	@rm test.*

static: $(files)
	$(cc) -o $(bin) mila.c -static -DML_NO_DL $(cflags_generic) $(libraries)
	$(STRIP) $(bin)

mll: $(files)
	$(cc) -o $(bin) mila.c -static -DML_NO_DL -DML_LINUX $(cflags_generic) $(libraries)
	$(STRIP) $(bin)

smallest: $(files)
	$(cc) $(cflags) -o $(bin) -Os mila.c $(libraries)
	$(STRIP) $(bin)

release: $(files)
	$(cc) $(cflags) -O3 -o $(bin) mila.c $(libraries)
	$(STRIP) $(bin)

test-embed: embed.c
	$(cc) -o embed$(EXE) embed.c -Iheaders $(libraries)
	./embed$(EXE) && ls -lh embed$(EXE)
	rm embed$(EXE)

test-lib: example/hello.c
	@$(cc) -o hello$(LIBEXT) example/hello.c -Iheaders -I. $(SHARED) $(libraries)
	@./$(bin) -r 'load("./hello" + LIB_EXT); hello(); greet("User");'
	@rm hello$(LIBEXT)

install:
	$(MAKE) release
	$(SUDO) cp $(bin) $(PREFIX)/bin/
	cp $(bin) mila.release$(EXE)

install-debug:
	$(MAKE)
	$(SUDO) cp $(bin) $(PREFIX)/bin/
	cp $(bin) mila.release$(EXE)

clean:
	rm -f mila mila.exe *.so *.dll *.dylib test.* *.a mtags mtcheck mtags.exe mtcheck.exe

mtags: $(files)
	$(cc) -o mtags$(EXE) mtags.c -Iheaders -O3 -std=c11\
         $(eflags) -flto -ffunction-sections -fdata-sections $(LDGC)\
         -fno-stack-protector

mtcheck: $(files)
	$(cc) -o mtcheck$(EXE) mtcheck.c -Iheaders -O3 -std=c11\
         $(eflags) -flto -ffunction-sections -fdata-sections $(LDGC)\
         -fno-stack-protector

clang-format:
	clang-format -i -style="{BasedOnStyle: LLVM, BreakBeforeBraces: Attach, IndentWidth: 4, UseTab: Never}" *.[ch] **/*.[ch]
