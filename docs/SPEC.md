# Specification

Status: Phases 1 to 3 are implemented and accepted ([ROADMAP](ROADMAP.md)); how the targets were met is in F-181 and F-182.
F- and R-numbers refer to [FINDINGS.md](FINDINGS.md).

## 1. Purpose and scope

Apps see an output device named **Virtual Speakers** with eight channels. What they play is
handed to a router process over shared memory, rendered to two channels, and played on a
physical device the user chose. The virtual device's rate is locked to the physical device, so
nothing is resampled and the latency is fixed.

Phase 1 delivers:

- the virtual speakers (an AudioServerPlugIn driver),
- the shared memory broker (a LaunchDaemon),
- the router library,
- the router CLI, mainly for automated tests.

Phase 1 renders with a plain downmix. Phase 2 adds:

- binaural rendering, so that the channels sound like speakers around the listener (5.9),
- a daemon in the user's session that runs the router, in the same executable as the CLI (11, 12),
- an app to choose the output, the mode and the rendering (13).

Out of scope until Phase 4: an installer and uninstaller, Developer ID signing and notarization. Also out
of scope: DSP plug-ins (R-10), headphone compensation, head tracking, languages other than English in the app, a
separate
virtual device for system sounds, capture of other apps' audio, more than one
router at a time, following the system's default output.

Supported systems: macOS 12.0 and later, arm64 and x86_64, universal binaries.

## 2. Architecture

```
 apps ──> coreaudiod ──> VirtualSpeakers.driver ──┐  writes: ring, time line, volume
                          (_coreaudiod)           │
                                                  ▼
 broker (root LaunchDaemon) ──owns──────> shared memory
   decides who may attach                         ▲
                                                  │  writes: configuration, clock request
 physical device <── router library ──────────────┘
                     (user process: the daemon, or vspk run)
                                     ▲
 app, vspk set ───── XPC ────────────┘  settings, state, levels; never audio
```

| Component | Language | Role |
|---|---|---|
| Driver | C17 | Presents the device, writes audio to the ring, derives its clock from the router's request |
| Broker | C17 | Owns the memory, checks who attaches, saves the configuration, forwards notifications |
| Router library `libvspkrouter` | C++20 core (Objective-C++ for app watching), C API with a module map for Swift | Plays the ring on the physical device, controls clock and latency, implements the operating modes |
| `vspk` | C++20, uses only the C APIs | One executable: the CLI that runs and inspects the router, and the daemon (11) |
| Control client `libvspkcontrol` | C API with a module map for Swift | What the app and the CLI use to talk to the daemon (12) |
| App `Virtual Speakers` | Swift, AppKit and SwiftUI | Settings, state, licenses (13). Not a client of the broker and without the router library |
| Protocol header | C17 and C++20 | Memory layout, messages, ring functions; shared by all |

Build: CMake with CTest. The only third-party code is libmysofa, vendored at a fixed version and run only in
the process that imports SOFA files (5.9); the only third-party data are the HRTFs. Swift is compiled by
calling `swiftc` once per architecture and joining the results with `lipo`, since CMake's Makefile generator
does not support
Swift. Standard library features that need a
newer system than the deployment target are not used; availability warnings are errors.

### 2.1 Names and locations

| Item | Value |
|---|---|
| Device name | `Virtual Speakers` |
| Base ID | `io.github.jederneim.vspk` |
| Driver bundle ID | `io.github.jederneim.vspk.driver` |
| Device UID | `io.github.jederneim.vspk.driver.speakers` |
| Model UID | `io.github.jederneim.vspk.driver.model.speakers` |
| Broker label and mach service | `io.github.jederneim.vspk.broker` |
| CLI signing identifier | `io.github.jederneim.vspk.cli` |
| Test client signing identifier | `io.github.jederneim.vspk.testclient` (development only) |
| Log subsystem | `io.github.jederneim.vspk` |
| App name, also `CFBundleName` | `Virtual Speakers` (one character more than Apple recommends, like Activity Monitor) |
| App bundle ID and signing identifier | `io.github.jederneim.vspk.app` |
| Daemon label and mach service | `io.github.jederneim.vspk.router` |

| Path | Content |
|---|---|
| `/Library/Audio/Plug-Ins/HAL/VirtualSpeakers.driver` | Driver |
| `/Library/PrivilegedHelperTools/io.github.jederneim.vspk.broker` | Broker |
| `/Library/LaunchDaemons/io.github.jederneim.vspk.broker.plist` | Broker job |
| `/Library/Application Support/io.github.jederneim.vspk/router.req` | Code requirement for routers, root-owned |
| `/Library/Application Support/io.github.jederneim.vspk/state.plist` | Saved configuration, written by the broker |
| `~/Library/Application Support/io.github.jederneim.vspk/rate-offsets.plist` | Clock offsets per device and rate, written by the router |
| `/Applications/Virtual Speakers.app` | App; contains `vspk` as `Contents/MacOS/vspk`, the licenses and the icon in `Contents/Resources`, and the shipped HRTF in `Contents/Resources/hrtf` |
| `/Library/LaunchAgents/io.github.jederneim.vspk.router.plist` | Job of the daemon |
| `~/Library/Application Support/io.github.jederneim.vspk/settings.plist` | Settings, written only by the daemon; `settings.plist.damaged` is one that could not be read |
| `~/Library/Application Support/io.github.jederneim.vspk/hrtf/` | Imported HRTFs in the internal format, `NAME.vhrtf` |

A second virtual device, if it is ever added, gets its own suffix next to `speakers`.

## 3. Shared memory protocol

### 3.1 Attaching

A client looks up the broker's mach service and sends one attach request with its role, the
protocol version and a send right to a port it keeps for as long as it is attached (F-5, F-7).
The reply holds a status, the size, a memory entry, and a send right to the broker's **liveness
port**. `vspk/client.h` implements the client's side.

| Role | Who | Access | Number |
|---|---|---|---|
| driver | euid `_coreaudiod` (F-3) | read-write | 1; a new driver replaces the old one |
| router | code satisfying `router.req` (F-6) | read-write | 1; others are refused as busy |
| monitor | code satisfying `router.req` | read-only entry (F-45) | up to 64 |

- Refusals have distinct codes. The checks run in this order, and the first that fails decides:
  1. version mismatch;
  2. unknown role;
  3. driver: not coreaudiod, also if the uid of `_coreaudiod` is not known;
  4. router and monitor: no usable requirement, then code check failed;
  5. router: busy.
- `router.req` is ignored unless it is a regular file of at most 4096 bytes without null bytes,
  neither it nor its directory is a link, root owns both and nobody else can write to them. Any
  access control list on either makes it unusable. Without it, only the driver is admitted. It is read at every attach.
- An admitted client's port must be a live send right that stands for no other attach, and not
  one of the broker's own ports; otherwise the attach is refused with `KERN_INVALID_RIGHT`. A
  monitor beyond the limit is refused with `KERN_RESOURCE_SHORTAGE`.
- The broker identifies a client by its audit token, which is bound to one execution of one
  process: neither a reused process ID nor an `exec` after the request passes for it.
- Malformed messages are dropped. The request's reply port must be a send-once right, so that a
  reply can never block; dropping the message destroys the right, which tells the client.
- A client counts as attached until its port dies or, for a driver, until it is replaced. The
  broker cannot take back memory that a client has mapped.
- The broker logs every decision with pid, uid and path.
- There is no other way to the audio: no POSIX shared memory (R-1).

### 3.2 Broker restart

The prototype could not recover from this (F-8). The liveness port is a port the broker
allocates itself. The service port does not serve this purpose, because its receive right goes
back to launchd when the broker dies.

- Driver and router request a dead-name notification on the liveness port. When it fires, they
  attach again; the lookup makes launchd start a new broker, which restores the saved
  configuration. Every attach gets a liveness port of its own, because a process can watch a port
  only once: with a common one, the second attach of a process would silence the first (F-48).
- A driver that is replaced (3.1) keeps its liveness port: it must not attach again, or two
  drivers would replace each other for ever. The broker keeps up to 16 replaced drivers that still
  run. Beyond that it refuses a new driver with `KERN_RESOURCE_SHORTAGE`; the driver tries again.
- The driver replaces its mapping without blocking IO. Every path that touches the memory,
  including `GetZeroTimeStamp`, first raises a use count and then loads the mapping pointer
  (both sequentially consistent). The replacing thread swaps the pointer, then waits for a count
  of zero before it unmaps the old memory (F-50). The router stops its output before it
  remaps.
- The replacing thread does not publish a time line itself. It sets a flag, and the next
  `GetZeroTimeStamp` publishes the running time line as a new start in the new memory (3.4). An
  audible gap is acceptable; staying silent is not.
- If no broker answers, the driver retries once a second. The device keeps working and its audio
  is dropped. Until there is new memory the old one stays in use, unless the broker still runs: it
  would hand out the same memory again, which must not have two writers.
- A client's rate request that the router has not read is lost with the old memory; the device
  then simply keeps its rate. The same holds for one made in the moment in which a router attaches.

### 3.3 Notifications

Shared memory carries the values. To avoid polling, a client that changed something the other
side must act on sends the broker a small `NOTIFY` message; the broker forwards it to the other
client's port without waiting. If that port's queue is full, the notification is dropped: the
client has unread ones, and will see the change when it looks at the memory after reading them
(F-47). It is used for configuration, rate and latency
changes (router to driver) and for rate requests (driver to router). On a notification from the
router the broker also saves the configuration if it changed. Notifications carry no data and
may be merged; receivers compare the memory with what they last saw. Realtime code never sends
them.

The broker also notifies the other side when the driver or the router attaches or goes away. When
the router goes away it first saves the configuration, as after a notification: a router that
publishes, notifies and exits at once may be gone before its notification is read, since the two
arrive on different ports. Notifications from monitors and from clients that are not attached are
ignored.

### 3.4 Memory layout

Every field has exactly one writer. Each writer's fields are on their own cache lines. Access
goes through helper functions built on the compiler's `__atomic` operations, usable from C and
C++.

| Writer | Fields |
|---|---|
| Broker | magic, protocol version; attached clients (pid and attach generation of driver and router, number of monitors); the saved configuration |
| Driver | IO running, time line, write positions, volume, mute, requested rate and its counter, statistics |
| Router | configuration (configured flag, offered rates, output rate, latency to report), clock request and its time, status (mode, output state, measured latency, counters) |

- **Time line**: one record under a sequence counter: start number, sample rate, ring position
  and sample time of the start's first frame, and an anchor (sample, host time, host ticks per
  frame). A new start number means the reader must place the sound again. A reader tries a few
  times. If it fails, it goes on with its last record, or plays silence until the next callback
  if it has no valid one.
- **One writer at a time**: `StartIO` writes the record when IO starts from idle, before the HAL
  asks for time stamps. While IO runs, only `GetZeroTimeStamp` writes it, or a configuration change that
  the HAL performs meanwhile, which holds the same flags. Concurrent calls take
  a try-flag; a call that does not get it returns the last pair.
- **Driver restart**: the memory outlives coreaudiod. On attach the driver resets all its fields
  before anything else, and start numbers begin at a value derived from the host time, so they
  never repeat. Ring positions begin at the host time for the same reason: ticks run faster than
  any sample rate, so a new writer always starts above everything the previous one wrote. The
  positions are only ever moved forward, never zeroed: `write_begin` may be the only trace of a
  write that a crash interrupted. The counter of rate requests also begins at the host time. The
  router ignores the fields of a driver that the broker no longer lists as
  attached.
- **Configuration**: also one record under a sequence counter, with at most 16 rates. Readers
  copy it, then validate the copy. The broker's saved configuration is a record of its own, always
  equal to the saved file; it counts until a router has published one in this memory. A driver that has just attached also
  uses it if the router's record is unusable, because the router died while writing.
- **Sequence counters** have 64 bits, begin at a value derived from the host time, and are kept
  privately by the writer. A new writer thus repairs a record that its predecessor left half
  written.
- **Clock request**: host ticks per frame in one 64-bit value, so the driver never retries.
- **Ring**: 32768 frames of 8 interleaved float32 channels (683 ms at 48 kHz, 171 ms at 192
  kHz).

**Trust.** The driver runs inside the audio system and must survive any content. Channel count
and ring size are constants, not read from memory. Rates outside 8-384 kHz and clock requests
more than 500 ppm from nominal are ignored; a reported latency above the ring size counts as 0.
The driver keeps its own positions privately, publishes copies, never reads them back, and masks
every ring index.

### 3.5 Ring

A frame's position is `start position + (sample time - start sample)`. The writer always writes
and never checks the reader; it fills gaps with silence, and a gap of a whole ring or more
clears the ring. Positions never go back: frames at positions already written are dropped,
because a reader could not notice the change. This replaces the prototype's queue, whose writer
stopped when the reader was late, and removes the failure in F-9: a jump of any size moves the
position (unit tests; no such jump came up in the device tests).

Because the writer may overwrite what is being read, it publishes two positions: `write_begin`,
the end of the range it is about to write (including filled gaps), before touching the samples,
and `write_end` after them. A reader accepts positions below `write_end`, copies, and then
checks that they are still at or above `write_begin - ring size`. Samples are accessed as
relaxed 32-bit atomics, so the overlap is not a data race; the header's functions contain the
necessary fences.

The reader asks for the positions it needs:

- not written in time, while IO runs: silence, counted as **late frames**;
- already overwritten: silence, counted as **lost frames**;
- written, but due before the output could play them, at a start or when a router joins a
  running sound: skipped, counted as **skipped at start**, as far as the ring still holds them.
  This is expected in `on-demand` (F-26). A sound of which nothing is left to play when the
  output gets to it is ignored: it is neither placed nor counted nor reported;
- written, but passed over because the output itself broke off or was rebuilt (5.2): counted as **missed
  frames**. The status in shared memory has no field for them; there they are part of the lost
  frames.

The padding before the first IO cycle (F-23) and the time after the last write of a stopped
sound are not counted. The reader sees that the first cycle has come when `write_end` passes the
start position. What it asked for before that counts as padding, even if the first cycle was late.
At a start the driver stores the time line first and then, with release order, that IO runs; the
reader loads them the other way round. Otherwise the end of the last sound could count as late. Since reading changes nothing, monitors can record the ring while a
router plays it.

## 4. Virtual speakers (driver)

- One output stream: 8 channels, float32, interleaved. **No input stream**, so apps are not
  asked for microphone access (F-40).
- Preferred channel layout, as channel descriptions: L R C LFE Ls Rs Rls Rrs (F-10).
- **Presence**: the device exists while an output is configured, whether or not a router runs or
  the output is plugged in (F-34, R-6). Without a router its audio is dropped. With no saved
  configuration it is hidden. Attaching may block, so it happens on a thread of the driver's own,
  and the device appears a moment after coreaudiod has loaded the driver. If the device is
  configured again while the HAL has not stopped IO on it yet, it returns once IO has stopped, or
  after 1 s.
- **Nominal rates**: exactly the rates the router published; its current rate follows the
  output's. A client's rate change becomes a request to the router if one runs, else the driver
  changes by itself (F-35). That rate stays until the configuration changes or a router attaches.
  Rates are announced again when the device appears (F-37). At that moment macOS sets the rate the
  device had before; the driver ignores rates set by coreaudiod itself (F-51).
- **Clock**: `GetZeroTimeStamp` uses a period of 16384 frames. At each period it re-anchors at
  the last returned pair and moves its ticks per frame towards the request, by at most 2 ppm
  (F-19). When IO starts from idle and after a nominal rate change, it takes a valid request at
  once (F-15). A request older than 3 s means there is no router, and the driver returns to the
  nominal rate. The seed stays constant.
- **StartIO** starts the time line at once and returns. It never waits for the router (F-20).
- **Changes of rate, offered rates and latency** all affect IO, so the driver asks the HAL for one
  configuration change and applies them together when the HAL performs it. The HAL restarts running
  IO for it (F-52). A refused or aborted change is tried again after 1 s, one that is not answered after
  5 s.
- **Latency**: reports the value the router published, 0 if there is none. The saved
  configuration has none, so after a broker restart the driver keeps the last one unless the
  output's rate differs.
- **Sample times**: the HAL may count samples from another origin than the driver's time line. If
  the sample time and the host time of a block disagree by more than 5 ms, the driver measures the
  offset again, so that the ring follows the driver's time line.
- **Volume and mute**: a master volume of -96 to 0 dB and a mute control, so the volume keys
  work. The control's position p (0 to 1) stands for 60 log10(p) dB, that is, a gain of p³, and the
  lowest position, like every one at or below -96 dB, for silence. The driver publishes the linear gain and the mute state, and does
  not change the audio itself. Both survive restarts through the plug-in host's storage
  (F-54).
- **Icon**: `VirtualSpeakers.icns` in the driver's bundle, for Audio MIDI Setup. The driver looks it up
  once, when it is initialized; without it the device has no icon property. Source: `design/icons/`.
- Derived from Apple's NullAudio sample, reduced to what is needed: no input, data source,
  play-through or box objects (F-53).

## 5. Router library

### 5.1 Output

- Plays through AUHAL with input disabled, at the device's nominal rate, on the device's
  preferred stereo channels. Any existing output can be chosen by UID except Virtual Speakers
  itself and aggregates that contain it.
- Follows devices by UID and moves its listeners when IDs change (F-32).
- While the chosen output is missing the router waits, and resumes when it returns. It never
  switches to another device by itself.
- Restarts an output that delivers no callbacks for 3 s while system audio is available (F-30), or
  for 1.5 s after system audio has become available again, until the first callback. Also restarts one that
  played less than half of its rate for 2.5 to 4 s (F-43).
- Asks the output for an **IO buffer** of a certain size. The size holds only for the router's process (F-91). It is
  chosen in one of three steps, each about the same time at every rate, so that a high rate does not shorten it (F-136):

  | Output's rate | Low latency | Standard | Stable |
  |---|---|---|---|
  | up to 8 kHz | 32 frames | 64 | 128 |
  | up to 16 kHz | 64 | 128 | 256 |
  | up to 32 kHz | 128 | 256 | 512 |
  | 44.1 and 48 kHz | 256 | 512 | 1024 |
  | 88.2 and 96 kHz | 512 | 1024 | 2048 |
  | 176.4 kHz and above | 1024 | 2048 | 4096 |

  The size is chosen anew whenever the output or its rate changes. It is limited to what the device allows, and to what
  leaves the target of 5.2 below half the ring. The rows below 44.1 kHz and the rates above 192 kHz follow from the others and are not measured.
- Instead of a step it can be a number of frames (`buffer_frames`), which then holds at every rate as far as the device
  allows it, or be left as the output has it, usually 512 frames. The latter is the default of the library and of
  `vspk run`; the daemon always chooses a size (11).
- Every change of the output (another rate, ID or timing, a stall, a restarted audio system, new shared
  memory) leads to the same step: the output is built anew and the target computed again. An output
  that shows another timing whenever it is open, within 3 s of being built, is rebuilt only once for
  that timing.
- The router listens to the device list, to restarts of the audio system, and to the output's rate,
  presence, buffer size, safety offset and latency. At each notification, and once a second in case
  one is missing, it compares all of these with what the output was built for. A failed attempt is
  repeated at the next notification or after a second.
- A call into the audio system can stay without an answer for long (F-79). None of them runs on the
  control loop: the clock request, the status and the events go on meanwhile. After 5 s
  without an answer the router reports an error, and it goes on when the answer comes.
- Starting the router fails if the output does not exist at that moment, or cannot be used, in every
  mode. Only a running router waits for it, unless the configuration says otherwise (`wait`, 5.7).
- Offers the rates that the output names, the usual ones within its ranges, and always the current
  one.

### 5.2 Latency

```
target   = 2 x output IO buffer + output safety offset + margin (default 256 frames)
reported = target + processor latency + output device latency + latency of its first stream
```

With the USB DAC that was measured and binaural rendering, the three steps give 15 to 21, 26 to 33 and 48 to 56 ms (F-136). The status of the
router says for each of them what it reports, or would report with the present output and rate.

The target is fixed for a device, rate and buffer size, and does not depend on when a sound
starts (F-16). It is computed again whenever one of them changes. An output whose target exceeds
half the ring is refused.

At every new start number, the render callback places the start's first frame `target` frames
after its presentation time: silence before it if there is time left, otherwise the frames
already due are skipped (F-22). A router that joins a running sound places it in the same way.
Latency measurements from before are discarded, and implausible ones rejected. The time line is
never shifted to catch up, and nothing is trimmed (R-4).

If a sound starts within `target` frames of the last one's end, or the HAL restarts IO (F-52), the end of
the last sound has not been played yet. It goes on as before in the time before the new sound's first
frame. Only what would overlap with the new sound is dropped.

The placement ties ring positions to the output's sample time, not to the number of callbacks:

- When the output skips time (its sample time jumps, and the host clock agrees within 5 ms), the
  reader passes over the same number of frames, and the latency stays.
- When the output's time line breaks, the sound is placed again. Without this, a stalled output
  would leave the latency wrong for minutes, since the correction in 5.3 gains only 3 ms per
  minute. The break is audible anyway. It has happened when the sample time goes back or jumps
  without the host clock agreeing, or when three time stamps in a row are more than 5 ms away from
  where the earlier ones lead. A single one is taken as wrong and ignored.
- The placement uses the output's time stamps smoothed over 10 s, not that of a single callback:
  its jitter would otherwise stay in the latency for about a minute. The time stamps of a USB output
  also wander with a period of seconds (F-73). The filter goes on from one to the next with the
  output's rate, measured or saved (5.3). As long as none is known, it takes the virtual device's and smooths over
  1 s only. Right after the output has started or broken off there are no earlier ones to smooth
  with.
- The sound is also placed again when three latencies in a row are implausible: not between 0 and
  twice the target. With a short target, steps below 5 ms can add up to that.

The reader plays silence while the time line is unusable: there is none, its rate is not the
output's, its ticks per frame are more than 1000 ppm from nominal, its start lies more than a ring
in the future, or it was left behind by a driver that has been replaced. It notices the latter
because the broker lists another client while the start number is still the same.

### 5.3 Clock

- Rate estimate: least-squares slope over the last 60 s of render time stamps, one per second,
  used from 30 s on (F-14). A time stamp more than 2 ms away from where the previous one leads
  starts the estimate over: a stall inside the window would falsify it by tens of ppm.
- Before that: the last estimate for this device and rate in this run, else the saved offset, else
  0 ppm (F-15). Offsets beyond 500 ppm are not used, since the driver would ignore the request. The
  estimate is saved when it becomes usable and then once a minute.
- Correction: the measured latency, averaged over each second and smoothed over 10 s, is pulled
  to the target with a 60 s time constant, by at most 50 ppm (F-17). Offset and correction together
  stay within 499.5 ppm, so that the driver accepts them. In a second without a
  measurement the correction stays. It returns to 0 when the sound is placed again, IO ends, or the
  output stops.
- The request is refreshed every second for as long as the router runs, also while the output is
  stopped.

- `rate-offsets.plist` is a property list with `Version` (1) and `Offsets`, a dictionary from device
  UID to a dictionary from the nominal rate (a string) to ppm (a number). It is replaced as a whole.
  One that cannot be read counts as empty.

### 5.4 Rate changes

When the output's rate changes, the router rebuilds its output at the new rate, waits until it
runs, and then publishes the rate (F-36). If the output is meant to be off (state `idle`, 5.6), it
publishes at once instead of waiting; during sleep it does nothing, because the wake builds the output
anyway. In both cases it computes the target again and
loads the offset for the new rate, and leaves nothing pending that could drop the start of the
next sound (F-39). Until the virtual device has followed, it plays silence. A client's request
is applied to the output, also to an idle one, if it offers that rate; if the output refuses, both stay as they are and the
router reports an error. If requests follow each other faster than the output changes (F-35), the last one
counts. A request made while no router runs, while the Mac sleeps, or while the output is missing, is
not applied later.

### 5.5 Processing

Rendering is a replaceable processor: 8 channels in, 2 channels out, same frame count, with a
declared latency. It is called on the render thread under the realtime rules, also for silence.

The built-in downmix, with a default gain of 0.5:

```
L = gain * (FL + 0.707 * (C + Ls + Rls))
R = gain * (FR + 0.707 * (C + Rs + Rrs))        LFE is ignored
```

The router then applies volume and mute, with a ramp of about 10 ms on changes, clips to ±1, and
counts clipped samples (F-11). A sample that is not a number becomes 0 and counts as clipped. The physical device's own volume is not touched.

The downmix remains in Phase 2 as "no binaural processing", for comparison and for loudspeakers. The binaural
processor is described in 5.9.

**Changing the processor while the router runs.** The new processor is prepared outside the
render thread and handed over through an atomic pointer; the render callback fades from the old one to the new
one within 20 ms, in which both run, and the old one is released when no callback can use it any more. If the
latency differs, or no callback comes for 2 s, the change goes through a rebuilt output instead (5.1), which
interrupts the sound. To avoid that, the daemon delays the downmix by the latency of the binaural processor.
A new rate always goes through a rebuilt output, for which the impulse responses have to be
computed first: until they are ready the output plays silence, its latency is not published, and the control
loop goes on. The binaural processor builds them when it is prepared, and keeps those of the last three rates.

A processor is prepared on a queue of its own, for a rate, and again before the next output uses it, because
it must forget what it played. When the output goes off because it is not wanted (5.6), this happens at once,
so that the next sound need not wait for it. A processor that is prepared for the right rate and has not been
used is not prepared again.

**Levels.** The render callback measures the peak of each of the 8 input channels and of both
output channels and leaves them in atomics. Reading them resets them. Without a reader this costs only the
measurement. The inputs are measured as they come from the ring, before the volume, the outputs as played.

### 5.6 Operating modes

| Mode | The physical output runs | Beginning of a sound |
|---|---|---|
| `always` | while the router runs | complete |
| `on-demand` | from the start of IO on the virtual device until a hold time (default 10 s) after it ends | cut off by the output's start time, if the output was off (F-26) |
| `apps` | as `always` while one of the listed apps runs, else as `on-demand` | complete for listed apps, once the output runs |

The default is `on-demand`: the output runs only when it is needed, and only the first sound after a
pause loses anything. How much depends on the output (F-88), and outputs that were not measured may
lose more. `always` and `apps` are there for outputs and apps where that matters.

- The output is **wanted** while the mode is `always`, while an app does IO on the virtual device, and,
  in the mode `apps`, while a listed app runs. When the last of these reasons ends, the output goes on
  for the hold time; a reason that comes meanwhile ends the hold time. This holds for every way a
  reason can end, also for a change of the mode or of the app list. The hold time is at least the
  reported latency and 0.1 s, so that the end of a sound is played.
- **Idle** is a state of its own: the router runs, and the output is off because it is not wanted. The
  router still looks at the output at every notification and once a second, and publishes its rates and
  latency at once when they change. If the output goes away the state is `missing`, and `idle` again
  when it returns. The clock request is refreshed as always.
- Going from idle to playing is a normal start: it is not counted as a restart and causes no `restart`
  event, only changes of the state.
- An output may show another latency while it is off than while it is open. While it is idle, the
  router keeps to what the output had when it was open, until what it shows changes or it has another
  rate or ID. Otherwise each start would change the published latency, which interrupts the sound
  (F-52).

- **Sleep**: in every mode the router allows sleep while its output runs
  (`kAudioHardwarePropertySleepingIsAllowed`, F-28), stops the output when the system is about
  to sleep, and starts it again on wake if the mode asks for it (F-29). The system may sleep once the
  output is closed, or after 5 s if the audio system does not answer. Until the wake the state is
  `stopped`, and while system audio is unavailable (dark wake) no output is started. The router's own
  loop goes on in a dark wake. A hold time ends when the Mac falls asleep. An app that is playing
  still keeps the Mac awake, as with any device.
- **on-demand** starts on `IsRunningSomewhere` of the virtual device (F-25), not by polling. The look
  once a second is only for a notification that is missing.
  Frames already due are skipped, so the latency is the same as in the other modes.
- **apps** matches bundle identifiers, exactly, against `NSWorkspace.runningApplications`, observed by
  KVO. This covers apps without a Dock icon, which the launch notifications leave out, and works in a
  LaunchAgent (F-87). The list only changes while the main run loop runs, so in
  this mode the host process must run it. Helper processes do not count; the app
  itself must run. Only in this mode does the router look at apps at all.
- Mode, app list and hold time can be changed at any time, without interrupting a running sound. Going
  from `always` to `on-demand` while the device is idle stops the output after the hold time. A new
  hold time also applies to one that is running, counted from its beginning.

### 5.7 C API

The header `vspk/router.h` is the reference; the module map next to it makes it the Swift module
`VspkRouter`. The library is one static archive, `libvspkrouter.a`.

- Opaque handles, plain C types, no exceptions across the boundary. Structs that may grow start
  with their size: the library fills in as much as the caller's version has, and refuses a
  configuration larger than its own.
- `vspk_router_create` takes a copy of the configuration (output, mode, app list, hold time, margin,
  gain, callbacks),
  `_start` attaches, starts the output, waits up to 2 s until it plays and only then publishes the
  rates and the latency. If the output does not play by then, `_start` still succeeds, and the
  configuration is published as soon as it plays. If the output is not wanted (5.6), `_start` does
  not start it: it publishes what the output has, and returns in the state `idle`. If `_start` fails the router is stopped. `_stop`
  leaves the virtual device configured, `_destroy` ends all callbacks.
- `vspk_router_set_output`, `_set_mode` (with the app list), `_set_hold` and `_set_processor` (5.5) work at
  any time. `_set_processor` returns when the old processor is not used any more. While the output cannot run, because the
  Mac sleeps or there is no
  broker, `_set_output` only checks that the device exists and is allowed. In idle, `_set_output` publishes the new output's rates and
  latency without starting it. An app list may be empty: `apps` is then the same as `on-demand`. An
  empty bundle identifier is an error. In the other modes the list is ignored.
- `vspk_router_get_status` gives a snapshot. Events (status once a second, state changes, starts of
  sounds, rebuilt outputs, errors) and the final two channels, if asked for, arrive through
  callbacks on a serial queue of the library's own. They may call the router's functions, except
  `_destroy`. Audio that a slow callback leaves waiting for more than 4 s is dropped and counted.
- `vspk_list_outputs` lists what a router can use, `vspk_unconfigure` hides the virtual device,
  and `vspk_monitor_open`, `_get_status` and `_read` look at the shared memory and at the ring's
  audio without a router's role.
- With `wait` in the configuration, `_start` succeeds while the output does not exist (state `missing`) or
  while another router is attached (state `busy`), and the router goes on by itself when that ends. It looks
  for the place of the other router after 0.3 s and then every 3 s, because the broker checks the program each
  time. Any other failure is one with `wait` too.
- `vspk_router_get_levels` gives the levels (5.5) since the last call and never waits.
- `vspk_outputs_watch_begin` reports when a device may have come or gone.
- `vspk/types.h` holds what the client of the daemon (12) has in common with the router. It is a Swift module
  of its own, `VspkTypes`, so that such a client does not need the router library.
- Two settings hold for the whole process: the audio system delivers its notifications on a thread
  of its own instead of the main run loop, and sleep is allowed while audio runs (5.6).

One serial queue owns the router's state: the public functions, the broker's events and the
one-second loop run on it. A second one makes every call into the audio system and sends the results
back; the first never waits for it. Launch Services are asked for the running apps on a third.
`_start`, `_stop` and `_set_output` wait on the caller's thread
until both have done their part. The render callback shares with it only the renderer and the recording
queue, which change only while no callback can run. The library ensures this itself, with a count
of running callbacks, because the audio system does not promise it.

### 5.8 Process and permissions

- The router runs in the user's session, not as root (R-8). It stops at logout; the virtual
  device stays and drops audio.
- With fast user switching the first router keeps the ring; others get "busy".
- Executables using the library are signed with the hardened runtime, **without** the
  `com.apple.security.device.audio-input` entitlement and without
  `NSMicrophoneUsageDescription`. Then outputs that also have an input cause no prompt, provided
  the process is its own responsible process (F-41). A CLI started from a terminal is not; run
  it as a LaunchAgent for such outputs.

- Release signatures do not carry `com.apple.security.get-task-allow`; with it, other processes
  of the user could read the router's memory, and so the audio.

### 5.9 Binaural rendering

At run time this is only a convolution: 8 channels in, 2 out, with one impulse response per channel and ear.
Everything that needs judgement lies in the **IR builder**, which computes these responses outside the render
thread. Another room or another HRTF changes the responses, not the realtime code.

**Convolver** (`dsp/src/convolver.h`). With a block of B frames, the first 2B samples of each response are
applied directly in the time domain, the rest in partitions of B samples with FFTs of 2B (Accelerate), so that
the convolution adds no latency of its own. B is 256 up to 48 kHz and 512 up to 96 kHz (F-109). Above, one
size would take too long: the rest has several stages, with B 256 at first, 1024 from sample 2048 on, and
4096 from sample 8192 on (F-128). The work of each stage is spread over the
block that follows, so callbacks of the same size do the same work. Channels that are silent, and whose room has
died away, are left out (F-135): the FFTs, the products and the direct part of each. That changes no bit of the output, and
the work of a block, which is known when it begins, is spread evenly as before and never more than with all 8 channels. It accepts any
number of frames per call, treats samples that are not numbers as 0, limits input to ±1e6, replaces tiny
values by 0 (they would slow the processor down), and follows the realtime rules. FFT setups and buffers are
allocated in `prepare`. Responses belong to one rate; prepared for another, the convolver renders silence.

**IR builder** (`dsp/src/ir_builder.h`). Input: an HRTF, the rate, the settings. The same input gives the same result. Steps:

1. Choose the HRIRs for the speakers' directions: L/R ±30°, C 0°, Ls/Rs ±100°, Rls/Rrs ±145°, elevation 0°,
   unless the user has set other angles (below). If the HRTF has none within 0.5°, it is
   interpolated from the three directions around it, after moving their responses to a common arrival time at
   each ear.
2. Equalize for the diffuse field, so that the dummy head and the measuring loudspeaker do not color the
   sound: the mean power over all directions and both ears, each direction weighted with the area around it,
   smoothed, limited to ±12 dB, constant below 60 Hz and above 18 kHz, as a minimum-phase filter.
3. Add the room (below).
4. Remove the delay common to all channels. A sound arrives with the first sample that reaches half the
   response's peak (F-108). The earliest of all speakers arrives after the processor's declared latency,
   0.5 ms, and the ringing of the measurement before it is kept.
5. Set the level, so that independent signals on L and R are as loud (K-weighted, pink spectrum) as with the
   downmix.
6. Convert to the output's rate. All rates of 3.4 from 8 to 192 kHz are supported; above that the router falls
   back to the downmix.

The LFE channel goes to both ears through a low-pass (Linkwitz-Riley, 24 dB per octave, 120 Hz), without an
HRIR, and starts after the declared latency. In each ear it is as loud as a front speaker is in
the downmix (gain 0 dB, F-117).

Step 5 also sets the headroom: a gain of 0.5, as in the downmix. Ordinary material does not clip, even at full
scale; only an extreme signal does (F-118). The router clips after the volume (5.5), so turning Virtual Speakers
down helps then.

Building takes about 0.1 s (VM) or 0.4 s (test Mac, synthetic room). After a change of a setting the old
processor plays on until the new responses are there; at a new rate there is silence meanwhile (5.5).

Everything that is a matter of taste is a number with a name, a range and a default in
`dsp/src/render_settings.h`. The defaults of the LFE, the level and the room were chosen by listening (F-114, F-117,
F-118).

**What belongs to an HRTF.** The angles of the speakers and the amount of room, both below, are tuned by ear for one
head and do not suit another. So each HRTF has its own, the shipped one too, and choosing another one brings back
what was set for it. One that is used for the first time starts with the defaults. The values go when the HRTF is deleted
and stay when it is imported again under the same name. Everything else is common to all: output, mode, buffer,
margin, and the choice between binaural and downmix.

**Angles of the speakers.** The user can set three angles, each for the left and the right speaker of a
pair alike. The center stays at 0°, and the elevation too. The ranges do not overlap, so the order of the speakers stays.

| Pair | Range | Default |
|---|---|---|
| Front, L/R | 5 to 60° | 30° |
| Side, Ls/Rs | 60 to 120° | 100° |
| Rear, Rls/Rrs | 120 to 175° | 145° |

The defaults are the usual places of such speakers, and not the 22/100/150° that one listener preferred with a head that is not
their own (F-116): what suits is a matter of the listener, which is why it can be set. A change is like
one of the room: new responses, and no interruption of the sound. The reflections move with the speakers.

**Room.** Without any reflections the sound tends to stay inside the head. So a box with the listener in
it is calculated: early reflections up to the second order (image sources), each through the HRIR nearest to
its direction, darker and weaker with every wall; then decaying noise, in octave bands with their own decay
times, with the spectrum of a diffuse field and the correlation between the ears that this HRTF gives it. The
noise has a fixed seed per channel. The user has one setting for the amount, 0 to 1. A measured room was the
other candidate (F-114, R-13).

**HRTFs.**

- One is shipped: the dummy head Neumann KU100, subject D1 of SADIE II (Apache 2.0, F-104), chosen by ear
  (F-115). It is tracked in the internal format in `dsp/data`, with a part of the measured directions.
  `dsp/tools/convert_sadie.cpp` made it, itself through the import process below.
- The user can import SOFA files with free-field HRIRs (`SimpleFreeFieldHRIR`). SOFA is a complex format from
  unknown sources, and the daemon has the right to the audio. So the file is **never parsed in the daemon**:
  the daemon starts `vspk import-hrtf` as a process of its own (`dsp/src/import_process.h`), gives it the
  opened file, and ends it after 10 s. That process alone calls libmysofa and returns the internal format. It
  has the file, the pipe for the result and one for messages, no other descriptor and no environment. It first
  puts itself into a sandbox that denies everything (F-106), and reads at most 256 MiB.
- A crash of that process is an error of the import and nothing more. It does happen (F-107).
- The internal format is flat, little-endian: `VSPKHRTF`; as uint32 the version 1, 0, the rate, the
  numbers of directions and of samples per response, and 0; azimuth and elevation of each direction in degrees
  as float32 (azimuth 90 is left); the samples as float32, by direction, ear and time.
  Nothing follows. The reader checks it like any foreign data: rate 8 to 384 kHz, at most 32768
  directions, 16 to 8192 samples per response, 64 MiB of samples in all, before anything is
  allocated; all values finite, no sample beyond ±1e6, and not silent. An HRTF that does not pass is refused
  with a message, and the router goes on with the one it has.
- If the chosen HRTF is missing or damaged at the start, or gives no result at a rate, the shipped one is used,
  and if that fails too, the downmix. The shipped one is then rendered with its own angles and room, not with
  those of the one it stands in for. The daemon reports either as an error; there is always sound. The setting
  keeps the name and the values.
- An import replaces an HRTF of the same name, and at once if it is the chosen one, but does not choose it.
  Names that differ only in case are refused, since the file system takes them for the same, and so is the name
  of the shipped one. There can be 200.
- If the chosen HRTF is deleted, the shipped one is chosen. If a deletion fails, everything stays as it was.

## 6. Broker

- LaunchDaemon started on demand through its mach service; no polling, no other interface.
  launchd starts a job at most once every 10 s by default, so the job sets `ThrottleInterval` to
  1 (F-46).
- Holds the memory, runs the policy in 3.1, forwards notifications (3.3).
- Saves the configured flag, offered rates and output rate to `state.plist` (written to a
  temporary file and renamed), and restores them at start, before any router runs (F-34). Values
  are range-checked in both directions, as in 3.4: invalid and repeated rates are left out, and a
  configuration is unusable without its output rate among them. The latency is not saved; it is 0
  until a router publishes one. An unusable configuration from the router leaves the saved one
  alone. An unusable file counts as none: not configured.
- `state.plist` is a property list with `Version` (1), `Configured` (boolean), and, as integers,
  `OutputRate` and the array `Rates`. The last two matter only if `Configured` is true. A link, a
  file above 16 KB, more than 16 entries in `Rates`, or a value of another type makes it unusable.
- Checking a client's code means reading files that the client controls, and these can make the
  check wait for ever (F-49). It therefore runs in a process of its own, which the broker starts
  from its own executable and ends after 2 s; the attach is then refused with `KERN_OPERATION_TIMED_OUT`. At
  most 16 checks run at once; further requests are refused with `KERN_RESOURCE_SHORTAGE`. After
  either the client should try again. The driver's attach needs no such check and never waits for one.
- The router requirement is `router.req`. Development builds pin the code directory hash. A
  universal binary has **one hash per architecture**, and all of them are listed. Releases
  (Phase 4) use the Developer ID team and signing identifier, and do not list the test client.

## 7. CLI

```
vspk devices [--json]                      list outputs: UID, name, rates, has input
vspk run --device UID [options]            run the router in the foreground
vspk status [--json]                       configuration, attached clients, rates, latency, counters
vspk dump --seconds S OUT.wav              record the ring (8 channels), also while a router runs
vspk unconfigure                           hide Virtual Speakers; refused while a router runs
vspk set [options]                         change the daemon's settings (11)
vspk daemon                                the daemon; only launchd can start it
vspk import-hrtf < IN > OUT                convert SOFA to the internal format (5.9)
vspk render --hrtf FILE [options] IN.wav OUT.wav   render a file offline (7.1)
```

`import-hrtf` reads the file it is given as standard input and takes no path.

`set` takes `--device UID` or `--device none`, `--mode`, `--app`, `--hold`, `--buffer`, `--margin`,
`--rendering binaural|downmix`, `--hrtf`, `--room`, and `--angles FRONT,SIDE,REAR` or `--angles default`,
with the meanings below and in 5.9. What is not named
stays as it is, and either all of it is changed or nothing. `--room` and `--angles` are for the HRTF that `--hrtf` names
in the same command, else for the chosen one; `--hrtf` without them brings back the HRTF's own. Every `--app` belongs to the new list, which
replaces the old one; `--app none` empties it. `--buffer` takes a step, `low-latency`, `standard` or `stable`, or a number of
frames, 14 to 16384, which then holds at every rate (5.1). `--buffer 0` is the default, `standard`; it does not
leave the buffer as the output has it any more, because nobody could tell the latency from that.
`--hrtf FILE.sofa` imports the file first, under its name without the suffix, and `--hrtf default` is the
shipped one. If the settings are accepted but the router has a problem, `set` succeeds and prints a warning.

`status` also shows the daemon's part: its version, all settings, the rendering in use, the router's state and the
last error. `buffer` is the name of the step or the number of frames, and `step_latency` lists what the three steps give in reported
latency, in frames, with the present output and rate (5.2; null if it is not known). `speaker_setup` is the setup of 11,
as Audio MIDI Setup names it, `other` for one without a name, or null if there is none to read. In the JSON form that is the object `daemon`, or null if there is no daemon; in the text form its
lines begin with `daemon.`.

### 7.1 Development commands

The broker trusts `vspk` with the audio. Any program of the user can start `vspk`, and so could record what
others play with `dump` or `run --record`, without the permission macOS asks for otherwise. These commands are
therefore **not part of a release**:

- The CMake option `VSPK_DEV_COMMANDS` (on by default) decides whether `run`, `dump` and `render`
  are compiled. Off, their code is not in the executable; a setting at run time would not be enough.
- `daemon`, `set`, `status`, `devices`, `unconfigure` and `import-hrtf` are always there. None of them returns
  audio or takes a path for a recording.
- The CMake preset `release` turns the option off. An ordinary build also contains the variant without these
  commands (`vspk-cli-release`), and CTest checks that their code, their texts and the library's function that
  reads the ring are not in it.

`render` turns a WAV file of 1 to 8 channels into two, at the file's rate, without a broker or audio. It takes
`--set NAME=VALUE` for every number of the IR builder (`vspk render` alone lists them), and `--downmix` for the plain downmix with
the same latency, to compare with. It prints the latency, the room's level relative to the direct sound, the
largest possible output and the peak.

Options of `run`:

| Option | Meaning |
|---|---|
| `--mode always\|on-demand\|apps` | Operating mode, default `on-demand` |
| `--app BUNDLE_ID` | Repeatable; with `--mode apps` |
| `--hold SECONDS` | Hold time of `on-demand` and `apps`, 0 to 86400, default 10 |
| `--control PIPE` | Takes commands from an existing named pipe (`-` for standard input) while the router runs |
| `--margin FRAMES` | Latency margin, default 256 |
| `--buffer SIZE` | IO buffer of the output: `low-latency`, `standard`, `stable` (5.1), or 14 to 16384 frames; default as it is (usually 512). Counts twice in the latency |
| `--gain G` | Downmix gain, default 0.5 |
| `--stats FILE` | JSON Lines: one record per second and one per event (`-` for stdout) |
| `--record FILE.wav` | Also write the final two channels to a file |
| `--duration SECONDS` | Stop by itself |
| `--check` | At the end, fail on late, lost or missed frames, output restarts, gaps in the recording, errors, a recording that ended early, an output that never played or did not play all the time (except while idle and for up to 2 s of starting), or a one-second mean of the latency more than 1 ms off target. Frames skipped at a start are reported but do not fail it |

`--mode apps` needs at least one `--app`, and the other modes accept none.

A command is a line: `mode always`, `mode on-demand`, `mode apps BUNDLE_ID...`, `hold SECONDS`, or `gain G`,
which replaces the processor by a downmix with that gain (5.5). The result, or that it is no command, goes to
standard error. Several writers may use the pipe one after the other.

Exit codes: 0 success, 1 runtime error, 2 usage, 3 refused by the broker, 4 another router is
running, 5 device not found, 6 `--check` failed. SIGINT and SIGTERM stop cleanly.

Every line of the statistics is an object with `event` and `time` (seconds since the start), an
event's `message`, and the whole status: `mode`, `state` (`stopped`, `starting`, `running`, `missing`, `idle`,
`busy`), `attached`,
`playing`, `rate`, `buffer`, `target`, `reported`, `latency` (mean of the last second, or null),
`offset_ppm`, `offset_source` (`none`, `saved`, `measured`), `correction_ppm`, `callbacks`, `start`
(the sound's number), `placements`, `spare`, `ahead` (the fewest frames that were already written beyond those a callback
needed, in the last sound, or null), and the counters `late`, `lost`, `missed`, `skipped`,
`clipped`, `restarts`, `recording_lost`. `event` is `status` once a second, else `state`, `start`,
`replaced`, `restart` or `error`. A start is noticed up to a second later; of two sounds that begin
within a second only the last is reported.

`dump` runs for S seconds, or until it is interrupted, and records what apps play in that time. Time
in which nothing plays is left out. It ends early when the rate changes, and exits with 1 if frames
were lost or nothing was played. WAV files are 32-bit float; a file's rate is that of its first
frames.

Recording and logging happen outside the render callback, which only fills a preallocated queue.

## 8. Failure behavior

| Event | Behavior |
|---|---|
| Router stops or crashes | Device stays; audio is dropped; the clock returns to nominal after 3 s. A new router is admitted at once and joins a running sound. |
| Broker stops or crashes | Driver and router attach again by themselves (3.2). |
| coreaudiod restarts | The driver loads and attaches again; the router notices, rebuilds its output and moves its listeners. |
| Output unplugged | Router waits; the virtual device stays. Playback resumes when the output returns, at whatever rate it has (F-38). |
| Output rate changes | 5.4. |
| Output stops to play, or nearly | Built anew after 3 to 4 s (5.1). |
| Audio system does not answer | The router's loop goes on; playback resumes when the answer comes (5.1). |
| Sleep, dark wake | 5.6; no restarts while system audio is unavailable (F-30). |
| Client jumps in sample time | Heard as silence for the gap; the time line is kept (3.5). |
| Mismatched versions | The broker refuses the attach; the driver and a running router keep retrying once a second. A router that is being started fails. |
| Daemon crashes | launchd starts it again; it attaches as a new router and goes on with the saved settings. |
| The chosen output is missing when the daemon starts | As for an unplugged output: it waits. |
| There is no broker when the daemon starts | It tries again every 3 s and shows the error in its state. |
| Settings unusable, or HRTF | 11 and 5.9: defaults or the shipped HRTF, and an error in the status. |

## 9. Targets

| Quantity | Target |
|---|---|
| Late, lost and skipped frames, output running | 0 at starts and during 30 min |
| Latency at a start | equal to the target, ±2 frames; on outputs whose time stamps wander, ± that wander (up to 20 frames seen at 44.1 kHz, more in proportion at higher rates; up to 30 until the output's rate is measured for the first time), and ±5 frames in the mean over many starts |
| Latency during a sound | within ±1 ms of the target |
| Same latency in all modes | yes |
| Idle sleep with an idle router | not prevented in any mode |
| Time of a render callback with binaural processing, test Mac, sound on 8 channels, 512 frames and the frames of the step Standard (5.1) | at most a quarter of the buffer's duration at 44.1-96 kHz, half at 176.4 and 192 kHz, in the mean; met: 5 to 17 % and 14 to 17 % (F-181) |
| Latency added by binaural processing | below 1 ms (0.5 ms), and part of the reported latency |
| Recovery after any event in section 8 | without user action, within 5 s of the cause ending; a sleep ends when the system has woken its drivers (F-85) |

The first target holds with other programs busy, too, with one known exception on the test Mac: at 192 kHz with sound on
8 channels, heavy load and a screen saver together, the step Standard can miss frames. The step Stable did not (F-162).

The second value for the latency at a start is needed for USB outputs. Their time stamps swing around the
true line by up to 0.4 ms with a period of seconds (F-73), and the latency of a single start is measured
with these time stamps. Most of the deviation is therefore an error of the measurement, not of the
placement: the router places a sound by time stamps smoothed over 10 s, in simulation within 2
frames of the true line. Only the mean over many starts shows this on a device. Before the rate of the
output has been measured, for which it must have run for 30 s without a stop (5.3), the router smooths
over 1 s only, and the error of the placement (up to 15 frames) adds to that of the measurement.

## 10. Risks and open points

- Whether a dummy head's HRTF convinces a given listener cannot be known in advance. The import of other HRTFs
  and the plain downmix are the ways out.
- Any program of the user can change the daemon's settings (12). This is accepted: it gives no access to
  audio, and such a program could change the user's other settings as well.

- Real hardware on macOS newer than 12, Bluetooth outputs, and outputs with input on real
  hardware are untested. Bluetooth is not a Phase 1 target, but must not crash or hang the
  router.
- The driver role is checked by uid only; any `_coreaudiod` process could claim it. Root can
  read the audio in any case.
- Any local process can flood the broker with requests and so delay an attach, or use up the
  places for code checks and keep a new router out while the flood lasts. Clients that are
  attached keep their memory, so sound that is playing goes on.
- The margin of 256 frames was enough with buffers of 64 to 2048 frames in the router and in the app, and with
  twice as many busy threads as processors: at the least 287 frames were left (F-94). Only two machines were
  measured. After a rate change as little as 13 frames were left once (F-42), though at least 266 in later
  measurements (F-82).
- On an old Mac, sound can break off for some milliseconds at high rates while other programs keep all processors
  busy and the screen saver runs. With 512 frames that happened at 176.4 and 192 kHz in every run with sound on 8 channels (F-132), and at
  96 kHz in some (F-133). With the step Standard no run up to 176.4 kHz missed any, for 11 to 12 ms more latency at 88.2 and 96 kHz and 16 to 17 ms above (F-136).
  At 192 kHz it still happened in 4 of 18 such runs with 8 channels, and with Stable in none of 14 (F-162). That is accepted; stereo sound missed nothing with any step.
- The first long sound on an output that was never measured drifts by about 1 ms, more than section 9 allows, until the
  output's rate is known (F-93). Later sounds do not.
- Unlisted apps in `apps` mode, and all apps in `on-demand`, lose the beginning of a sound that
  has to start the output: 4-14 ms on some outputs, 65-125 ms on others (F-88), and
  possibly more on outputs that were not measured. A sound shorter than that is lost as a whole, as some alert
  sounds are on a USB DAC (F-101). This is accepted, for system sounds too: there will
  be no separate device for them. Where it matters, `always` or `apps` avoids it.

## 11. Daemon

`vspk daemon` is a LaunchAgent: it runs in the user's session, for the reasons in 5.8 and R-8, and owns the one router.

- The job lies in `/Library/LaunchAgents`, sets `RunAtLoad` and `KeepAlive`, offers the mach service, and
  names the app in `AssociatedBundleIdentifiers`, so that macOS can attribute it to the app in its list of
  background items. `SMAppService` is not used (R-12).
- It runs the main run loop (5.6, `apps`).
- It listens for clients only when it has loaded its settings, and handles changes only after the attempt to start the
  first router. launchd keeps what clients send before that, so they get an answer and not an error (F-120).
- Without a chosen output it runs no router and waits for a setting. The virtual device then stays hidden, as
  before the first use. `--device none` returns to this state and hides the device, unless another router
  uses it.
- An output that is missing at the start, and a router in another session (fast user switching), are waited for (5.7).
- **Settings** are in `settings.plist`, a property list. The daemon alone writes it, as a whole, to a
  temporary file that is then renamed. Unknown keys are kept; a value that is missing or out of range counts as
  its default. A file that cannot be read, or that has another version, is renamed to `settings.plist.damaged`
  and reported, and the defaults are used.

  | Key | Values, default |
  |---|---|
  | `Version` | 1 |
  | `Output`, `OutputName` | UID, and the name to show while the device is unplugged; none |
  | `Mode` | `always`, `on-demand`, `apps`; `on-demand` |
  | `Apps` | up to 256 bundle identifiers; none |
  | `Hold` | 0 to 86400 s; 10 |
  | `Buffer` | a step, `low-latency`, `standard` or `stable`, or a number of frames, 14 to 16384 (5.1); `standard` |
  | `Margin` | 0 to 16384 frames; 256 |
  | `Rendering` | `binaural`, `downmix`; `binaural` |
  | `HRTF` | a name, or empty = the shipped one; empty |
  | `Room` | of the chosen HRTF: 0 to 1; 0.5 |
  | `FrontAngle`, `SideAngle`, `RearAngle` | of the chosen HRTF: degrees, ranges and defaults in 5.9 |
  | `HRTFSettings` | a dictionary with the last four keys for each of the other HRTFs, by name, the shipped one as `KU100`; none |

  In a file from before there were steps `Buffer` is a number. 0 meant "as the output has it" and was the default, so it
  counts as missing now and gives `standard`; any other number was chosen by somebody, and stays.
  In a file from before there was `HRTFSettings` the values belong to the HRTF that is chosen in it. An entry whose name
  is not one for an HRTF is ignored, and one that is no dictionary counts as missing. Unknown keys in an entry stay with it, and go when the HRTF is deleted.

- A change takes effect at once and is saved if the router accepted it. If it is refused, for instance because
  the output cannot be used, or if it cannot be saved, everything stays as it was and the client gets the
  reason. A new output must exist at that moment. Another buffer or margin needs a new router, which
  interrupts the sound.
- What is not the fault of the settings does not make them refused: if there is no broker, they are saved, the
  error is shown, and the daemon tries to start the router every 3 s.
- The last error stays in the state until the router starts, a setting is changed, or all has been well again
  for 30 s.
- The state says which rendering is in use, which may be less than the settings ask for (5.9). An HRTF can only
  be chosen if its file is in order.
- The imported HRTFs belong to the daemon too: it stores, lists and deletes them. It waits for the process that
  reads a SOFA file on a queue of its own, one import at a time.
- **Speaker setup.** Audio MIDI Setup keeps one for Virtual Speakers, in macOS and not in the driver (F-140). Every setup
  but "7.1 Rear Surround" takes channels away from the apps before the sound gets here (F-143 to F-145). The daemon does
  not follow it (F-146), but reads it as any client of the audio system can, listens for changes, registers again after a restart
  of coreaudiod, and names it in its state: one of those of F-143, "other", or unknown while the device is
  hidden or the audio system does not say. It sets "7.1 Rear Surround" when a client asks for that, and never by itself. The daemon
  does it and not the app, so that the app needs no audio system of its own and hears of the result in the same way as of
  every other change. Only the layout is set; the pair for stereo stays.
- It logs to the unified log, errors and changes of state only.

## 12. Control protocol

XPC messages (dictionaries) to the daemon's mach service. `vspk/control.h` is the only code that knows them;
the app and the CLI use its C API.

| Request | Reply |
|---|---|
| state | version, settings, router status (as `vspk_status`, with the latency that each step of the buffer gives), rendering in use, last error, HRTFs, each with its angles and room, the speaker setup (11) |
| outputs | what `vspk_list_outputs` gives |
| set | done, or an error and its reason; all of the changes or none |
| import HRTF, delete HRTF (5.9) | done, or an error and its reason |
| reset speaker setup (11) | done, or an error and its reason |
| subscribe | first everything as it is, from then on changes of settings, state and the list of outputs, and, only if asked for, levels about 25 times a second |

A request carries the protocol's version (4) and its name; a reply has a result, the values of `vspk_result`, and
for an error a text in English.

- **No audio passes here**, and no request makes the daemon write or read a path that the client names. For an
  import the client opens the file and sends the descriptor. This also avoids a permission dialog for the
  daemon when the file is in a protected folder.
- Every message is checked like foreign data on both sides: types, ranges, sizes, UTF-8. A client with another
  protocol version is told so.
- The buffer is one value, in a `set` as in the state: a string with the name of the step, or an integer with the frames.
  0 is refused here; the C API makes the default step of it.
- Angles and room in a `set` are for the HRTF that is chosen in the same request, else for the chosen one. They can
  name the HRTF that they are meant for (`VSPK_SETTING_OF_HRTF`) and then never go to another, whatever has been
  chosen meanwhile; that alone does not choose it. Both in one request are refused, and so is an HRTF that is
  not there, unless it is the chosen one.
- The state can be asked for at any time, also while the audio system does not answer: what may take long
  happens on queues of its own. A client may have 8 requests open, and 64 clients may be connected.
- Any program of the same user may connect; a mach service of a LaunchAgent is only reachable in that user's
  session. The daemon does not check the client's signature (section 10).
- A client that does not read is not waited for: it gets nothing more until it has taken the last message, and
  then the newest state and the highest levels since. While a router runs, the state comes once a second.
- The client library connects again by itself when the daemon comes back, and says so.
- The daemon reads and sends levels only while somebody subscribes to them.

## 13. App

An ordinary app with one main window, for macOS 12 and later, in English. It shows and changes what the daemon
holds, and keeps no settings of its own about the sound. Closing the window or quitting the app does not
affect the sound.

- The window fits a small screen: what the router does now is always at the top, and the rest is in three **tabs**: "Output"
  (the device, binaural or plain stereo, the level meters), "Speakers" (the HRTF and all that belongs to it) and "Operation" (the
  operating mode and the buffer). The menu View has them too, with Command-1 to Command-3. The window opens with
  580 x 660, in which the whole tab "Speakers" can be seen, and can be made as small as 440 x 360, where the tabs scroll.
- **Speaker setup**, at the top of "Output" and only if there is something to say: if Audio MIDI Setup has something else than "7.1 Rear
  Surround" or "5.1 Surround" for Virtual Speakers (11), the app names it, says that apps leave channels out or mix them
  together then, and has a button that sets "7.1 Rear Surround". 5.1 can be a sensible choice (F-147). The hint comes and goes
  as the setup changes, also while the app is open. There is none while the setup is unknown, as with a hidden device. The app never
  sets it without the button.
- **Output**: a list of the devices that can be used. A chosen device that is unplugged stays in the list,
  marked as such. The last entry is "None": nothing is played, and the virtual device is hidden (11).
- **Play as**, in "Output", since it depends on what is connected there: binaural for headphones or plain stereo for
  loudspeakers, each with a sentence. If the router plays something else than was chosen, the app says so here.
- **Speakers** is one box, because all in it belongs to the HRTF at its top: the angles and the room change with it (5.9), and a
  sentence says that each HRTF keeps its own. From top to bottom:
  - the HRTF, as a pop-up menu, and beside it a menu "…" with "Import…" and "Remove…". An imported HRTF gets the name of its
    file, with a number if there is one of that name, and is chosen at once. Removing asks first, and says that the angles and
    the room go too; if it was in use, the shipped one takes its place. The shipped one cannot be removed.
  - the view from above, and beside it the numbers (both below)
  - the amount of room
  - With plain stereo, all of this is dimmed and cannot be used. A line above says why, with a button "Use Binaural".
- Room and angles of another HRTF are shown as soon as it is chosen, also if the
  daemon takes its time. Every change of them names the HRTF whose values were shown when it was made. So a slider that
  has just been moved, or a number that is still being typed, counts for that one, whatever is chosen meanwhile. If the HRTF
  changes while a speaker is dragged, as by the CLI, the drag ends there; the new HRTF keeps its angles.
- **View from above**: the listener in the middle, looking up, and the seven speakers on a circle around them.
  - Dragging a speaker moves its partner on the other side too, in whole degrees. It does not jump to the pointer when it is
    taken hold of, and beyond the end of its range it stays at that end, also if the pointer goes past 0 or 180°.
  - The ranges are drawn on the circle as bands, with gaps where two meet. Those of the pair under the pointer, being dragged,
    or with the keyboard focus are strong, its speakers have the accent color, and its angle is shown in the listener's
    head. Beside the speakers there would be no room for it at 5 and 175°.
  - C stands at 0° and cannot be moved. LFE has no direction: it is a plain square inside the circle, to the left in front of the
    listener. Straight in front would look like a direction.
  - Each speaker glows with the level of its channel, larger and stronger the louder it is, red above 0 dB. That shows where
    the sound is; how loud it is can be read from the meters in "Output".
  - A speaker that was clicked, or reached with the tab key, is moved by the arrow keys, 1° each, **to where the arrow
    points** on the screen: on the left side, the left arrow makes the front angle larger, on the right side smaller. The
    side speakers take only up and down, because left and right would turn around at 90°.
  - Over every speaker that can be moved the pointer is an open hand, and while one is dragged a closed one, wherever the pointer
    is. It belongs to the view and goes with it, also if the tab changes under the pointer.
- **Numbers**: for front, side and rear a field, also with decimals, a stepper of 1°, and the range below. "Reset" sets the
  three angles back to their defaults, and nothing else. It is off while they have them. The reset is one change, and so are
  changes of several pairs that are under way together.
- **Operating mode**: the three modes of 5.6, each with a sentence that says when the output runs, what
  happens to the beginning of a sound, and whom it suits. With `apps`, the list of apps, chosen in the file
  dialog or from the running apps with a Dock icon, and shown with name and icon. With `on-demand` and `apps`, the hold time.
- **Buffer**, in "Operation": the steps of 5.1, "Low latency", "Standard" and "Stable", each with a sentence that says whom it
  suits, and with the whole latency that it gives with the present output, as the router reports it (12); without a number while
  that is not known. "Stable" is for sound that breaks up, as it can at high sample rates on a busy Mac (F-162). A sentence says that a change
  interrupts the sound for a moment. If the buffer is set to a number of frames, by the CLI or an older
  settings file, no step is chosen, and the app shows the number. Choosing a step replaces it; the app cannot set a number itself.
- **State**: what the router does now, rate and latency, the last error in plain words. While the daemon replaces the router,
  as after a change of the buffer, the app goes on showing the old one until the new one is there, for 1.5 s at most. A **level meter
  for each of the 8 channels**, in "Output", so that one can see which speakers an app uses. They show the ring, before volume and
  rendering, from -60 to 0 dB, red above that; they rise at once and fall by 40 dB per second. The glow in "Speakers"
  follows the same values. Levels are asked for only while the window can be seen.
- Changes take effect at once; there is no Apply button. A refused change jumps back and says why, at the top of the box with the
  setting. A tab whose change was refused while another one is shown gets a warning sign. "Use Binaural" belongs to "Play as",
  but its refusal is shown in "Speakers" too, where the button is.
  One change is sent at a time, and of several for one setting (of one HRTF) only the last, so that a slider does
  not leave a queue behind. A change stays visible until the daemon's state has it.
- If the daemon does not answer for 2 s, the app says so and what to do, and connects by itself when the daemon is back.
  A shorter pause, as after a crash, is not shown.
- The daemon's and the router's messages are translated into words that need no knowledge of routers and brokers. What
  the app does not know is shown as it is.
- **Open source licenses**, in a window of its own, opened from the app menu: every file in `LICENSES/`, that is
  `NullAudio.txt`, libmysofa and the HRTF data, each complete and with the name of the part it applies to. The
  project's own `LICENSE` is in the bundle, but not in this list. The texts are read from the bundle, so the window
  works without the daemon. A test compares the bundle with `LICENSES/`.
- **Icon**: that of the driver, from `design/icons/`: compiled from `VirtualSpeakers.icon` for macOS 26 and
  later, `VirtualSpeakers.icns` before.
- Usable with the keyboard and VoiceOver; every control has a label. In the view from above VoiceOver finds one slider for
  each pair, "Angle of the front speakers", with steps of 1° (F-124). The drawings, C and LFE are hidden from it, and
  so are the steppers, which would say the same again; the fields are not.
