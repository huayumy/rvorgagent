/*
 * init.c - 首次运行时的交互式初始化。
 *
 * 流程：
 *   1. UNSAFE 字符画 + unsafe 团队 / 官方频道
 *   2. 方向键选择模型（最后一项为自定义模型）
 *   3. 填写 API Key（自定义模型会先填写模型 ID 和 API 地址）
 *   4. 保存到加密的 privacy.txt，安装完成并自动进入对话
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
#define MODEL_NOTE "\x1b[2;37m  目前只支持openai\x1b[0m"

typedef struct {
    const char *label;
    const char *id;
} ModelChoice;

static const ModelChoice models[] = {
    {"GPT-5", "gpt-5"},
    {"GPT-5 mini", "gpt-5-mini"},
    {"GPT-4.1", "gpt-4.1"},
    {"GPT-4.1 mini", "gpt-4.1-mini"},
    {"GPT-4o", "gpt-4o"},
    {"GPT-4o mini", "gpt-4o-mini"},
    {"o4-mini", "o4-mini"},
    {"自定义模型", NULL}
};

#define MODEL_COUNT (sizeof(models) / sizeof(models[0]))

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

static int model_menu(int *selected_out)
{
    int selected = 0;
    int scroll = 0;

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
                      "\x1b[1;37m选择模型\x1b[0m  "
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
                selected = (int)MODEL_COUNT - 1;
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
                        const char *placeholder, char *out, size_t out_size,
                        int masked, int allow_empty)
{
    char error[256] = "";
    size_t len = 0;

    if (!out || out_size == 0)
        return -1;
    out[0] = '\0';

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

static void show_error_screen(const char *message)
{
    for (;;) {
        RvFrame frame;
        int compact;
        char line[RVORG_ERR_MAX + 64];

        rv_term_size(&frame.rows, &frame.cols);
        rv_frame_open(&frame);
        draw_header(&frame, &compact);
        char clean[RVORG_ERR_MAX];

        snprintf(clean, sizeof(clean), "%s", message);
        rv_sanitize(clean);
        rv_frame_line(&frame, "\x1b[1;31m初始化失败\x1b[0m");
        snprintf(line, sizeof(line), "\x1b[1;31m%s\x1b[0m", clean);
        rv_frame_line(&frame, line);
        rv_frame_line(&frame, "");
        rv_frame_line(&frame, "\x1b[2;37m按 Enter 退出\x1b[0m");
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
    char line[1024];

    rv_term_size(&frame.rows, &frame.cols);
    rv_frame_open(&frame);
    draw_header(&frame, &compact);
    rv_frame_line(&frame, "\x1b[1;32m安装完成\x1b[0m");
    rv_frame_line(&frame, "\x1b[2;37mAPI 和 API Key 已加密保存到 ~/.rvorg/privacy.txt\x1b[0m");
    snprintf(line, sizeof(line), "\x1b[2;37m模型: %s\x1b[0m", cfg->model);
    rv_frame_line(&frame, line);
    rv_frame_line(&frame, "");
    rv_frame_line(&frame, "\x1b[1;36m正在启动 rvorg ...\x1b[0m");
    rv_frame_finish(&frame);
    sleep_ms(800);
}

int rv_run_setup(RvConfig *cfg)
{
    int selected;
    int rc = -1;
    char err[RVORG_ERR_MAX];

    memset(cfg, 0, sizeof(*cfg));
    rv_term_enter();
    rv_term_clear();

    if (model_menu(&selected) != 0)
        goto done;

    if (models[selected].id) {
        snprintf(cfg->model, sizeof(cfg->model), "%s", models[selected].id);
        snprintf(cfg->base_url, sizeof(cfg->base_url), "%s", RVORG_DEFAULT_BASE);
    } else {
        char title[256];

        if (input_screen("自定义模型",
                         "请输入模型 ID，例如 gpt-5 或 ft:...",
                         "输入模型 ID", cfg->model, sizeof(cfg->model),
                         0, 0) != 0)
            goto done;
        snprintf(title, sizeof(title), "API 地址（模型: %s）", cfg->model);
        if (input_screen(title,
                         "回车使用默认 OpenAI 地址；目前只支持 OpenAI 兼容接口",
                         RVORG_DEFAULT_BASE, cfg->base_url, sizeof(cfg->base_url),
                         0, 1) != 0)
            goto done;
        if (!cfg->base_url[0])
            snprintf(cfg->base_url, sizeof(cfg->base_url), "%s", RVORG_DEFAULT_BASE);
    }

    {
        char hint[512];

        snprintf(hint, sizeof(hint),
                 "模型: %s · 输入内容会加密保存到 privacy.txt", cfg->model);
        if (input_screen("API Key", hint, "输入或粘贴 API Key",
                         cfg->api_key, sizeof(cfg->api_key), 1, 0) != 0)
            goto done;
    }

    if (rv_config_save(cfg, err, sizeof(err)) != 0) {
        show_error_screen(err);
        goto done;
    }
    show_success_screen(cfg);
    rc = 0;

done:
    rv_term_leave();
    return rc;
}
