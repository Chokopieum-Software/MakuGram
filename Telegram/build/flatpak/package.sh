#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../../.."

app=io.github.Chokopieum_Software.MakuGram
bundle=MakuGram-x86_64.flatpak
test "$(flatpak --default-arch)" = x86_64
desktop-file-validate Telegram/build/flatpak/MakuGram.desktop
mkdir -p out/flatpak
cp Telegram/build/flatpak/{"$app.yml",MakuGram.desktop,MakuGram.service} \
    Telegram/Resources/art/icon512.png LICENSE out/flatpak/
strip --strip-unneeded -o out/flatpak/MakuGram out/Debug/Telegram
cd out/flatpak
flatpak-builder --user --force-clean --disable-rofiles-fuse --install-deps-from=flathub \
    --repo=repo build "$app.yml"
flatpak build-bundle --runtime-repo=https://flathub.org/repo/flathub.flatpakrepo \
    repo "$bundle" "$app" master
sha256sum "$bundle" > "$bundle.sha256"
