/*
 * init.c - 初始化、模型/服务商选择以及设置修改。
 */
#include "rvorg.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define TEAM_LINE "\x1b[1;37m 该软件由unsafe团队制作\x1b[0m"
#define CHANNEL_LINE "\x1b[1;36m 官方频道请加:@UnixRV\x1b[0m"
#define MODEL_NOTE "\x1b[2;37m  支持 OpenAI 兼容接口\x1b[0m"

typedef struct {
    const char *label;
    const char *model;
    const char *base_url;
    const char *provider;
} ModelChoice;

static const ModelChoice models[] = {
    {"OpenAI · GPT-5", "gpt-5", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · GPT-5 mini", "gpt-5-mini", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · GPT-4.1", "gpt-4.1", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · GPT-4.1 mini", "gpt-4.1-mini", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · GPT-4o", "gpt-4o", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · GPT-4o mini", "gpt-4o-mini", "https://api.openai.com/v1", "OpenAI"},
    {"OpenAI · o4-mini", "o4-mini", "https://api.openai.com/v1", "OpenAI"},
    {"DeepSeek · deepseek-chat", "deepseek-chat", "https://api.deepseek.com/v1", "DeepSeek"},
    {"DeepSeek · deepseek-reasoner", "deepseek-reasoner", "https://api.deepseek.com/v1", "DeepSeek"},
    {"通义千问 · qwen-plus", "qwen-plus", "https://dashscope.aliyuncs.com/compatible-mode/v1", "通义千问"},
    {"通义千问 · qwen-max", "qwen-max", "https://dashscope.aliyuncs.com/compatible-mode/v1", "通义千问"},
    {"通义千问 · qwen-turbo", "qwen-turbo", "https://dashscope.aliyuncs.com/compatible-mode/v1", "通义千问"},
    {"Moonshot · kimi-latest", "kimi-latest", "https://api.moonshot.cn/v1", "Moonshot"},
    {"Moonshot · moonshot-v1-128k", "moonshot-v1-128k", "https://api.moonshot.cn/v1", "Moonshot"},
    {"智谱 · glm-4-plus", "glm-4-plus", "https://open.bigmodel.cn/api/paas/v4", "智谱"},
    {"智谱 · glm-4-flash", "glm-4-flash", "https://open.bigmodel.cn/api/paas/v4", "智谱"},
    {"自定义模型", NULL, NULL, "自定义"}
};

#define MODEL_COUNT (sizeof(models) / sizeof(models[0]))
#define CUSTOM_MODEL_INDEX ((int)MODEL_COUNT - 1)

static void copy_sanitized(char *dst, size_t dst_size, const char *src)
{
    if (!dst || dst_size == 0)
        return;
    snprintf(dst, dst_size, "%s", src ? src : "");
    rv_sanitize(dst);
}

static void draw_header(RvFrame *frame, int *compact)
{
    char line[256];
    int i;
    int rows;

    *compact = rv_banner_compact(frame->cols, frame->rows);
    rows = rv_banner_rows(*compact);
    for (i = 0; i < rows; i++) {
        rv_banner_line(*compact, i, line, sizeof(line));
        rv_frame_line(frame, line);
    }
    rv_frame_line(frame, TEAM_LINE);
    rv_frame_line(frame, CHANNEL_LINE);
    rv_frame_line(frame, "");
}

static void sleep_ms(long milliseconds)
{
    struct timespec ts;

    ts.tv_sec = milliseconds / 1000;
    ts.tv_nsec = (milliseconds % 1000) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
        /* 被信号打断时继续睡完剩余时间。 */
    }
}

static int model_index_for_config(const RvConfig *cfg)
{
    size_t i;

    for (i = 0; i < MODEL_COUNT - 1; i++) {
        if (strcmp(models[i].model, cfg->model) == 0 &&
            strcmp(models[i].base_url, cfg->base_url) == 0)
            return (int)i;
    }
    return CUSTOM_MODEL_INDEX;
}

static int model_menu(int initial, int *selected_out)
{
    int selected = initial;
    int scroll = 0;

    if (selected < 0 || selected >= (int)MODEL_COUNT)
        selected = 0;

    for (;;) {
        RvFrame frame;
        int compact;
        char line[512];
        int list_visible;
        int i;

        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);
        rv_frame_line(&frame,
                      "\x1b[1;37m选择模型 / 服务商\x1b[0m  "
                      "\x1b[2;37m↑/↓ 移动  Enter 确认  Ctrl+C 退出\x1b[0m");

        list_visible = frame.rows - frame.row - 1; /* 留一行显示提示 */
        if (list_visible < 1)
            list_visible = 1;
        if (selected < scroll)
            scroll = selected;
        if (selected >= scroll + list_visible)
            scroll = selected - list_visible + 1;
        if (scroll > (int)MODEL_COUNT - list_visible)
            scroll = (int)MODEL_COUNT - list_visible;
        if (scroll < 0)
            scroll = 0;

        for (i = 0; i < list_visible; i++) {
            int index = scroll + i;
            if (index >= (int)MODEL_COUNT)
                break;
            if (index == selected) {
                snprintf(line, sizeof(line), "\x1b[1;36m> %s\x1b[0m",
                         models[index].label);
            } else {
                snprintf(line, sizeof(line), "  %s", models[index].label);
            }
            rv_frame_line(&frame, line);
        }
        if (list_visible > 0)
            rv_frame_line(&frame, MODEL_NOTE);
        rv_frame_finish(&frame);

        {
            int key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_UP || key == 'k') {
                selected = (selected + (int)MODEL_COUNT - 1) % (int)MODEL_COUNT;
                continue;
            }
            if (key == RV_KEY_DOWN || key == 'j') {
                selected = (selected + 1) % (int)MODEL_COUNT;
                continue;
            }
            if (key == RV_KEY_HOME) {
                selected = 0;
                continue;
            }
            if (key == RV_KEY_END) {
                selected = CUSTOM_MODEL_INDEX;
                continue;
            }
            if (key == RV_KEY_ENTER) {
                *selected_out = selected;
                return 0;
            }
            if (key == 3 || key == 4 || key == RV_KEY_ESCAPE ||
                key == RV_KEY_EOF)
                return -1;
        }
    }
}

static void delete_previous_word(char *text, size_t *len)
{
    size_t p = *len;

    while (p > 0) {
        size_t q = rv_utf8_prev(text, p);
        if (!isspace((unsigned char)text[q]))
            break;
        p = q;
    }
    while (p > 0) {
        size_t q = rv_utf8_prev(text, p);
        if (isspace((unsigned char)text[q]))
            break;
        p = q;
    }
    text[p] = '\0';
    *len = p;
}

static int input_screen(const char *title, const char *hint,
                        const char *placeholder, const char *initial,
                        char *out, size_t out_size, int masked,
                        int allow_empty)
{
    char error[256] = "";
    size_t len;

    if (!out || out_size == 0)
        return -1;
    if (initial == out) {
        out[out_size - 1] = '\0';
    } else {
        snprintf(out, out_size, "%s", initial ? initial : "");
    }
    len = strlen(out);

    for (;;) {
        RvFrame frame;
        int compact;
        int input_row;
        int cursor_col;
        char input_line[RVORG_INPUT_MAX + 64];
        char line[1024];

        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);

        snprintf(line, sizeof(line), "\x1b[1;37m%s\x1b[0m", title);
        rv_frame_line(&frame, line);
        input_row = frame.row + 1;
        cursor_col = rv_input_line("> ", out, masked, placeholder, frame.cols,
                                   input_line, sizeof(input_line));
        rv_frame_line(&frame, input_line);
        snprintf(line, sizeof(line), "\x1b[2;37m%s\x1b[0m", hint);
        rv_frame_line(&frame, line);
        if (error[0])
            snprintf(line, sizeof(line), "\x1b[1;31m%s\x1b[0m", error);
        else
            line[0] = '\0';
        rv_frame_line(&frame, line);
        rv_frame_finish(&frame);
        rv_cursor_to(input_row, cursor_col);

        {
            int key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_ENTER) {
                rv_trim(out);
                if (!allow_empty && out[0] == '\0') {
                    snprintf(error, sizeof(error), "内容不能为空");
                    len = 0;
                    continue;
                }
                return 0;
            }
            if (key == 3 || key == 4 || key == RV_KEY_ESCAPE ||
                key == RV_KEY_EOF)
                return -1;
            if (key == RV_KEY_BACKSPACE) {
                if (len > 0) {
                    len = rv_utf8_prev(out, len);
                    out[len] = '\0';
                    error[0] = '\0';
                }
                continue;
            }
            if (key == 21) { /* Ctrl+U */
                len = 0;
                out[0] = '\0';
                error[0] = '\0';
                continue;
            }
            if (key == 23) { /* Ctrl+W */
                delete_previous_word(out, &len);
                error[0] = '\0';
                continue;
            }
            if ((key >= 32 && key <= 126) || (key >= 128 && key <= 255)) {
                if (len + 1 < out_size) {
                    out[len++] = (char)key;
                    out[len] = '\0';
                }
                error[0] = '\0';
            }
        }
    }
}

static void show_error_screen(const char *title, const char *message)
{
    for (;;) {
        RvFrame frame;
        int compact;
        char line[RVORG_ERR_MAX + 64];
        char clean[RVORG_ERR_MAX];

        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);
        snprintf(clean, sizeof(clean), "%s", message);
        rv_sanitize(clean);
        snprintf(line, sizeof(line), "\x1b[1;31m%s\x1b[0m", title);
        rv_frame_line(&frame, line);
        snprintf(line, sizeof(line), "\x1b[1;31m%s\x1b[0m", clean);
        rv_frame_line(&frame, line);
        rv_frame_line(&frame, "");
        rv_frame_line(&frame, "\x1b[2;37m按 Enter 继续\x1b[0m");
        rv_frame_finish(&frame);

        {
            int key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_ENTER || key == 3 || key == 4 ||
                key == RV_KEY_ESCAPE || key == RV_KEY_EOF)
                return;
        }
    }
}

static void show_success_screen(const RvConfig *cfg)
{
    RvFrame frame;
    int compact;
    char line[RVORG_MODEL_MAX + RVORG_URL_MAX + 128];
    char model[RVORG_MODEL_MAX];
    char base[RVORG_URL_MAX];

    copy_sanitized(model, sizeof(model), cfg->model);
    copy_sanitized(base, sizeof(base), cfg->base_url);
    rv_term_size(&frame.rows, &frame.cols);
    rv_frame_open(&frame);
    draw_header(&frame, &compact);
    rv_frame_line(&frame, "\x1b[1;32m安装完成\x1b[0m");
    rv_frame_line(&frame, "\x1b[2;37mAPI 和 API Key 已加密保存到 ~/.rvorg/privacy.txt\x1b[0m");
    snprintf(line, sizeof(line), "\x1b[2;37m模型: %s\x1b[0m", model);
    rv_frame_line(&frame, line);
    snprintf(line, sizeof(line), "\x1b[2;37mAPI:  %s\x1b[0m", base);
    rv_frame_line(&frame, line);
    rv_frame_line(&frame, "");
    rv_frame_line(&frame, "\x1b[1;36m正在启动 rvorg ...\x1b[0m");
    rv_frame_finish(&frame);
    sleep_ms(800);
}

static void show_saved_screen(const RvConfig *cfg)
{
    RvFrame frame;
    int compact;
    char line[RVORG_MODEL_MAX + RVORG_URL_MAX + 128];
    char model[RVORG_MODEL_MAX];
    char base[RVORG_URL_MAX];

    copy_sanitized(model, sizeof(model), cfg->model);
    copy_sanitized(base, sizeof(base), cfg->base_url);
    rv_term_size(&frame.rows, &frame.cols);
    rv_frame_open(&frame);
    draw_header(&frame, &compact);
    rv_frame_line(&frame, "\x1b[1;32m设置已保存\x1b[0m");
    snprintf(line, sizeof(line), "\x1b[2;37m模型: %s\x1b[0m", model);
    rv_frame_line(&frame, line);
    snprintf(line, sizeof(line), "\x1b[2;37mAPI:  %s\x1b[0m", base);
    rv_frame_line(&frame, line);
    rv_frame_line(&frame, "");
    rv_frame_line(&frame, "\x1b[1;36m正在返回 rvorg ...\x1b[0m");
    rv_frame_finish(&frame);
    sleep_ms(650);
}

static int settings_menu(const RvConfig *cfg, int initial)
{
    static const char *const items[] = {
        "修改模型 / 服务商",
        "修改 API 地址",
        "修改 API Key",
        "加载历史对话",
        "保存并返回",
        "取消"
    };
    int selected = initial;
    int count = (int)(sizeof(items) / sizeof(items[0]));

    if (selected < 0 || selected >= count)
        selected = 0;
    for (;;) {
        RvFrame frame;
        int compact;
        char line[RVORG_MODEL_MAX + RVORG_URL_MAX + 128];
        char model[RVORG_MODEL_MAX];
        char base[RVORG_URL_MAX];
        int i;

        copy_sanitized(model, sizeof(model), cfg->model);
        copy_sanitized(base, sizeof(base), cfg->base_url);
        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);
        rv_frame_line(&frame,
                      "\x1b[1;37m设置\x1b[0m  "
                      "\x1b[2;37m↑/↓ 移动  Enter 确认  Ctrl+C 取消\x1b[0m");
        snprintf(line, sizeof(line), "\x1b[2;37m模型: %s\x1b[0m", model);
        rv_frame_line(&frame, line);
        snprintf(line, sizeof(line), "\x1b[2;37mAPI:  %s\x1b[0m", base);
        rv_frame_line(&frame, line);
        rv_frame_line(&frame, "");
        for (i = 0; i < count; i++) {
            if (i == selected)
                snprintf(line, sizeof(line), "\x1b[1;36m> %s\x1b[0m", items[i]);
            else
                snprintf(line, sizeof(line), "  %s", items[i]);
            rv_frame_line(&frame, line);
        }
        rv_frame_finish(&frame);

        {
            int key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_UP || key == 'k') {
                selected = (selected + count - 1) % count;
                continue;
            }
            if (key == RV_KEY_DOWN || key == 'j') {
                selected = (selected + 1) % count;
                continue;
            }
            if (key == RV_KEY_HOME) {
                selected = 0;
                continue;
            }
            if (key == RV_KEY_END) {
                selected = count - 1;
                continue;
            }
            if (key == RV_KEY_ENTER)
                return selected;
            if (key == 3 || key == 4 || key == RV_KEY_ESCAPE ||
                key == RV_KEY_EOF)
                return -1;
        }
    }
}


static int history_menu(const RvConversationEntry *entries, size_t count,
                        int initial)
{
    int selected = initial;
    int scroll = 0;

    if (count == 0) {
        for (;;) {
            RvFrame frame;
            int compact;
            int key;

            rv_term_size(&frame.rows, &frame.cols);
            rv_frame_open(&frame);
            draw_header(&frame, &compact);
            rv_frame_line(&frame, "\x1b[1;37m历史对话\x1b[0m");
            rv_frame_line(&frame, "没有找到历史对话");
            rv_frame_line(&frame, "");
            rv_frame_line(&frame, "\x1b[2;37m按 Enter 返回\x1b[0m");
            rv_frame_finish(&frame);
            key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_ENTER || key == 3 || key == 4 ||
                key == RV_KEY_ESCAPE || key == RV_KEY_EOF)
                return -1;
        }
    }

    if (selected < 0 || selected >= (int)count)
        selected = 0;
    for (;;) {
        RvFrame frame;
        int compact;
        int list_visible;
        int i;
        char line[2304];

        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);
        snprintf(line, sizeof(line),
                 "\x1b[1;37m历史对话（%zu 个）\x1b[0m  "
                 "\x1b[2;37m↑/↓ 选择  Enter 加载  Ctrl+C 返回\x1b[0m",
                 count);
        rv_frame_line(&frame, line);

        list_visible = frame.rows - frame.row - 1;
        if (list_visible < 1)
            list_visible = 1;
        if (selected < scroll)
            scroll = selected;
        if (selected >= scroll + list_visible)
            scroll = selected - list_visible + 1;
        if (scroll > (int)count - list_visible)
            scroll = (int)count - list_visible;
        if (scroll < 0)
            scroll = 0;

        for (i = 0; i < list_visible; i++) {
            int index = scroll + i;
            char name[RVORG_CONV_NAME_MAX];
            char meta[1024];
            char plain[2048];
            size_t pos;
            int n;

            if (index >= (int)count)
                break;
            copy_sanitized(name, sizeof(name), entries[index].name);
            pos = 0;
            meta[0] = '\0';
            if (entries[index].time_text && entries[index].time_text[0]) {
                n = snprintf(meta + pos, sizeof(meta) - pos, "%s",
                             entries[index].time_text);
                if (n > 0)
                    pos += (size_t)n;
            }
            if (entries[index].model && entries[index].model[0]) {
                char model[RVORG_MODEL_MAX];

                copy_sanitized(model, sizeof(model), entries[index].model);
                if (pos < sizeof(meta))
                    snprintf(meta + pos, sizeof(meta) - pos, "%s%s",
                             pos ? " · " : "", model);
                pos = strlen(meta);
            }
            if (entries[index].message_count > 0 && pos < sizeof(meta)) {
                snprintf(meta + pos, sizeof(meta) - pos, "%s%zu 条",
                         pos ? " · " : "", entries[index].message_count);
                pos = strlen(meta);
            }
            if (entries[index].legacy && pos < sizeof(meta)) {
                snprintf(meta + pos, sizeof(meta) - pos, "%s旧格式",
                         pos ? " · " : "");
            }
            snprintf(plain, sizeof(plain), "%s%s%s",
                     name, meta[0] ? "  " : "", meta);
            if (index == selected)
                snprintf(line, sizeof(line), "\x1b[1;36m> %s\x1b[0m", plain);
            else
                snprintf(line, sizeof(line), "  %s", plain);
            rv_frame_line(&frame, line);
        }
        rv_frame_line(&frame, "\x1b[2;37m加载会替换当前对话并返回聊天\x1b[0m");
        rv_frame_finish(&frame);

        {
            int key = rv_term_read_key();
            if (key == RV_KEY_RESIZE) {
                rv_term_clear();
                continue;
            }
            if (key == RV_KEY_UP || key == 'k') {
                selected = (selected + (int)count - 1) % (int)count;
                continue;
            }
            if (key == RV_KEY_DOWN || key == 'j') {
                selected = (selected + 1) % (int)count;
                continue;
            }
            if (key == RV_KEY_PAGEUP) {
                selected -= list_visible;
                if (selected < 0)
                    selected = 0;
                continue;
            }
            if (key == RV_KEY_PAGEDOWN) {
                selected += list_visible;
                if (selected >= (int)count)
                    selected = (int)count - 1;
                continue;
            }
            if (key == RV_KEY_HOME) {
                selected = 0;
                continue;
            }
            if (key == RV_KEY_END) {
                selected = (int)count - 1;
                continue;
            }
            if (key == RV_KEY_ENTER)
                return selected;
            if (key == 3 || key == 4 || key == RV_KEY_ESCAPE ||
                key == RV_KEY_EOF)
                return -1;
        }
    }
}

static int edit_model_in_settings(RvConfig *draft)
{
    int selected;
    int index = model_index_for_config(draft);
    char old_base[RVORG_URL_MAX];
    char new_model[RVORG_MODEL_MAX];
    char new_base[RVORG_URL_MAX];
    RvConfig previous = *draft;

    snprintf(old_base, sizeof(old_base), "%s", draft->base_url);
    if (model_menu(index, &selected) != 0)
        return -1;
    if (selected != CUSTOM_MODEL_INDEX) {
        snprintf(draft->model, sizeof(draft->model), "%s", models[selected].model);
        snprintf(draft->base_url, sizeof(draft->base_url), "%s",
                 models[selected].base_url);
    } else {
        snprintf(new_model, sizeof(new_model), "%s", draft->model);
        snprintf(new_base, sizeof(new_base), "%s", draft->base_url);
        if (input_screen("自定义模型",
                         "请输入模型 ID，例如 deepseek-chat 或 qwen-plus",
                         "输入模型 ID", new_model, new_model, sizeof(new_model),
                         0, 0) != 0)
            return -1;
        if (input_screen("API 地址",
                         "支持 OpenAI 兼容接口（DeepSeek、千问等）",
                         RVORG_DEFAULT_BASE, new_base, new_base, sizeof(new_base),
                         0, 1) != 0)
            return -1;
        if (!new_base[0])
            snprintf(new_base, sizeof(new_base), "%s", RVORG_DEFAULT_BASE);
        snprintf(draft->model, sizeof(draft->model), "%s", new_model);
        snprintf(draft->base_url, sizeof(draft->base_url), "%s", new_base);
    }

    if (strcmp(old_base, draft->base_url) != 0) {
        char temp_key[RVORG_KEY_MAX];
        char hint[512];

        temp_key[0] = '\0';
        snprintf(hint, sizeof(hint),
                 "API 地址已变更；留空保持当前 API Key");
        if (input_screen("API Key · 新服务商", hint, "留空保持不变",
                         "", temp_key, sizeof(temp_key), 1, 1) != 0) {
            *draft = previous;
            return -1;
        }
        if (temp_key[0])
            snprintf(draft->api_key, sizeof(draft->api_key), "%s", temp_key);
    }
    return 0;
}

int rv_run_settings(RvConfig *cfg, RvHistory *history,
                    char *loaded_name, size_t loaded_name_size)
{
    RvConfig draft = *cfg;
    int selected = 0;
    int rc = -1;
    char err[RVORG_ERR_MAX];

    if (loaded_name && loaded_name_size)
        loaded_name[0] = '\0';
    rv_term_enter();
    rv_term_clear();
    for (;;) {
        char temp[RVORG_KEY_MAX];
        int choice;

        choice = settings_menu(&draft, selected);
        if (choice < 0)
            goto done;
        selected = choice;
        switch (choice) {
        case 0:
            if (edit_model_in_settings(&draft) != 0)
                continue;
            break;
        case 1:
            snprintf(temp, sizeof(temp), "%s", draft.base_url);
            if (input_screen("API 地址",
                             "支持 OpenAI 兼容接口（DeepSeek、千问等）",
                             "https://api.openai.com/v1", temp, temp, sizeof(temp),
                             0, 0) != 0)
                continue;
            snprintf(draft.base_url, sizeof(draft.base_url), "%s", temp);
            break;
        case 2:
            temp[0] = '\0';
            {
                char hint[512];
                char model[RVORG_MODEL_MAX];

                copy_sanitized(model, sizeof(model), draft.model);
                snprintf(hint, sizeof(hint),
                         "模型: %s · 留空保持当前 API Key", model);
                if (input_screen("API Key", hint, "留空保持不变",
                                 "", temp, sizeof(temp), 1, 1) != 0)
                    continue;
            }
            if (temp[0])
                snprintf(draft.api_key, sizeof(draft.api_key), "%s", temp);
            break;
        case 3: {
            RvConversationEntry *entries = NULL;
            size_t count = 0;
            int index;

            if (!history) {
                show_error_screen("加载失败", "没有可替换的当前对话");
                continue;
            }
            if (rv_conversation_scan(&entries, &count, err, sizeof(err)) != 0) {
                show_error_screen("加载失败", err);
                continue;
            }
            index = history_menu(entries, count, 0);
            if (index >= 0) {
                RvHistory loaded;
                char name[RVORG_CONV_NAME_MAX];

                memset(&loaded, 0, sizeof(loaded));
                name[0] = '\0';
                if (rv_conversation_load(entries[index].path, &loaded,
                                         name, sizeof(name),
                                         err, sizeof(err)) != 0) {
                    show_error_screen("加载失败", err);
                    rv_history_free(&loaded);
                    rv_conversation_entries_free(entries, count);
                    continue;
                }
                rv_history_free(history);
                *history = loaded;
                if (loaded_name && loaded_name_size)
                    snprintf(loaded_name, loaded_name_size, "%s",
                             name[0] ? name : entries[index].name);
                rv_conversation_entries_free(entries, count);
                rc = 1;
                goto done;
            }
            rv_conversation_entries_free(entries, count);
            continue;
        }
        case 4:
            if (rv_config_save(&draft, err, sizeof(err)) != 0) {
                show_error_screen("保存失败", err);
                continue;
            }
            *cfg = draft;
            show_saved_screen(cfg);
            rc = 0;
            goto done;
        default:
            goto done;
        }
    }

done:
    rv_term_leave();
    return rc;
}

int rv_run_setup(RvConfig *cfg)
{
    int selected;
    int rc = -1;
    char err[RVORG_ERR_MAX];
    char api_key_title[128];

    memset(cfg, 0, sizeof(*cfg));
    rv_term_enter();
    rv_term_clear();

    if (model_menu(0, &selected) != 0)
        goto done;

    if (selected != CUSTOM_MODEL_INDEX) {
        snprintf(cfg->model, sizeof(cfg->model), "%s", models[selected].model);
        snprintf(cfg->base_url, sizeof(cfg->base_url), "%s",
                 models[selected].base_url);
    } else {
        if (input_screen("自定义模型",
                         "请输入模型 ID，例如 deepseek-chat 或 qwen-plus",
                         "输入模型 ID", "", cfg->model, sizeof(cfg->model),
                         0, 0) != 0)
            goto done;
        if (input_screen("API 地址",
                         "支持 OpenAI 兼容接口（DeepSeek、千问等）；回车使用默认地址",
                         RVORG_DEFAULT_BASE, "", cfg->base_url, sizeof(cfg->base_url),
                         0, 1) != 0)
            goto done;
        if (!cfg->base_url[0])
            snprintf(cfg->base_url, sizeof(cfg->base_url), "%s", RVORG_DEFAULT_BASE);
    }

    {
        char hint[512];
        const char *provider = models[selected].provider;

        snprintf(api_key_title, sizeof(api_key_title), "API Key · %s", provider);
        snprintf(hint, sizeof(hint),
                 "模型: %s · 输入内容会加密保存到 privacy.txt", cfg->model);
        if (input_screen(api_key_title, hint, "输入或粘贴 API Key",
                         "", cfg->api_key, sizeof(cfg->api_key), 1, 0) != 0)
            goto done;
    }

    if (rv_config_save(cfg, err, sizeof(err)) != 0) {
        show_error_screen("初始化失败", err);
        goto done;
    }
    show_success_screen(cfg);
    rc = 0;

done:
    rv_term_leave();
    return rc;
}
