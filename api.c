/*
 * api.c - 开放式对话历史、Agent 工具调用与 OpenAI 兼容接口请求。
 */
#include "rvorg.h"

#include <curl/curl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "jsonlite.h"

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} StrBuf;

typedef struct {
    char *data;
    size_t len;
    size_t cap;
} Response;

static const char TOOLS_JSON[] =
    "["
    "{\"type\":\"function\",\"function\":{"
    "\"name\":\"run_command\","
    "\"description\":\"Run a shell command in the current working directory. "
    "Use this for tests, build commands, git, listing and other shell tasks. "
    "The command runs non-interactively; its stdout and stderr are returned. "
    "Default timeout is 30 seconds (maximum 120).\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"command\":{\"type\":\"string\",\"description\":\"Shell command to execute\"},"
    "\"timeout\":{\"type\":\"integer\",\"description\":\"Timeout in seconds, 1-120 (default 30)\"}"
    "},\"required\":[\"command\"]}"
    "}},"
    "{\"type\":\"function\",\"function\":{"
    "\"name\":\"read_file\","
    "\"description\":\"Read a text file. Lines are numbered. Use start_line and "
    "line_count to read a portion of a large file.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Path to the file to read\"},"
    "\"start_line\":{\"type\":\"integer\",\"description\":\"First line to read, 1-based (default 1)\"},"
    "\"line_count\":{\"type\":\"integer\",\"description\":\"Maximum number of lines to return (default 200, max 1000)\"}"
    "},\"required\":[\"path\"]}"
    "}},"
    "{\"type\":\"function\",\"function\":{"
    "\"name\":\"write_file\","
    "\"description\":\"Create or overwrite a file with the provided content. "
    "Parent directories are created when needed. The user may be asked to approve this operation.\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Path to the file to write\"},"
    "\"content\":{\"type\":\"string\",\"description\":\"Complete new content of the file\"}"
    "},\"required\":[\"path\",\"content\"]}"
    "}},"
    "{\"type\":\"function\",\"function\":{"
    "\"name\":\"list_files\","
    "\"description\":\"List files and directories in a directory (non-recursive).\","
    "\"parameters\":{\"type\":\"object\",\"properties\":{"
    "\"path\":{\"type\":\"string\",\"description\":\"Directory path (default .)\"}"
    "},\"required\":[]}"
    "}}"
    "]";

static void set_error(char **err, const char *fmt, ...)
{
    char buf[RVORG_ERR_MAX];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    rv_sanitize(buf);
    free(*err);
    *err = strdup(buf);
}

static void tool_calls_free(RvToolCall *calls, size_t count)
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

static int tool_calls_copy(RvToolCall **dst, const RvToolCall *src, size_t count)
{
    RvToolCall *copy;
    size_t i;

    *dst = NULL;
    if (count == 0)
        return 0;
    copy = calloc(count, sizeof(*copy));
    if (!copy)
        return -1;
    for (i = 0; i < count; i++) {
        copy[i].id = strdup(src[i].id ? src[i].id : "");
        copy[i].name = strdup(src[i].name ? src[i].name : "");
        copy[i].arguments = strdup(src[i].arguments ? src[i].arguments : "{}");
        if (!copy[i].id || !copy[i].name || !copy[i].arguments) {
            tool_calls_free(copy, i + 1);
            return -1;
        }
    }
    *dst = copy;
    return 0;
}

static void message_clear(RvMessage *message)
{
    free(message->role);
    free(message->content);
    free(message->tool_call_id);
    free(message->tool_name);
    tool_calls_free(message->tool_calls, message->tool_call_count);
    memset(message, 0, sizeof(*message));
}

static RvMessage *history_slot(RvHistory *h)
{
    RvMessage *grown;
    size_t new_cap;

    if (h->count == h->cap) {
        new_cap = h->cap ? h->cap * 2 : 8;
        if (new_cap < h->cap)
            return NULL;
        grown = realloc(h->items, new_cap * sizeof(*grown));
        if (!grown)
            return NULL;
        h->items = grown;
        h->cap = new_cap;
    }
    memset(&h->items[h->count], 0, sizeof(h->items[h->count]));
    return &h->items[h->count];
}

int rv_history_push(RvHistory *h, const char *role, const char *content)
{
    RvMessage *slot;

    if (!h || !role || !content)
        return -1;
    slot = history_slot(h);
    if (!slot)
        return -1;
    slot->role = strdup(role);
    slot->content = strdup(content);
    if (!slot->role || !slot->content) {
        message_clear(slot);
        return -1;
    }
    h->count++;
    return 0;
}

int rv_history_push_assistant(RvHistory *h, const char *content,
                              const RvToolCall *calls, size_t call_count)
{
    RvMessage *slot;

    if (!h)
        return -1;
    slot = history_slot(h);
    if (!slot)
        return -1;
    slot->role = strdup("assistant");
    slot->content = strdup(content ? content : "");
    if (!slot->role || !slot->content ||
        tool_calls_copy(&slot->tool_calls, calls, call_count) != 0) {
        message_clear(slot);
        return -1;
    }
    slot->tool_call_count = call_count;
    h->count++;
    return 0;
}

int rv_history_push_tool(RvHistory *h, const char *tool_call_id,
                         const char *tool_name, const char *content)
{
    RvMessage *slot;

    if (!h || !tool_call_id || !content)
        return -1;
    slot = history_slot(h);
    if (!slot)
        return -1;
    slot->role = strdup("tool");
    slot->content = strdup(content);
    slot->tool_call_id = strdup(tool_call_id);
    slot->tool_name = strdup(tool_name ? tool_name : "");
    if (!slot->role || !slot->content || !slot->tool_call_id ||
        !slot->tool_name) {
        message_clear(slot);
        return -1;
    }
    h->count++;
    return 0;
}

void rv_history_pop(RvHistory *h)
{
    if (!h || h->count == 0)
        return;
    h->count--;
    message_clear(&h->items[h->count]);
}

void rv_history_free(RvHistory *h)
{
    size_t i;

    if (!h)
        return;
    for (i = 0; i < h->count; i++)
        message_clear(&h->items[i]);
    free(h->items);
    h->items = NULL;
    h->count = 0;
    h->cap = 0;
}

void rv_reply_free(RvReply *reply)
{
    if (!reply)
        return;
    free(reply->content);
    tool_calls_free(reply->tool_calls, reply->tool_call_count);
    memset(reply, 0, sizeof(*reply));
}

static int sb_reserve(StrBuf *b, size_t extra)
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

static int sb_append(StrBuf *b, const char *s, size_t n)
{
    if (sb_reserve(b, n) != 0)
        return -1;
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
    return 0;
}

static int sb_append_char(StrBuf *b, char c)
{
    return sb_append(b, &c, 1);
}

static int sb_append_json_string(StrBuf *b, const char *s)
{
    const unsigned char *p = (const unsigned char *)(s ? s : "");

    if (sb_append_char(b, '"') != 0)
        return -1;
    while (*p) {
        char tmp[8];

        switch (*p) {
        case '"':
            if (sb_append(b, "\\\"", 2) != 0)
                return -1;
            break;
        case '\\':
            if (sb_append(b, "\\\\", 2) != 0)
                return -1;
            break;
        case '\b':
            if (sb_append(b, "\\b", 2) != 0)
                return -1;
            break;
        case '\f':
            if (sb_append(b, "\\f", 2) != 0)
                return -1;
            break;
        case '\n':
            if (sb_append(b, "\\n", 2) != 0)
                return -1;
            break;
        case '\r':
            if (sb_append(b, "\\r", 2) != 0)
                return -1;
            break;
        case '\t':
            if (sb_append(b, "\\t", 2) != 0)
                return -1;
            break;
        default:
            if (*p < 0x20) {
                snprintf(tmp, sizeof(tmp), "\\u%04x", (unsigned int)*p);
                if (sb_append(b, tmp, 6) != 0)
                    return -1;
            } else if (sb_append_char(b, (char)*p) != 0) {
                return -1;
            }
            break;
        }
        p++;
    }
    return sb_append_char(b, '"');
}

static int append_message(StrBuf *request, const RvMessage *message)
{
    size_t i;

    if (sb_append(request, ",{\"role\":", 9) != 0 ||
        sb_append_json_string(request, message->role) != 0)
        return -1;

    if (strcmp(message->role, "tool") == 0) {
        if (sb_append(request, ",\"tool_call_id\":", 16) != 0 ||
            sb_append_json_string(request, message->tool_call_id) != 0 ||
            sb_append(request, ",\"content\":", 11) != 0 ||
            sb_append_json_string(request, message->content) != 0 ||
            sb_append_char(request, '}') != 0)
            return -1;
        return 0;
    }

    if (strcmp(message->role, "assistant") == 0 &&
        message->tool_call_count > 0) {
        if (sb_append(request, ",\"content\":", 11) != 0)
            return -1;
        if (message->content && message->content[0]) {
            if (sb_append_json_string(request, message->content) != 0)
                return -1;
        } else if (sb_append(request, "null", 4) != 0) {
            return -1;
        }
        if (sb_append(request, ",\"tool_calls\":[", 15) != 0)
            return -1;
        for (i = 0; i < message->tool_call_count; i++) {
            const RvToolCall *call = &message->tool_calls[i];
            if (i > 0 && sb_append_char(request, ',') != 0)
                return -1;
            if (sb_append(request, "{\"id\":", 6) != 0 ||
                sb_append_json_string(request, call->id) != 0 ||
                sb_append(request, ",\"type\":\"function\",\"function\":{\"name\":", 38) != 0 ||
                sb_append_json_string(request, call->name) != 0 ||
                sb_append(request, ",\"arguments\":", 13) != 0 ||
                sb_append_json_string(request, call->arguments) != 0 ||
                sb_append(request, "}}", 2) != 0)
                return -1;
        }
        if (sb_append(request, "]}", 2) != 0)
            return -1;
        return 0;
    }

    if (sb_append(request, ",\"content\":", 11) != 0 ||
        sb_append_json_string(request, message->content) != 0 ||
        sb_append_char(request, '}') != 0)
        return -1;
    return 0;
}

static int build_request(const RvConfig *cfg, const RvHistory *history,
                         StrBuf *request)
{
    char cwd[RVORG_PATH_MAX];
    char system_buf[RVORG_PATH_MAX + 1024];
    const char *system_prompt = getenv("RVORG_SYSTEM_PROMPT");
    size_t i;

    if (!getcwd(cwd, sizeof(cwd)))
        snprintf(cwd, sizeof(cwd), ".");
    if (system_prompt && *system_prompt) {
        snprintf(system_buf, sizeof(system_buf), "%s\nCurrent working directory: %s",
                 system_prompt, cwd);
    } else {
        snprintf(system_buf, sizeof(system_buf),
                 "You are rvorg, a terminal coding agent. You can inspect files, "
                 "run shell commands and modify files with the provided tools. "
                 "Use tools when they are needed to complete the user's request. "
                 "Do not print tool-call JSON to the user. Reply in the same "
                 "language as the user.\nCurrent working directory: %s", cwd);
    }

    if (sb_append(request, "{\"model\":", 9) != 0 ||
        sb_append_json_string(request, cfg->model) != 0 ||
        sb_append(request, ",\"messages\":[", 13) != 0 ||
        sb_append(request, "{\"role\":\"system\",\"content\":", 27) != 0 ||
        sb_append_json_string(request, system_buf) != 0 ||
        sb_append_char(request, '}') != 0)
        return -1;
    for (i = 0; i < history->count; i++) {
        if (append_message(request, &history->items[i]) != 0)
            return -1;
    }
    if (sb_append(request, "],\"tools\":", 10) != 0 ||
        sb_append(request, TOOLS_JSON, sizeof(TOOLS_JSON) - 1) != 0 ||
        sb_append_char(request, '}') != 0)
        return -1;
    return 0;
}

static int ends_with(const char *s, const char *suffix)
{
    size_t sl = strlen(s);
    size_t l = strlen(suffix);

    return sl >= l && strcmp(s + sl - l, suffix) == 0;
}

static int build_endpoint(const char *base, char *out, size_t out_size)
{
    char cleaned[RVORG_URL_MAX];
    size_t len;
    int n;

    if (!base || !*base)
        base = RVORG_DEFAULT_BASE;
    if (strlen(base) >= sizeof(cleaned))
        return -1;
    strcpy(cleaned, base);
    rv_trim(cleaned);
    len = strlen(cleaned);
    while (len > 0 && cleaned[len - 1] == '/')
        cleaned[--len] = '\0';
    if (len == 0) {
        strcpy(cleaned, RVORG_DEFAULT_BASE);
        len = strlen(cleaned);
    }

    if (ends_with(cleaned, "/chat/completions")) {
        n = snprintf(out, out_size, "%s", cleaned);
    } else if (ends_with(cleaned, "/v1")) {
        n = snprintf(out, out_size, "%s/chat/completions", cleaned);
    } else {
        const char *scheme = strstr(cleaned, "://");
        const char *path = scheme ? strchr(scheme + 3, '/') : strchr(cleaned, '/');
        if (!path || path[1] == '\0')
            n = snprintf(out, out_size, "%s/v1/chat/completions", cleaned);
        else
            n = snprintf(out, out_size, "%s/chat/completions", cleaned);
    }
    if (n < 0 || (size_t)n >= out_size)
        return -1;
    return 0;
}

static int add_header(struct curl_slist **list, const char *value)
{
    struct curl_slist *grown = curl_slist_append(*list, value);

    if (!grown)
        return -1;
    *list = grown;
    return 0;
}

static size_t write_callback(char *ptr, size_t size, size_t nmemb, void *userdata)
{
    Response *r = (Response *)userdata;
    size_t total = size * nmemb;
    size_t need;
    size_t cap;
    char *grown;

    if (total == 0 || r->len > (size_t)-1 - total - 1)
        return 0;
    need = r->len + total;
    if (need + 1 > r->cap) {
        cap = r->cap ? r->cap : 4096;
        while (cap < need + 1) {
            if (cap > ((size_t)-1) / 2)
                return 0;
            cap *= 2;
        }
        grown = realloc(r->data, cap);
        if (!grown)
            return 0;
        r->data = grown;
        r->cap = cap;
    }
    memcpy(r->data + r->len, ptr, total);
    r->len += total;
    r->data[r->len] = '\0';
    return total;
}

static void set_http_error(char **err, long status, const char *body)
{
    Jv *root = jv_parse(body);
    const char *message = NULL;
    Jv *error_obj = jv_get(root, "error");

    if (error_obj)
        message = jv_string(jv_get(error_obj, "message"));
    if (!message)
        message = jv_string(jv_get(root, "message"));
    if (message) {
        set_error(err, "HTTP %ld: %s", status, message);
    } else {
        char snippet[321];
        size_t n = strlen(body);

        if (n > 300)
            n = 300;
        memcpy(snippet, body, n);
        snippet[n] = '\0';
        rv_sanitize(snippet);
        set_error(err, "HTTP %ld: %s", status, snippet);
    }
    jv_free(root);
}

static char *extract_content(const Jv *choice)
{
    Jv *message = jv_get(choice, "message");
    Jv *content = jv_get(message, "content");
    const char *text = jv_string(content);

    if (text)
        return strdup(text);
    if (content && jv_length(content) > 0) {
        StrBuf joined = {0};
        size_t i;
        int ok = 1;

        for (i = 0; i < jv_length(content); i++) {
            Jv *part = jv_at(content, i);
            const char *part_text = jv_string(jv_get(part, "text"));
            if (part_text && sb_append(&joined, part_text, strlen(part_text)) != 0) {
                ok = 0;
                break;
            }
        }
        if (ok && joined.data && joined.len > 0)
            return joined.data;
        free(joined.data);
    }
    text = jv_string(jv_get(choice, "text"));
    return text ? strdup(text) : NULL;
}

static int extract_tool_calls(const Jv *choice, RvToolCall **out_calls,
                              size_t *out_count)
{
    Jv *message = jv_get(choice, "message");
    Jv *calls = jv_get(message, "tool_calls");
    size_t count = jv_length(calls);
    RvToolCall *result;
    size_t i;

    *out_calls = NULL;
    *out_count = 0;
    if (count == 0)
        return 0;
    result = calloc(count, sizeof(*result));
    if (!result)
        return -1;
    for (i = 0; i < count; i++) {
        Jv *call = jv_at(calls, i);
        Jv *function = jv_get(call, "function");
        const char *id = jv_string(jv_get(call, "id"));
        const char *name = jv_string(jv_get(function, "name"));
        const char *arguments = jv_string(jv_get(function, "arguments"));
        char fallback_id[64];

        if (!name || !*name) {
            tool_calls_free(result, i);
            return -1;
        }
        if (!id || !*id) {
            snprintf(fallback_id, sizeof(fallback_id), "call_local_%zu", i);
            id = fallback_id;
        }
        result[i].id = strdup(id);
        result[i].name = strdup(name);
        result[i].arguments = strdup((arguments && *arguments) ? arguments : "{}");
        if (!result[i].id || !result[i].name || !result[i].arguments) {
            tool_calls_free(result, i + 1);
            return -1;
        }
    }
    *out_calls = result;
    *out_count = count;
    return 0;
}

int rv_api_chat(const RvConfig *cfg, const RvHistory *history,
                RvReply *reply, char **error)
{
    static int curl_ready;
    CURL *curl = NULL;
    struct curl_slist *headers = NULL;
    char endpoint[RVORG_URL_MAX + 64];
    char auth[RVORG_KEY_MAX + 64];
    char curl_error[CURL_ERROR_SIZE];
    StrBuf request = {0};
    Response response = {0};
    Jv *root = NULL;
    long status = 0;
    CURLcode result;
    int rc = -1;

    memset(reply, 0, sizeof(*reply));
    *error = NULL;
    curl_error[0] = '\0';

    if (!curl_ready) {
        if (curl_global_init(CURL_GLOBAL_DEFAULT) != CURLE_OK) {
            set_error(error, "无法初始化网络库");
            return -1;
        }
        curl_ready = 1;
    }
    if (build_endpoint(cfg->base_url, endpoint, sizeof(endpoint)) != 0) {
        set_error(error, "API 地址无效");
        return -1;
    }
    if (build_request(cfg, history, &request) != 0) {
        set_error(error, "无法构造请求");
        goto done;
    }
    if (snprintf(auth, sizeof(auth), "Authorization: Bearer %s", cfg->api_key) >=
        (int)sizeof(auth)) {
        set_error(error, "API Key 过长");
        goto done;
    }

    curl = curl_easy_init();
    if (!curl) {
        set_error(error, "无法创建网络请求");
        goto done;
    }
    if (add_header(&headers, "Content-Type: application/json") != 0 ||
        add_header(&headers, "Accept: application/json") != 0 ||
        add_header(&headers, "Expect:") != 0 ||
        add_header(&headers, auth) != 0) {
        set_error(error, "内存不足");
        goto done;
    }

    curl_easy_setopt(curl, CURLOPT_URL, endpoint);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.data);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)request.len);
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "rvorg/" RVORG_VERSION);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 180L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, curl_error);

    result = curl_easy_perform(curl);
    if (result != CURLE_OK) {
        set_error(error, "网络请求失败: %s",
                  curl_error[0] ? curl_error : curl_easy_strerror(result));
        goto done;
    }
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    if (status < 200 || status >= 300) {
        set_http_error(error, status, response.data ? response.data : "");
        goto done;
    }
    if (!response.data) {
        set_error(error, "AI 返回了空响应");
        goto done;
    }
    root = jv_parse(response.data);
    if (!root) {
        set_error(error, "无法解析 AI 返回内容");
        goto done;
    }
    {
        Jv *error_obj = jv_get(root, "error");
        const char *message = error_obj ? jv_string(jv_get(error_obj, "message")) : NULL;
        if (message) {
            set_error(error, "AI 接口返回错误: %s", message);
            goto done;
        }
    }
    {
        Jv *choices = jv_get(root, "choices");
        Jv *first = jv_at(choices, 0);
        char *content;

        if (!first) {
            set_error(error, "AI 返回内容中没有 choices");
            goto done;
        }
        if (extract_tool_calls(first, &reply->tool_calls,
                               &reply->tool_call_count) != 0) {
            set_error(error, "无法解析工具调用");
            goto done;
        }
        content = extract_content(first);
        if (content) {
            reply->content = content;
        }
        if (!reply->content && reply->tool_call_count == 0) {
            set_error(error, "AI 没有返回文本内容或工具调用");
            goto done;
        }
        rc = 0;
    }

done:
    jv_free(root);
    if (headers)
        curl_slist_free_all(headers);
    if (curl)
        curl_easy_cleanup(curl);
    free(response.data);
    free(request.data);
    if (rc != 0)
        rv_reply_free(reply);
    return rc;
}
