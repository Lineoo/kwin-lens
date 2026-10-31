#!/usr/bin/env bash
# Rebuild and put the new code into the *running* compositor without logging out.
#
# Qt keeps a plugin library mapped once it has been loaded, so reinstalling the
# same kwin_lens.so and calling unloadEffect/loadEffect hands you the old code
# again. Loading a copy under a fresh file name (which means a fresh plugin id,
# because the metadata no longer hardcodes an "Id") sidesteps that cache.
set -euo pipefail

cd "$(dirname "$0")/.."

scripts/build.sh

PLUGIN_DIR=/usr/lib/qt6/plugins/kwin/effects/plugins
NEW_ID="kwin_lens_hot$(date +%H%M%S)"

sudo install -m 755 build/kwin_lens.so "$PLUGIN_DIR/kwin_lens.so"

# Unload every instance that looks like ours (the main id and older hot copies).
for file in "$PLUGIN_DIR"/kwin_lens*.so; do
    [ -e "$file" ] || continue
    id="$(basename "$file" .so)"
    qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.unloadEffect "$id" >/dev/null 2>&1 || true
done

sudo rm -f "$PLUGIN_DIR"/kwin_lens_hot*.so
sudo install -m 755 build/kwin_lens.so "$PLUGIN_DIR/${NEW_ID}.so"

qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.loadEffect "$NEW_ID" >/dev/null 2>&1 || true

if qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.isEffectLoaded "$NEW_ID" 2>/dev/null | grep -q true; then
    echo "Loaded ${NEW_ID} — Meta+Alt+Z 开关，Meta+Alt+滚轮 缩放"
else
    echo "加载失败，看看日志：" >&2
    echo "  journalctl --user -u plasma-kwin_wayland -b | tail -40" >&2
    exit 1
fi
