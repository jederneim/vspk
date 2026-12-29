# Testing and deployment

## 1. Passwordless deployment

Installing the driver, managing the broker and restarting coreaudiod need root. For unattended
tests, sudo allows exactly one command without a password: a wrapper with fixed subcommands.

```
/Library/PrivilegedHelperTools/io.github.jederneim.vspk.devctl      root:wheel 0755
/etc/sudoers.d/vspk-dev                                             root:wheel 0440
    <user> ALL=(root) NOPASSWD: /Library/PrivilegedHelperTools/io.github.jederneim.vspk.devctl
```

The sudoers file name has no dot, because sudo ignores files in that directory whose name
contains one.

> **This is equivalent to root access for that user**, since the user decides what gets
> installed and run as root. The wrapper prevents accidents, not attacks. Use it only on
> disposable test machines, and remove it afterwards.

| Subcommand | Effect |
|---|---|
| `install` | Install driver, broker, `router.req`, the app and the daemon's job from the staging directory; restart the broker, coreaudiod unless the same driver is installed already, and the daemon |
| `uninstall` | Remove everything `install` and the broker created; restart coreaudiod |
| `restart-audio` | `killall -9 coreaudiod` (F-2), on systems after macOS 12 together with AirPlayXPCHelper (F-80) |
| `pause-audio SECONDS` | Stop coreaudiod for 1-60 s, as if it did not answer, then let it go on |
| `restart-broker` | Kill the broker; launchd starts it on the next request |
| `reset-state` | Delete `state.plist` and restart the broker |
| `sleep-test MINUTES WAKE` | Save the power settings, set the idle sleep timer (1-60 min), turn off TCP keepalive and Power Nap, and schedule a wake in WAKE seconds (60-3600) |
| `restore-power` | Restore the saved power settings |
| `version` | Print the wrapper's version |

The saved power settings are in `devctl-power.txt` next to `router.req`. `uninstall` restores
them if they are still there. A scheduled wake cannot be cancelled.

Since version 3 the app and the daemon's job belong to it (SPEC 2.1). The job is loaded into and removed from
the session of the user who ran the setup; if that user is not logged in, it loads at the next login.
`uninstall` leaves the user's settings alone. An app of the same name with another bundle ID is neither
replaced nor removed.

Rules for the wrapper:

- `install` creates missing system directories owned by root; `/Library/Audio/Plug-Ins/HAL` may
  not exist. It refuses executables signed with `get-task-allow`.
- No other arguments, no paths, no environment: it sets its own `PATH` and ignores the rest.
- The staging directory is fixed at setup time to one path in the user's home,
  `~/.vspk-staging`. It holds exactly the driver bundle, the broker, its job, the app bundle with
  the CLI inside, the daemon's job and the test client. Its content is copied to a root-owned temporary directory first; symlinks are refused, and names, bundle IDs
  and signing identifiers are checked on the copy.
- `router.req` is generated from the CLI in the app bundle and the test client, listing the code directory hash
  of **every architecture** in them (SPEC 6).
- The only files it changes are those in SPEC 2.1 and its own saved power settings. Other
  drivers are left alone.
- It prints what it did and exits nonzero on the first failure. Only `uninstall` runs all its
  steps, whatever fails, and exits nonzero at the end.

### Setup, once per machine

The user runs `tools/devctl-setup.sh` in a terminal and types the password there. Scripts and
agents never handle the password. For the test Mac, `tools/deploy.sh push-setup` copies the
scripts to `~/.vspk-setup`; then run `.vspk-setup/devctl-setup.sh` there over `ssh -t`.

The script creates `/Library/PrivilegedHelperTools` if it is missing (root-owned), installs the
wrapper, checks the sudoers rule with `visudo -cf` before installing it, and offers to remove
leftovers of the prototype. Updating the wrapper needs the password again; other scripts compare
`version` and say so when it is outdated. `tools/devctl-remove.sh` takes back the sudoers rule
and the wrapper.

## 2. Deployment

- Everything is built on the development machine as universal binaries. The test Mac needs no
  build tools. `cmake -S . -B build && cmake --build build` builds, `ctest --test-dir build -j3`
  runs the unit tests.
- `tools/deploy.sh` fills the staging directory, locally or over ssh, and calls `devctl
  install`; with the argument `uninstall` it removes everything again. The remote destination
  comes from the environment variable `VSPK_REMOTE`; without it only the local machine is used.
  `--local` and `--remote` select one of the two.
- After installing it checks that the files are in place, the broker's job is loaded, coreaudiod
  runs, the driver's process exists, the broker and the daemon answer, and watches for 12 s that neither
  coreaudiod nor the driver's process restarts. From M2 on it also checks that the broker
  granted the driver's attach. After uninstalling it checks that no file, job or process is left.
- If audio breaks: `devctl uninstall`. It must work even when coreaudiod keeps crashing.

## 3. Test layers

`tests/acceptance.sh` runs everything below that needs nobody at a machine: it builds, runs the unit
tests, installs the build on both machines, runs all live tests on them side by side, uninstalls and
prints a summary. It exits with 0 only if every part passed and both machines were left clean. A part
that fails does not stop the others. It takes about 115 minutes, or 60 with `--quick`, which leaves out
the 30 min sound and idle sleep. `--only PART,...`, `--local`, `--remote` and `--no-unit` do less.

What is particular to a machine comes from the environment or from `tests/acceptance.conf`, which git
ignores; the head of the script lists the names. For example:

```
VSPK_REMOTE=user@host
VSPK_LOCAL_OUTPUT=AVIODevice
VSPK_LOCAL_OTHER=96000
VSPK_REMOTE_RATE=44100
VSPK_REMOTE_OTHER=48000
VSPK_REMOTE_WANDER=20
VSPK_REMOTE_LOAD=4,8
```

| Layer | Needs | Content |
|---|---|---|
| Unit (CTest) | nothing; `app.model` a login session | Ring, time line, estimator, controller, downmix, gain; simulated clocks; the app's logic |
| Broker | `devctl` for the installed one | Policy, state, restart, notifications |
| Device | `devctl`, audio | Properties, channel order, presence, rates, volume |
| Router | `devctl`, audio | Starts, latency, change of the processor, recovery, modes |
| Daemon | `devctl`, audio | Settings, clients, playing again after everything that can stop it |
| Endurance | `devctl`, audio | With binaural rendering: 30 min, on the test Mac with drift; CPU load, IO buffer sizes, all rates, many starts, sleep. Shorter with the downmix |

The tests of router and daemon that play scenarios leave what they printed in `failed-tests/` in the build directory if they
fail or CTest ends them. Builds for ThreadSanitizer map and unmap the shared memory in a way the sanitizer can follow
(`protocol/tests/tsan_map.c`, F-126). Any crash or report counts.

Tests are scripts that need no interaction, print one line per check and exit nonzero on
failure. They judge from `vspk status --json`, the statistics file and recorded WAV files, not
from listening. Raw output goes to `logs/` (ignored by git); conclusions go to FINDINGS.md.

The broker has three kinds of tests:

- `broker/tests` tests the policy, `router.req` and `state.plist` function by function. This covers
  what cannot be produced from outside: coreaudiod's uid and an unsafe or missing `router.req`.
- `tests/broker-checks.sh local`, part of CTest, runs the real server as a normal user under another
  service name. There, this user may also attach as the driver, and leaked port rights are counted.
- `tests/broker-live.sh` installs the build on both machines, runs the same checks against the
  installed broker, and uninstalls again. It takes about a minute.

All of them use `vspk-testclient`, which attaches in any role and carries out actions in order;
without arguments it lists them. Its `abuse` command sends the broker what it must refuse or ignore.

The driver has two kinds of tests:

- `driver/tests` tests the clock, the ring writer, the property tables and the handling of the
  configuration as functions. `driver_test` runs the whole driver in a process of its own, with a
  stand-in for the HAL, against a real broker under another service name. All of them also run under
  sanitizers.
- `tests/driver-live.sh` installs the build on both machines, runs `tests/driver-checks.sh` there
  and uninstalls again (`--keep` leaves it installed). It takes about two minutes, restarts
  coreaudiod three times on each machine and starts no IO on a physical output.

`vspk-testclient` stands in for the router. Its `record` command writes the ring to a WAV file,
`follow` answers rate requests, `clock` requests a clock and `garbage` fills everything the driver
reads with random and extreme values. After `garbage` the broker must be restarted (F-56).
`vspk-tone` plays a tone of another frequency on each of 1-8 channels, with or without a layout,
and shows the device as a client sees it. It refuses devices that have an input. `analyze_wav.py`
prints the level of each tone in each channel of a recording.

The router and the CLI have two kinds of tests:

- `router/tests` tests the library in virtual time (`loop_test`, `spec_*`), part by part, and the
  whole router against a real broker under another service name and a simulated output
  (`router_test`, `recovery_test` for the events of SPEC 8 and `modes_test` for SPEC 5.6, the last two
  also under ThreadSanitizer); then the C API from C and from Swift. `cli/tests`
  tests the options, the statistics and the WAV files. None of them starts IO on a device.
- `tests/router-live.sh` installs the build on both machines, runs `tests/router-checks.sh` on their
  default outputs and uninstalls again. Arguments after `--` go to the checks; `--output UID` chooses
  another output. With the defaults (20 starts, 30 s of latency) it takes about three minutes. It
  plays quiet tones and silence, changes no rate, and keeps the statistics files in `logs/`.

```
tests/router-live.sh --local -- --output AVIODevice
tests/router-live.sh --remote -- --rate 44100 --long 305 --wander 20    # drift, on a USB DAC
```

`--rate` is the rate the output is expected to have. `--wander` is for USB outputs: their time
stamps swing around the true line by up to 0.4 ms (F-73), and with them what the router measures in
a single second. A start then counts as on target within that swing, if the mean of all starts is
within a quarter of it. How exactly starts are placed on such an output is tested by simulation, with
the swing that was measured.

Recovery (SPEC 8) has three live tests of its own:

- `tests/recovery-live.sh` changes the output's rate, idle and during sounds, from outside and by a
  client; removes and returns the output; restarts coreaudiod and makes it pause; kills router and
  broker; and installs a broker of another protocol version (`vspk-broker-next`) for a while. For
  the removal, `vspk-tone --wrap` puts the output into an aggregate device, which comes and goes
  like a device that is unplugged. It takes about five minutes; `--only` selects parts. The
  output must have the rate `--rate` and offer `--other`.
- `tests/sleep-live.sh` puts the test Mac into a dark wake and into real sleep. The checks run
  there as a job of their own, because the connection does not survive the sleep. It takes about four
  minutes.
- `tests/live.sh unplug --remote` needs somebody at the test Mac, who unplugs the output when the
  script says so and plugs it in again.

```
tests/recovery-live.sh --local -- --output AVIODevice --other 96000
tests/recovery-live.sh --remote -- --rate 44100 --other 48000 --wander 20
```

The operating modes (SPEC 5.6) have one:

- `tests/modes-live.sh` counts what is skipped when a sound starts the output, changes mode, app list
  and hold time through `vspk run --control`, opens and quits apps with and without a Dock icon
  (`vspk-testapp`, in bundles made on the spot), and does to an idle output what `recovery-live.sh`
  does to a running one. The router runs as a LaunchAgent. It takes about four minutes. `--only pauses
  --pauses 2,10,300` instead measures starts after the output has been off for so many seconds.
- `tests/sleep-live.sh -- --only idle` lets the test Mac fall asleep by itself in each mode,
  with the router running, and checks that the power log names idle sleep as the cause. It takes about
  13 minutes, during which the Mac cannot be reached; `--modes` selects modes.
- With `--with daemon` after `--`, it does either with the installed daemon and the app open.

```
tests/modes-live.sh --local -- --output AVIODevice --other 96000
tests/modes-live.sh --remote -- --rate 44100 --other 48000 --wander 20
```

The daemon and its client library have two kinds of tests:

- `control/tests` tests the messages with damaged and foreign ones, and the C API from C and from Swift.
  `daemon/tests` tests the settings file, and the daemon with its server and real clients against a real broker
  and a simulated output, also under ThreadSanitizer.
- `tests/daemon-live.sh` checks the installed daemon: settings, clients (`vspk-watch`) with levels, clients and
  signals in the first moments of the daemon, its end with clients connected, the steps of the buffer, binaural rendering with the shipped and an
  imported HRTF, each with angles and a room of its own, during
  a sound and at another rate (`--other`), a crash, a new start of the job, a start without the output, a killed
  broker, another router in its place, the `apps` mode, the speaker setup of macOS, changed by another process and across a restart of
  coreaudiod, and no output at all. It sets the user's settings aside
  and restores them, and looks for new crash reports. It takes about eight minutes; `--only` selects parts.

A new start of the job (`launchctl bootout` and `bootstrap`) does what launchd does at a login, but it is not a
login: whether audio is ready that early shows only when somebody logs out and in, or restarts the Mac.

The other live tests run routers of their own. They stop the daemon first and start it again at the end
(`stop_daemon` in `tests/checks-lib.sh`).

```
tests/daemon-live.sh --local -- --output AVIODevice --other 96000
tests/daemon-live.sh --remote -- --rate 44100 --other 48000
```

`daemon_test` also runs the daemon with the real binaural processors, and imports a SOFA file through `vspk`.

The build without the development commands (SPEC 7.1) has the preset `release`: `cmake --preset release`,
`cmake --build --preset release`, `ctest --preset release`. The live tests need the other build, since they use
`vspk run` and `vspk dump`.

Acceptance adds two:

- `tests/render-live.sh` measures the time of the convolver's callbacks, with 512 frames and with those of the step "standard", on the
  test Mac also against SPEC 9.
- `tests/endurance-live.sh` plays one sound for 30 min; sounds while other threads compute, which it
  records and searches for breaks; sounds with other IO buffer sizes of the router and of the app; and
  many sounds that have to start the output, with and without load. The part `rates`, which does not run by default,
  plays at every rate the output offers up to 192 kHz. So does the part `steps`, only with the daemon: with each of the
  three steps of the buffer, chosen during a sound, with and without load, and changes the rate during a sound as well. The part
  `channels`, also only with the daemon, plays at the highest rate on one channel while the others come and go. `--only` selects parts. With `--with daemon` the installed
  daemon plays them with binaural rendering, otherwise `vspk run` with the downmix. The daemon cannot record what
  it plays, so with it only the counters and the latency are judged. With it the sounds are quiet tones (-80 dBFS) on all 8 channels and
  never silence: silent channels are not computed (SPEC 5.9), so silence would test nothing. The load
  (`vspk-load`) has a time limit of its own and ends with the script. Begin with few threads on a
  virtual machine: one froze under load. The part `display`, which does not run by default, sends the
  display to sleep and wakes it while its own output runs.

```
tests/endurance-live.sh --local -- --output AVIODevice --only load --load 1
tests/endurance-live.sh --remote -- --rate 44100 --wander 20 --minutes 30 --only long --with daemon
tests/endurance-live.sh --remote -- --rate 44100 --wander 20 --only steps --with daemon
tests/endurance-live.sh --remote -- --only display --display-output UID
```

After each part the script shows from the system log which processes skipped IO cycles, and when.

A virtual machine pauses now and then, and then the router misses frames like everything else on it (F-127). To tell
that from a fault, `vspk-witness` runs beside the router in these tests: a thread with realtime scheduling for each processor that only
has to wake up every 5 ms, and a silent client of the same output that has nothing to do with this project. If a sound has
frames that are late, lost, missed or skipped, and in **each** second in which that happened the witness was stopped too, and for long enough,
the check begins with `PAUSED` instead of `FAIL` on a virtual machine, and the acceptance run calls the part "paused". The checks print
both sides with their times. Everything else still fails: another latency, a restart of the output, or one single second that
the witness does not explain. A paused part shows less than a passed one; repeat it if it matters.
On a real Mac it stays a failure, because a router that computes too long can hold up the witness, too (F-128). Even on a virtual machine
the witness does not see every stop of a single processor, and with IO buffers of 64 frames every such stop costs frames: there
`VSPK_LOCAL_BUFFERS=256,2048` leaves them out.

Binaural rendering (`dsp/tests`) needs neither audio nor an installation. Every test runs twice, the second
time with all libraries, libmysofa included, under AddressSanitizer and UndefinedBehaviorSanitizer (`-asan`).

- `convolver_test` compares the convolver with a direct computation for fixed and random callback sizes at
  8 to 192 kHz, and checks that it does the same work in each callback and allocates nothing. For random patterns of
  channels that start, pause and end it compares the output bit by bit with that of a convolver that leaves out
  nothing, and checks that no callback does more work than with sound on all channels, and that a channel that has died away takes none.
  The FFTs round differently for another alignment of the memory, so the test allocates all of it with the same one.
- `hrtf_test` and `sofa_test` give the readers of the internal format and of SOFA files valid, damaged and
  random data. A crash of the import process is a pass, one of the caller is not. `sofa_test` makes its own
  SOFA files; with file names it does the same to real ones, a longer run:
  `build/dsp/tests/sofa_test-asan FILE.sofa ...` (F-107 names the collections that were used).
- `ir_builder_test` uses heads whose right answers are known, and the shipped ones. It is the slowest, 1 min
  under the sanitizers.
- `cli/tests/cli_test.sh` renders files with `vspk render` and checks arrival, sides and tail.

For listening, `dsp/tools/listening.sh BUILD OUT` makes 8-channel material (music, a film scene, a voice that
names each channel, and one that asks where it is) and spoken announcements. `vspk render` renders versions of
it, and `vspk-listening join` puts them into one file, each announced and equally loud. Play such files quietly
at first, and announce everything, so that a lost sound is not taken for a version.

Before judging directions by ear, check the headphones' plug and cable with a voice on L alone and on R alone, in plain stereo: each must be
in one ear only. With a bad contact the directions are wrong and can still sound plausible, so a "sounds right" proves little by
itself. The order of the channels is therefore also checked in a recording (`vspk dump`).

`vspk-convolver-bench` is no test: it measures the time of render callbacks (F-128) at the pace of a real
output. It is one file, which can be copied to a machine without anything else. Measure while nothing else runs.

```
build/dsp/tests/vspk-convolver-bench --seconds 9
```

The live tests build and copy what they need under a lock and then use the copy, so that they can run
side by side and the build directory can change meanwhile.

What no live test produces, because no device here does it: an output that refuses a rate, and a jump
in a client's sample time. Unit tests cover both.

Deployments restart coreaudiod. Leave some minutes between many of them, and run nothing heavy,
such as the sanitizer tests, at the same time. On macOS 27.3 each restart by other means than `devctl`
takes twice as long as the one before (F-74). Installing (unless only the broker or the CLI has
changed) and uninstalling restart it once each, `tests/driver-checks.sh` once more. With `--keep` a live test leaves its build
installed, and with `--no-install` the next one uses that and restarts nothing.

On the VM a run of `tests/router-live.sh` or `tests/daemon-live.sh` sometimes fails because of missed frames alone, when the
machine has paused (F-86, F-127). These have no witness: look for "overload" in the system log at that time, and run
the part again.

The app has two kinds of tests, neither of which needs a daemon, and a visit on both machines (section 3.1):

- `app.model` tests the logic against a stand-in for the daemon (`app/fake`): refused, late and overtaken answers, a
  daemon that goes and comes back, names of imported files, meters, the values from and to C, the arithmetic of the view
  from above, the hint about the speaker setup; and the arrow keys,
  fields and buttons in the real window, which is never shown. Angles and rooms that are changed just before another HRTF is
  chosen have to end up with the right one, however slow the daemon is. It also looks for every message that the app translates in
  the sources of router and daemon, and for a name for every file in `LICENSES/`.
- `app.bundle` compares the licenses in the bundle with `LICENSES/`, and checks icon, name and code in it.

`build/app/Virtual Speakers Demo.app` is the app with that stand-in, to look at. It needs no installation and plays
nothing. Its menu Demo goes through the states, also those that are hard to produce. The options are at the top
of `app/demo/main.swift`; `--accessibility` prints what VoiceOver gets.

What each machine can show:

| | VM | Test Mac |
|---|---|---|
| Clock drift | no, output runs on the host's clock (F-12) | yes, with a USB DAC |
| Output with input stream, microphone prompt | yes | no |
| Behavior of a current macOS (F-20) | yes | no |
| Real sleep, dark wake and unplugging | no | yes |

### 3.1 Looking at the app

The test Mac is too old for the agent's own tools, so its screen is operated from the development machine
through Screen Sharing (F-103). This is for what only the screen shows: layout, texts, whether a control does
what it says. Everything else is checked over ssh, with `vspk status --json` and the settings file.

1. Over ssh, `caffeinate -u -t 2`, then `caffeinate -d -i -t SECONDS` for the time of the visit. Without it
   the display goes to sleep.
2. Check that the screen is not locked: `ioreg -n Root -d1 | grep CGSSessionScreenIsLocked` finds nothing (`IOConsoleLocked` does
   not show it, F-149). If it is locked, try what section 4 says about the screen saver. If that does not help,
   stop and ask the user. Agents never type a password, not even into a login window on the remote screen.
3. Open `vnc://$VSPK_REMOTE`; the user has saved the login once. Click a window once to bring it to the front,
   then use it. Send text as single key presses.
4. Restore what was changed, close the connection, end `caffeinate`, and check that `pmset -g assertions`
   names no `screensharingd`. No connection may be open during a sleep test.

Do not use `screencapture` over ssh: it succeeds but shows no windows.

## 4. Rules for hardware tests

- Wake the Mac first with `caffeinate -u -t 2`, and hold an assertion during the test. Over ssh
  alone it sits in dark wake, where no audio runs (F-30). Idle sleep tests must not hold one.
- Check the output's nominal rate before every test and stop if it is not the expected one
  (F-38).
- Play silence or quiet tones unless a listening check is intended.
- On an output with an input stream, run the CLI as a LaunchAgent in the user's session. From a
  terminal the microphone dialog would block the start (F-40, F-41).
- Restore what a test changes: rates, default output, power settings, configuration.
- A test that starts the screen saver leaves the screen locked and black when it ends it (F-149). Afterwards quit the screen saver, run
  `pmset displaysleepnow`, wait 10 s, run `caffeinate -u -t 5`, and check that `CGSSessionScreenIsLocked` is gone.
- For a real sleep, turn File Sharing off first (the user does this); it may hold the Mac in
  dark wake. Confirm in `pmset -g log` that it entered sleep.

## 5. Pass criteria

| Check | Pass |
|---|---|
| Starts, output running | 20 of 20 on target ±2 frames (USB: see `--wander` in section 3), 0 late frames |
| Latency during a sound | every one-second mean within ±1 ms of the target |
| 30 min run | 0 late, lost and missed frames, 0 output restarts, every one-second mean within ±1 ms |
| CPU load, other IO buffer sizes | as for the 30 min run, in a shorter time; no break in the recorded tone |
| Channel order | each test tone only in its own channel, level within 0.1 dB |
| Recovery | playing again within 5 s after the cause ends, without action |
| `on-demand` | frames skipped at start recorded, 0 late, latency equal to `always`; output stopped after the hold time |
| Idle sleep | the power log shows the Mac asleep with the router running |
| Clean removal | no files, jobs or processes left |
