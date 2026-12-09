SRCS := $(wildcard *.c)

# termios based, so Linux/macOS/BSD only
ifeq ($(shell uname -s 2>/dev/null),Darwin)
EXT = .dylib
SHARED = -dynamiclib -undefined dynamic_lookup -fPIC
else
EXT = .so
SHARED = -shared -fPIC
endif

all: $(SRCS:.c=)

%: %.c
	$(CC) $(SHARED) -o $@$(EXT) $< -I../../headers

clean:
	rm -f *.so *.dylib
