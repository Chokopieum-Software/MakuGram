#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."

# Upstream's Rocky Linux build environment with static Qt, WebRTC and Rust libraries.
image=ghcr.io/telegramdesktop/tdesktop/centos_env@sha256:f5aed321d3f7ec48c778e4c8005c48aa8534ed5caf9fef42cd7f8b0a9fd99d27
mkdir -p out/ccache
python3 .agents/skills/process-inbox/scripts/workspace.py build-wait
docker run --rm -u "$(id -u):$(id -g)" \
    -v "$PWD:/usr/src/tdesktop" -v "$PWD/out/ccache:/var/cache/ccache" \
    -e CONFIG=Debug -e CMAKE_BUILD_PARALLEL_LEVEL="${JOBS:-4}" \
    -e CCACHE_MAXSIZE=3G -e CCACHE_SLOPPINESS=pch_defines,time_macros \
    "$image" env -u CCACHE_DISABLE Telegram/build/docker/centos_env/build.sh \
    -DCMAKE_CONFIGURATION_TYPES=Debug \
    -DCMAKE_MODULE_PATH=/usr/src/tdesktop/Telegram/build/flatpak \
    "-DCMAKE_C_FLAGS_DEBUG=-O0 -fpch-preprocess" \
    "-DCMAKE_CXX_FLAGS_DEBUG=-O0 -fpch-preprocess" \
    -DDESKTOP_APP_ENABLE_LTO=OFF \
    -DDESKTOP_APP_DISABLE_AUTOUPDATE=ON \
    -DDESKTOP_APP_DISABLE_CRASH_REPORTS=ON \
    -DTDESKTOP_API_TEST=ON
test -x out/Debug/Telegram
test -x out/libexec/TelegramDesktop/TelegramWidgetHelper
