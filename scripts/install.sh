#!/usr/bin/env bash
# Build, install system-wide (needs sudo) and enable the effect for the next login.
set -euo pipefail

cd "$(dirname "$0")/.."

scripts/build.sh

echo
echo "Installing to /usr/lib/qt6/plugins/kwin/effects/plugins/ (sudo required)"
sudo cmake --install build

kwriteconfig6 --file kwinrc --group Plugins --key kwin_lensEnabled true

qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.unloadEffect kwin_lens >/dev/null 2>&1 || true
qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.loadEffect kwin_lens >/dev/null 2>&1 || true

if qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.isEffectLoaded kwin_lens 2>/dev/null | grep -q true; then
    echo "Loaded kwin_lens — Meta+Alt+Z 开关，Meta+Alt+滚轮 缩放"
else
    echo
    echo "File installed, but the running KWin did not (re)load it."
    echo "If you had it open before, Qt is still using the old library."
    echo "Run scripts/hotload.sh for a fresh copy, or log out and back in."
fi
