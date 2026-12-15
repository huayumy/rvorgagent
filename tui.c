/*
 * tui.c - Agent 对话界面。
 *
 * 对话默认只在内存里，按 Ctrl+O 才会把当前内容写入 ~/.rvorg/conversations。
 * AI 返回工具调用时，会在界面中显示 AI 工具调用 / TOOL 结果，并在执行
 * 命令和写文件前请求确认。
 */
#include "rvorg.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHAT_CHANNEL_LINE "\x1b[1;36m 官方频道@UnixRV\x1b[0m"
#define CHAT_PLACEHOLDER "在这里输入文本内容..."
#define AGENT_MAX_STEPS 12

typedef struct {
    RvHistory history;
    char input[RVORG_INPUT_MAX];
    size_t input_len;
    int scroll;
    int scroll_max;
    char status[RVORG_ERR_MAX];
    int status_error;
    char **lines;
    size_t line_count;
    size_t line_cap;
    int cache_width;
    int lines_dirty;
    int confirm_active;
    char confirm_prompt[512];
    int auto_approve;
    int name_prompt_active;
    char name_input[RVORG_CONV_NAME_MAX];
    size_t name_input_len;
    char name_prompt_error[256];
    char conversation_name[RVORG_CONV_NAME_MAX];
} ChatState;

static void set_status(ChatState *st, int is_error, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(st->status, sizeof(st->status), fmt, ap);
    va_end(ap);
    st->status_error = is_error;
}

static void lines_clear(ChatState *st)
{
    size_t i;

    for (i = 0; i < st->line_count; i++)
        free(st->lines[i]);
    st->line_count = 0;
}

static int lines_add(ChatState *st, const char *line)
{
    char **grown;
    char *copy;

    if (st->line_count == st->line_cap) {
        size_t new_cap = st->line_cap ? st->line_cap * 2 : 64;

        if (new_cap < st->line_cap)
            return -1;
        grown = realloc(st->lines, new_cap * sizeof(*grown));
        if (!grown)
            return -1;
        st->lines = grown;
        st->line_cap = new_cap;
    }
    copy = strdup(line);
    if (!copy)
        return -1;
    st->lines[st->line_count++] = copy;
    return 0;
}

static int add_wrapped_message(ChatState *st, const char *prefix,
                               const char *content, int width)
{
    char line[8192];
    size_t len;
    size_t prefix_len;
    int used;
    int prefix_width;
    int indent;
    const unsigned char *p = (const unsigned char *)content;

    if (width < 8)
        width = 8;
    prefix_len = strlen(prefix);
    if (prefix_len + 1 >= sizeof(line))
        return -1;
    memcpy(line, prefix, prefix_len);
    len = prefix_len;
    line[len] = '\0';
    prefix_width = rv_utf8_width(prefix);
    used = prefix_width;
    indent = (width >= prefix_width + 8) ? prefix_width : 0;

    if (*p == '\0')
        return lines_add(st, line);

    while (*p) {
        uint32_t cp;
        size_t clen = rv_utf8_decode((const char *)p, &cp);
        const char *emit;
        size_t emit_len;
        int char_width;

        if (cp == '\n') {
            if (lines_add(st, line) != 0)
                return -1;
            len = 0;
            used = 0;
            if (indent > 0) {
                memset(line, ' ', (size_t)indent);
                len = (size_t)indent;
                used = indent;
            }
            line[len] = '\0';
            p += clen;
            continue;
        }
        if (cp == '\r') {
            p += clen;
            continue;
        }
        if (cp == '\t') {
            int k;
            for (k = 0; k < 4; k++) {
                if (used + 1 > width || len + 1 >= sizeof(line)) {
                    if (lines_add(st, line) != 0)
                        return -1;
                    len = 0;
                    used = 0;
                    if (indent > 0) {
                        memset(line, ' ', (size_t)indent);
                        len = (size_t)indent;
                        used = indent;
                    }
                    line[len] = '\0';
                }
                line[len++] = ' ';
                line[len] = '\0';
                used++;
            }
            p += clen;
            continue;
        }

        /* 去掉控制字符，避免模型输出中的 ESC 干扰终端显示。 */
        if (cp < 0x20 || cp == 0x7F || (cp >= 0x80 && cp <= 0x9F) ||
            cp == 0xFFFD) {
            emit = "?";
            emit_len = 1;
            char_width = 1;
        } else {
            emit = (const char *)p;
            emit_len = clen;
            char_width = rv_codepoint_width(cp);
        }

        if (used + char_width > width || len + emit_len >= sizeof(line)) {
            if (lines_add(st, line) != 0)
                return -1;
            len = 0;
            used = 0;
            if (indent > 0) {
                memset(line, ' ', (size_t)indent);
                len = (size_t)indent;
                used = indent;
            }
            line[len] = '\0';
        }
        if (len + emit_len + 1 > sizeof(line))
            return -1;
        memcpy(line + len, emit, emit_len);
        len += emit_len;
        line[len] = '\0';
        used += char_width;
        p += clen;
    }
    return lines_add(st, line);
}

static int build_conversation(ChatState *st, int width)
{
    size_t i;

    lines_clear(st);
    for (i = 0; i < st->history.count; i++) {
        const RvMessage *message = &st->history.items[i];
        if (i > 0 && lines_add(st, "") != 0)
            goto fail;

        if (strcmp(message->role, "user") == 0) {
            if (add_wrapped_message(st, "USER: ",
                                    message->content ? message->content : "",
                                    width) != 0)
                goto fail;
        } else if (strcmp(message->role, "tool") == 0) {
            char prefix[256];
            snprintf(prefix, sizeof(prefix), "TOOL(%s): ",
                     message->tool_name ? message->tool_name : "");
            if (add_wrapped_message(st, prefix,
                                    message->content ? message->content : "",
                                    width) != 0)
                goto fail;
        } else {
            int printed = 0;
            size_t j;

            if (message->content && message->content[0]) {
                if (add_wrapped_message(st, "AI: ", message->content, width) != 0)
                    goto fail;
                printed = 1;
            }
            for (j = 0; j < message->tool_call_count; j++) {
                char *preview = rv_tool_preview(message->tool_calls[j].name,
                                                message->tool_calls[j].arguments);
                if (!preview) {
                    preview = strdup("");
                    if (!preview)
                        goto fail;
                }
                if (add_wrapped_message(st, "AI 工具调用: ", preview, width) != 0) {
                    free(preview);
                    goto fail;
                }
                free(preview);
                printed = 1;
            }
            if (!printed &&
                add_wrapped_message(st, "AI: ",
                                    message->content ? message->content : "",
                                    width) != 0)
                goto fail;
        }
    }
    st->cache_width = width;
    st->lines_dirty = 0;
    return 0;

fail:
    lines_clear(st);
    st->cache_width = width;
    st->lines_dirty = 0;
    return -1;
}

static void draw_rule(RvFrame *frame)
{
    size_t cols = (size_t)frame->cols;
    char *line = malloc(cols * 3 + 32);
    size_t pos = 0;
    size_t i;

    if (!line) {
        rv_frame_line(frame, "");
        return;
    }
    memcpy(line + pos, "\x1b[2;37m", 7);
    pos += 7;
    for (i = 0; i < cols; i++) {
        memcpy(line + pos, "\xe2\x94\x80", 3);
        pos += 3;
    }
    memcpy(line + pos, "\x1b[0m", 4);
    pos += 4;
    line[pos] = '\0';
    rv_frame_line(frame, line);
    free(line);
}

static void chat_draw(ChatState *st, const RvConfig *cfg)
{
    RvFrame frame;
    int compact;
    int header_rows;
    int conv_rows;
    int i;
    size_t start;
    int input_row;
    int cursor_col;
    char line[2048];
    char input_line[RVORG_INPUT_MAX + 64];
    const char *placeholder;

    rv_frame_open(&frame);
    compact = rv_banner_compact(frame.cols, frame.rows);
    header_rows = rv_banner_rows(compact) + 1;
    conv_rows = frame.rows - header_rows - 3;
    if (conv_rows < 0)
        conv_rows = 0;

    if (!st->lines_dirty && st->cache_width != frame.cols)
        st->lines_dirty = 1;
    if (st->lines_dirty || st->cache_width != frame.cols) {
        if (build_conversation(st, frame.cols) != 0)
            set_status(st, 1, "内存不足，无法显示对话");
    }

    if (conv_rows > 0 && st->line_count > (size_t)conv_rows)
        st->scroll_max = (int)(st->line_count - (size_t)conv_rows);
    else
        st->scroll_max = 0;
    if (st->scroll > st->scroll_max)
        st->scroll = st->scroll_max;
    if (st->scroll < 0)
        st->scroll = 0;

    for (i = 0; i < rv_banner_rows(compact); i++) {
        rv_banner_line(compact, i, line, sizeof(line));
        rv_frame_line(&frame, line);
    }
    rv_frame_line(&frame, CHAT_CHANNEL_LINE);

    start = 0;
    if (st->line_count > (size_t)conv_rows)
        start = st->line_count - (size_t)conv_rows - (size_t)st->scroll;
    for (i = 0; i < conv_rows; i++) {
        if (start + (size_t)i < st->line_count)
            rv_frame_line(&frame, st->lines[start + (size_t)i]);
        else
            rv_frame_line(&frame, "");
    }

    if (st->name_prompt_active) {
        if (st->name_prompt_error[0]) {
            char clean[sizeof(st->name_prompt_error)];

            snprintf(clean, sizeof(clean), "%s", st->name_prompt_error);
            rv_sanitize(clean);
            snprintf(line, sizeof(line), "\x1b[1;31m%s\x1b[0m", clean);
        } else {
            snprintf(line, sizeof(line),
                     "\x1b[1;36m保存对话：请输入名称\x1b[0m  "
                     "\x1b[2;37mEnter 保存  Esc 取消\x1b[0m");
        }
        rv_frame_line(&frame, line);
    } else if (st->confirm_active) {
        char clean[sizeof(st->confirm_prompt)];

        snprintf(clean, sizeof(clean), "%s", st->confirm_prompt);
        rv_sanitize(clean);
        snprintf(line, sizeof(line), "\x1b[1;33m%s\x1b[0m", clean);
        rv_frame_line(&frame, line);
    } else if (st->status[0]) {
        char clean[RVORG_ERR_MAX];

        snprintf(clean, sizeof(clean), "%s", st->status);
        rv_sanitize(clean);
        snprintf(line, sizeof(line), "\x1b[1;%sm%s\x1b[0m",
                 st->status_error ? "31" : "32", clean);
        rv_frame_line(&frame, line);
    } else {
        char model[RVORG_MODEL_MAX];

        snprintf(model, sizeof(model), "%s", cfg->model);
        rv_sanitize(model);
        snprintf(line, sizeof(line),
                 "\x1b[2;37m模型: %s · Agent%s · Ctrl+O 命名保存 · Ctrl+E 设置 · "
                 "↑↓ 滚动 · Ctrl+C 退出\x1b[0m",
                 model, st->auto_approve ? "（自动允许工具）" : "");
        rv_frame_line(&frame, line);
    }

    draw_rule(&frame);
    input_row = frame.row + 1;
    if (st->name_prompt_active) {
        placeholder = "输入对话名称";
        cursor_col = rv_input_line("> ", st->name_input, 0, placeholder,
                                   frame.cols, input_line, sizeof(input_line));
    } else if (st->confirm_active) {
        placeholder = "y 允许 / n 拒绝 / a 本次会话全部允许";
        cursor_col = rv_input_line("> ", "", 0, placeholder, frame.cols,
                                   input_line, sizeof(input_line));
    } else {
        placeholder = CHAT_PLACEHOLDER;
        cursor_col = rv_input_line("> ", st->input, 0, placeholder,
                                   frame.cols, input_line, sizeof(input_line));
    }
    rv_frame_line(&frame, input_line);
    rv_frame_finish(&frame);
    if (st->confirm_active)
        rv_hide_cursor();
    else
        rv_cursor_to(input_row, cursor_col);
}

static int chat_confirm_tool(ChatState *st, RvConfig *cfg,
                             const char *tool_name, const char *arguments)
{
    char *preview = rv_tool_preview(tool_name, arguments);

    for (;;) {
        int key;

        st->confirm_active = 1;
        snprintf(st->confirm_prompt, sizeof(st->confirm_prompt),
                 "AI 请求执行工具：%s  是否允许？", preview ? preview : tool_name);
        chat_draw(st, cfg);
        key = rv_term_read_key();
        if (key == RV_KEY_RESIZE) {
            rv_term_clear();
            continue;
        }
        if (key == 'y' || key == 'Y') {
            st->confirm_active = 0;
            free(preview);
            return 1;
        }
        if (key == 'a' || key == 'A') {
            st->confirm_active = 0;
            st->auto_approve = 1;
            free(preview);
            return 1;
        }
        if (key == 'n' || key == 'N' || key == RV_KEY_ESCAPE) {
            st->confirm_active = 0;
            free(preview);
            return 0;
        }
        if (key == 3 || key == 4 || key == RV_KEY_EOF) {
            st->confirm_active = 0;
            free(preview);
            return -1;
        }
    }
}

static int chat_ask_save_name(ChatState *st, const RvConfig *cfg,
                              char *out, size_t out_size)
{
    st->name_prompt_active = 1;
    snprintf(st->name_input, sizeof(st->name_input), "%s", st->conversation_name);
    st->name_input_len = strlen(st->name_input);
    st->name_prompt_error[0] = '\0';

    for (;;) {
        int key;

        chat_draw(st, cfg);
        key = rv_term_read_key();
        if (key == RV_KEY_RESIZE) {
            rv_term_clear();
            continue;
        }
        if (key == RV_KEY_ENTER) {
            rv_trim(st->name_input);
            st->name_input_len = strlen(st->name_input);
            if (rv_conversation_name_check(st->name_input,
                                           st->name_prompt_error,
                                           sizeof(st->name_prompt_error)) != 0)
                continue;
            if (strlen(st->name_input) >= out_size) {
                snprintf(st->name_prompt_error, sizeof(st->name_prompt_error),
                         "对话名称过长");
                continue;
            }
            strcpy(out, st->name_input);
            st->name_prompt_active = 0;
            return 0;
        }
        if (key == 3 || key == 4 || key == RV_KEY_ESCAPE || key == RV_KEY_EOF) {
            st->name_prompt_active = 0;
            return -1;
        }
        if (key == RV_KEY_BACKSPACE) {
            if (st->name_input_len > 0) {
                st->name_input_len = rv_utf8_prev(st->name_input,
                                                  st->name_input_len);
                st->name_input[st->name_input_len] = '\0';
                st->name_prompt_error[0] = '\0';
            }
            continue;
        }
        if (key == 21) { /* Ctrl+U */
            st->name_input[0] = '\0';
            st->name_input_len = 0;
            st->name_prompt_error[0] = '\0';
            continue;
        }
        if (key == 23) { /* Ctrl+W */
            size_t pos = st->name_input_len;

            while (pos > 0) {
                size_t q = rv_utf8_prev(st->name_input, pos);
                if (!isspace((unsigned char)st->name_input[q]))
                    break;
                pos = q;
            }
            while (pos > 0) {
                size_t q = rv_utf8_prev(st->name_input, pos);
                if (isspace((unsigned char)st->name_input[q]))
                    break;
                pos = q;
            }
            st->name_input[pos] = '\0';
            st->name_input_len = pos;
            st->name_prompt_error[0] = '\0';
            continue;
        }
        if ((key >= 32 && key <= 126) || (key >= 128 && key <= 255)) {
            if (st->name_input_len + 1 < sizeof(st->name_input)) {
                st->name_input[st->name_input_len++] = (char)key;
                st->name_input[st->name_input_len] = '\0';
                st->name_prompt_error[0] = '\0';
            }
        }
    }
}

static int is_blank(const char *s)
{
    while (*s) {
        if (!isspace((unsigned char)*s))
            return 0;
        s++;
    }
    return 1;
}

static void restore_input(ChatState *st, const char *text)
{
    size_t len = strlen(text);

    if (len >= sizeof(st->input))
        len = sizeof(st->input) - 1;
    memcpy(st->input, text, len);
    st->input[len] = '\0';
    st->input_len = len;
}

static void submit_message(ChatState *st, RvConfig *cfg)
{
    char *pending;
    size_t start_count;
    int step;

    if (st->input_len == 0 || is_blank(st->input))
        return;
    pending = strdup(st->input);
    if (!pending) {
        set_status(st, 1, "内存不足");
        return;
    }
    start_count = st->history.count;
    if (rv_history_push(&st->history, "user", pending) != 0) {
        set_status(st, 1, "内存不足");
        free(pending);
        return;
    }

    st->input[0] = '\0';
    st->input_len = 0;
    st->lines_dirty = 1;
    st->scroll = 0;

    for (step = 0; step < AGENT_MAX_STEPS; step++) {
        RvReply reply;
        char *api_error = NULL;
        size_t j;

        set_status(st, 0, step == 0 ? "AI 正在思考..." : "AI 正在继续处理...");
        chat_draw(st, cfg);
        if (rv_api_chat(cfg, &st->history, &reply, &api_error) != 0) {
            set_status(st, 1, "%s", api_error ? api_error : "请求失败");
            free(api_error);
            if (st->history.count == start_count + 1) {
                rv_history_pop(&st->history);
                restore_input(st, pending);
                st->lines_dirty = 1;
                st->scroll = 0;
            }
            free(pending);
            return;
        }
        if (reply.tool_call_count > 0) {
            if (rv_history_push_assistant(&st->history,
                                          reply.content ? reply.content : "",
                                          reply.tool_calls,
                                          reply.tool_call_count) != 0) {
                set_status(st, 1, "内存不足，无法保存 AI 回复");
                rv_reply_free(&reply);
                if (st->history.count == start_count + 1) {
                    rv_history_pop(&st->history);
                    restore_input(st, pending);
                    st->lines_dirty = 1;
                    st->scroll = 0;
                }
                free(pending);
                return;
            }
        } else {
            if (rv_history_push(&st->history, "assistant",
                                reply.content ? reply.content : "") != 0) {
                set_status(st, 1, "内存不足，无法保存 AI 回复");
                rv_reply_free(&reply);
                if (st->history.count == start_count + 1) {
                    rv_history_pop(&st->history);
                    restore_input(st, pending);
                    st->lines_dirty = 1;
                    st->scroll = 0;
                }
                free(pending);
                return;
            }
        }
        st->lines_dirty = 1;
        st->scroll = 0;

        if (reply.tool_call_count == 0) {
            set_status(st, 0, "");
            rv_reply_free(&reply);
            free(pending);
            return;
        }

        set_status(st, 0, "AI 请求使用工具...");
        chat_draw(st, cfg);
        for (j = 0; j < reply.tool_call_count; j++) {
            const RvToolCall *call = &reply.tool_calls[j];
            char *result = NULL;
            int allowed = 1;
            int aborted_here = 0;

            if (st->confirm_active) {
                st->confirm_active = 0;
            }
            if (rv_tool_needs_approval(call->name) && !st->auto_approve) {
                int answer = chat_confirm_tool(st, cfg, call->name, call->arguments);
                if (answer < 0) {
                    aborted_here = 1;
                    allowed = 0;
                } else if (answer == 0) {
                    allowed = 0;
                }
            }
            if (allowed) {
                char tool_err[RVORG_ERR_MAX];

                set_status(st, 0, "正在执行工具: %s...", call->name);
                chat_draw(st, cfg);
                result = rv_tool_execute(call->name, call->arguments,
                                         tool_err, sizeof(tool_err));
                if (!result)
                    result = strdup(tool_err[0] ? tool_err : "工具执行失败");
            } else if (aborted_here) {
                result = strdup("用户取消了本次 Agent 操作。");
            } else {
                result = strdup("用户拒绝执行此工具调用。");
            }
            if (!result) {
                set_status(st, 1, "内存不足");
                rv_reply_free(&reply);
                free(pending);
                return;
            }
            if (rv_history_push_tool(&st->history, call->id, call->name,
                                     result) != 0) {
                free(result);
                set_status(st, 1, "内存不足，无法保存工具结果");
                rv_reply_free(&reply);
                free(pending);
                return;
            }
            free(result);
            st->lines_dirty = 1;
            st->scroll = 0;
            set_status(st, 0, "工具执行完成");
            chat_draw(st, cfg);
            if (aborted_here) {
                for (j = j + 1; j < reply.tool_call_count; j++) {
                    if (rv_history_push_tool(&st->history,
                                             reply.tool_calls[j].id,
                                             reply.tool_calls[j].name,
                                             "用户取消了本次 Agent 操作。") != 0)
                        break;
                    st->lines_dirty = 1;
                    st->scroll = 0;
                }
                set_status(st, 0, "已取消本次 Agent 操作");
                rv_reply_free(&reply);
                free(pending);
                return;
            }
        }
        rv_reply_free(&reply);
    }
    set_status(st, 1, "Agent 步数达到上限（%d）", AGENT_MAX_STEPS);
    free(pending);
}

static void delete_input_word(ChatState *st)
{
    size_t p = st->input_len;

    while (p > 0) {
        size_t q = rv_utf8_prev(st->input, p);
        if (!isspace((unsigned char)st->input[q]))
            break;
        p = q;
    }
    while (p > 0) {
        size_t q = rv_utf8_prev(st->input, p);
        if (isspace((unsigned char)st->input[q]))
            break;
        p = q;
    }
    st->input[p] = '\0';
    st->input_len = p;
}

int rv_run_chat(RvConfig *cfg, RvHistory *initial_history,
                const char *initial_name)
{
    ChatState st;

    memset(&st, 0, sizeof(st));
    if (initial_history) {
        st.history = *initial_history;
        memset(initial_history, 0, sizeof(*initial_history));
    }
    if (initial_name)
        snprintf(st.conversation_name, sizeof(st.conversation_name), "%s",
                 initial_name);
    st.cache_width = -1;
    st.lines_dirty = 1;

    rv_term_enter();
    rv_term_clear();

    for (;;) {
        int key;

        chat_draw(&st, cfg);
        key = rv_term_read_key();

        if (key == RV_KEY_RESIZE) {
            rv_term_clear();
            continue;
        }
        if (key == RV_KEY_ENTER) {
            submit_message(&st, cfg);
            continue;
        }
        if (key == 3 || key == 4 || key == RV_KEY_EOF)
            break;
        if (key == 15) { /* Ctrl+O 命名保存 */
            char saved_name[RVORG_CONV_NAME_MAX];
            char saved_path[RVORG_PATH_MAX + RVORG_CONV_NAME_MAX + 32];
            char save_error[RVORG_ERR_MAX];

            if (st.history.count == 0) {
                set_status(&st, 1, "还没有可保存的对话");
                continue;
            }
            if (chat_ask_save_name(&st, cfg, saved_name, sizeof(saved_name)) != 0) {
                set_status(&st, 0, "已取消保存");
                continue;
            }
            if (rv_conversation_save(saved_name, cfg, &st.history,
                                     saved_path, sizeof(saved_path),
                                     save_error, sizeof(save_error)) == 0) {
                snprintf(st.conversation_name, sizeof(st.conversation_name),
                         "%s", saved_name);
                set_status(&st, 0, "已保存: %s", saved_path);
            } else {
                set_status(&st, 1, "%s", save_error);
            }
            continue;
        }
        if (key == 5) { /* Ctrl+E 设置 */
            int settings_rc;
            char loaded_name[RVORG_CONV_NAME_MAX];

            loaded_name[0] = '\0';
            rv_term_leave();
            settings_rc = rv_run_settings(cfg, &st.history,
                                          loaded_name, sizeof(loaded_name));
            rv_term_enter();
            rv_term_clear();
            if (settings_rc == 1) {
                st.lines_dirty = 1;
                st.scroll = 0;
                snprintf(st.conversation_name, sizeof(st.conversation_name),
                         "%s", loaded_name);
                set_status(&st, 0, "已加载历史对话: %s",
                           loaded_name[0] ? loaded_name : "未命名");
            } else if (settings_rc == 0) {
                set_status(&st, 0, "设置已保存");
            } else {
                set_status(&st, 0, "设置已取消");
            }
            continue;
        }
        if (key == RV_KEY_UP) {
            if (st.scroll < st.scroll_max)
                st.scroll++;
            continue;
        }
        if (key == RV_KEY_DOWN) {
            if (st.scroll > 0)
                st.scroll--;
            continue;
        }
        if (key == RV_KEY_PAGEUP) {
            int amount = 10;
            if (st.scroll + amount > st.scroll_max)
                amount = st.scroll_max - st.scroll;
            st.scroll += amount;
            continue;
        }
        if (key == RV_KEY_PAGEDOWN) {
            int amount = 10;
            if (st.scroll - amount < 0)
                amount = st.scroll;
            st.scroll -= amount;
            continue;
        }
        if (key == RV_KEY_HOME) {
            st.scroll = st.scroll_max;
            continue;
        }
        if (key == RV_KEY_END) {
            st.scroll = 0;
            continue;
        }
        if (key == RV_KEY_BACKSPACE) {
            if (st.input_len > 0) {
                st.input_len = rv_utf8_prev(st.input, st.input_len);
                st.input[st.input_len] = '\0';
            }
            continue;
        }
        if (key == 21) { /* Ctrl+U */
            st.input[0] = '\0';
            st.input_len = 0;
            continue;
        }
        if (key == 23) { /* Ctrl+W */
            delete_input_word(&st);
            continue;
        }
        if (key == 12) { /* Ctrl+L */
            rv_term_clear();
            continue;
        }
        if ((key >= 32 && key <= 126) || (key >= 128 && key <= 255)) {
            if (st.input_len + 1 < sizeof(st.input)) {
                st.input[st.input_len++] = (char)key;
                st.input[st.input_len] = '\0';
            }
        }
    }

    rv_term_leave();
    lines_clear(&st);
    free(st.lines);
    rv_history_free(&st.history);
    return 0;
}
