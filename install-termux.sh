#!/bin/sh
# rvorg 的 Termux 专用安装脚本（不需要 root）。
#
# 用法：sh install-termux.sh
set -eu

SCRIPT_DIR=$(CDPATH= cd "$(dirname "$0")" && pwd)
SRC_FILES="main.c create.c term.c banner.c init.c tui.c api.c tools.c history.c jsonlite.c"
HDR_FILES="rvorg.h jsonlite.h"

if [ -z "${PREFIX:-}" ] || [ ! -d "$PREFIX" ]; then
    if [ -d /data/data/com.termux/files/usr ]; then
        PREFIX=/data/data/com.termux/files/usr
    else
        echo "错误：没有检测到 Termux 环境。Linux 请使用 install.sh。" >&2
        exit 1
    fi
fi

if ! command -v pkg >/dev/null 2>&1; then
    echo "错误：找不到 Termux 的 pkg 命令，请在 Termux 中运行。" >&2
    exit 1
fi

for f in $SRC_FILES $HDR_FILES; do
    if [ ! -f "$SCRIPT_DIR/$f" ]; then
        echo "错误：在 $SCRIPT_DIR 中找不到 $f" >&2
        echo "请在 rvorg 源码目录中运行此脚本。" >&2
        exit 1
    fi
done

echo "更新 Termux 软件源并安装编译依赖 ..."
pkg update -y >/dev/null 2>&1 || true
pkg install -y clang openssl libcurl pkg-config

CC=${CC:-clang}
CFLAGS=${CFLAGS:-"-O2 -std=c11 -Wall -Wextra -D_XOPEN_SOURCE=700"}
if ! command -v "$CC" >/dev/null 2>&1; then
    for candidate in clang cc gcc; do
        if command -v "$candidate" >/dev/null 2>&1; then
            CC=$candidate
            break
        fi
    done
fi
if ! command -v "$CC" >/dev/null 2>&1; then
    echo "错误：找不到编译器。" >&2
    exit 1
fi

PKG_CFLAGS="-I$PREFIX/include"
PKG_LIBS="-L$PREFIX/lib -lcurl -lcrypto"
if command -v pkg-config >/dev/null 2>&1 &&
    pkg-config --exists libcurl openssl 2>/dev/null; then
    PKG_CFLAGS=$(pkg-config --cflags libcurl openssl 2>/dev/null || true)
    PKG_LIBS=$(pkg-config --libs libcurl openssl 2>/dev/null || true)
fi
LDFLAGS="-Wl,-rpath,$PREFIX/lib"

BUILD_DIR=$(mktemp -d "${TMPDIR:-$PREFIX/tmp}/rvorg-build.XXXXXX") || {
    echo "错误：无法创建临时构建目录" >&2
    exit 1
}
trap 'rm -rf "$BUILD_DIR"' 0
trap 'rm -rf "$BUILD_DIR"; exit 1' HUP INT TERM

cd "$SCRIPT_DIR"
echo "正在编译 rvorg ..."
# shellcheck disable=SC2086
if ! "$CC" $CFLAGS $PKG_CFLAGS -o "$BUILD_DIR/rvorg" $SRC_FILES $PKG_LIBS $LDFLAGS; then
    echo "错误：编译失败。" >&2
    exit 1
fi

mkdir -p "$PREFIX/bin"
cp "$BUILD_DIR/rvorg" "$PREFIX/bin/rvorg"
chmod 755 "$PREFIX/bin/rvorg"

if ! "$PREFIX/bin/rvorg" --version >/dev/null 2>&1; then
    echo "错误：安装后的 rvorg 无法运行。" >&2
    exit 1
fi

echo "rvorg 已安装：$PREFIX/bin/rvorg"
echo "现在输入 rvorg 即可启动。"
