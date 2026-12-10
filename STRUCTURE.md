# Project structure

Night-vision goggles from an Oculus Rift CV1: one or two Rift Sensors (infrared cameras) are
shown on the headset's screens, one sensor per eye.

```
oculus_night_goggles/
├── nvg.sh                     macOS: one script to set up, build, fix the display and run
├── STRUCTURE.md               this file
├── README.md                  original project readme (Windows build)
├── structure                  original author's design notes
│
├── hmd/                       turns the headset's screens on
│   ├── main.c                 opens the Rift over USB HID, enables the display, sends keep-alives
│   ├── rift.c / rift.h        the two HID feature reports (enable components, keep-alive)
│   ├── hmd.exe                prebuilt Windows binary
│   └── hmd_mac                macOS build (generated)
│
├── sensor/                    one camera viewer per sensor
│   ├── main.c                 USB streaming, frame decoding, image processing, window, controls
│   ├── uvc.c / uvc.h          UVC probe/commit control requests
│   ├── esp770u.c / .h         the sensor's USB bridge chip (Etron eSP770U): init, I2C access
│   ├── ar0134.c / .h          the image sensor (Aptina AR0134): timing, gain, exposure, AE
│   ├── goggles.exe            prebuilt Windows binary
│   ├── goggles_mac            macOS build (generated)
│   └── calibration/           saved dark-frame calibrations, one file per sensor serial (generated)
│
└── mac/                       macOS-only helpers
    ├── control_panel.py       web control panel (http://127.0.0.1:8765), Python standard library only
    ├── make_edid_override.py  builds the display override from the headset's own EDID
    ├── compat/windows.h       empty stand-in so hmd/main.c compiles on macOS
    └── edid/                  generated override + original/patched EDID as hex
```

## Running on macOS

```bash
./nvg.sh setup     # once: installs sdl2, libusb, hidapi, jpeg-turbo, pkg-config with Homebrew
./nvg.sh edid      # once: lets macOS use the Rift as a display (asks for your password)
./nvg.sh           # builds if needed, turns the headset on, starts both eyes and the control panel
./nvg.sh stop      # stops everything
```

`./nvg.sh build` only builds; `./nvg.sh edid remove` undoes the display override.

## How it fits together

1. **Headset screens** – `hmd_mac` sends the Rift an "enable display" HID report, then a keep-alive
   every 0.5 s. Without keep-alives the headset turns its screens off after ~10 s.
2. **Display** – macOS keeps displays that identify as a VR headset ("OVR" manufacturer ID) off the
   desktop. `make_edid_override.py` copies the headset's EDID, changes only the manufacturer/product
   ID and screen size (the 2160×1200 @ 90 Hz timing is untouched), and `nvg.sh edid` installs it in
   `/Library/Displays/Contents/Resources/Overrides/DisplayVendorID-3ed2/`. The Rift then appears as
   "Rift NVG". On Windows the same problem exists; CRU can apply the same EDID change.
3. **Eyes** – `goggles_mac <sensor> <display>` streams one sensor into a borderless window covering
   one half of the display: sensor 0 left eye, sensor 1 right eye. `<display>` is an SDL display
   number or part of a display name (`nvg.sh` passes `Rift`). The windows are raised above the
   macOS menu bar, which macOS otherwise draws across the top of the headset display.
4. **Control panel** – each viewer listens on UDP `127.0.0.1:47100 + sensor` for text commands
   (`status`, `gain N`, `exposure N`, `ae 0|1`, `black N`, `calibrate`, `uncalibrate`, `restart`) and
   answers with its state as JSON. `control_panel.py` serves a page that drives both eyes.

## Sensor video paths

| Link  | Stream from the bridge chip            | Rate     | Decoding                                   |
|-------|----------------------------------------|----------|--------------------------------------------|
| USB 3 | raw 8-bit grayscale, 1280×960, linear  | ~50 fps  | copied as is                               |
| USB 2 | MJPEG, 1280×960, gamma-encoded (~2.2)  | ~54 fps  | libjpeg-turbo; JPEGs are cut out of the byte stream by their own FF D8 / FF D9 markers, because the bridge's end-of-frame flags don't line up with them |

Raw video over USB 2 is also possible (10-bit pixels in 2 bytes, frame index 2) but only at 8 fps.
USB 2 MJPEG uses ~24 MB/s, close to the USB 2 limit: bright or noisy scenes can still lose frames.
The sensor ignores requests for lower JPEG quality or frame rate, so a USB 3 port is better.

## Image processing (both eyes, `sensor/main.c`)

1. convert to linear light (the USB 2 JPEG is de-gamma'd first)
2. subtract the per-pixel dark frame from calibration (if any), then the black level
3. apply a 1/2.2 gamma curve, so both eyes respond the same and shadows are lifted
4. fill hot pixels (found during calibration) from their neighbours

Uncalibrated, the black level is 20/255 (the sensor's floor). Calibration (cover the sensor, press
C or the panel button) averages 32 dark frames, finds pixels that glow or flicker in the dark, sets
the black level just above the remaining noise and saves it to `sensor/calibration/<serial>.bin`.

## Keys (in an eye's window)

| Key            | Action                                     |
|----------------|--------------------------------------------|
| G / Shift+G    | gain down / up (8–255, 32 = 1×)            |
| E / Shift+E    | exposure down / up (1–995 lines)           |
| A              | auto exposure on/off                       |
| B / Shift+B    | black level down / up                      |
| C / Shift+C    | calibrate (sensor covered) / forget it     |
| R              | restart the sensor                         |
