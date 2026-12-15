# rvorg

一个纯 C 编写的终端 AI Agent 工具。启动命令就是：

```sh
rvorg
```

不需要输入更长的名字。界面使用 ANSI/VT 转义序列自己绘制，不依赖 ncurses；网络请求使用 libcurl，`privacy.txt` 的加密使用 OpenSSL。除了对话，它还会调用本地工具执行命令、读写文件和列出目录。

## 特性

- 首次运行时自动进入初始化向导：
  - 运行时计算并输出 `UNSAFE` 字符画
  - 显示“该软件由unsafe团队制作”“官方频道请加:@UnixRV”
  - 方向键选择模型/服务商：OpenAI、DeepSeek、通义千问、Moonshot、智谱，以及“自定义模型”
  - 选择预置模型后填写对应服务商的 API Key
  - 配置加密写入 `~/.rvorg/privacy.txt`
  - 安装完成后自动进入 Agent 对话
- Agent 对话：
  - 顶部显示 `UNSAFE` 字符画和“官方频道@UnixRV”
  - 用户消息显示为 `USER: ...`，AI 回复显示为 `AI: ...`
  - AI 发起的工具调用显示为 `AI 工具调用: ...`，结果显示为 `TOOL(...)`
  - 最下方是 `>` 输入框
  - 长内容自动换行、无闪烁重绘、支持滚动
- Agent 工具（OpenAI Chat Completions 的 function/tool calling）：
  - `run_command`：执行 shell 命令
  - `read_file`：按行读取文本文件
  - `write_file`：创建或覆盖文件
  - `list_files`：列出目录内容
  - 执行命令和写文件前请求确认；每次确认可以选择允许、拒绝或本次会话全部允许
- 设置修改：
  - 对话中按 `Ctrl+E`
  - 或运行 `rvorg --settings`
  - 可以单独修改模型/服务商、API 地址或 API Key，不必重新初始化
  - 可以选择“加载历史对话”，递归扫描 `~/.rvorg` 下的历史对话，列出后按 Enter 加载
- 对话默认只保存在内存中；按 `Ctrl+O` 会先要求输入对话名称，再保存为 `~/.rvorg/conversations/名称.json`（包含工具调用和工具结果）。
- 初始化过程中 API Key 输入内容会以 `*` 显示，且终端不回显。
- Linux 和 Termux 都提供 shell 安装脚本，安装时现场编译，不需要预打包二进制。

## 安装

### 普通 Linux

在源码目录运行：

```sh
sh install.sh
```

脚本会：

1. 检测 apt、dnf、yum、pacman、zypper、apk、xbps、emerge、eopkg 等包管理器；
2. 如果缺少编译依赖，自动安装 gcc/clang、libcurl 开发包和 OpenSSL 开发包；
3. 在本机编译出 `rvorg`；
4. 安装到 `/usr/local/bin/rvorg`（有 root/sudo 时）或 `~/.local/bin/rvorg`（没有 root/sudo 时）。

安装完成后直接运行：

```sh
rvorg
```

如果 `~/.local/bin` 不在 `PATH` 中，脚本会打印需要添加的 `export PATH=...`。

也可以指定安装位置：

```sh
PREFIX="$HOME/.local" sh install.sh
```

如果系统不在上面列出的包管理器范围内，可以先手动安装 gcc（或 clang）、libcurl 开发头文件和 OpenSSL 开发头文件，再运行脚本。

### Termux（不需要 root）

在 Termux 中进入源码目录运行：

```sh
sh install-termux.sh
rvorg
```

脚本会通过 `pkg` 安装 `clang`、`openssl`、`libcurl` 和 `pkg-config`，然后编译并安装到 `$PREFIX/bin/rvorg`。整个流程不使用 root，也不使用 sudo。

### 手动编译

```sh
make
./rvorg
```

依赖：

- C11 编译器（gcc、clang 或其他 POSIX `cc`）
- libcurl（包含 `curl/curl.h`）
- OpenSSL（包含 `openssl/evp.h`）

如果系统有 `pkg-config`，Makefile 会优先使用它；没有时回退到 `PKG_CFLAGS=""` 和 `PKG_LIBS="-lcurl -lcrypto"`。

## 初始化流程

首次启动或运行 `rvorg --setup` 时：

1. 显示 `UNSAFE` 字符画。
2. 显示团队和频道信息。
3. 使用 `↑` / `↓` 选择模型，`Enter` 确认，`Ctrl+C` 退出。
   - OpenAI：GPT-5、GPT-5 mini、GPT-4.1、GPT-4.1 mini、GPT-4o、GPT-4o mini、o4-mini
   - DeepSeek：deepseek-chat、deepseek-reasoner
   - 通义千问：qwen-plus、qwen-max、qwen-turbo
   - Moonshot：kimi-latest、moonshot-v1-128k
   - 智谱：glm-4-plus、glm-4-flash
   - 最后一项是“自定义模型”，可填写任意 OpenAI 兼容的模型 ID 和 API 地址
4. 选择预置模型后直接填写 API Key；选择自定义模型时先填写模型 ID 和 API 地址。
5. API Key 填写完成后，配置写入 `~/.rvorg/privacy.txt`，显示“安装完成”，随后自动进入对话界面。

DeepSeek、通义千问、Moonshot、智谱都走 OpenAI 兼容接口，预置选项会自动设置对应 API 地址。需要 OpenRouter 或其他兼容服务时，选择“自定义模型”即可。

预置模型和服务商列表在 [`init.c`](init.c) 的 `models` 数组中；如果后续需要增加模型，可以直接修改那里。

## Agent 模式

发送消息后，接口会携带当前对话上下文请求 OpenAI Chat Completions（`/chat/completions`），并附带工具定义。

如果模型返回 `tool_calls`，`rvorg` 会：

1. 显示 `AI 工具调用: ...`；
2. 执行工具（命令和写文件前请求确认）；
3. 把结果作为 `TOOL(...)` 显示并回传给模型；
4. 继续请求模型，直到模型给出最终文本回复或达到步数上限（12 步）。

示例：

```text
USER: 看一下当前目录里有什么
AI 工具调用: list_files: .
TOOL(list_files): 目录: .
d  src/
f  README.md  (6319 字节)
...
AI: 当前目录包含 src 和 README.md。
```

### 工具

| 工具 | 作用 | 是否需要确认 |
| --- | --- | --- |
| `run_command` | 在当前目录执行 shell 命令，默认超时 30 秒，最多 120 秒 | 是 |
| `read_file` | 读取文本文件，可按行范围和行数读取，返回带行号的内容 | 否 |
| `write_file` | 创建或覆盖文件，必要时创建父目录 | 是 |
| `list_files` | 列出目录内容（非递归） | 否 |

确认提示出现时：

| 按键 | 作用 |
| --- | --- |
| `y` | 允许执行当前工具 |
| `n` | 拒绝执行当前工具 |
| `a` | 允许当前工具，并在本次会话中自动允许后续工具 |

`run_command` 会在独立进程组中运行，超时会被终止。工具结果会截断到合理大小，避免把极长输出全部塞进上下文。

Agent 工具调用需要模型支持 OpenAI 的 tool/function calling。不同服务商和模型的工具支持情况不同；如果模型不支持，接口可能直接返回错误，请换用支持工具调用的模型。

### 安全说明

工具以当前用户的权限运行，可以读写当前用户有权限访问的文件。请只在可信项目中使用；不要在不清楚命令含义时按 `y` 或 `a`。

`run_command` 和 `write_file` 默认需要确认。`read_file` 和 `list_files` 不需要确认，但只会读取当前用户有权限访问的内容。

## 修改 API 地址 / 模型 / API Key

有两种方式：

### 在对话中修改

按 `Ctrl+E`，进入设置界面：

- 修改模型 / 服务商
- 修改 API 地址
- 修改 API Key
- 加载历史对话
- 保存并返回
- 取消

修改 API 地址时，输入框会预填当前地址，可以直接用 `Ctrl+U` 清空后重新输入。保存后新的 API 地址立即生效，对话历史保留。

如果更换模型时 API 地址也发生了变化，程序会提示填写新的 API Key；直接回车则继续使用旧 Key。

### 加载历史对话

在设置界面选择“加载历史对话”，`rvorg` 会递归搜索 `~/.rvorg` 下的历史对话并列出：

- 新版 `<名称>.json`：完整保留消息、工具调用和工具结果
- 旧版 `.txt`：也能列出和加载，但旧格式没有原始工具参数，加载时会把工具调用/结果转换为普通 AI 文本

列表中可以按 `↑` / `↓` 选择，按 Enter 加载，按 `Ctrl+C` 返回。加载会替换当前对话并返回聊天界面。

`Ctrl+O` 保存时也会提示输入名称。对话名称不能为空，不能包含 `/`、`\` 或控制字符，也不能以 `.` 开头。同名文件已存在时会自动使用 `名称-2.json`、`名称-3.json`，不会覆盖已有对话。

加载历史对话会直接返回聊天；如果同时修改了模型或 API 地址，请先选择“保存并返回”保存设置，再加载历史。

### 命令行修改

```sh
rvorg --settings
```

也会进入同一个设置界面。修改完成后自动进入对话。

## 对话界面

```text
UNSAFE 字符画
 官方频道@UnixRV
 USER: 你好
 AI: 这是回复内容
 AI 工具调用: run_command: ls -la
 TOOL(run_command): 退出码: 0
 ...
 ────────────────────────────
 > 在这里输入文本内容...
```

### 快捷键

| 按键 | 作用 |
| --- | --- |
| `Enter` | 发送输入框中的消息 |
| `Ctrl+O` | 输入名称并保存当前对话到 `~/.rvorg/conversations/名称.json` |
| `Ctrl+E` | 打开设置，修改模型 / API 地址 / API Key，或加载历史对话 |
| `↑` / `↓` | 向上 / 向下滚动对话 |
| `PageUp` / `PageDown` | 翻页滚动 |
| `Home` / `End` | 滚动到顶部 / 底部 |
| `Backspace` | 删除输入框最后一个字符 |
| `Ctrl+U` | 清空输入框 |
| `Ctrl+W` | 删除上一段输入 |
| `Ctrl+L` | 强制重绘界面 |
| `Ctrl+C` | 退出 |

对话没有设置自动保存：不按 `Ctrl+O` 退出时，本次对话不会落盘。

## 配置文件与安全性

- 配置目录：`~/.rvorg/`
- 加密配置：`~/.rvorg/privacy.txt`
- 对话保存目录：`~/.rvorg/conversations/`（只有按 `Ctrl+O` 才会创建文件）
- 新保存对话：`~/.rvorg/conversations/<名称>.json`
- 旧版对话：`~/.rvorg/conversations/chat-时间.txt`（仍可被历史列表发现）

`privacy.txt` 中的内容不是明文，形式为：

```text
RVENCV1
<base64(nonce || tag || ciphertext)>
```

加密算法为 AES-256-GCM。明文包含：

```text
model=...
base_url=...
api_key=...
```

密钥由以下信息派生：

- `/etc/machine-id`（不存在时使用主机名，例如 Termux）
- 当前用户名
- 当前 uid

因此配置与当前设备/用户绑定。把 `privacy.txt` 复制到另一台设备后一般无法直接解密，需要重新运行 `rvorg --setup`。

需要明确的是：这不是“输入主密码才能解密”的方案。能读取同一台设备、同一个用户目录和系统 machine-id 的人原则上可以恢复配置。它的主要目的是避免 API Key 和 API 地址以明文直接躺在磁盘上。

对话保存文件包含名称、模型、创建时间、消息、工具调用和工具输出，但不包含 API Key。工具输出可能包含敏感文件内容，保存前请自行确认。

## 其他命令

```sh
rvorg --setup       # 重新选择模型、填写 API Key
rvorg --settings    # 修改模型 / API 地址 / API Key，或加载历史对话
rvorg --version     # 查看版本
rvorg --help        # 查看帮助
```

## 文件说明

| 文件 | 说明 |
| --- | --- |
| `rvorg.h` | 公共类型和函数声明 |
| `main.c` | 入口、命令行参数、locale 初始化 |
| `create.c` | 数据目录、AES-256-GCM、privacy.txt 读写 |
| `term.c` | 原始模式终端、按键解析、UTF-8 宽度、逐行绘制 |
| `banner.c` | 运行时生成 UNSAFE 字符画 |
| `init.c` | 模型/服务商选择、API Key 输入、设置界面、历史对话列表 |
| `tui.c` | Agent 对话界面、工具确认、上下文历史、命名保存、Ctrl+O |
| `api.c` | OpenAI 兼容接口、工具定义、tool_calls 解析、历史与上下文 |
| `tools.c` | Agent 本地工具：命令、读文件、写文件、列目录 |
| `history.c` | 对话 JSON 保存/加载、旧版文本兼容、历史对话扫描 |
| `jsonlite.c` / `jsonlite.h` | 不依赖第三方库的小型 JSON 解析器 |
| `install.sh` | 普通 Linux 安装脚本 |
| `install-termux.sh` | Termux 无 root 安装脚本 |
| `Makefile` | 手动构建 |
| `privacy.txt` | 运行时在用户目录生成，不在源码目录 |
