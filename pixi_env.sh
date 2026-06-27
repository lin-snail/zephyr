#!/usr/bin/env bash
# Pixi activation script for Zephyr workspace.
# Runs only inside `pixi run` / `pixi shell` — never touches global shell.

# Zephyr SDK (外部 tarball，conda-forge 不提供)
export ZEPHYR_BASE="${PIXI_PROJECT_ROOT}"
export ZEPHYR_SDK_INSTALL_DIR="${HOME}/.local/zephyr-sdk-1.0.1"

# 把 SDK 的 RISC-V 工具链 bin 加到 PATH 头部
_SDK_BIN="${ZEPHYR_SDK_INSTALL_DIR}/gnu/riscv64-zephyr-elf/bin"
case ":${PATH}:" in
    *":${_SDK_BIN}:"*) ;;
    *) export PATH="${_SDK_BIN}:${PATH}" ;;
esac

# 清华 pip 镜像（仅本环境）
export PIP_INDEX_URL="https://pypi.tuna.tsinghua.edu.cn/simple"
export PIP_TRUSTED_HOST="pypi.tuna.tsinghua.edu.cn"
