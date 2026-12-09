#include "mila.h"
#include <sys/ioctl.h>
#include <string.h>
#include <termios.h>
#include <errno.h>
#include <unistd.h>

Value* native_mila_termios_get_cursor(Env* env, int argc, Value** argv) {
    struct termios orig_termios, raw;
    int fd;
    if (argc == 1 && is_numeric(argv[0]))
    	fd = to_int(argv[0]); // which tty?
    else if (argc == 0)
        fd = STDOUT_FILENO;
    else
        return verror("Unexpected argument.");

    if (tcgetattr(fd, &orig_termios) == -1) return verror("tcgetattr: %s", strerror(errno));

    raw = orig_termios;
    raw.c_lflag &= ~(ECHO | ICANON);
    if (tcsetattr(fd, TCSANOW, &raw) == -1) return verror("tcsetattr: %s", strerror(errno));

    if (write(fd, "\033[6n", 4) != 4) {
        tcsetattr(fd, TCSAFLUSH, &orig_termios);
        return verror("tcgetattr: %s", strerror(errno));
    }

    char buf[32];
    unsigned int i = 0;
    int err = 0;
    int clean = 0;
    size_t temp_errno;

    while (i < sizeof(buf) - 1) {
        if ((err = read(fd, &buf[i], 1)) != 1) {
            temp_errno = errno;
            if (err == -1) goto read_fail; // other err
            else goto eof_fail; // EOF handling
        }
        if (buf[i] == 'R') {
            i++;
            clean = 1;
            break;
        }
        i++;
    }
    buf[i] = '\0';

    if (!clean) {
        tcsetattr(fd, TCSANOW, &orig_termios);
        return verror("termios.get_cursor: Returned invalid cursor position, somehow you got a screen so large it couldnt fit the digits in. (or your terminal is bugged), yes this error is intentionally long to get your attention.");
    }

    temp_errno = errno; // NOTE: only read when failure is certain
    tcsetattr(fd, TCSANOW, &orig_termios);

    int rows, cols;
    if (buf[0] != '\033' || buf[1] != '[') return verror("Unexpected character sequence: \\x%X%s", buf[0], buf+1);
    if (sscanf(&buf[2], "%d;%d", &rows, &cols) != 2) return verror("tcgetattr: %s", strerror(temp_errno));
    Value* a, *b, *res = make_list(a=vint(cols), b=vint(rows), NULL);
    return res;

read_fail:;
    tcsetattr(fd, TCSANOW, &orig_termios);
    return verror("termios.get_cursor: %zu: %s", temp_errno, strerror(temp_errno));

eof_fail:;
    tcsetattr(fd, TCSANOW, &orig_termios);
    return verror("termios.get_cursor: unexpected EOF");
}

Value* native_mila_termios_get_console_dim(Env* env, int argc, Value** argv) {
    int fd;
    if (argc == 1 && is_numeric(argv[0]))
        fd = to_int(argv[0]); // which tty?
    else if (argc == 0)
        fd = STDOUT_FILENO;
    else
        return verror("Unexpected argument.");
    struct winsize ws;

    if (ioctl(fd, TIOCGWINSZ, &ws) == -1)
        return verror("ioctl(TIOCGWINSZ): %s", strerror(errno));

    if (ws.ws_col == 0 || ws.ws_row == 0)
        return verror("Terminal dimensions unavailable");

    return make_list(
        vint(ws.ws_col),
        vint(ws.ws_row),
        NULL
    );
}

int _mila_lib_init(Env* env) {
    env_builtins_init();
    return 0;
}

void _mila_lib_deinit(Env* env) {
    env_builtins_deinit();
}

const NativeEntry lib_function_entries[] = {
    {"termios.get_cursor", native_mila_termios_get_cursor},
    {"termios.get_console_dimensions", native_mila_termios_get_console_dim},
    {NULL, NULL}
};