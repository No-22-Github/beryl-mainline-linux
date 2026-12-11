# beryl touch test

A full-screen Qt Widgets canvas for the FocalTech FT3519 touchscreen.  It uses
the same Qt 6 + `linuxfb` + `evdevtouch` stack as Orbital, but at scale 1.0 so
touch coordinates are 1:1 with the 1080x2400 panel.

## What it shows

- 120 px grid in panel pixels, so a calibration offset is visible immediately.
- One coloured trail per touch id, with the current point and pressure (the
  FT3519 reports touch area as pressure).
- Event rate, active touch count, Qt platform and devicePixelRatio.
- `CLEAR` / `SNAP` / `QUIT` buttons in the top-right corner.

`SNAP` saves a PNG under `/tmp/touch-test/` on the phone; it can be pulled over
SSH.  Press/release and every 20th move are logged to stderr.

## Build

On the phone (arm64 Debian trixie):

```sh
apt-get install -y --no-install-recommends qt6-base-dev
tools/touch-test/build.sh
install -m755 tools/touch-test/build/touch-test /opt/touch-test/touch-test
install -m755 tools/touch-test/run.sh /opt/touch-test/run.sh
```

## Run

Over SSH, as root:

```sh
/opt/touch-test/run.sh
```

The wrapper stops `beryl-console`/`getty@tty1`, unbinds fbcon, starts the app on
`/dev/fb0` with `/dev/input/event2`, and restores the console when the app exits
(`QUIT`, Ctrl-C, or Esc/Q on a keyboard).

If the console does not come back after a hard kill, run `beryl-screen on`.

## How to read it

- Touch a grid intersection: the trail should start under the finger and stay
  under it while dragging; the HUD `x/y` should match the panel pixel.
- Drag along a horizontal/vertical grid line: the trail should track it without
  bowing or jumping.
- Use two fingers: two independent ids/trails mean multi-touch protocol B is
  working; a single id or crossing trails indicates a slot/parser problem.
- The driver reports the controller's native coordinates (no `x-max`
  calibration).  A constant edge offset is controller/panel geometry; a wobble
  or lag is more likely IRQ/report-rate or Qt scaling related.
- Run Orbital afterwards and compare: if the test is correct at scale 1.0 but
  Orbital feels off, the issue is Orbital/Qt scaling, not the kernel driver.
