# rvorg

一个纯 C 编写的终端 AI 对话工具。启动命令就是：

```sh
rvorg
```

不需要输入更长的名字。界面使用 ANSI/VT 转义序列自己绘制，不依赖 ncurses；网络请求使用 libcurl，`privacy.txt` 的加密使用 OpenSSL。

## 特性

- 首次运行时自动进入初始化向导：
  - 运行时计算并输出 `UNSAFE` 字符画
  - 显示“该软件由unsafe团队制作”“官方频道请加:@UnixRV”
  - 方向键选择模型，最后一个选项是“自定义模型”
  - 用户选择模型后填写 API Key
  - 配置加密写入 `~/.rvorg/privacy.txt`
  - 安装完成后自动进入对话
- 对话界面：
  - 顶部显示 `UNSAFE` 字符画和“官方频道@UnixRV”
  - 用户消息显示为 `USER: ...`，AI 回复显示为 `AI: ...`
  - 最下方是 `>` 输入框
  - 长内容自动换行、无闪烁重绘、支持滚动
- 对话默认只保存在内存中；按 `Ctrl+O` 才会把当前对话写入 `~/.rvorg/conversations/`。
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
   - 预置模型包含 GPT-5、GPT-5 mini、GPT-4.1、GPT-4.1 mini、GPT-4o、GPT-4o mini、o4-mini。
   - 最后一项是“自定义模型”，其下提示“目前只支持openai”。
4. 选择预置模型后直接填写 API Key；选择自定义模型时先填写模型 ID 和 API 地址。
5. API Key 填写完成后，配置写入 `~/.rvorg/privacy.txt`，显示“安装完成”，随后自动进入对话界面。

预置模型列表在 [`init.c`](init.c) 的 `models` 数组中；如果后续需要增加模型，可以直接修改那里。

## 对话界面

```text
UNSAFE 字符画
 官方频道@UnixRV
 USER: 你好
 AI: 这是回复内容
 ...
 ────────────────────────────
 > 在这里输入文本内容...
```

发送消息后，接口会携带当前对话上下文请求 OpenAI Chat Completions（`/chat/completions`）。

### 快捷键

| 按键 | 作用 |
| --- | --- |
| `Enter` | 发送输入框中的消息 |
| `Ctrl+O` | 将当前对话保存到 `~/.rvorg/conversations/chat-时间.txt` |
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

对话保存文件只包含模型名、时间和对话内容，不包含 API Key。

## 其他命令

```sh
rvorg --setup       # 重新选择模型、填写 API Key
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
| `init.c` | 方向键模型选择、API Key 输入、初始化完成页 |
| `tui.c` | 对话界面、上下文历史、Ctrl+O 保存 |
| `api.c` | 对话历史与 OpenAI Chat Completions 请求 |
| `jsonlite.c` / `jsonlite.h` | 不依赖第三方库的小型 JSON 解析器 |
| `install.sh` | 普通 Linux 安装脚本 |
| `install-termux.sh` | Termux 无 root 安装脚本 |
| `Makefile` | 手动构建 |
| `privacy.txt` | 运行时在用户目录生成，不在源码目录 |
