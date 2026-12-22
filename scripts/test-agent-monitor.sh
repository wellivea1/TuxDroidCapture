#!/usr/bin/env bash
# Run the native mixer, observation service, GTK and real stdio adapter on a
# fresh graph. No capture hardware, Discord routes or user preferences required.
set -eu
if [ "${1:-}" != --inner ]; then
    test_bin=$(realpath "${1:-build/meson}/test_agent")
    exec dbus-run-session -- bash "$0" --inner "$test_bin"
fi
export XDG_RUNTIME_DIR=$(mktemp -d)
export HOME="$XDG_RUNTIME_DIR/home" XDG_CONFIG_HOME="$XDG_RUNTIME_DIR/config"
export XDG_STATE_HOME="$XDG_RUNTIME_DIR/state" XDG_CACHE_HOME="$XDG_RUNTIME_DIR/cache"
export GIO_USE_VFS=local GTK_A11Y=none GDK_BACKEND=x11 GSK_RENDERER=cairo
unset PIPEWIRE_REMOTE PIPEWIRE_RUNTIME_DIR WAYLAND_DISPLAY
mkdir -p "$HOME" "$XDG_CONFIG_HOME/wireplumber/wireplumber.conf.d"
cat > "$XDG_CONFIG_HOME/wireplumber/wireplumber.conf.d/50-no-hardware.conf" <<'CFG'
wireplumber.profiles = {
  main = {
    monitor.alsa = disabled
    monitor.bluez = disabled
    monitor.bluez-midi = disabled
    monitor.libcamera = disabled
    monitor.v4l2 = disabled
  }
}
CFG
pids=()
cleanup() {
    for pid in "${pids[@]}"; do kill "$pid" 2>/dev/null || true; done
    wait || true
    rm -rf -- "$XDG_RUNTIME_DIR"
}
trap cleanup EXIT
Xvfb -screen 0 1120x720x24 -displayfd 1 -nolisten tcp >"$HOME/display" 2>"$HOME/xlog" &
pids+=("$!")
pipewire >"$HOME/graph" 2>&1 &
pids+=("$!")
wireplumber >"$HOME/policy" 2>&1 &
pids+=("$!")
for attempt in {1..60}; do
    if [ -s "$HOME/display" ] && pw-cli ls Client 2>/dev/null | grep -q WirePlumber; then break; fi
    sleep .1
done
export DISPLAY=":$(cat "$HOME/display")"
sleep .4
# Start three processes against the same private user profile.
for phase in unlimited timed verify; do
    TDC_ACCESS_TEST="$phase" "$2" --private-graph
done
