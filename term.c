/*
 * term.c - 终端原始模式、按键解析、UTF-8 宽度计算与逐行绘制。
 *
 * 不依赖 ncurses，直接使用 ANSI/VT 转义序列，方便在 Linux 和 Termux
 * 上现场编译。
 */
#include "rvorg.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>
#include <wchar.h>

static struct termios g_saved_termios;
static int g_raw_active;
static int g_screen_active;
static int g_atexit_registered;
static volatile sig_atomic_t g_resize_pending;

static const char ENTER_SCREEN[] = "\x1b[?1049h\x1b[?25l\x1b[2J\x1b[H";
static const char LEAVE_SCREEN[] = "\x1b[0m\x1b[?25h\x1b[?1049l";

static void write_all(int fd, const char *s)
{
    size_t len = strlen(s);
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, s + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        off += (size_t)n;
    }
}

static void restore_terminal(void)
{
    if (g_screen_active) {
        write_all(STDOUT_FILENO, LEAVE_SCREEN);
        g_screen_active = 0;
    }
    if (g_raw_active) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_termios);
        g_raw_active = 0;
    }
}

static void on_winch(int sig)
{
    (void)sig;
    g_resize_pending = 1;
}

static void on_fatal_signal(int sig)
{
    restore_terminal();
    _exit(128 + sig);
}

static void on_exit_cleanup(void)
{
    rv_term_leave();
}

static void install_signals(void)
{
    struct sigaction sa;

    memset(&sa, 0, sizeof(sa));
    sigemptyset(&sa.sa_mask);
    sa.sa_handler = on_winch;
    sigaction(SIGWINCH, &sa, NULL);

    sa.sa_handler = on_fatal_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sigaction(SIGQUIT, &sa, NULL);
}

int rv_term_is_tty(void)
{
    return isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
}

void rv_term_enter(void)
{
    struct termios raw;

    if (g_screen_active)
        return;
    if (tcgetattr(STDIN_FILENO, &g_saved_termios) != 0)
        return;

    raw = g_saved_termios;
    raw.c_iflag &= (tcflag_t)~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= (tcflag_t)~OPOST;
    raw.c_cflag |= CS8;
    raw.c_lflag &= (tcflag_t)~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;

    install_signals();
    if (!g_atexit_registered) {
        atexit(on_exit_cleanup);
        g_atexit_registered = 1;
    }
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) != 0)
        return;
    g_raw_active = 1;
    g_screen_active = 1;
    fputs(ENTER_SCREEN, stdout);
    fflush(stdout);
}

void rv_term_leave(void)
{
    if (g_screen_active) {
        fputs(LEAVE_SCREEN, stdout);
        fflush(stdout);
        g_screen_active = 0;
    }
    if (g_raw_active) {
        tcsetattr(STDIN_FILENO, TCSANOW, &g_saved_termios);
        g_raw_active = 0;
    }
}

void rv_term_clear(void)
{
    fputs("\x1b[2J\x1b[H", stdout);
    fflush(stdout);
}

void rv_term_size(int *rows, int *cols)
{
    struct winsize ws;
    int r = 24;
    int c = 80;

    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0) {
        if (ws.ws_row > 0)
            r = (int)ws.ws_row;
        if (ws.ws_col > 0)
            c = (int)ws.ws_col;
    } else {
        const char *env_rows = getenv("LINES");
        const char *env_cols = getenv("COLUMNS");
        if (env_rows && atoi(env_rows) > 0)
            r = atoi(env_rows);
        if (env_cols && atoi(env_cols) > 0)
            c = atoi(env_cols);
    }

    if (r < 8)
        r = 8;
    if (r > 500)
        r = 500;
    if (c < 20)
        c = 20;
    if (c > 1000)
        c = 1000;
    *rows = r;
    *cols = c;
}

void rv_frame_open(RvFrame *frame)
{
    rv_term_size(&frame->rows, &frame->cols);
    frame->row = 0;
    fputs("\x1b[?25l\x1b[H", stdout);
}

size_t rv_utf8_decode(const char *s, uint32_t *out)
{
    const unsigned char *bytes = (const unsigned char *)s;
    unsigned char c = bytes[0];
    uint32_t cp;

    if (c < 0x80) {
        *out = c;
        return 1;
    }
    if (c >= 0xC2 && c <= 0xDF && (bytes[1] & 0xC0) == 0x80) {
        *out = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(bytes[1] & 0x3F);
        return 2;
    }
    if (c >= 0xE0 && c <= 0xEF && (bytes[1] & 0xC0) == 0x80 &&
        (bytes[2] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)(bytes[1] & 0x3F) << 6) |
             (uint32_t)(bytes[2] & 0x3F);
        if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) {
            *out = 0xFFFD;
            return 1;
        }
        *out = cp;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4 && (bytes[1] & 0xC0) == 0x80 &&
        (bytes[2] & 0xC0) == 0x80 && (bytes[3] & 0xC0) == 0x80) {
        cp = ((uint32_t)(c & 0x07) << 18) | ((uint32_t)(bytes[1] & 0x3F) << 12) |
             ((uint32_t)(bytes[2] & 0x3F) << 6) | (uint32_t)(bytes[3] & 0x3F);
        if (cp < 0x10000 || cp > 0x10FFFF) {
            *out = 0xFFFD;
            return 1;
        }
        *out = cp;
        return 4;
    }
    *out = 0xFFFD;
    return 1;
}

static int is_zero_width(uint32_t cp)
{
    if (cp >= 0x0300 && cp <= 0x036F)
        return 1;
    if (cp >= 0x0483 && cp <= 0x0489)
        return 1;
    if (cp >= 0x0591 && cp <= 0x05BD)
        return 1;
    if (cp == 0x05BF || (cp >= 0x05C1 && cp <= 0x05C2))
        return 1;
    if ((cp >= 0x0610 && cp <= 0x061A) ||
        (cp >= 0x064B && cp <= 0x065F))
        return 1;
    if ((cp >= 0x1AB0 && cp <= 0x1AFF) ||
        (cp >= 0x1DC0 && cp <= 0x1DFF))
        return 1;
    if ((cp >= 0x200B && cp <= 0x200F) ||
        (cp >= 0x202A && cp <= 0x202E) ||
        (cp >= 0x2060 && cp <= 0x206F))
        return 1;
    if ((cp >= 0x20D0 && cp <= 0x20FF) ||
        (cp >= 0xFE00 && cp <= 0xFE0F) ||
        (cp >= 0xFE20 && cp <= 0xFE2F))
        return 1;
    if (cp >= 0xE0100 && cp <= 0xE01EF)
        return 1;
    return 0;
}

static int is_wide(uint32_t cp)
{
    if (cp >= 0x1100 && cp <= 0x115F)
        return 1;
    if (cp == 0x2329 || cp == 0x232A)
        return 1;
    if (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F)
        return 1;
    if (cp >= 0xAC00 && cp <= 0xD7A3)
        return 1;
    if (cp >= 0xF900 && cp <= 0xFAFF)
        return 1;
    if (cp >= 0xFE10 && cp <= 0xFE19)
        return 1;
    if (cp >= 0xFE30 && cp <= 0xFE6F)
        return 1;
    if (cp >= 0xFF00 && cp <= 0xFF60)
        return 1;
    if (cp >= 0xFFE0 && cp <= 0xFFE6)
        return 1;
    if (cp >= 0x1B000 && cp <= 0x1B2FF)
        return 1;
    if (cp >= 0x1F300 && cp <= 0x1FAFF)
        return 1;
    if (cp >= 0x20000 && cp <= 0x3FFFD)
        return 1;
    return 0;
}

int rv_codepoint_width(uint32_t cp)
{
    int width;

    if (cp == 0)
        return 0;
    if (is_zero_width(cp))
        return 0;
    if (is_wide(cp))
        return 2;
    width = wcwidth((wchar_t)cp);
    return width < 0 ? 1 : width;
}

int rv_utf8_width(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    int width = 0;

    while (*p) {
        uint32_t cp;
        size_t len = rv_utf8_decode((const char *)p, &cp);
        width += rv_codepoint_width(cp);
        p += len;
    }
    return width;
}

size_t rv_utf8_prev(const char *s, size_t len)
{
    if (len == 0)
        return 0;
    len--;
    while (len > 0 && ((unsigned char)s[len] & 0xC0) == 0x80)
        len--;
    return len;
}

static void print_clipped(const char *s, int max_cols)
{
    const unsigned char *p = (const unsigned char *)s;
    int used = 0;

    while (*p) {
        if (*p == 0x1B) {
            fputc(*p++, stdout);
            if (*p == '[') {
                fputc(*p++, stdout);
                while (*p) {
                    unsigned char c = *p++;
                    fputc(c, stdout);
                    if (c >= 0x40 && c <= 0x7E)
                        break;
                }
            } else if (*p) {
                fputc(*p++, stdout);
            }
            continue;
        }
        {
            uint32_t cp;
            size_t len = rv_utf8_decode((const char *)p, &cp);
            int width = rv_codepoint_width(cp);
            if (used + width > max_cols)
                break;
            fwrite(p, 1, len, stdout);
            used += width;
            p += len;
        }
    }
}

void rv_frame_line(RvFrame *frame, const char *line)
{
    if (frame->row >= frame->rows)
        return;
    fputs("\x1b[2K", stdout);
    print_clipped(line, frame->cols);
    fputs("\x1b[0m", stdout);
    if (frame->row < frame->rows - 1)
        fputs("\r\n", stdout);
    frame->row++;
}

void rv_frame_finish(RvFrame *frame)
{
    while (frame->row < frame->rows)
        rv_frame_line(frame, "");
    fflush(stdout);
}

void rv_cursor_to(int row, int col)
{
    if (row < 1)
        row = 1;
    if (col < 1)
        col = 1;
    printf("\x1b[%d;%dH\x1b[?25h", row, col);
    fflush(stdout);
}

void rv_hide_cursor(void)
{
    fputs("\x1b[?25l", stdout);
    fflush(stdout);
}

void rv_sanitize(char *s)
{
    unsigned char *p = (unsigned char *)s;

    for (; *p; p++) {
        if (*p < 0x20 || *p == 0x7F)
            *p = ' ';
    }
}

static int wait_readable(int milliseconds)
{
    for (;;) {
        fd_set fds;
        struct timeval tv;
        int r;

        FD_ZERO(&fds);
        FD_SET(STDIN_FILENO, &fds);
        tv.tv_sec = milliseconds / 1000;
        tv.tv_usec = (milliseconds % 1000) * 1000;
        r = select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv);
        if (r < 0 && errno == EINTR)
            continue;
        return r;
    }
}

static int read_one_byte(int wait_ms)
{
    unsigned char c;
    ssize_t n;

    if (wait_ms >= 0) {
        int ready = wait_readable(wait_ms);
        if (ready <= 0)
            return -1;
    }
    do {
        n = read(STDIN_FILENO, &c, 1);
    } while (n < 0 && errno == EINTR);
    if (n != 1)
        return -1;
    return (int)c;
}

static int map_arrow_final(int final)
{
    switch (final) {
    case 'A':
        return RV_KEY_UP;
    case 'B':
        return RV_KEY_DOWN;
    case 'C':
        return RV_KEY_RIGHT;
    case 'D':
        return RV_KEY_LEFT;
    case 'H':
        return RV_KEY_HOME;
    case 'F':
        return RV_KEY_END;
    default:
        return 0;
    }
}

static int parse_csi_final(int final, const char *params)
{
    long number;

    if (final == '~') {
        number = strtol(params, NULL, 10);
        switch (number) {
        case 1:
        case 7:
            return RV_KEY_HOME;
        case 4:
        case 8:
            return RV_KEY_END;
        case 3:
            return RV_KEY_DELETE;
        case 5:
            return RV_KEY_PAGEUP;
        case 6:
            return RV_KEY_PAGEDOWN;
        default:
            return 0;
        }
    }
    return map_arrow_final(final);
}

int rv_term_read_key(void)
{
    int first;

    for (;;) {
        if (g_resize_pending) {
            g_resize_pending = 0;
            return RV_KEY_RESIZE;
        }
        {
            int ready = wait_readable(250);
            if (ready == 0)
                continue;
            if (ready < 0)
                return RV_KEY_EOF;
        }
        first = read_one_byte(-1);
        if (first < 0)
            return RV_KEY_EOF;
        break;
    }

    if (first == 0x1B) {
        int second = read_one_byte(35);
        if (second < 0)
            return RV_KEY_ESCAPE;
        if (second == '[') {
            char params[32];
            size_t len = 0;
            int final = 0;

            for (;;) {
                int c = read_one_byte(35);
                if (c < 0)
                    return 0;
                if (c >= 0x40 && c <= 0x7E) {
                    final = c;
                    break;
                }
                if (len + 1 < sizeof(params))
                    params[len++] = (char)c;
            }
            params[len] = '\0';
            return parse_csi_final(final, params);
        }
        if (second == 'O') {
            int final = read_one_byte(35);
            if (final < 0)
                return 0;
            return map_arrow_final(final);
        }
        return 0; /* Alt+... 忽略，避免误触发取消 */
    }

    if (first == '\r' || first == '\n')
        return RV_KEY_ENTER;
    if (first == 127 || first == 8)
        return RV_KEY_BACKSPACE;
    return first;
}

static char *mask_copy(const char *input)
{
    const unsigned char *p = (const unsigned char *)input;
    size_t bytes = strlen(input);
    char *masked = malloc(bytes + 1);
    size_t out = 0;

    if (!masked)
        return NULL;
    while (*p) {
        uint32_t cp;
        size_t len = rv_utf8_decode((const char *)p, &cp);
        masked[out++] = '*';
        p += len;
    }
    masked[out] = '\0';
    return masked;
}

int rv_input_line(const char *prompt, const char *input, int masked,
                  const char *placeholder, int cols,
                  char *out, size_t out_size)
{
    char *masked_copy = NULL;
    const char *display = input;
    size_t display_len;
    int prompt_width;
    int limit;
    int total_width;
    size_t start = 0;
    int suffix_width;
    int n;
    size_t used;

    if (!out || out_size == 0)
        return 1;
    if (!prompt)
        prompt = "";
    if (!input)
        input = "";

    prompt_width = rv_utf8_width(prompt);
    /* 留一列给光标，避免输入填满整行后触发终端自动换行。 */
    limit = cols - prompt_width - 1;
    if (limit < 0)
        limit = 0;

    if (input[0] == '\0') {
        if (placeholder && placeholder[0] != '\0') {
            snprintf(out, out_size,
                     "\x1b[1;32m%s\x1b[0m\x1b[2;37m%s\x1b[0m",
                     prompt, placeholder);
        } else {
            snprintf(out, out_size, "\x1b[1;32m%s\x1b[0m", prompt);
        }
        n = prompt_width + 1;
        if (n > cols)
            n = cols;
        return n;
    }

    if (masked) {
        masked_copy = mask_copy(input);
        if (!masked_copy) {
            snprintf(out, out_size, "\x1b[1;32m%s\x1b[0m", prompt);
            n = prompt_width + 1;
            if (n > cols)
                n = cols;
            return n;
        }
        display = masked_copy;
    }

    display_len = strlen(display);
    total_width = rv_utf8_width(display);
    suffix_width = total_width;

    while (start < display_len && suffix_width > limit) {
        uint32_t cp;
        size_t len = rv_utf8_decode(display + start, &cp);
        suffix_width -= rv_codepoint_width(cp);
        start += len;
    }

    used = (size_t)snprintf(out, out_size, "\x1b[1;32m%s\x1b[0m", prompt);
    if (used < out_size) {
        size_t available = out_size - used - 1;
        size_t copy_len = display_len - start;

        if (copy_len > available)
            copy_len = available;
        memcpy(out + used, display + start, copy_len);
        used += copy_len;
        out[used] = '\0';
    }
    if (used + 5 < out_size) {
        memcpy(out + used, "\x1b[0m", 4);
        used += 4;
        out[used] = '\0';
    }

    free(masked_copy);
    n = prompt_width + suffix_width + 1;
    if (n > cols)
        n = cols;
    return n;
}
