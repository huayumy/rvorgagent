#!/bin/sh
# rvorg 通用 Linux 安装脚本。
#
# 用法：
#   sh install.sh
#   PREFIX="$HOME/.local" sh install.sh
#
# 脚本会检测发行版的包管理器，必要时安装 libcurl/OpenSSL 开发文件，
# 然后在本机现场编译（不需要提前打包二进制）。
set -eu

SCRIPT_DIR=$(CDPATH= cd "$(dirname "$0")" && pwd)
SRC_FILES="main.c create.c term.c banner.c init.c tui.c api.c tools.c history.c jsonlite.c"
HDR_FILES="rvorg.h jsonlite.h"

for f in $SRC_FILES $HDR_FILES; do
    if [ ! -f "$SCRIPT_DIR/$f" ]; then
        echo "错误：在 $SCRIPT_DIR 中找不到 $f" >&2
        echo "请在 rvorg 源码目录中运行此脚本。" >&2
        exit 1
    fi
done

# Termux 没有 root，使用单独的安装脚本。
if [ -n "${TERMUX_VERSION:-}" ] || [ "${PREFIX:-}" = "/data/data/com.termux/files/usr" ]; then
    echo "检测到 Termux，请改用：sh install-termux.sh" >&2
    exit 1
fi

SUDO=""
if [ "$(id -u)" -ne 0 ]; then
    if command -v sudo >/dev/null 2>&1; then
        SUDO="sudo"
    elif command -v doas >/dev/null 2>&1; then
        SUDO="doas"
    fi
fi

CC=${CC:-}
CFLAGS=${CFLAGS:-"-O2 -std=c11 -Wall -Wextra -D_XOPEN_SOURCE=700"}
PKG_CFLAGS=""
PKG_LIBS="-lcurl -lcrypto"

BUILD_DIR=$(mktemp -d "${TMPDIR:-/tmp}/rvorg-build.XXXXXX") || {
    echo "错误：无法创建临时构建目录" >&2
    exit 1
}
trap 'rm -rf "$BUILD_DIR"' 0
trap 'rm -rf "$BUILD_DIR"; exit 1' HUP INT TERM

find_compiler() {
    for candidate in ${CC:-} cc gcc clang; do
        if [ -n "$candidate" ] && command -v "$candidate" >/dev/null 2>&1; then
            CC=$candidate
            return 0
        fi
    done
    return 1
}

refresh_pkg_config() {
    PKG_CFLAGS=""
    PKG_LIBS="-lcurl -lcrypto"
    if command -v pkg-config >/dev/null 2>&1 &&
        pkg-config --exists libcurl openssl 2>/dev/null; then
        PKG_CFLAGS=$(pkg-config --cflags libcurl openssl 2>/dev/null || true)
        PKG_LIBS=$(pkg-config --libs libcurl openssl 2>/dev/null || true)
    fi
}

deps_ok() {
    find_compiler || return 1
    refresh_pkg_config
    cat > "$BUILD_DIR/deps.c" <<'EOF'
#include <curl/curl.h>
#include <openssl/evp.h>
int main(void) { return 0; }
EOF
    # shellcheck disable=SC2086
    "$CC" $CFLAGS $PKG_CFLAGS "$BUILD_DIR/deps.c" -o "$BUILD_DIR/deps" $PKG_LIBS \
        >/dev/null 2>&1
}

install_packages() {
    echo "缺少编译依赖，正在安装 libcurl/OpenSSL 开发文件 ..." >&2
    if command -v apt-get >/dev/null 2>&1; then
        $SUDO apt-get update -y >/dev/null 2>&1 || true
        $SUDO env DEBIAN_FRONTEND=noninteractive apt-get install -y \
            build-essential pkg-config libcurl4-openssl-dev libssl-dev
        return $?
    fi
    if command -v dnf >/dev/null 2>&1; then
        $SUDO dnf install -y gcc make pkgconf-pkg-config libcurl-devel openssl-devel ||
            $SUDO dnf install -y gcc make pkgconfig libcurl-devel openssl-devel
        return $?
    fi
    if command -v yum >/dev/null 2>&1; then
        $SUDO yum install -y gcc make pkgconfig libcurl-devel openssl-devel
        return $?
    fi
    if command -v pacman >/dev/null 2>&1; then
        $SUDO pacman -S --needed --noconfirm gcc pkgconf libcurl openssl
        return $?
    fi
    if command -v zypper >/dev/null 2>&1; then
        $SUDO zypper --non-interactive install gcc pkg-config libcurl-devel libopenssl-devel
        return $?
    fi
    if command -v apk >/dev/null 2>&1; then
        $SUDO apk add --no-cache build-base pkgconf curl-dev openssl-dev
        return $?
    fi
    if command -v xbps-install >/dev/null 2>&1; then
        $SUDO xbps-install -Sy gcc pkgconf curl-devel openssl-devel
        return $?
    fi
    if command -v emerge >/dev/null 2>&1; then
        $SUDO emerge --ask=n sys-devel/gcc dev-util/pkgconf net-misc/curl dev-libs/openssl
        return $?
    fi
    if command -v eopkg >/dev/null 2>&1; then
        $SUDO eopkg install -y gcc pkg-config libcurl-devel openssl-devel
        return $?
    fi
    return 1
}

if ! deps_ok; then
    if [ "$(id -u)" -ne 0 ] && [ -z "$SUDO" ]; then
        echo "错误：缺少 libcurl/OpenSSL 开发文件，且当前用户无法安装系统包。" >&2
        echo "请先安装 gcc、libcurl 和 OpenSSL 的开发包，或使用 root/sudo 运行本脚本。" >&2
        exit 1
    fi
    if ! install_packages; then
        echo "错误：无法自动安装编译依赖。" >&2
        echo "请手动安装 gcc、pkg-config、libcurl 开发包和 OpenSSL 开发包后重试。" >&2
        exit 1
    fi
    if ! deps_ok; then
        echo "错误：依赖安装后仍找不到 curl/curl.h 或 openssl/evp.h。" >&2
        exit 1
    fi
fi

if [ -n "${PREFIX:-}" ]; then
    TARGET_PREFIX="$PREFIX"
    PREFIX_EXPLICIT=1
elif [ "$(id -u)" -eq 0 ] || [ -n "$SUDO" ]; then
    TARGET_PREFIX="/usr/local"
    PREFIX_EXPLICIT=0
else
    TARGET_PREFIX="$HOME/.local"
    PREFIX_EXPLICIT=0
fi

install_binary() {
    target_dir="$1"
    if mkdir -p "$target_dir" 2>/dev/null &&
        cp "$BUILD_DIR/rvorg" "$target_dir/rvorg" 2>/dev/null &&
        chmod 755 "$target_dir/rvorg" 2>/dev/null; then
        return 0
    fi
    if [ -n "$SUDO" ]; then
        $SUDO mkdir -p "$target_dir" &&
            $SUDO cp "$BUILD_DIR/rvorg" "$target_dir/rvorg" &&
            $SUDO chmod 755 "$target_dir/rvorg"
        return $?
    fi
    return 1
}

cd "$SCRIPT_DIR"
echo "正在编译 rvorg ..."
# shellcheck disable=SC2086
if ! "$CC" $CFLAGS $PKG_CFLAGS -o "$BUILD_DIR/rvorg" $SRC_FILES $PKG_LIBS; then
    echo "错误：编译失败。" >&2
    exit 1
fi

TARGET_DIR="$TARGET_PREFIX/bin"
if ! install_binary "$TARGET_DIR"; then
    if [ "$PREFIX_EXPLICIT" -eq 0 ] && [ "$TARGET_DIR" != "$HOME/.local/bin" ]; then
        echo "提示：无法写入 $TARGET_DIR，改为安装到 $HOME/.local/bin。" >&2
        TARGET_DIR="$HOME/.local/bin"
        if ! install_binary "$TARGET_DIR"; then
            echo "错误：无法安装到 $TARGET_DIR" >&2
            exit 1
        fi
    else
        echo "错误：无法写入 $TARGET_DIR" >&2
        exit 1
    fi
fi

if ! "$TARGET_DIR/rvorg" --version >/dev/null 2>&1; then
    echo "错误：安装后的 rvorg 无法运行，可能缺少运行时库。" >&2
    exit 1
fi

echo "rvorg 已安装：$TARGET_DIR/rvorg"
case ":$PATH:" in
    *":$TARGET_DIR:"*) ;;
    *)
        echo "提示：$TARGET_DIR 不在 PATH 中，请把下面一行加入 shell 配置："
        echo "  export PATH=\"$TARGET_DIR:\$PATH\""
        ;;
esac
echo "现在输入 rvorg 即可启动。"
