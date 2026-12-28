# Virtual Speakers

An eight-channel virtual output device for macOS. Apps play to **Virtual Speakers** as they would to
a 7.1 system; a router process renders that to two channels and plays it on a physical device of your
choice.

```
 apps ──> Virtual Speakers ──> shared memory ──> router ──> physical device
          (driver, 8 ch)       (broker)          (8 → 2 ch)
```

- **Nothing is resampled.** The virtual device runs at the sample rate of the physical one, and its
  clock follows that device's real clock.
- **The latency is fixed**, about 30 ms with the usual 512-frame buffer plus the device's own, and
  reported to apps, so that players can keep video in sync.
- **It recovers by itself** from rate changes, unplugged devices, sleep, and restarts of the audio
  system or of its own parts.
- **It does not keep the Mac awake** when nothing plays, in any mode.

## Status

Phase 1 is complete: the driver, the broker, the router library with its C API, and the command line
router `vspk`. It is a development version:

- The router makes a **plain stereo downmix**. Binaural rendering, which will make the channels sound
  like speakers around you, is being built in Phase 2. The background service that runs the router
  and the app for its settings exist. An installer comes after that.
- There are no signed releases. The only way to install it is the development setup below, which is
  meant for test machines.
- It supports macOS 12 and later on Apple silicon and Intel, but has been tested on two machines
  only: a Mac with macOS 12 (Intel) and a virtual machine with macOS 27 (Apple silicon). Bluetooth
  outputs are untested.

[FINDINGS.md](docs/FINDINGS.md) lists how the result compares with the targets (F-99) and what has not
been tested.

## Build

Needs Xcode 26 and CMake 3.24 or later. There are no other dependencies.

```bash
cmake -S . -B build && cmake --build build
ctest --test-dir build -j3      # unit tests, about 4 minutes; they play no sound
```

## Install for development

> **Use a disposable test machine.** The setup lets your user install and run code as root without a
> password, which is equivalent to root access. [TESTING.md](docs/TESTING.md) explains what it does.

```bash
tools/devctl-setup.sh           # once per machine; asks for your password
tools/deploy.sh                 # builds, installs and checks; interrupts all audio for a moment
```

The broker admits only the exact build that was installed, so run `tools/deploy.sh` again after
every change. With `VSPK_REMOTE=user@host` set, it also installs on that machine over ssh.

To remove everything:

```bash
tools/deploy.sh uninstall       # the driver, the broker, the app and the daemon
tools/devctl-remove.sh          # also the passwordless setup
```

What remains are your settings and a small file with the measured clock offsets of your devices, in
`~/Library/Application Support/io.github.jederneim.vspk/`.

## Use

Open **Virtual Speakers** in the Applications folder and choose an output. The app shows and changes everything
below, and need not stay open. The same from the command line:

```bash
vspk="/Applications/Virtual Speakers.app/Contents/MacOS/vspk"
"$vspk" devices                         # outputs and their UIDs
"$vspk" set --device UID                # from now on, also after a restart
"$vspk" status
```

Virtual Speakers appears once an output is chosen. Choose it as the output in the Sound settings or in an
app. The volume keys work on it; the volume of the physical device is left alone.

A daemon in your session runs the router and starts by itself at login. `"$vspk" set --device none` turns it
off and hides the device. For tests, `vspk run --device UID` runs a router in the terminal instead, while the
daemon has no output.

If the physical device also has an input, macOS may ask for access to the microphone, and playback waits
for your answer. The router never uses the input, and works if you refuse.

### Modes

`vspk set --mode` decides when the physical output runs:

| Mode | The output runs | Beginning of a sound |
|---|---|---|
| `on-demand` (default) | while something plays, and 10 s longer | the first sound after a pause loses 4-125 ms, depending on the device |
| `always` | as long as the router runs | complete |
| `apps` | as `always` while one of the apps given with `--app BUNDLE_ID` runs, else as `on-demand` | complete for these apps |

In `on-demand` a very short alert sound can be lost altogether. That does not matter for music and
video; use one of the other modes where it does.

`vspk` without arguments lists all commands and options, among them statistics, recording, and changing
the mode while the router runs. Programs can use the router through the C API in
[router.h](router/include/vspk/router.h), from Swift as the module `VspkRouter`, and the daemon through
[control.h](control/include/vspk/control.h), module `VspkControl`.

## Layout

| Directory | Content |
|---|---|
| `driver/` | The virtual device, an AudioServerPlugIn |
| `broker/` | LaunchDaemon that owns the shared memory and decides who may use it |
| `protocol/` | Memory layout and messages, shared by all parts |
| `router/` | Router library `libvspkrouter` and its C API |
| `daemon/` | The daemon: settings, the life of the router, the server for its clients |
| `control/` | Client library `libvspkcontrol` and the messages of the control protocol |
| `cli/` | The executable `vspk`: command line and daemon |
| `app/` | The settings app in Swift, a demo of it that needs no installation, and the bundle that also holds `vspk` |
| `design/icons/` | The icon and its layered source |
| `tests/`, `tools/` | Live tests, deployment |

## Documents

- [SPEC.md](docs/SPEC.md): how it works, in detail
- [FINDINGS.md](docs/FINDINGS.md): measurements behind the design
- [TESTING.md](docs/TESTING.md): deployment and tests
- [ROADMAP.md](docs/ROADMAP.md): milestones of all phases

## License

[Boost Software License 1.0](LICENSE). The driver is derived from Apple's NullAudio sample, whose
[MIT license](LICENSES/NullAudio.txt) also applies to it. `vspk` contains libmysofa
([BSD licenses](LICENSES/libmysofa.txt)). The HRTFs in `dsp/data` are from the SADIE II database of the
University of York ([Apache License 2.0](LICENSES/SADIE-II.txt)).
