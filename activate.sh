#!/bin/bash
# Zephyr 开发环境激活脚本（中国镜像）
# 进入 /home/user008/zephyr 目录时由 ~/.bashrc 自动调用

_SDK_DIR="$HOME/.local/zephyr-sdk-1.0.1"
_TOOLCHAIN_BIN="$_SDK_DIR/gnu/riscv64-zephyr-elf/bin"
_LOCAL_BIN="$HOME/.local/bin"

# ── PATH（避免重复添加）
if [[ ":$PATH:" != *":$_TOOLCHAIN_BIN:"* ]]; then
    export PATH="$_LOCAL_BIN:$_TOOLCHAIN_BIN:$PATH"
elif [[ ":$PATH:" != *":$_LOCAL_BIN:"* ]]; then
    export PATH="$_LOCAL_BIN:$PATH"
fi

# ── Zephyr 环境变量
export ZEPHYR_SDK_INSTALL_DIR="$_SDK_DIR"
export ZEPHYR_BASE="/home/user008/zephyr"

# ── 国内 pip 镜像（清华）
export PIP_INDEX_URL="https://pypi.tuna.tsinghua.edu.cn/simple"
export PIP_TRUSTED_HOST="pypi.tuna.tsinghua.edu.cn"

# ── 标记已激活（防止重复 source）
export _ZEPHYR_ENV_ACTIVATED=1

echo "[Zephyr] 环境已激活 | SDK: $(basename "$_SDK_DIR") | pip→清华镜像"
