#ifndef RVORG_H
#define RVORG_H

#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif

#include <stddef.h>
#include <stdint.h>

#define RVORG_VERSION "0.3.0"
#define RVORG_NAME "rvorg"

#define RVORG_DATA_DIRNAME ".rvorg"
#define RVORG_PRIVACY_FILE "privacy.txt"
#define RVORG_CONV_DIRNAME "conversations"
#define RVORG_DEFAULT_BASE "https://api.openai.com/v1"

#define RVORG_MODEL_MAX 160
#define RVORG_URL_MAX 512
#define RVORG_KEY_MAX 1024
#define RVORG_INPUT_MAX 8192
#define RVORG_PATH_MAX 4096
#define RVORG_ERR_MAX 1024
#define RVORG_CONV_NAME_MAX 256

/* 配置文件在内存中的表示。落盘时会整体加密进 privacy.txt。 */
typedef struct {
    char model[RVORG_MODEL_MAX];
    char base_url[RVORG_URL_MAX];
    char api_key[RVORG_KEY_MAX];
} RvConfig;

typedef struct {
    char *id;
    char *name;
    char *arguments; /* JSON 字符串，原样保存 */
} RvToolCall;

typedef struct {
    char *role; /* user / assistant / tool / system */
    char *content;
    char *tool_call_id;
    char *tool_name; /* 只用于界面显示，不发给接口 */
    RvToolCall *tool_calls;
    size_t tool_call_count;
} RvMessage;

typedef struct {
    RvMessage *items;
    size_t count;
    size_t cap;
} RvHistory;

typedef struct {
    char *content;
    RvToolCall *tool_calls;
    size_t tool_call_count;
} RvReply;

typedef struct {
    char *path;
    char *name;
    char *model;
    char *time_text;
    size_t message_count;
    long long mtime;
    int legacy; /* 旧版纯文本对话 */
} RvConversationEntry;

/* 一帧画面。行数不足时 rv_frame_finish 会自动补空行。 */
typedef struct {
    int rows;
    int cols;
    int row;
} RvFrame;

/* 特殊按键；普通可打印字符和 Ctrl 组合键直接返回对应字节值。 */
#define RV_KEY_ENTER 1001
#define RV_KEY_BACKSPACE 1002
#define RV_KEY_UP 1003
#define RV_KEY_DOWN 1004
#define RV_KEY_LEFT 1005
#define RV_KEY_RIGHT 1006
#define RV_KEY_PAGEUP 1007
#define RV_KEY_PAGEDOWN 1008
#define RV_KEY_HOME 1009
#define RV_KEY_END 1010
#define RV_KEY_DELETE 1011
#define RV_KEY_RESIZE 1012
#define RV_KEY_EOF 1013
#define RV_KEY_ESCAPE 27

/* create.c */
int rv_data_dir(char *out, size_t out_size);
int rv_config_path(char *out, size_t out_size);
int rv_conv_dir(char *out, size_t out_size);
int rv_config_exists(void);
int rv_config_load(RvConfig *cfg, char *err, size_t err_size);
int rv_config_save(const RvConfig *cfg, char *err, size_t err_size);
void rv_trim(char *s);

/* term.c */
int rv_term_is_tty(void);
void rv_term_enter(void);
void rv_term_leave(void);
void rv_term_clear(void);
void rv_term_size(int *rows, int *cols);
int rv_term_read_key(void);
void rv_frame_open(RvFrame *frame);
void rv_frame_line(RvFrame *frame, const char *line);
void rv_frame_finish(RvFrame *frame);
void rv_cursor_to(int row, int col);
void rv_hide_cursor(void);
int rv_utf8_width(const char *s);
size_t rv_utf8_prev(const char *s, size_t len);
size_t rv_utf8_decode(const char *s, uint32_t *codepoint);
int rv_codepoint_width(uint32_t codepoint);
int rv_input_line(const char *prompt, const char *input, int masked,
                  const char *placeholder, int cols,
                  char *out, size_t out_size);
void rv_sanitize(char *s);

/* banner.c */
int rv_banner_compact(int cols, int term_rows);
int rv_banner_rows(int compact);
void rv_banner_line(int compact, int row, char *out, size_t out_size);

/* init.c */
int rv_run_setup(RvConfig *cfg);
int rv_run_settings(RvConfig *cfg, RvHistory *history,
                    char *loaded_name, size_t loaded_name_size);

/* history.c */
int rv_conversation_scan(RvConversationEntry **entries, size_t *count,
                         char *err, size_t err_size);
void rv_conversation_entries_free(RvConversationEntry *entries, size_t count);
int rv_conversation_name_check(const char *name, char *err, size_t err_size);
int rv_conversation_save(const char *name, const RvConfig *cfg,
                         const RvHistory *history,
                         char *out_path, size_t out_path_size,
                         char *err, size_t err_size);
int rv_conversation_load(const char *path, RvHistory *out,
                         char *name_out, size_t name_out_size,
                         char *err, size_t err_size);

/* api.c */
int rv_api_chat(const RvConfig *cfg, const RvHistory *history,
                RvReply *reply, char **error);
int rv_history_push(RvHistory *h, const char *role, const char *content);
int rv_history_push_assistant(RvHistory *h, const char *content,
                              const RvToolCall *calls, size_t call_count);
int rv_history_push_tool(RvHistory *h, const char *tool_call_id,
                         const char *tool_name, const char *content);
void rv_history_pop(RvHistory *h);
void rv_history_free(RvHistory *h);
void rv_reply_free(RvReply *reply);

/* tools.c */
int rv_tool_needs_approval(const char *name);
char *rv_tool_preview(const char *name, const char *arguments);
char *rv_tool_execute(const char *name, const char *arguments,
                      char *err, size_t err_size);

/* tui.c */
int rv_run_chat(RvConfig *cfg, RvHistory *initial_history,
                const char *initial_name);

#endif /* RVORG_H */
