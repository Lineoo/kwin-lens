#!/usr/bin/env bash
# Remove the effect from the running session and from disk (needs sudo for the file).
set -euo pipefail

PLUGIN_DIR=/usr/lib/qt6/plugins/kwin/effects/plugins

for file in "$PLUGIN_DIR"/kwin_lens*.so; do
    [ -e "$file" ] || continue
    qdbus6 org.kde.KWin /Effects org.kde.kwin.Effects.unloadEffect "$(basename "$file" .so)" >/dev/null 2>&1 || true
done

kwriteconfig6 --file kwinrc --group Plugins --key kwin_lensEnabled false

sudo rm -f "$PLUGIN_DIR"/kwin_lens.so "$PLUGIN_DIR"/kwin_lens_hot*.so

echo "kwin_lens unloaded and removed."
