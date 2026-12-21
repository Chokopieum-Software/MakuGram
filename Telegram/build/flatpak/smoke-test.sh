#!/usr/bin/env bash
# Run under Xvfb in a fresh CI session. Do not use a logged-in profile.
set -euo pipefail
app=io.github.Chokopieum_Software.MakuGram
flatpak run --unshare=network --env=QT_QPA_PLATFORM=xcb "$app" &
pid=$!
trap 'flatpak kill "$app" || true' EXIT
for attempt in {1..45}; do
    kill -0 "$pid" || exit 1
    if xdotool search --onlyvisible --class 'TelegramDesktop|MakuGram' >/dev/null; then
        echo "MakuGram opened a window without network access."
        exit 0
    fi
    sleep 1
done
echo "No visible MakuGram window within 45 seconds." >&2
xwininfo -root -tree >&2
exit 1
