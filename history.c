/*
 * history.c - 历史对话的保存、加载和扫描。
 *
 * 新版本使用 JSON 保存，能完整恢复 tool_calls 和 tool 结果。
 * 也兼容旧版本留下的 "rvorg 对话记录" 文本文件，但旧格式没有原始
 * tool_calls 参数，加载时会把工具调用/结果转换成普通 AI 文本。
 */
#include "rvorg.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "jsonlite.h"

#define CONV_MAX_FILE (32 * 1024 * 1024)

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} HBuf;

static void set_error(char *err, size_t err_size, const char *fmt, ...)
{
    va_list ap;

    if (!err || err_size == 0)
        return;
    va_start(ap, fmt);
    vsnprintf(err, err_size, fmt, ap);
    va_end(ap);
}

static void hb_free(HBuf *b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0;
    b->cap = 0;
}

static int hb_reserve(HBuf *b, size_t extra)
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

static int hb_append(HBuf *b, const char *s, size_t n)
{
    if (hb_reserve(b, n) != 0)
        return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int hb_puts(HBuf *b, const char *s)
{
    return hb_append(b, s, strlen(s));
}

static int hb_putc(HBuf *b, char c)
{
    return hb_append(b, &c, 1);
}

static int hb_json_string(HBuf *b, const char *text)
{
    const unsigned char *p = (const unsigned char *)(text ? text : "");

    if (hb_putc(b, '"') != 0)
        return -1;
    while (*p) {
        char tmp[8];

        switch (*p) {
        case '"':
            if (hb_append(b, "\\\"", 2) != 0)
                return -1;
            break;
        case '\\':
            if (hb_append(b, "\\\\", 2) != 0)
                return -1;
            break;
        case '\b':
            if (hb_append(b, "\\b", 2) != 0)
                return -1;
            break;
        case '\f':
            if (hb_append(b, "\\f", 2) != 0)
                return -1;
            break;
        case '\n':
            if (hb_append(b, "\\n", 2) != 0)
                return -1;
            break;
        case '\r':
            if (hb_append(b, "\\r", 2) != 0)
                return -1;
            break;
        case '\t':
            if (hb_append(b, "\\t", 2) != 0)
                return -1;
            break;
        default:
            if (*p < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned int)*p);
                if (hb_append(b, tmp, 6) != 0)
                    return -1;
            } else if (hb_putc(b, (char)*p) != 0) {
                return -1;
            }
            break;
        }
        p++;
    }
    return hb_putc(b, '"');
}

static int read_whole_file(const char *path, char **out, size_t *out_len,
                           char *err, size_t err_size)
{
    FILE *fp;
    long size;
    char *data;
    size_t read_len;

    *out = NULL;
    *out_len = 0;
    fp = fopen(path, "rb");
    if (!fp) {
        set_error(err, err_size, "无法打开 %s: %s", path, strerror(errno));
        return -1;
    }
    if (fseek(fp, 0, SEEK_END) != 0 || (size = ftell(fp)) < 0 ||
        fseek(fp, 0, SEEK_SET) != 0) {
        fclose(fp);
        set_error(err, err_size, "无法读取 %s", path);
        return -1;
    }
    if (size > CONV_MAX_FILE) {
        fclose(fp);
        set_error(err, err_size, "文件过大: %s", path);
        return -1;
    }
    data = malloc((size_t)size + 1);
    if (!data) {
        fclose(fp);
        set_error(err, err_size, "内存不足");
        return -1;
    }
    read_len = fread(data, 1, (size_t)size, fp);
    if (read_len != (size_t)size || ferror(fp)) {
        free(data);
        fclose(fp);
        set_error(err, err_size, "读取 %s 失败", path);
        return -1;
    }
    fclose(fp);
    data[read_len] = '\0';
    *out = data;
    *out_len = read_len;
    return 0;
}

static int ends_with_ci(const char *text, const char *suffix)
{
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);
    size_t i;

    if (text_len < suffix_len)
        return 0;
    for (i = 0; i < suffix_len; i++) {
        if (tolower((unsigned char)text[text_len - suffix_len + i]) !=
            tolower((unsigned char)suffix[i]))
            return 0;
    }
    return 1;
}

static void basename_no_ext(const char *path, char *out, size_t out_size)
{
    const char *base = strrchr(path, '/');
    char *dot;
    size_t len;

    base = base ? base + 1 : path;
    snprintf(out, out_size, "%s", base);
    dot = strrchr(out, '.');
    if (dot && dot != out)
        *dot = '\0';
    len = strlen(out);
    if (len == 0 && out_size > 1)
        snprintf(out, out_size, "conversation");
}

static void format_time(time_t t, char *out, size_t out_size)
{
    struct tm tm_value;

    if (!localtime_r(&t, &tm_value)) {
        out[0] = '\0';
        return;
    }
    if (strftime(out, out_size, "%Y-%m-%d %H:%M:%S", &tm_value) == 0)
        out[0] = '\0';
}

int rv_conversation_name_check(const char *name, char *err, size_t err_size)
{
    const unsigned char *p;
    size_t len;

    if (!name || !*name) {
        set_error(err, err_size, "对话名称不能为空");
        return -1;
    }
    len = strlen(name);
    if (len > 200) {
        set_error(err, err_size, "对话名称太长（最多 200 字节）");
        return -1;
    }
    if (name[0] == '.') {
        set_error(err, err_size, "对话名称不能以 . 开头");
        return -1;
    }
    for (p = (const unsigned char *)name; *p; p++) {
        if (*p == '/' || *p == '\\' || *p < 0x20 || *p == 0x7F) {
            set_error(err, err_size, "对话名称不能包含 /、\\ 或控制字符");
            return -1;
        }
    }
    return 0;
}

static int append_history_json(HBuf *json, const RvHistory *history)
{
    size_t i;

    if (hb_puts(json, ",\"messages\":[") != 0)
        return -1;
    for (i = 0; i < history->count; i++) {
        const RvMessage *message = &history->items[i];
        size_t j;

        if (i > 0 && hb_putc(json, ',') != 0)
            return -1;
        if (hb_puts(json, "{\"role\":") != 0 ||
            hb_json_string(json, message->role) != 0 ||
            hb_puts(json, ",\"content\":") != 0 ||
            hb_json_string(json, message->content ? message->content : "") != 0)
            return -1;
        if (strcmp(message->role, "assistant") == 0 &&
            message->tool_call_count > 0) {
            if (hb_puts(json, ",\"tool_calls\":[") != 0)
                return -1;
            for (j = 0; j < message->tool_call_count; j++) {
                const RvToolCall *call = &message->tool_calls[j];
                if (j > 0 && hb_putc(json, ',') != 0)
                    return -1;
                if (hb_puts(json, "{\"id\":") != 0 ||
                    hb_json_string(json, call->id) != 0 ||
                    hb_puts(json, ",\"type\":\"function\",\"function\":{\"name\":") != 0 ||
                    hb_json_string(json, call->name) != 0 ||
                    hb_puts(json, ",\"arguments\":") != 0 ||
                    hb_json_string(json, call->arguments) != 0 ||
                    hb_puts(json, "}}") != 0)
                    return -1;
            }
            if (hb_putc(json, ']') != 0)
                return -1;
        } else if (strcmp(message->role, "tool") == 0) {
            if (hb_puts(json, ",\"tool_call_id\":") != 0 ||
                hb_json_string(json, message->tool_call_id) != 0 ||
                hb_puts(json, ",\"name\":") != 0 ||
                hb_json_string(json, message->tool_name) != 0)
                return -1;
        }
        if (hb_putc(json, '}') != 0)
            return -1;
    }
    if (hb_puts(json, "]}") != 0)
        return -1;
    return 0;
}

static int write_all(int fd, const char *data, size_t len)
{
    size_t off = 0;

    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

int rv_conversation_save(const char *raw_name, const RvConfig *cfg,
                         const RvHistory *history,
                         char *out_path, size_t out_path_size,
                         char *err, size_t err_size)
{
    char name[RVORG_CONV_NAME_MAX];
    char dir[RVORG_PATH_MAX];
    char path[RVORG_PATH_MAX + RVORG_CONV_NAME_MAX + 32];
    char created[64];
    char stem[RVORG_CONV_NAME_MAX];
    time_t now;
    HBuf json;
    size_t stem_len;
    int attempt;
    int fd = -1;
    int n;

    if (!history || history->count == 0) {
        set_error(err, err_size, "还没有可保存的对话");
        return -1;
    }
    if (!raw_name)
        raw_name = "";
    snprintf(name, sizeof(name), "%s", raw_name);
    rv_trim(name);
    if (rv_conversation_name_check(name, err, err_size) != 0)
        return -1;
    if (rv_conv_dir(dir, sizeof(dir)) != 0) {
        set_error(err, err_size, "无法创建对话保存目录");
        return -1;
    }
    now = time(NULL);
    format_time(now, created, sizeof(created));

    memset(&json, 0, sizeof(json));
    if (hb_puts(&json, "{\"format\":\"rvorg-conversation\",\"version\":1,\"name\":") != 0 ||
        hb_json_string(&json, name) != 0 ||
        hb_puts(&json, ",\"model\":") != 0 ||
        hb_json_string(&json, cfg ? cfg->model : "") != 0 ||
        hb_puts(&json, ",\"created_at\":") != 0 ||
        hb_json_string(&json, created) != 0 ||
        append_history_json(&json, history) != 0) {
        hb_free(&json);
        set_error(err, err_size, "内存不足，无法生成对话文件");
        return -1;
    }

    snprintf(stem, sizeof(stem), "%s", name);
    stem_len = strlen(stem);
    if (ends_with_ci(stem, ".json")) {
        stem_len -= 5;
        stem[stem_len] = '\0';
    }
    for (attempt = 0; attempt < 1000; attempt++) {
        if (attempt == 0) {
            n = snprintf(path, sizeof(path), "%s/%s.json", dir, stem);
        } else {
            n = snprintf(path, sizeof(path), "%s/%s-%d.json", dir, stem, attempt);
        }
        if (n < 0 || (size_t)n >= sizeof(path)) {
            hb_free(&json);
            set_error(err, err_size, "保存路径过长");
            return -1;
        }
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL, S_IRUSR | S_IWUSR);
        if (fd >= 0)
            break;
        if (errno != EEXIST) {
            hb_free(&json);
            set_error(err, err_size, "无法创建对话文件: %s", strerror(errno));
            return -1;
        }
    }
    if (fd < 0) {
        hb_free(&json);
        set_error(err, err_size, "无法创建对话文件");
        return -1;
    }
    (void)fchmod(fd, S_IRUSR | S_IWUSR);
    {
        int write_failed = write_all(fd, json.data, json.len) != 0;
        int close_failed = close(fd) != 0;
        fd = -1;
        if (write_failed || close_failed) {
            unlink(path);
            hb_free(&json);
            set_error(err, err_size, "写入对话文件失败");
            return -1;
        }
    }
    hb_free(&json);
    if (strlen(path) >= out_path_size) {
        unlink(path);
        set_error(err, err_size, "保存路径过长");
        return -1;
    }
    if (out_path)
        strcpy(out_path, path);
    return 0;
}

static void free_tool_calls(RvToolCall *calls, size_t count)
{
    size_t i;

    if (!calls)
        return;
    for (i = 0; i < count; i++) {
        free(calls[i].id);
        free(calls[i].name);
        free(calls[i].arguments);
    }
    free(calls);
}

static int load_tool_calls(const Jv *message, RvToolCall **out, size_t *count,
                           char *err, size_t err_size)
{
    Jv *calls = jv_get(message, "tool_calls");
    size_t n = jv_length(calls);
    RvToolCall *result;
    size_t i;

    *out = NULL;
    *count = 0;
    if (n == 0)
        return 0;
    result = calloc(n, sizeof(*result));
    if (!result) {
        set_error(err, err_size, "内存不足");
        return -1;
    }
    for (i = 0; i < n; i++) {
        Jv *call = jv_at(calls, i);
        Jv *function = jv_get(call, "function");
        const char *id = jv_string(jv_get(call, "id"));
        const char *name = jv_string(jv_get(function, "name"));
        const char *arguments = jv_string(jv_get(function, "arguments"));
        char fallback_id[64];

        if (!name || !*name) {
            free_tool_calls(result, i);
            set_error(err, err_size, "历史对话中的工具调用不完整");
            return -1;
        }
        if (!id || !*id) {
            snprintf(fallback_id, sizeof(fallback_id), "call_history_%zu", i);
            id = fallback_id;
        }
        result[i].id = strdup(id);
        result[i].name = strdup(name);
        result[i].arguments = strdup(arguments ? arguments : "{}");
        if (!result[i].id || !result[i].name || !result[i].arguments) {
            free_tool_calls(result, i + 1);
            set_error(err, err_size, "内存不足");
            return -1;
        }
    }
    *out = result;
    *count = n;
    return 0;
}

static int load_json_conversation(const char *text, const char *fallback_name,
                                  RvHistory *out, char *name_out,
                                  size_t name_out_size,
                                  char *err, size_t err_size)
{
    Jv *root = jv_parse(text);
    Jv *messages;
    const char *format;
    const char *saved_name;
    RvHistory tmp;
    size_t i;
    int rc = -1;

    memset(&tmp, 0, sizeof(tmp));
    if (!root) {
        set_error(err, err_size, "对话文件不是合法 JSON");
        return -1;
    }
    format = jv_string(jv_get(root, "format"));
    if (!format || strcmp(format, "rvorg-conversation") != 0) {
        set_error(err, err_size, "不支持的对话文件格式");
        goto done;
    }
    messages = jv_get(root, "messages");
    if (!messages || jv_length(messages) == 0) {
        set_error(err, err_size, "对话文件中没有消息");
        goto done;
    }
    for (i = 0; i < jv_length(messages); i++) {
        Jv *message = jv_at(messages, i);
        const char *role = jv_string(jv_get(message, "role"));
        const char *content = jv_string(jv_get(message, "content"));

        if (!role)
            continue;
        if (strcmp(role, "user") == 0) {
            if (rv_history_push(&tmp, "user", content ? content : "") != 0)
                goto oom;
        } else if (strcmp(role, "assistant") == 0) {
            RvToolCall *calls = NULL;
            size_t call_count = 0;
            int push_rc;

            if (load_tool_calls(message, &calls, &call_count,
                                err, err_size) != 0)
                goto done;
            push_rc = rv_history_push_assistant(&tmp, content ? content : "",
                                                calls, call_count);
            free_tool_calls(calls, call_count);
            if (push_rc != 0)
                goto oom;
        } else if (strcmp(role, "tool") == 0) {
            const char *tool_call_id = jv_string(jv_get(message, "tool_call_id"));
            const char *name = jv_string(jv_get(message, "name"));

            if (!tool_call_id) {
                set_error(err, err_size, "历史对话中的工具结果缺少 tool_call_id");
                goto done;
            }
            if (rv_history_push_tool(&tmp, tool_call_id, name ? name : "",
                                     content ? content : "") != 0)
                goto oom;
        }
    }
    if (tmp.count == 0) {
        set_error(err, err_size, "对话文件中没有可加载的消息");
        goto done;
    }
    saved_name = jv_string(jv_get(root, "name"));
    if (!saved_name || !*saved_name)
        saved_name = fallback_name;
    if (name_out && name_out_size)
        snprintf(name_out, name_out_size, "%s", saved_name ? saved_name : "");
    *out = tmp;
    memset(&tmp, 0, sizeof(tmp));
    rc = 0;
    goto done;

oom:
    set_error(err, err_size, "内存不足，无法加载对话");

done:
    rv_history_free(&tmp);
    jv_free(root);
    return rc;
}

static const char AI_TOOL_PREFIX[] = "AI 工具调用: ";

static int parse_legacy_line_prefix(const char *line, size_t len,
                                    int *role, const char **rest,
                                    size_t *rest_len, const char **prefix_text)
{
    (void)prefix_text;
    if (len >= 6 && strncmp(line, "USER: ", 6) == 0) {
        *role = 1;
        *rest = line + 6;
        *rest_len = len - 6;
        return 1;
    }
    if (len >= sizeof(AI_TOOL_PREFIX) - 1 &&
        strncmp(line, AI_TOOL_PREFIX, sizeof(AI_TOOL_PREFIX) - 1) == 0) {
        *role = 2;
        *rest = line;
        *rest_len = len;
        return 1;
    }
    if (len >= 4 && strncmp(line, "AI: ", 4) == 0) {
        *role = 2;
        *rest = line + 4;
        *rest_len = len - 4;
        return 1;
    }
    if (len >= 5 && strncmp(line, "TOOL(", 5) == 0) {
        *role = 2;
        *rest = line;
        *rest_len = len;
        return 1;
    }
    return 0;
}

static int load_legacy_conversation(const char *text, const char *fallback_name,
                                    RvHistory *out, char *name_out,
                                    size_t name_out_size,
                                    char *err, size_t err_size)
{
    const char *p = text;
    RvHistory tmp;
    HBuf current;
    int have_message = 0;
    int current_role = 0;
    int in_body = 0;
    int rc = -1;

    memset(&tmp, 0, sizeof(tmp));
    memset(&current, 0, sizeof(current));
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        const char *line = p;
        int role = 0;
        const char *rest = NULL;
        size_t rest_len = 0;

        if (len > 0 && line[len - 1] == '\r')
            len--;
        p = nl ? nl + 1 : p + len;

        if (!in_body) {
            if (len >= 8) {
                size_t k;
                int all_equal = 1;
                for (k = 0; k < len; k++) {
                    if (line[k] != '=') {
                        all_equal = 0;
                        break;
                    }
                }
                if (all_equal) {
                    in_body = 1;
                    continue;
                }
            }
            if (p == text + strlen(text))
                break;
            continue;
        }
        if (parse_legacy_line_prefix(line, len, &role, &rest, &rest_len, NULL)) {
            if (have_message) {
                while (current.len > 0 &&
                       (current.data[current.len - 1] == '\n' ||
                        current.data[current.len - 1] == '\r'))
                    current.data[--current.len] = '\0';
                if (rv_history_push(&tmp,
                                    current_role == 1 ? "user" : "assistant",
                                    current.data ? current.data : "") != 0)
                    goto oom;
            }
            hb_free(&current);
            have_message = 1;
            current_role = role;
            if (rest_len >= sizeof(AI_TOOL_PREFIX) - 1 &&
                strncmp(line, AI_TOOL_PREFIX, sizeof(AI_TOOL_PREFIX) - 1) == 0) {
                if (hb_puts(&current, "工具调用: ") != 0 ||
                    hb_append(&current, rest + (sizeof(AI_TOOL_PREFIX) - 1),
                              rest_len - (sizeof(AI_TOOL_PREFIX) - 1)) != 0)
                    goto oom;
            } else if (rest_len >= 5 && strncmp(line, "TOOL(", 5) == 0) {
                const char *open = line + 5;
                const char *close = NULL;
                const char *scan;
                for (scan = open; scan + 2 < line + len; scan++) {
                    if (scan[0] == ')' && scan[1] == ':' && scan[2] == ' ') {
                        close = scan;
                        break;
                    }
                }
                if (close) {
                    if (hb_puts(&current, "工具结果(") != 0 ||
                        hb_append(&current, open, (size_t)(close - open)) != 0 ||
                        hb_puts(&current, "): ") != 0 ||
                        hb_append(&current, close + 3,
                                  (size_t)((line + len) - (close + 3))) != 0)
                        goto oom;
                } else {
                    if (hb_puts(&current, "工具结果: ") != 0 ||
                        hb_append(&current, line, len) != 0)
                        goto oom;
                }
            } else {
                if (hb_append(&current, rest, rest_len) != 0)
                    goto oom;
            }
            continue;
        }
        if (have_message) {
            if (hb_append(&current, line, len) != 0 || hb_putc(&current, '\n') != 0)
                goto oom;
        }
    }
    if (have_message) {
        while (current.len > 0 &&
               (current.data[current.len - 1] == '\n' ||
                current.data[current.len - 1] == '\r'))
            current.data[--current.len] = '\0';
        if (rv_history_push(&tmp,
                            current_role == 1 ? "user" : "assistant",
                            current.data ? current.data : "") != 0)
            goto oom;
    }
    hb_free(&current);
    if (tmp.count == 0) {
        set_error(err, err_size, "旧版对话文件中没有可加载的消息");
        goto done;
    }
    if (name_out && name_out_size)
        snprintf(name_out, name_out_size, "%s", fallback_name);
    *out = tmp;
    memset(&tmp, 0, sizeof(tmp));
    rc = 0;
    goto done;

oom:
    set_error(err, err_size, "内存不足，无法加载对话");

done:
    hb_free(&current);
    rv_history_free(&tmp);
    return rc;
}

int rv_conversation_load(const char *path, RvHistory *out,
                         char *name_out, size_t name_out_size,
                         char *err, size_t err_size)
{
    char *text = NULL;
    size_t text_len = 0;
    char fallback[RVORG_CONV_NAME_MAX];
    const char *first;
    int rc;

    if (!path || !out) {
        set_error(err, err_size, "无效的对话路径");
        return -1;
    }
    if (read_whole_file(path, &text, &text_len, err, err_size) != 0)
        return -1;
    basename_no_ext(path, fallback, sizeof(fallback));
    first = text;
    while (*first == ' ' || *first == '\t' || *first == '\r' || *first == '\n')
        first++;
    if (*first == '{') {
        rc = load_json_conversation(text, fallback, out, name_out,
                                    name_out_size, err, err_size);
    } else if (strncmp(first, "rvorg", 5) == 0) {
        rc = load_legacy_conversation(text, fallback, out, name_out,
                                      name_out_size, err, err_size);
    } else {
        set_error(err, err_size, "无法识别的对话文件格式");
        rc = -1;
    }
    free(text);
    return rc;
}

void rv_conversation_entries_free(RvConversationEntry *entries, size_t count)
{
    size_t i;

    if (!entries)
        return;
    for (i = 0; i < count; i++) {
        free(entries[i].path);
        free(entries[i].name);
        free(entries[i].model);
        free(entries[i].time_text);
    }
    free(entries);
}

static int entry_append(RvConversationEntry **entries, size_t *count,
                        size_t *cap, RvConversationEntry *entry)
{
    RvConversationEntry *grown;
    size_t new_cap;

    if (*count == *cap) {
        new_cap = *cap ? *cap * 2 : 16;
        if (new_cap < *cap)
            return -1;
        grown = realloc(*entries, new_cap * sizeof(*grown));
        if (!grown)
            return -1;
        *entries = grown;
        *cap = new_cap;
    }
    (*entries)[*count] = *entry;
    (*count)++;
    return 0;
}

static int load_entry_json(const char *path, const struct stat *st,
                           RvConversationEntry **entries,
                           size_t *count, size_t *cap,
                           char *err, size_t err_size)
{
    char *text = NULL;
    size_t text_len = 0;
    Jv *root = NULL;
    const char *format;
    const char *name;
    const char *model;
    char fallback[RVORG_CONV_NAME_MAX];
    char time_text[64];
    RvConversationEntry entry;
    int rc = 0;

    if (read_whole_file(path, &text, &text_len, err, err_size) != 0)
        return 0;
    root = jv_parse(text);
    if (!root)
        goto done;
    format = jv_string(jv_get(root, "format"));
    if (!format || strcmp(format, "rvorg-conversation") != 0)
        goto done;
    basename_no_ext(path, fallback, sizeof(fallback));
    name = jv_string(jv_get(root, "name"));
    model = jv_string(jv_get(root, "model"));
    memset(&entry, 0, sizeof(entry));
    entry.path = strdup(path);
    entry.name = strdup((name && *name) ? name : fallback);
    entry.model = strdup(model ? model : "");
    format_time(st->st_mtime, time_text, sizeof(time_text));
    entry.time_text = strdup(time_text);
    entry.message_count = jv_length(jv_get(root, "messages"));
    entry.mtime = (long long)st->st_mtime;
    entry.legacy = 0;
    if (!entry.path || !entry.name || !entry.model || !entry.time_text ||
        entry_append(entries, count, cap, &entry) != 0) {
        free(entry.path);
        free(entry.name);
        free(entry.model);
        free(entry.time_text);
        set_error(err, err_size, "内存不足");
        rc = -1;
        goto done;
    }
    rc = 1;

done:
    jv_free(root);
    free(text);
    (void)text_len;
    return rc;
}

static int load_entry_text(const char *path, const struct stat *st,
                           RvConversationEntry **entries,
                           size_t *count, size_t *cap,
                           char *err, size_t err_size)
{
    char *text = NULL;
    size_t text_len = 0;
    char fallback[RVORG_CONV_NAME_MAX];
    char model[RVORG_MODEL_MAX];
    char time_text[64];
    const char *p;
    const char *first_line;
    size_t first_len;
    int message_count = 0;
    RvConversationEntry entry;

    if (read_whole_file(path, &text, &text_len, err, err_size) != 0)
        return 0;
    p = text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    first_line = p;
    p = strchr(first_line, '\n');
    first_len = p ? (size_t)(p - first_line) : strlen(first_line);
    if (first_len > 0 && first_line[first_len - 1] == '\r')
        first_len--;
    if (first_len < 5 || strncmp(first_line, "rvorg", 5) != 0) {
        free(text);
        return 0;
    }
    model[0] = '\0';
    {
        const char *m = strstr(text, "模型: ");
        if (m) {
            const char *end;
            size_t len;
            m += strlen("模型: ");
            end = strchr(m, '\n');
            len = end ? (size_t)(end - m) : strlen(m);
            if (len >= sizeof(model))
                len = sizeof(model) - 1;
            memcpy(model, m, len);
            model[len] = '\0';
            rv_trim(model);
        }
    }
    {
        const char *line = text;
        int in_body = 0;
        while (*line) {
            const char *nl = strchr(line, '\n');
            size_t len = nl ? (size_t)(nl - line) : strlen(line);
            const char *scan = line;

            if (!in_body) {
                size_t k;
                int all_equal = (len >= 8);
                for (k = 0; k < len && all_equal; k++) {
                    if (line[k] != '=')
                        all_equal = 0;
                }
                if (all_equal) {
                    in_body = 1;
                    line = nl ? nl + 1 : line + len;
                    continue;
                }
            } else {
                if ((len >= 6 && strncmp(scan, "USER: ", 6) == 0) ||
                    (len >= 4 && strncmp(scan, "AI: ", 4) == 0) ||
                    (len >= sizeof(AI_TOOL_PREFIX) - 1 &&
                     strncmp(scan, AI_TOOL_PREFIX,
                             sizeof(AI_TOOL_PREFIX) - 1) == 0) ||
                    (len >= 5 && strncmp(scan, "TOOL(", 5) == 0))
                    message_count++;
            }
            line = nl ? nl + 1 : line + len;
        }
    }
    basename_no_ext(path, fallback, sizeof(fallback));
    memset(&entry, 0, sizeof(entry));
    entry.path = strdup(path);
    entry.name = strdup(fallback);
    entry.model = strdup(model);
    format_time(st->st_mtime, time_text, sizeof(time_text));
    entry.time_text = strdup(time_text);
    entry.message_count = (size_t)message_count;
    entry.mtime = (long long)st->st_mtime;
    entry.legacy = 1;
    if (!entry.path || !entry.name || !entry.model || !entry.time_text ||
        entry_append(entries, count, cap, &entry) != 0) {
        free(entry.path);
        free(entry.name);
        free(entry.model);
        free(entry.time_text);
        set_error(err, err_size, "内存不足");
        free(text);
        return -1;
    }
    free(text);
    (void)text_len;
    return 1;
}

static int compare_entries(const void *a, const void *b)
{
    const RvConversationEntry *ea = a;
    const RvConversationEntry *eb = b;

    if (ea->mtime < eb->mtime)
        return 1;
    if (ea->mtime > eb->mtime)
        return -1;
    return strcmp(ea->name, eb->name);
}

static int scan_dir(const char *dir, RvConversationEntry **entries,
                    size_t *count, size_t *cap, int depth,
                    char *err, size_t err_size)
{
    DIR *d;
    struct dirent *de;

    d = opendir(dir);
    if (!d) {
        if (depth == 0) {
            set_error(err, err_size, "无法打开目录 %s: %s", dir, strerror(errno));
            return -1;
        }
        return 0;
    }
    while ((de = readdir(d)) != NULL) {
        char path[RVORG_PATH_MAX];
        struct stat st;
        int n;

        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        if (de->d_name[0] == '.')
            continue;
        n = snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof(path))
            continue;
        if (lstat(path, &st) != 0)
            continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 16 &&
                scan_dir(path, entries, count, cap, depth + 1,
                         err, err_size) < 0) {
                closedir(d);
                return -1;
            }
        } else if (S_ISREG(st.st_mode)) {
            int rc;
            if (ends_with_ci(de->d_name, ".json"))
                rc = load_entry_json(path, &st, entries, count, cap,
                                     err, err_size);
            else if (ends_with_ci(de->d_name, ".txt"))
                rc = load_entry_text(path, &st, entries, count, cap,
                                     err, err_size);
            else
                continue;
            if (rc < 0) {
                closedir(d);
                return -1;
            }
        }
    }
    closedir(d);
    return 0;
}

int rv_conversation_scan(RvConversationEntry **entries, size_t *count,
                         char *err, size_t err_size)
{
    char dir[RVORG_PATH_MAX];
    size_t cap = 0;

    *entries = NULL;
    *count = 0;
    if (rv_data_dir(dir, sizeof(dir)) != 0) {
        set_error(err, err_size, "无法确定数据目录");
        return -1;
    }
    if (scan_dir(dir, entries, count, &cap, 0, err, err_size) != 0) {
        rv_conversation_entries_free(*entries, *count);
        *entries = NULL;
        *count = 0;
        return -1;
    }
    if (*count > 1)
        qsort(*entries, *count, sizeof(**entries), compare_entries);
    return 0;
}
