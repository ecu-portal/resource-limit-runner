#!/bin/sh
# Scripted demonstration of the Resource Limit Runner.
#
#   ./examples/demo.sh
#
# Each scenario prints the report the tool produced and the exit code it
# returned. Non-zero exits are expected here, so the script does not stop on
# them.
set -u

here=$(cd "$(dirname "$0")" && pwd)
root=$(dirname "$here")
rlrun="$root/bin/rlrun"

if [ ! -x "$rlrun" ]; then
    echo "bin/rlrun is missing; building first..."
    (cd "$root" && make) || exit 1
fi
cd "$root" || exit 1

scenario() {
    title=$1
    shift
    echo
    echo "################################################################"
    echo "# $title"
    echo "################################################################"
    "$@"
    echo "--> exit code: $?"
}

scenario "1. Well behaved program (should be WITHIN LIMITS)" \
    "$rlrun" --cpu 2 --mem 64M -- ./bin/quick

scenario "2. Endless loop under a 1 s CPU limit" \
    "$rlrun" --cpu 1 -- ./bin/cpu_burn

scenario "3. Allocation loop under a 32 MiB memory limit" \
    "$rlrun" --mem 32M -- ./bin/mem_hog

scenario "4. Descriptor loop under a 32 descriptor limit" \
    "$rlrun" --nofile 32 -- ./bin/fd_hog

scenario "5. Sleeping process with a 1 s wall-clock guard" \
    "$rlrun" --cpu 5 --wall 1 -- ./bin/sleeper 30

scenario "6. File writer under a 64 KiB file-size limit" \
    "$rlrun" --fsize 64K -- ./bin/file_writer /tmp/rlrun_demo.bin

scenario "7. A command that does not exist" \
    "$rlrun" --cpu 2 -- ./bin/does-not-exist

scenario "8. A command that fails on its own, with no limit reached" \
    "$rlrun" --cpu 5 -- ./bin/quick 3

echo
echo "Done. Run ./gui/run-gui.sh for the same scenarios in the control panel."
