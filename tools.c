/*
 * tools.c - Agent 可用的本地工具：执行命令、读文件、写文件、列目录。
 */
#include "rvorg.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "jsonlite.h"

#define TOOL_OUTPUT_MAX (64 * 1024)
#define READ_FILE_MAX (128 * 1024)
#define LIST_MAX 1000

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} TBuf;

static void tbuf_init(TBuf *b)
{
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static void tbuf_free(TBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int tbuf_reserve(TBuf *b, size_t extra)
{
    size_t need;
    size_t cap;
    char *p;

    if (b->len > (size_t)-1 - extra)
        return -1;
    need = b->len + extra;
    if (need + 1 <= b->cap)
        return 0;
    cap = b->cap ? b->cap : 256;
    while (cap < need + 1) {
        if (cap > ((size_t)-1) / 2)
            return -1;
        cap *= 2;
    }
    p = realloc(b->data, cap);
    if (!p)
        return -1;
    b->data = p;
    b->cap = cap;
    return 0;
}

static int tbuf_append(TBuf *b, const char *s, size_t n)
{
    if (tbuf_reserve(b, n) != 0)
        return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int tbuf_puts(TBuf *b, const char *s)
{
    return tbuf_append(b, s, strlen(s));
}

static int tbuf_putc(TBuf *b, char c)
{
    return tbuf_append(b, &c, 1);
}

static char *tbuf_take(TBuf *b)
{
    if (!b->data)
        return strdup("");
    return b->data;
}

/* 将任意字节转成合法 UTF-8；NUL 和非法字节替换成 '?'。 */
static char *utf8_sanitize(const char *data, size_t len)
{
    TBuf out;
    size_t i = 0;

    tbuf_init(&out);
    if (tbuf_reserve(&out, len + 1) != 0)
        return NULL;
    while (i < len) {
        unsigned char c = (unsigned char)data[i];
        uint32_t cp;
        size_t n;

        if (c == '\0') {
            if (tbuf_putc(&out, ' ') != 0)
                goto fail;
            i++;
            continue;
        }
        n = rv_utf8_decode(data + i, &cp);
        if (n == 0 || i + n > len) {
            if (tbuf_putc(&out, '?') != 0)
                goto fail;
            i++;
            continue;
        }
        if (cp == 0xFFFD && n == 1) {
            if (tbuf_putc(&out, '?') != 0)
                goto fail;
            i++;
            continue;
        }
        if (cp == 0x1B) {
            if (tbuf_putc(&out, '?') != 0)
                goto fail;
        } else {
            if (tbuf_append(&out, data + i, n) != 0)
                goto fail;
        }
        i += n;
    }
    return tbuf_take(&out);

fail:
    tbuf_free(&out);
    return NULL;
}

static char *one_line(const char *text, size_t max_len)
{
    char *clean;
    size_t len;
    size_t i;

    if (!text)
        return strdup("");
    clean = utf8_sanitize(text, strlen(text));
    if (!clean)
        return NULL;
    for (i = 0; clean[i]; i++) {
        if (clean[i] == '\n' || clean[i] == '\r' || clean[i] == '\t')
            clean[i] = ' ';
    }
    len = strlen(clean);
    if (len > max_len) {
        char *short_text;
        size_t cut = max_len;

        /* 不要在 UTF-8 多字节字符中间截断。 */
        while (cut > 0 &&
               ((unsigned char)clean[cut] & 0xC0) == 0x80)
            cut--;
        short_text = malloc(cut + 4);
        if (!short_text) {
            free(clean);
            return NULL;
        }
        memcpy(short_text, clean, cut);
        memcpy(short_text + cut, "...", 3);
        short_text[cut + 3] = '\0';
        free(clean);
        clean = short_text;
    }
    return clean;
}

static int parse_int_arg(const Jv *root, const char *key, int default_value,
                         int min_value, int max_value)
{
    double number;

    if (!jv_number(jv_get(root, key), &number))
        return default_value;
    if (number < min_value)
        return min_value;
    if (number > max_value)
        return max_value;
    return (int)number;
}

static const char *arg_string(const Jv *root, const char *key)
{
    return jv_string(jv_get(root, key));
}

int rv_tool_needs_approval(const char *name)
{
    return name &&
           (strcmp(name, "run_command") == 0 || strcmp(name, "write_file") == 0);
}

char *rv_tool_preview(const char *name, const char *arguments)
{
    Jv *root = jv_parse(arguments ? arguments : "{}");
    const char *command = arg_string(root, "command");
    const char *path = arg_string(root, "path");
    const char *content = arg_string(root, "content");
    TBuf out;
    char *one;
    int start_line;
    int line_count;

    tbuf_init(&out);
    if (name && strcmp(name, "run_command") == 0) {
        tbuf_puts(&out, "run_command: ");
        tbuf_puts(&out, command ? command : "(缺少 command)");
    } else if (name && strcmp(name, "read_file") == 0) {
        start_line = parse_int_arg(root, "start_line", 1, 1, 100000000);
        line_count = parse_int_arg(root, "line_count", 200, 1, 1000);
        tbuf_puts(&out, "read_file: ");
        tbuf_puts(&out, path ? path : "(缺少 path)");
        if (start_line != 1 || line_count != 200) {
            char extra[64];
            snprintf(extra, sizeof(extra), " (line %d, %d lines)",
                     start_line, line_count);
            tbuf_puts(&out, extra);
        }
    } else if (name && strcmp(name, "write_file") == 0) {
        char extra[64];
        snprintf(extra, sizeof(extra), "write_file: %s (%zu 字节)",
                 path ? path : "(缺少 path)", content ? strlen(content) : 0);
        tbuf_puts(&out, extra);
        if (content && *content) {
            tbuf_puts(&out, " 内容预览: ");
            tbuf_puts(&out, content);
        }
    } else if (name && strcmp(name, "list_files") == 0) {
        tbuf_puts(&out, "list_files: ");
        tbuf_puts(&out, path && *path ? path : ".");
    } else {
        tbuf_puts(&out, name ? name : "unknown");
        tbuf_puts(&out, " ");
        tbuf_puts(&out, arguments ? arguments : "");
    }
    jv_free(root);
    one = one_line(out.data ? out.data : "", 300);
    tbuf_free(&out);
    return one;
}

static int mkdir_parents(const char *path)
{
    char tmp[RVORG_PATH_MAX];
    char *slash;
    size_t len = strlen(path);

    if (len >= sizeof(tmp))
        return -1;
    strcpy(tmp, path);
    slash = strrchr(tmp, '/');
    if (!slash)
        return 0;
    if (slash == tmp) {
        *slash = '\0';
    } else {
        *slash = '\0';
    }
    if (tmp[0] == '\0')
        return 0;
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static char *expand_tilde(const char *path)
{
    const char *home;
    char *out;
    size_t len;

    if (!path)
        return strdup("");
    if (path[0] != '~' || (path[1] != '/' && path[1] != '\0'))
        return strdup(path);
    home = getenv("HOME");
    if (!home)
        return strdup(path);
    len = strlen(home) + strlen(path + 1) + 1;
    out = malloc(len);
    if (!out)
        return NULL;
    snprintf(out, len, "%s%s", home, path + 1);
    return out;
}

static char *tool_read_file(const Jv *root)
{
    const char *raw_path = arg_string(root, "path");
    char *path;
    FILE *fp;
    char *line = NULL;
    size_t line_cap = 0;
    ssize_t n;
    long long line_no = 0;
    int start_line = parse_int_arg(root, "start_line", 1, 1, 100000000);
    int line_count = parse_int_arg(root, "line_count", 200, 1, 1000);
    int emitted = 0;
    TBuf out;
    char header[RVORG_PATH_MAX + 128];
    int truncated = 0;

    if (!raw_path || !*raw_path)
        return strdup("读取失败：缺少 path 参数");
    path = expand_tilde(raw_path);
    if (!path)
        return strdup("读取失败：内存不足");
    fp = fopen(path, "rb");
    if (!fp) {
        tbuf_init(&out);
        snprintf(header, sizeof(header), "读取失败：%s: %s", path, strerror(errno));
        tbuf_puts(&out, header);
        free(path);
        return tbuf_take(&out);
    }
    tbuf_init(&out);
    snprintf(header, sizeof(header), "path: %s\n", path);
    tbuf_puts(&out, header);
    while ((n = getline(&line, &line_cap, fp)) >= 0) {
        size_t content_len = (size_t)n;
        size_t limit;
        char numbuf[64];

        line_no++;
        if (memchr(line, '\0', (size_t)n)) {
            free(line);
            fclose(fp);
            tbuf_free(&out);
            free(path);
            return strdup("读取失败：文件看起来是二进制文件");
        }
        if (line_no < start_line)
            continue;
        if (emitted >= line_count)
            break;
        if (content_len > 0 && line[content_len - 1] == '\n')
            content_len--;
        if (content_len > 0 && line[content_len - 1] == '\r')
            content_len--;
        if (out.len > READ_FILE_MAX) {
            truncated = 1;
            break;
        }
        snprintf(numbuf, sizeof(numbuf), "%lld: ", line_no);
        if (tbuf_puts(&out, numbuf) != 0) {
            free(line);
            fclose(fp);
            tbuf_free(&out);
            free(path);
            return NULL;
        }
        limit = content_len;
        if (limit > 2000)
            limit = 2000;
        if (tbuf_append(&out, line, limit) != 0) {
            free(line);
            fclose(fp);
            tbuf_free(&out);
            free(path);
            return NULL;
        }
        if (limit < content_len && tbuf_puts(&out, "...") != 0) {
            free(line);
            fclose(fp);
            tbuf_free(&out);
            free(path);
            return NULL;
        }
        if (tbuf_putc(&out, '\n') != 0) {
            free(line);
            fclose(fp);
            tbuf_free(&out);
            free(path);
            return NULL;
        }
        emitted++;
    }
    if (ferror(fp))
        tbuf_puts(&out, "[读取错误]\n");
    if (emitted == 0)
        tbuf_puts(&out, "（没有可显示的行）\n");
    if (truncated)
        tbuf_puts(&out, "[输出已截断]\n");
    free(line);
    fclose(fp);
    free(path);
    return tbuf_take(&out);
}

static char *tool_write_file(const Jv *root)
{
    const char *raw_path = arg_string(root, "path");
    const char *content = arg_string(root, "content");
    char *path;
    FILE *fp;
    size_t content_len;
    TBuf out;
    char msg[RVORG_PATH_MAX + 128];

    if (!raw_path || !*raw_path)
        return strdup("写入失败：缺少 path 参数");
    if (!content)
        content = "";
    path = expand_tilde(raw_path);
    if (!path)
        return strdup("写入失败：内存不足");
    if (mkdir_parents(path) != 0) {
        tbuf_init(&out);
        snprintf(msg, sizeof(msg), "写入失败：无法创建目录 %s: %s",
                 path, strerror(errno));
        tbuf_puts(&out, msg);
        free(path);
        return tbuf_take(&out);
    }
    fp = fopen(path, "wb");
    if (!fp) {
        tbuf_init(&out);
        snprintf(msg, sizeof(msg), "写入失败：无法打开 %s: %s",
                 path, strerror(errno));
        tbuf_puts(&out, msg);
        free(path);
        return tbuf_take(&out);
    }
    content_len = strlen(content);
    if (content_len > 0 && fwrite(content, 1, content_len, fp) != content_len) {
        fclose(fp);
        tbuf_init(&out);
        snprintf(msg, sizeof(msg), "写入失败：写入 %s 时出错", path);
        tbuf_puts(&out, msg);
        free(path);
        return tbuf_take(&out);
    }
    if (fclose(fp) != 0) {
        tbuf_init(&out);
        snprintf(msg, sizeof(msg), "写入失败：关闭 %s 时出错", path);
        tbuf_puts(&out, msg);
        free(path);
        return tbuf_take(&out);
    }
    tbuf_init(&out);
    snprintf(msg, sizeof(msg), "已写入文件: %s (%zu 字节)", path, content_len);
    tbuf_puts(&out, msg);
    free(path);
    return tbuf_take(&out);
}

static int compare_names(const void *a, const void *b)
{
    const char *const *sa = a;
    const char *const *sb = b;
    return strcmp(*sa, *sb);
}

static char *tool_list_files(const Jv *root)
{
    const char *raw_path = arg_string(root, "path");
    char *path;
    DIR *dir;
    struct dirent *entry;
    char **names = NULL;
    size_t count = 0;
    size_t cap = 0;
    size_t i;
    TBuf out;
    char line[RVORG_PATH_MAX + 256];

    if (!raw_path || !*raw_path)
        raw_path = ".";
    path = expand_tilde(raw_path);
    if (!path)
        return strdup("列目录失败：内存不足");
    dir = opendir(path);
    if (!dir) {
        tbuf_init(&out);
        snprintf(line, sizeof(line), "列目录失败：%s: %s", path, strerror(errno));
        tbuf_puts(&out, line);
        free(path);
        return tbuf_take(&out);
    }
    while ((entry = readdir(dir)) != NULL) {
        char **grown;
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0)
            continue;
        if (count >= LIST_MAX)
            break;
        if (count == cap) {
            size_t new_cap = cap ? cap * 2 : 32;
            grown = realloc(names, new_cap * sizeof(*grown));
            if (!grown)
                break;
            names = grown;
            cap = new_cap;
        }
        names[count] = strdup(entry->d_name);
        if (!names[count])
            break;
        count++;
    }
    closedir(dir);
    if (count > 1)
        qsort(names, count, sizeof(*names), compare_names);
    tbuf_init(&out);
    snprintf(line, sizeof(line), "目录: %s\n", path);
    tbuf_puts(&out, line);
    for (i = 0; i < count; i++) {
        char full[RVORG_PATH_MAX];
        struct stat st;
        size_t n;

        if (snprintf(full, sizeof(full), "%s/%s", path, names[i]) >= (int)sizeof(full)) {
            tbuf_puts(&out, "? ");
            tbuf_puts(&out, names[i]);
            tbuf_puts(&out, "\n");
            free(names[i]);
            continue;
        }
        if (stat(full, &st) == 0) {
            if (S_ISDIR(st.st_mode))
                snprintf(line, sizeof(line), "d  %s/\n", names[i]);
            else
                snprintf(line, sizeof(line), "f  %s  (%lld 字节)\n",
                         names[i], (long long)st.st_size);
        } else {
            snprintf(line, sizeof(line), "?  %s\n", names[i]);
        }
        n = strlen(line);
        tbuf_append(&out, line, n);
        free(names[i]);
    }
    free(names);
    if (count >= LIST_MAX)
        tbuf_puts(&out, "[列表已截断]\n");
    free(path);
    return tbuf_take(&out);
}

static long long monotonic_ms(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return (long long)time(NULL) * 1000LL;
    return (long long)ts.tv_sec * 1000LL + (long long)ts.tv_nsec / 1000000LL;
}

static void sleep_short(void)
{
    struct timespec ts;

    ts.tv_sec = 0;
    ts.tv_nsec = 10000000L;
    nanosleep(&ts, NULL);
}

static char *tool_run_command(const Jv *root)
{
    const char *command = arg_string(root, "command");
    int timeout = parse_int_arg(root, "timeout", 30, 1, 120);
    int pipefd[2];
    pid_t pid;
    TBuf out;
    char *sanitized = NULL;
    int timed_out = 0;
    int truncated = 0;
    int status = 0;
    long long deadline;
    char header[256];

    if (!command || !*command)
        return strdup("执行失败：缺少 command 参数");
    if (pipe(pipefd) != 0)
        return strdup("执行失败：无法创建管道");
    pid = fork();
    if (pid < 0) {
        close(pipefd[0]);
        close(pipefd[1]);
        return strdup("执行失败：无法创建子进程");
    }
    if (pid == 0) {
        int devnull;
        setpgid(0, 0);
        devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            close(devnull);
        }
        dup2(pipefd[1], STDOUT_FILENO);
        dup2(pipefd[1], STDERR_FILENO);
        close(pipefd[0]);
        close(pipefd[1]);
        execl("/bin/sh", "sh", "-c", command, (char *)NULL);
        _exit(127);
    }
    close(pipefd[1]);
    (void)setpgid(pid, pid);
    tbuf_init(&out);
    deadline = monotonic_ms() + (long long)timeout * 1000LL;

    for (;;) {
        fd_set fds;
        struct timeval tv;
        long long remaining;
        int ready;
        char buf[4096];
        ssize_t n;

        remaining = deadline - monotonic_ms();
        if (remaining <= 0) {
            timed_out = 1;
            break;
        }
        FD_ZERO(&fds);
        FD_SET(pipefd[0], &fds);
        tv.tv_sec = (time_t)(remaining / 1000);
        tv.tv_usec = (suseconds_t)((remaining % 1000) * 1000);
        ready = select(pipefd[0] + 1, &fds, NULL, NULL, &tv);
        if (ready < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (ready == 0) {
            timed_out = 1;
            break;
        }
        n = read(pipefd[0], buf, sizeof(buf));
        if (n < 0) {
            if (errno == EINTR)
                continue;
            break;
        }
        if (n == 0)
            break;
        if (out.len < TOOL_OUTPUT_MAX) {
            size_t room = TOOL_OUTPUT_MAX - out.len;
            size_t take = (size_t)n < room ? (size_t)n : room;
            if (tbuf_append(&out, buf, take) != 0)
                break;
            if (take < (size_t)n)
                truncated = 1;
        } else {
            truncated = 1;
        }
    }
    close(pipefd[0]);

    if (!timed_out) {
        for (;;) {
            pid_t wait_result;
            long long remaining = deadline - monotonic_ms();
            if (remaining <= 0) {
                timed_out = 1;
                break;
            }
            wait_result = waitpid(pid, &status, WNOHANG);
            if (wait_result == pid)
                break;
            if (wait_result < 0) {
                if (errno == EINTR)
                    continue;
                break;
            }
            sleep_short();
        }
    }
    if (timed_out) {
        kill(-pid, SIGKILL);
        kill(pid, SIGKILL);
    }
    for (;;) {
        pid_t wait_result = waitpid(pid, &status, 0);
        if (wait_result == pid)
            break;
        if (wait_result < 0 && errno == EINTR)
            continue;
        break;
    }

    if (out.data)
        sanitized = utf8_sanitize(out.data, out.len);
    tbuf_free(&out);
    if (!sanitized)
        sanitized = strdup("");

    if (timed_out)
        snprintf(header, sizeof(header), "命令执行超时（%d 秒），已终止。\n", timeout);
    else if (WIFEXITED(status))
        snprintf(header, sizeof(header), "退出码: %d\n", WEXITSTATUS(status));
    else if (WIFSIGNALED(status))
        snprintf(header, sizeof(header), "被信号终止: %d\n", WTERMSIG(status));
    else
        snprintf(header, sizeof(header), "命令已结束。\n");

    tbuf_init(&out);
    tbuf_puts(&out, header);
    tbuf_puts(&out, "输出:\n");
    tbuf_puts(&out, sanitized ? sanitized : "");
    if (out.len > 0 && out.data[out.len - 1] != '\n')
        tbuf_putc(&out, '\n');
    if (truncated)
        tbuf_puts(&out, "[输出已截断]\n");
    if (!sanitized || !*sanitized)
        tbuf_puts(&out, "（无输出）\n");
    free(sanitized);
    return tbuf_take(&out);
}

char *rv_tool_execute(const char *name, const char *arguments,
                      char *err, size_t err_size)
{
    Jv *root;
    char *result;
    char *clean;

    if (err && err_size)
        err[0] = '\0';
    if (!name)
        return strdup("未知工具");
    root = jv_parse(arguments ? arguments : "{}");
    if (!root)
        return strdup("工具参数不是合法 JSON");

    if (strcmp(name, "run_command") == 0)
        result = tool_run_command(root);
    else if (strcmp(name, "read_file") == 0)
        result = tool_read_file(root);
    else if (strcmp(name, "write_file") == 0)
        result = tool_write_file(root);
    else if (strcmp(name, "list_files") == 0)
        result = tool_list_files(root);
    else {
        TBuf out;
        tbuf_init(&out);
        tbuf_puts(&out, "未知工具: ");
        tbuf_puts(&out, name);
        result = tbuf_take(&out);
    }
    jv_free(root);
    if (!result) {
        if (err && err_size)
            snprintf(err, err_size, "工具执行失败");
        return NULL;
    }
    clean = utf8_sanitize(result, strlen(result));
    free(result);
    if (!clean) {
        if (err && err_size)
            snprintf(err, err_size, "内存不足");
        return NULL;
    }
    return clean;
}
