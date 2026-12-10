#!/bin/sh
# Start the control panel for the Resource Limit Runner.
#
#   ./gui/run-gui.sh              start on port 8080 and open a browser
#   ./gui/run-gui.sh 9000         start on another port
#   RLRUN_NO_BROWSER=1 ./gui/run-gui.sh    do not open a browser
set -eu

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
port=${1:-8080}

if [ ! -x "$root/bin/rlrun" ]; then
    echo "bin/rlrun is missing; building first..."
    (cd "$root" && make)
fi

url="http://127.0.0.1:$port/"

if [ "${RLRUN_NO_BROWSER:-0}" != "1" ]; then
    # Windows Subsystem for Linux: hand the URL to the Windows browser.
    if command -v explorer.exe >/dev/null 2>&1 && grep -qi microsoft /proc/version 2>/dev/null; then
        ( sleep 1; explorer.exe "$url" >/dev/null 2>&1 || true ) &
    elif command -v xdg-open >/dev/null 2>&1; then
        ( sleep 1; xdg-open "$url" >/dev/null 2>&1 || true ) &
    fi
fi

echo "Open $url in your browser if it does not open by itself."
exec python3 "$here/server.py" --port "$port" --runner "$root/bin/rlrun"
