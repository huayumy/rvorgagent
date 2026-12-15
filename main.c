/*
 * main.c - rvorg 入口。
 */
#include "rvorg.h"

#include <langinfo.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

static void init_locale(void)
{
    const char *codeset;

    if (!setlocale(LC_ALL, ""))
        setlocale(LC_ALL, "C.UTF-8");
    codeset = nl_langinfo(CODESET);
    if (!codeset || (strcasecmp(codeset, "UTF-8") != 0 &&
                     strcasecmp(codeset, "utf8") != 0 &&
                     strcasecmp(codeset, "UTF8") != 0)) {
        if (!setlocale(LC_ALL, "C.UTF-8"))
            setlocale(LC_ALL, "en_US.UTF-8");
    }
    /* JSON 的小数点固定为 '.'，不受用户区域设置影响。 */
    setlocale(LC_NUMERIC, "C");
}

static void print_usage(FILE *out)
{
    fprintf(out,
            "用法: rvorg [选项]\n"
            "\n"
            "  rvorg             启动 Agent 对话；首次运行会进入初始化\n"
            "  rvorg --setup     重新初始化（选择模型并填写 API Key）\n"
            "  rvorg --settings  修改模型 / API 地址 / API Key\n"
            "  rvorg --version   显示版本\n"
            "  rvorg --help      显示帮助\n"
            "\n"
            "对话界面：Enter 发送，Ctrl+O 保存当前对话，Ctrl+E 设置，Ctrl+C 退出。\n"
            "Agent 可以调用工具执行命令、读写文件；执行命令和写文件前会请求确认。\n"
            "配置保存在 ~/.rvorg/privacy.txt（模型、API 地址和 API Key 均加密）。\n");
}

int main(int argc, char **argv)
{
    RvConfig cfg;
    RvHistory history;
    char err[RVORG_ERR_MAX];
    char initial_name[RVORG_CONV_NAME_MAX];
    int force_setup = 0;
    int edit_settings = 0;
    int have_config = 0;
    int have_initial_name = 0;
    int i;

    memset(&history, 0, sizeof(history));
    memset(initial_name, 0, sizeof(initial_name));
    init_locale();
    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(stdout);
            return 0;
        }
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-V") == 0) {
            printf("%s %s\n", RVORG_NAME, RVORG_VERSION);
            return 0;
        }
        if (strcmp(argv[i], "--setup") == 0 ||
            strcmp(argv[i], "--reconfigure") == 0) {
            force_setup = 1;
            continue;
        }
        if (strcmp(argv[i], "--settings") == 0 ||
            strcmp(argv[i], "--config") == 0) {
            edit_settings = 1;
            continue;
        }
        fprintf(stderr, "rvorg: 未知选项 %s\n", argv[i]);
        print_usage(stderr);
        return 2;
    }

    if (!rv_term_is_tty()) {
        fprintf(stderr, "rvorg: 需要在交互式终端中运行\n");
        return 1;
    }

    if (!force_setup) {
        if (rv_config_load(&cfg, err, sizeof(err)) == 0) {
            have_config = 1;
        } else if (rv_config_exists()) {
            fprintf(stderr, "rvorg: %s\n", err);
        }
    }

    if (!have_config) {
        if (edit_settings)
            fprintf(stderr, "rvorg: 还没有有效配置，先进入初始化\n");
        if (rv_run_setup(&cfg) != 0) {
            fprintf(stderr, "rvorg: 初始化已取消\n");
            return 1;
        }
    } else if (edit_settings) {
        char loaded_name[RVORG_CONV_NAME_MAX];
        int settings_rc;

        loaded_name[0] = '\0';
        settings_rc = rv_run_settings(&cfg, &history,
                                      loaded_name, sizeof(loaded_name));
        if (settings_rc == 1) {
            snprintf(initial_name, sizeof(initial_name), "%s", loaded_name);
            have_initial_name = 1;
        }
    }
    {
        int chat_rc = rv_run_chat(&cfg, &history,
                                  have_initial_name ? initial_name : NULL);
        rv_history_free(&history);
        return chat_rc;
    }
}
