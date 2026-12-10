# Oculus cv1 NVG
This repo contains code to interface with an oculus cv1 kit in order to repurpose it into night vision goggles.
It is made up of 2 main binaries, one that enable extended mode in the headset and the other that displays the frames captured by the sensor.

## Demo (macOS)
The headset's screens switched on by `hmd_mac`, and what the two eyes show (two Rift Sensors
pointed at a lamp in a dark room, after dark-frame calibration):

<img src="demo/headset_lit.webp" alt="Rift CV1 lenses lit up" height="380"> <img src="demo/goggles_view.webp" alt="Left and right eye views: a lamp as a bright dot on black" height="380">

## Hardware
In order to run this, you will need to have an oculus cv1 heaset and two Oculus Constellation sensor (basically infared webcams) if you have regular camera you could simply use it with the hmd binary.

## How to run it ?
```
git clone https://github.com/LJBoxx/oculus_night_goggles.git
```

### macOS (this branch)
Needs [Homebrew](https://brew.sh). Plug in the headset (HDMI + USB) and one or two sensors, then:
```
./nvg.sh setup     # once: installs the libraries
./nvg.sh edid      # once: lets macOS use the Rift as a display (asks for your password),
                   #       then unplug and replug the headset's HDMI cable
./nvg.sh           # builds, turns the headset on, starts both eyes and the control panel
```
The control panel opens at http://127.0.0.1:8765 (gain, exposure, black level, calibration, per eye).
`./nvg.sh stop` stops everything. Sensors work on USB 3 (~50 fps) and USB 2 (~54 fps, compressed).
See [STRUCTURE.md](/STRUCTURE.md) for how it works and the keyboard shortcuts.

### Windows
The original Windows version is on the [`windows`](https://github.com/LJBoxx/oculus_night_goggles/tree/windows) branch:
see the [Sensor README](/sensor/README.md) then the [HMD README](/hmd/README.md) there.
You can build or use the compiled binaries.

### Mentions
This repo also contains code from [ouvrt](https://github.com/pH5/ouvrt) and some code insipred from [doc-ok](https://github.com/Doc-Ok/OculusRiftCV1Camera)