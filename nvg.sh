#!/bin/bash
# Night-vision goggles on macOS: one script to set up, build, fix the headset display and run.
#
#   ./nvg.sh setup        install the libraries with Homebrew (once)
#   ./nvg.sh build        build hmd/hmd_mac and sensor/goggles_mac
#   ./nvg.sh edid         make macOS accept the Rift as a display (once, asks for your password)
#   ./nvg.sh edid remove  undo that
#   ./nvg.sh [run]        build if needed, turn the headset on, start both eyes + control panel
#   ./nvg.sh stop         stop everything started by run
#
# While running: Ctrl+C stops everything. The control panel opens at http://127.0.0.1:8765

set -e
DIR="$(cd "$(dirname "$0")" && pwd)"
OVERRIDE_DIR="/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-3ed2"
DEPS="sdl2 libusb hidapi jpeg-turbo pkg-config"

need_brew() {
    command -v brew >/dev/null || { echo "Homebrew is needed: https://brew.sh"; exit 1; }
}

cmd_setup() {
    need_brew
    brew install $DEPS
}

cmd_build() {
    need_brew
    export PKG_CONFIG_PATH="$(brew --prefix)/lib/pkgconfig:$(brew --prefix jpeg-turbo)/lib/pkgconfig:$PKG_CONFIG_PATH"
    for lib in sdl2 libusb-1.0 hidapi libturbojpeg; do
        pkg-config --exists "$lib" || { echo "Missing $lib: run ./nvg.sh setup"; exit 1; }
    done
    # The sources were written for Windows: Sleep() and TRUE are mapped at compile time
    local compat=(-include unistd.h '-DSleep(ms)=usleep((ms)*1000)')

    echo "Building hmd/hmd_mac"
    clang -O2 -w "$DIR"/hmd/main.c "$DIR"/hmd/rift.c "${compat[@]}" -DTRUE=1 \
        -I"$DIR/mac/compat" -I"$(brew --prefix)/include" \
        $(pkg-config --libs hidapi) -o "$DIR/hmd/hmd_mac"

    echo "Building sensor/goggles_mac"
    clang -O2 -w "$DIR"/sensor/main.c "$DIR"/sensor/uvc.c "$DIR"/sensor/esp770u.c "$DIR"/sensor/ar0134.c \
        "${compat[@]}" $(pkg-config --cflags --libs libusb-1.0 sdl2 libturbojpeg) -lobjc \
        -o "$DIR/sensor/goggles_mac"
}

build_if_needed() {
    local stale=0
    [ -x "$DIR/hmd/hmd_mac" ] && [ -x "$DIR/sensor/goggles_mac" ] || stale=1
    for src in "$DIR"/sensor/*.c "$DIR"/sensor/*.h "$DIR"/hmd/*.c "$DIR"/hmd/*.h; do
        [ "$src" -nt "$DIR/sensor/goggles_mac" ] && stale=1
    done
    [ $stale -eq 1 ] && cmd_build
    return 0
}

cmd_edid() {
    if [ "$1" = "remove" ]; then
        echo "Removing the display override (asks for your password)"
        sudo rm -rf "$OVERRIDE_DIR"
        echo "Done. Replug the headset's HDMI cable."
        return
    fi
    # The headset must be on for its display to be detected reliably
    start_hmd
    python3 "$DIR/mac/make_edid_override.py" "$DIR/mac/edid"
    echo "Installing the display override (asks for your password)"
    sudo mkdir -p "$OVERRIDE_DIR"
    sudo cp "$DIR/mac/edid/DisplayVendorID-3ed2/DisplayProductID-4" "$OVERRIDE_DIR/"
    echo "Installed. Unplug and replug the headset's HDMI cable; it should appear as \"Rift NVG\"."
}

STARTED=()

start_hmd() {
    if pgrep -x hmd_mac >/dev/null; then
        return
    fi
    echo "Turning the headset's screens on"
    "$DIR/hmd/hmd_mac" >/dev/null &
    STARTED+=($!)
    sleep 3
}

rift_display_present() {
    system_profiler SPDisplaysDataType 2>/dev/null | grep -q "Rift"
}

cleanup() {
    trap - INT TERM
    echo
    echo "Stopping"
    for p in "${STARTED[@]}"; do kill "$p" 2>/dev/null || true; done
    wait 2>/dev/null || true
    exit 0
}

cmd_run() {
    build_if_needed
    trap cleanup INT TERM
    start_hmd

    for i in 1 2 3 4 5; do
        rift_display_present && break
        sleep 1
    done
    if ! rift_display_present; then
        echo "macOS doesn't show the Rift as a display."
        [ -d "$OVERRIDE_DIR" ] || echo "Run ./nvg.sh edid once, then replug the headset's HDMI cable."
        [ -d "$OVERRIDE_DIR" ] && echo "Check the headset's HDMI cable, or replug it."
        cleanup
    fi

    local sensors
    sensors=$(ioreg -p IOUSB -w0 | grep -c "Rift Sensor@" || true)
    if [ "$sensors" -eq 0 ]; then echo "No Rift Sensor connected"; cleanup; fi
    echo "Starting $sensors eye(s) on the Rift"
    for ((i = 0; i < sensors && i < 2; i++)); do
        "$DIR/sensor/goggles_mac" "$i" Rift &
        STARTED+=($!)
        sleep 2   # stagger sensor start-up so their USB setup doesn't overlap
    done

    python3 "$DIR/mac/control_panel.py" &
    STARTED+=($!)
    echo "Running. Press Ctrl+C to stop."
    wait
}

cmd_stop() {
    pkill -x goggles_mac || true
    pkill -f "mac/control_panel.py" || true
    pkill -x hmd_mac || true
    echo "Stopped"
}

case "${1:-run}" in
    setup) cmd_setup ;;
    build) cmd_build ;;
    edid)  cmd_edid "$2" ;;
    run)   cmd_run ;;
    stop)  cmd_stop ;;
    *) sed -n '2,12p' "$0"; exit 1 ;;
esac
