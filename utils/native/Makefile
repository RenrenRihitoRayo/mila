
SRCS := $(wildcard *.c)

all: $(SRCS:.c=)

%: %.c
	gcc -lmila -fPIC -shared -o $@.so $< -I../../headers

clean:
	rm *.so

