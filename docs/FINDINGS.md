# Findings

Facts the design rests on, measured with a throwaway prototype in December 2026 before this
repository existed. Items are numbered so that other documents can cite them; numbers are never
reused. Add new measurements under the next free number, with the environment and date.

Environments:

- **VM**: macOS 27.3, arm64, virtual machine. Its only real output, the virtual sound device,
  also has an input stream and runs on the host's clock.
- **Mac**: an Intel Mac on macOS 12.7.6 with a built-in output (44.1 kHz), HDMI and a USB DAC
  (own crystal, 44.1 kHz and up). None of its outputs has input streams.

"Both" means both environments. Clock, start and rate-change runs played silence: "no glitches"
there means clean counters, not a listening test. Frames are at 48 kHz unless noted. The
prototype's driver was derived from Apple's NullAudio sample; its consumer process is called the
router here.

## Loading, processes and transport

**F-1 Ad-hoc signing is enough to load the driver** (both, SIP on). AMFI logs a complaint and
coreaudiod loads the plug-in anyway. Not tested: unsigned, Developer ID.

**F-2 Restarting coreaudiod.** `launchctl kickstart -k system/com.apple.audio.coreaudiod` is
refused while SIP is on (error 150, VM). `killall -9 coreaudiod` as root works; launchd
relaunches it.

**F-3 The driver runs in its own process** as `_coreaudiod` (uid 202), one process per plug-in.
The host executable's path differs between macOS versions, so identify it by uid, not path.

**F-4 Sandbox of the driver's host.** File writes outside the cache and temporary directories
are denied. Mach lookups are not restricted, even for names missing from
`AudioServerPlugIn_MachServices` (both). The key is the documented contract, so list the name
anyway.

**F-5 Shared memory through a broker works** (both). A root LaunchDaemon allocates the memory
and answers one mach request per client with a memory-entry send right, which the client maps.
After that the data path is a lock-free ring with no messages per IO cycle. launchd starts the
broker on demand.

**F-6 The broker can enforce who attaches** (both). It reads the audit token of the request.
Driver role: only euid `_coreaudiod`. Router role: `SecCodeCopyGuestWithAttributes` with the
audit token, then `SecCodeCheckValidity` against a requirement file owned by root. Other code
was refused with -67050. Without a certificate the requirement pins the build's cdhash, so every
rebuild must be allowed again.

**F-7 One router at a time.** The request carries a send right to a port the router keeps; the
broker frees the slot on its dead-name notification. A restarted router was admitted 12-214 ms
after the old one went away. Being root does not bypass the rule.

**F-8 A restarted broker hands out new memory** that an already attached driver does not use.
The prototype did not solve this; only restarting coreaudiod did.

**F-9 A producer jump beyond the ring must move the write position.** While a client
reconfigures, the HAL skips cycles and the sample time can jump by more than the ring size.
Dropping such a write without moving the position made every later write fail too, until the
sound ended. Marking the hole and playing it as silence fixed it.

## Channels

**F-10 Channel order.** With the preferred layout L R C LFE Ls Rs Rls Rrs, published as channel
descriptions, the HAL remaps client streams by speaker label: MPEG 7.1 (both), WAVE 7.1 and two
5.1 orders (VM) all landed on the right device channels, without leakage. Without a client
layout, channels map 1:1 by index. Stereo and 5.1 are not upmixed; the other channels are
silent.

**F-11 Downmix headroom.** With L/R at 1, C and surrounds at 0.707 and LFE ignored, seven
full-scale channels peak at 3.12. A gain of 0.5 therefore still clips (1.56) in the worst case.

## Clock and latency

**F-12 Drift without slaving.** USB DAC: +40 ppm against the host clock, the ring lost 115
frames/min and would underrun after about 18 min from a 2048-frame fill. Built-in output: no
drift (same crystal). VM: none measurable, so drift can only be tested on real hardware.

**F-13 The HAL follows a slowly changing zero time stamp rate.** Requested offsets of ±200 ppm
moved the ring fill as calculated, without glitches and with a constant seed (VM). Closed loop
on the USB DAC: 30 min with a constant fill, 0 underruns and 0 overruns, no resampler.

**F-14 Rate estimate.** Render time stamps of the USB DAC jitter. End points of a 20 s window
gave ±10 ppm of noise; a least-squares fit over 60 s of one-second samples gave ±1 ppm. An
estimate from a few seconds can be far off (-21 and +454 ppm were seen), so only estimates from
30 s or more are usable.

**F-15 Keep the offset.** The DAC's offset was stable between runs (37.9 and 38.5 ppm). With it
saved per device and applied from the first frame, the latency stayed on target from the start.
With nothing saved, a long sound drifted about 40 frames (0.9 ms) in its first 30 s, once.

**F-16 Fixed latency target.** `2 x IO buffer + safety offset + 256 frames` of margin worked on
both: 1380 frames (28.8 ms, VM) and 1353 frames (28.2 ms, USB DAC), with 512-frame buffers.
Every start on a running output landed exactly on target. The safety offset depends on the rate.

**F-17 Latency precision.** Controlling the latency measured from time stamps (60 s correction
time, 10 s smoothing) held it within about ±20 frames (±0.4 ms) on the USB DAC over 5 min. The
rest is the HAL's own view of the USB clock; a faster loop only chased the noise.

**F-18 Another process cannot read the virtual device's clock** unless it runs IO on it
(`AudioDeviceGetCurrentTime` fails). The driver must publish the origin and rate of its time
line.

**F-19 Clock steps.** The prototype's driver re-anchored every 16384 frames and changed its rate
by at most 2 ppm per period. That hides estimate noise and is fast enough for crystal drift.

## Starting IO

**F-20 `StartIO` must not wait for the router** (VM). On macOS 27.3, starting a built-in or
aggregate output makes the client process query every device, including the virtual one, and
those queries wait while the virtual device's `StartIO` runs. A `StartIO` that waits for the
router's output then ends in its timeout. macOS 12 with USB does not do this. The same handshake
had worked in the VM before a restart, for an unknown reason, and USB or Bluetooth outputs on
newer systems were not tried; the design must not depend on either.

**F-21 A blocked `StartIO` freezes property reads** on that device in every process, although
the HAL itself accepted delays up to 10 s. `IsRunningSomewhere` changes only after it returns.

**F-22 Non-blocking start works.** The driver starts its time line at once and publishes the
ring position and host time of sample 0; the router's render callback places sample 0 exactly
`target` after its presentation time. With the output already running, 18 of 18 starts were on
target with 0 late frames, 272-698 frames to spare on the USB DAC, and start calls of 13-27 ms
(VM).

**F-23 The first IO cycle comes about 10 ms after the start.** The gap before it is silence the
driver pads, not lost audio; do not count it as an underrun.

**F-24 Output start times**, from the start call to the first render callback: virtual device
25-38 ms; built-in output 13 ms, about 125 ms after a long idle; USB DAC 72-77 ms (the call
itself blocks 61-66 ms). Keeping the unit initialized does not make it faster. A stalled
built-in output took 10 s to fail (F-30).

**F-25 Activity signal.** `kAudioDevicePropertyDeviceIsRunningSomewhere` on the virtual device
fires about 12 ms after a client's start call, about 12 ms before the driver's first IO cycle,
and about 11 ms after a stop (both). It also works in a process outside a user session.

**F-26 Starting the output only on demand loses the beginning of a sound.** With the target of
F-16, 673-747 frames (14-16 ms) were skipped on the VM. A slower device loses more; F-24
suggests about 50-100 ms on a USB DAC. A margin covering the slowest start avoids the loss at
the cost of latency (100 ms margin: 123 ms in total, nothing lost, VM), but that start time is
not known in advance.

## Power

**F-27 A running output keeps the Mac awake.** coreaudiod holds `PreventUserIdleSystemSleep` for
as long as any client runs a physical output.

**F-28 `kAudioHardwarePropertySleepingIsAllowed` = 1 removes that** for the setting process
only. An app playing to the virtual device still holds the assertion, as usual (both). The Mac
really went to idle sleep with the router's output running.

**F-29 Sleep and wake.** Stopping the output on `kIOMessageSystemWillSleep` avoids useless
restarts. After `kIOMessageSystemHasPoweredOn` the output ran again within 73 ms, and sounds
started right after the wake were on target with 0 late frames.

**F-30 Outputs can fail silently.** In dark wake no audio device runs IO, yet
`AudioOutputUnitStart` returns success; the built-in output also once timed out this way. A
watchdog on missing render callbacks (3 s) recovers. It must not count while audio is
unavailable: `System Capabilities` of IOPMrootDomain has no audio bit in a dark wake (9, against
15 when awake).

## Device presence and rates

**F-31 The virtual device can be added and removed at run time** by notifying the change of the
plug-in's device list (the prototype also notified its box object). Apps see it like a hot-plug.
If it was the default output, macOS moves the default away on removal and back when it returns
(VM).

**F-32 Object IDs are not stable.** A device that comes back has a new ID, and IDs differ
between processes. Only the UID identifies a device; listeners must be moved to the new ID.

**F-33 Clients do not survive a removal.** A client bound to the removed device keeps getting
render callbacks without an error, and its audio goes nowhere, even after the device returns.

**F-34 Presence follows the configuration, not the hardware.** The broker saves "an output is
configured" and the output's rates, and restores them when it starts. The device was then right
after a restart of broker and coreaudiod, before any router ran, and stayed hidden after
unconfiguring (both).

**F-35 The virtual device can follow the output's nominal rate** through
`RequestDeviceConfigurationChange`: within 106-341 ms (VM) and 952-1169 ms including the DAC's
own 680 ms (Mac). A client setting the rate is served by the router setting the output (184-384
ms, VM).

**F-36 Order of a rate change.** The router must rebuild its output at the new rate and see it
running before it publishes the rate. The other order made the restart 3399-4194 frames late.

**F-37 Rate changes announced while the device is hidden are lost** (Mac). Announce the rates
again after the device appears. (The fix was checked only with rates unchanged while hidden.)

**F-38 A USB DAC may come back at another rate** after a replug (44.1 instead of 48 kHz).

**F-39 Unplug and replug** of the USB DAC were detected at once through the device list. A
queued reset that ran at the next start dropped its first 200 ms; clear state when the event
happens.

**F-42 Starts after a rate change have less time to spare**: 13-675 frames on the USB DAC,
87-603 on the VM, all still on target. At the low end the 256-frame margin is nearly used up.

**F-43 The VM's output sometimes nearly stops after a rate change** (1-2 callbacks/s for up to
about 6 s), which makes starts late. This is the virtual sound device, not the design. A
watchdog on missing callbacks does not notice it. See F-97.

## Shared memory ordering

**F-44 Large blocks hide a missing fence** (M0, December 2026, VM, arm64). With 512-frame
blocks, a two-thread stress test passed with 55000 mid-copy races per second even without the
ring's fences. Blocks of a single frame, and records rewritten without pause, show most of them.
Wrong results in 4 s of about 180 million frames or 700 million records, one run each:

| Taken out | Ring | Record |
|---|---|---|
| nothing | 0 | 0 |
| writer's release fence | 13 | 0, not found |
| writer's final release store | 17645 | 0, not found |
| reader's first acquire load | 1 | 596 |
| reader's acquire fence | 49197 | 1948784 |

The rare ones may be missed by a single run, and the two not found rest on reasoning alone. On
x86_64 (Mac), where only the compiler can reorder, the intact ring had no wrong frame either.

## Broker

Measured in M1, December 2026, on both machines.

**F-45 A monitor's mapping is read-only.** A write through it raises SIGBUS. `mach_vm_protect` and
`mprotect` to writable fail, and so does a mapping of the read-only entry with write access, now or
as its maximum. A private copy (`VM_PROT_COPY`) can be written, but does not reach the shared
memory.

**F-46 launchd counts `ThrottleInterval` from the job's last start.** Time from the broker's death
(SIGKILL) to a client's next grant, one run each:

| The broker had run for | default (10 s) | `ThrottleInterval` 1 |
|---|---|---|
| about 0.2-0.3 s | 10.0 s | 1.01 s |
| about 3 s | not measured | 0.01 s |
| about 12 s (6 s in the right column) | 0.01 s | 0.01 s |

A request sent meanwhile waits in the service port and is answered once the broker runs.

**F-47 Notifications can be forwarded without waiting.** The broker sends with a timeout of 0. Of
1000 notifications to a client that read nothing meanwhile, 5 were kept (the default queue length)
and the rest dropped, while the broker went on answering others (VM, unprivileged test broker).

**F-48 A process can watch a port's death only once.** `mach_port_request_notification` keeps one
request per port name, and all send rights to a port share one name, so a second request takes the
first one's place. On macOS 12 the call also failed with `KERN_INVALID_CAPABILITY` when the
earlier request's notification port was already gone; macOS 27 did not show this. With a liveness
port for each attach, two attachments of one process both hear of the broker's death.

**F-49 A client can make its code check wait for ever.** With a named pipe in place of its own
executable inside an app bundle, `SecCodeCopyGuestWithAttributes` blocks in `open`. This hung a
broker that did the check on its only thread. With the check in a process of its own, a router
attached in 16 ms while three such clients waited (VM, unprivileged test broker).

## The real driver

Measured in M2 on 2026-12-26 with the driver of this repository and `vspk-testclient` as the
router (`tests/driver-live.sh`), on both unless noted.

**F-50 The driver's attach works from the plug-in host's sandbox.** The broker grants the driver's
role to coreaudiod's driver process, and mapping the memory entry there works. After a restart
of coreaudiod the check saw it attached within 139 ms (VM) and 167 ms (Mac). When the
broker is killed (SIGKILL) during a sound, clients were attached again after 8-14 ms, and the next
sound reached the new memory; coreaudiod and the driver's process went on.

**F-51 macOS restores the rate of a returning device.** 30-90 ms after the device appears,
coreaudiod itself sets the nominal rate the device had when it was last seen, even though the
device now publishes another one. Passed on to the router it would switch the physical output to an
old rate. The request's client is coreaudiod's own process, which runs as the user the driver's
process runs as; a request from an app carries the app's process. The driver ignores the former.

**F-52 Configuration changes during IO.** After `RequestDeviceConfigurationChange` the HAL stops IO,
performs the change after 3 ms (VM) or 5-7 ms (Mac), and starts IO again about 15-20 ms after that.
This also happens when only the latency changes, so a router should publish its latency before a
sound rather than during one.

**F-53 Presence needs no box object.** Announcing the plug-in's device list is enough: the device
came and went, also during a sound, and rates changed while it was hidden were right after it
appeared. (F-31 and F-37 had been measured with a box object and with unchanged rates.) On the Mac,
clients saw the device up to about 75 ms after the router's notification and lost it within 10 ms.
When the device is removed during a sound, `StopIO` still comes, 1 ms (Mac) to 24 ms (VM) later.

**F-54 Volume and mute survive in the plug-in host's storage.** They were kept across `killall -9
coreaudiod` 1.5 s after the change (the driver saves after 200 ms). macOS keeps them in its own
settings, `/Library/Preferences/Audio/com.apple.audio.SystemSettings.plist`; uninstalling the
driver does not remove the entry there.

**F-55 The HAL's sample times follow the driver's time line.** In every sound of the regular
checks, sample time and host time of the blocks agreed within 1 frame, with the origin of each
start at 0, no gaps and no dropped frames, including with a clock request of 10-30 ppm. One
exception (VM): while garbage in the memory changed the configuration about every 50 ms, one start
delivered blocks up to 216 frames off and then 257 frames off. The driver measured the origin
again and wrote 257 frames of silence, as intended.

**F-56 Garbage in the memory does not crash the driver.** 8 s of random and extreme values during
sounds (about 1700 rounds) left coreaudiod and the driver's process running. The broker does not
repair its own block: after that test it has to be restarted.

**F-57 Every channel lands in its ring channel**, within the 0.1 dB the test allows: 1-8 channels
without a layout (mono plays on L and R), stereo, 5.1 as L R C LFE Ls Rs and C L R Ls Rs LFE, 7.1 as
L R C LFE Ls Rs Rls Rrs and with the two surround pairs swapped. This extends F-10 to the Mac.

## Router library, simulated

From M3a, December 2026: the library against a simulated driver (2 ppm slew, F-19) and output, in
virtual time. The tests in `router/tests` repeat these runs. Nothing here was measured on a device.

**F-70 An unknown offset costs up to about 1 ms, once.** Output at +38 ppm, 48 kHz, nothing saved,
sound from the moment the output starts: the latency moves 46-51 frames (0.97-1.06 ms) from the
target within about 35 s and is back within 0.4 ms after 90 s. This agrees with F-15. It is gone if
the output has run for 30 s before the first sound, as in `always` mode, or if an offset is saved:
then the largest deviation was 0.07 ms in 30 min.

**F-71 Jitter at the placement stays in the latency.** The correction takes a minute to remove an
error of the placement. Placed by a single time stamp with a jitter of +-30 frames, a sound may start
up to 30 frames off; with the time stamps smoothed over 1 s, 200 starts were at most 3.8 frames off.

**F-72 The compiler can check the realtime rules.** With Apple clang 21, `-Wfunction-effects`
reports every call from a function marked `[[clang::nonblocking]]` to one that may block or allocate.
It accepts the functions of the protocol header. The runtime check (`-fsanitize=realtime`) could
not be linked: its library is missing from the toolchain in use.

## Router, live

From M3b, December 2026: the router built from this repository, `always` mode, 512 frames per
buffer, margin 256. `tests/router-live.sh` repeats these runs, except F-73's long recording.

**F-73 A USB DAC's time stamps wander.** (Mac, 44.1 kHz, 100 s of render callbacks.) Around a
straight line (+36.0 ppm) the HAL's time stamps follow a sawtooth of about +-14 frames (at most
18.3, rms 8.1) with a period of about 4 s. A mean over 1 s is up to 14.6 frames off, so the 1 s of
F-71 does not help: a sound was placed up to 8.3 frames off the line in a replay of the recording,
3.0 with 5 s and 2.0 with 10 s, provided the output's rate is known. With the nominal rate instead,
a 10 s average lags behind the drift, and starts were about 10 frames early. The router therefore
smooths over 10 s once it knows the rate and over 1 s before that. The latency it reports wanders
with the time stamps, although the sound itself does not.

**F-74 On macOS 27.3 every restart of coreaudiod doubles the work of the next one** (VM). At each
restart AirPlayXPCHelper registers its driver again once for every registration it has made before:
the log counts 1, 2, 4, 8 ... 2048, 4096 lines "Registering remote driver" in thirteen coreaudiod
processes after one boot. 1024 took 4 s, 2048 took 25 s and 4096 about 2 min; after that coreaudiod
kept a core busy for more than 20 min. At first every audio client hung and the load rose to 50;
later each client spent 21 s of processor time before its first answer. A freeze of the VM
during repeated deployments probably had the same cause. The count starts again when
AirPlayXPCHelper does, that is with a reboot.

**F-75 Starts are on target.** Two runs of 20 sounds on each machine, the output running and its rate
measured. No frame was late, lost, missed or skipped.

| | VM, 48 kHz | Mac, USB DAC, 44.1 kHz |
|---|---|---|
| Target / reported latency | 1380 / 1380 frames | 1349 / 1417 frames |
| Off target | -0.5 to +0.5 frames | -14.2 to +11.6 frames, the wander of F-73 |
| Mean | -0.0 and +0.1 | +1.1 and -0.9 |
| Frames to spare | 275-676 and 277-758 | 286-765 and 390-752 |

After rate changes there had been as little as 13 frames to spare (F-42).

**F-76 The latency holds for 5 min.** One-second means over 305 s: on the drifting output (Mac, +34.8 to
+37.7 ppm) within -12.2 and +11.6 frames of the target (0.28 ms), mean -0.2, correction -4.4 to +0.9
ppm; on the VM within 0.2 frames. No frame late or lost, no restart.

**F-77 A killed broker costs well under a second** (both, during a sound). On the Mac the router was
attached again and its output ran 24 ms after it noticed; the sound went on by itself, with the
frames skipped that had come late (935 and 1274; VM 1469 and 1601). The latency of the next sound
was at most 28.7 frames (0.65 ms) off on the Mac, 0.5 on the VM.

**F-78 The router does not keep the Mac awake** (both). With sleep allowed (F-28), the system lists no
sleep assertion made for the router while its output runs.

**F-79 The control loop once stood still for 30 s** (VM, unexplained). In the first run after a reboot
the router's first status came 30.3 s after its start instead of 1 s. The output went on without a
gap, but the measurement of its rate began that much later. 30 s is also how long a client waits for
coreaudiod before it gives up (seen during F-74), so probably one HAL call got no answer. It did not
happen in 39 more starts, with a new broker, a new coreaudiod and other clients at the same time.
`tests/router-checks.sh` takes a sample of the router if it happens again.

## Recovery

From M4, December 2026.

**F-80 Restarting AirPlayXPCHelper ends the doubling of F-74** (VM). After a boot coreaudiod logged
1, 2 and 4 registrations at its first three starts. Then only the helper was killed: the new one
registered once with the running coreaudiod, and twice with the next one instead of 8 times.
`devctl` therefore restarts both together.

**F-81 A USB output tells about its new latency before its new rate** (test Mac). In 7 of 10 rate
changes while idle the router first saw another timing, and found the new rate only when it opened
the output again. Each change led to one rebuild, not two. The router names what it finds then.

**F-82 Rate changes interrupt the output for 0.04-0.13 s** on the USB DAC (44.1 and 48 kHz) and
0.02-0.06 s on the VM (48 and 96 kHz), from the stop of the old output to the first callback of the new
one, 14 changes each. Frames to spare at the first sound after a change while idle, from two
or three runs with 5 per rate:

| | USB DAC | VM |
|---|---|---|
| to 44.1 kHz | 266-742 | |
| to 48 kHz | 279-759 | 374-672 |
| to 96 kHz | | 319-767 |

The 13 frames of F-42 did not come again. The VM's output slowed down once as in F-43, to 23 and 47
callbacks/s for two seconds.

**F-83 Recovery**, from the end of the cause until the router's output plays:

| Cause | Test Mac | VM |
|---|---|---|
| Output returns (aggregate), same or other rate, also after the broker had died meanwhile | 0.1 s | 0.1 s |
| USB DAC unplugged during a sound and plugged in again | 0.1 s | |
| coreaudiod killed | 1.8 s | 1.4 s |
| coreaudiod does not answer for 9 s | 0.1 s | 0.2 s |
| Broker killed | 0.1 s | 0.1 s |
| Broker of the right version returns | 1.0 s | 0.9 s |
| Dark wake, then awake | 1.0 s | |
| 76 s of real sleep during a sound, from the end of the wake (F-85) | 0.6 s | |

**F-84 A coreaudiod that does not answer no longer stops the control loop** (both, stopped for 9 s
with `devctl pause-audio`). Status and clock request came every second throughout, the error after
5 s. One call was waiting on the audio queue all the time, as in F-79.

**F-85 The system itself may take more than 5 s to wake up** (test Mac). The power log's `WakeTime` was 1-2 s
as a rule and 6.2 s once. The notification that the system has powered on comes 0.5 s after that, and the
router's output plays 0.1 s after the notification. Corrected in M6: this said 0-3 s for the notification, because the
test counted the time it took to read the power log. In the system log of three sleeps the router opened its
output 5-7 ms after the notification and 1.6 s after the kernel woke up.

**F-86 The VM's output skips a cycle now and then.** In 2 of 6 runs of the router's checks 580 and 1072
frames were missed at once, with no frame late or lost. The system logged "skipping cycle due to
overload" both times. In the second case a client of the virtual device in another process skipped in
the same millisecond, so the whole machine had paused; for the first only the router's own entry was
found. A bare client of the same output saw no skip in 5 min alone and in 7 min beside the router.
None occurred on the test Mac.

## Operating modes

Measured on 2026-12-27.

**F-87 Watching apps works in a LaunchAgent, but only with a main run loop** (both; a normal app, one with
`LSUIElement` and one with `LSBackgroundOnly`). KVO on `NSWorkspace.runningApplications` reported
the start and the end of all three. The notifications `NSWorkspaceDidLaunchApplication` and
`DidTerminateApplication` came for the normal app only. Without a running main run loop neither KVO nor
reading the property again showed any change. The first read, on a background thread, took
3.5-5.2 ms.

**F-88 What a sound loses when it has to start the output** (`tests/modes-live.sh`, silent sounds, 512-frame
buffers). Milliseconds skipped, by how long the output had been off:

| Output | 3-21 s | 31-61 s | 5 min | First start of the router |
|---|---|---|---|---|
| Built-in (Mac, 44.1 kHz) | 4-5 | 110-116 | 117 | 125 |
| HDMI (Mac, 48 kHz) | 5-6 | 4-5 | 12 | 12 |
| USB DAC (Mac, 44.1 kHz) | 65-70 | 65-68 | 65 | 73 |
| Virtual sound device (VM, 48 kHz) | 6 | 6 | 14 | 14 |

One or two starts per output for each time; `--pauses` were 2 to 300 s, and the output had been off for about
1 s longer. Ten more starts in a row lost 64-76 ms on the USB DAC (mean 66) and 6-12 ms on the VM. The built-in
output seems to switch something off after 20-30 s, as in F-24. A USB DAC that had stopped only 0.25 s
before lost 2-3 ms. Every one of these sounds was within 1 frame of the target. `always` and
`on-demand` publish the same latency (compared on the USB DAC, 1417 frames, and the VM, 1380). Within the hold time, and in
`apps` while a listed app ran, nothing was lost. In runs too short to measure the output's rate, a sound on the
running USB DAC was up to 26.8 frames off, the wander of F-73 counted twice.

**F-89 An HDMI output does not start while its display sleeps** (Mac, `on-demand`). The device stays in the
list with its rates, but the start did not get through: once the call came back after 12 s without
the output having run, and once it went on 6 s later, when the display was on again. Sounds of 1.6 s were
lost altogether. The router reported after 5 s that the audio system does not answer, was idle again
after the call, and the next sounds with the display on played as usual. Tests on such an output have to
keep the display on (`caffeinate -d`). What an output does that already runs when its display goes to
sleep was not measured.

**F-90 The Mac falls asleep by itself in every mode** (test Mac, idle sleep after 1 min, USB DAC, router
running; `apps` with a listed app running). The power log says "Entering Sleep state due to 'Idle Sleep'" each
time. The Mac slept 75, 8 and 76 s in `always`, `on-demand` and `apps`; the short one was ended by the USB
controller, not by the scheduled wake. The router stopped its output before the sleep, and afterwards was
running, idle and running again. The next sound was complete in `always` and `apps` (-14.8 and +4.7
frames off target) and lost 75 ms in `on-demand` (+0.8 frames). A second run in M6 gave the same, again with 75, 8
and 75 s. The USB controller (XHC1) also ended a sleep after 8 s in `always`, and one after the build had been
uninstalled, so the router is not needed for it. Why it hit `on-demand` both times is not known.

**Decision (2026-12-27): no separate device for system sounds, and `on-demand` is the default mode.**

- The losses of F-88 depend on the output, so four outputs without a problem prove nothing about
  others. The device is dropped because system sounds are not important enough for it (R-9), not because
  the loss is known to be small everywhere.
- What is lost is the attack, and as much of a short alert as of music. 4-14 ms is unlikely to be
  noticed. 65-125 ms is a noticeable part of an alert, and a click or key sound may vanish altogether. This is
  an estimate, not a listening test.
- Only the first sound after the hold time is affected. Because some outputs may lose too much, `always`
  and `apps` remain: `always` loses nothing and lets the Mac sleep (F-78, F-90), and `apps` protects the
  apps that matter. A longer hold time also helps.
- macOS can play alerts on another device than everything else (Sound settings, "Play sound
  effects through"). With the physical output chosen there, the router is not involved. It does not cover
  apps that play their notification sounds as ordinary audio, and it was not measured here.

## Acceptance

From M6, December 2026.

**F-91 The IO buffer size belongs to a process** (both). A process that set 128 frames on an output saw them
at once, while another went on seeing 512. So neither apps nor Audio MIDI Setup change the router's buffer,
and trying other sizes needs an option of the router. The range was 14-4096 frames on the USB DAC and the built-in
output (Mac) and 15-4096 on the virtual sound device (VM).

**F-92 What a review of the whole router and driver found**, by reading and simulation. Fixed:

- The smoothed line of the output's time stamps was kept in whole ticks. What was rounded off at every
  callback added up until the smoothing took back as much: with 24 MHz ticks (Apple silicon), a rate that is
  not a whole number of ticks per callback, and a calculation of the same steps, 0.9 frames at 48 kHz and 512
  frames, 7.5 at 64 frames, 15 at 192 kHz and 512. Starts were off by that much. The earlier measurements could not
  show it: the VM's output has no offset, and the Mac's ticks are 1 ns.
- The end of a sound was cut off, without being counted, when the next one began before it had been played,
  that is within the latency of about 28 ms. This includes every restart of IO by the HAL (F-52).
- An output that takes more than 3 s to start and shows another latency once it is open was rebuilt for ever.
- After a rebuild of the output, a time line left by a driver that had crashed could count for a moment.
- Small ones: a report that could not be read reset the clock correction; the last event of a run had the
  time 0; `--check` passed when a rate change had ended the recording or the output began late.

Not fixed, because rare, harmless or unproven: a broker that answers late can hold up the router's loop for some
seconds; a listener that could not be added is not tried again (the look once a second stands in for it); a
client's rate request made in the moment in which a router attaches is lost; if a future macOS passes process ID 0
when it restores a rate (F-51), the driver would take that for an app's request; a mono output probably plays the left
channel only.

**F-93 The first long sound on an output that was never measured misses the ±1 ms** (Mac, USB DAC at +35 ppm,
44.1 kHz, `on-demand`). It drifted by about 40 frames until its rate was known, and with the wander of
the time stamps (F-73) one second read -51.4 frames, 1.17 ms. F-70 had it in simulation. In
`on-demand` nothing runs the output before that sound, so everybody with such a DAC gets this once per
device and rate; `always` measures the rate in 30 s without a sound. No frame was late or lost, and a drift
over half a minute cannot be heard. All later sounds start with the saved rate.

**F-94 Load and other buffer sizes leave the margin of 256 frames sufficient** (`tests/endurance-live.sh`, both).
The first number is the fewest frames to spare when a sound began on a running output (24 sounds), the
second the fewest frames written ahead of what a callback needed, in three sounds of 12 s without and three with load (2
busy threads on the VM, 4 on the Mac; both have 4 processors). Nothing was late, lost, missed or skipped, and
no second was more than 0.38 ms off the target.

| Buffer | VM, the router's | Mac, the router's | VM, the app's | Mac, the app's |
|---|---|---|---|---|
| 64 | 256, 652 | 261, 736 | 295, 289 | 262, 287 |
| 128 | 259, 656 | 263, 721 | 262, 325 | 306, 359 |
| 256 | 261, 648 | 254, 836 | 271, 459 | 278, 506 |
| 1024 | 258, 719 | 363, 774 | 289, 1207 | 329, 1264 |
| 2048 | 277, 808 | 379, 902 | 266, 2301 | 263, 2265 |

The other side had 512 frames each time. The first number is the margin and what the rounding of the start to
buffers adds; 254 is the wander of the time stamps. The second is what a delay may use up: at the least 287 frames, 6.5 ms, with an app that has a small
buffer. With 512 frames on both sides, three sounds of 120 s each under 2 and 4 busy threads on the VM and 4 and 8 on
the Mac had at the least 952 and 717 frames, and the recorded tone had no break. The default margin stays.

Of the first 120 of these starts on the USB DAC, the furthest were -15.9 and +13.5 frames off, and the mean 0.6.

**F-95 Many starts in `on-demand`** (both, USB DAC on the Mac; the output off before each sound, its rate
measured). 20 sounds each:

| | Skipped | Off the target |
|---|---|---|
| VM | 5.9-13.9 ms, mean 7.0 | -0.4 to +0.4 frames |
| VM, 4 busy threads | 7.4-12.6 ms, mean 8.9 | -0.5 to +0.5 |
| Mac | 64.1-77.1 ms, mean 66.1 | -0.3 to +1.3 |
| Mac, 8 busy threads | 69.5-82.0 ms, mean 73.1 | -0.4 to +1.5 |

No frame was late, lost or missed. Load lengthens the start by 2 and 7 ms.

**F-96 An HDMI output that already runs goes on when its display goes to sleep** (Mac, 48 kHz, `always` and
`on-demand`). It kept its state, was not rebuilt, and the latency stayed within 0.3 ms. While
the display slept, coreaudiod skipped cycles, about 1500 of 48000 frames each second, evenly spread; this ended
a few seconds after the display was on again. The router counted them as missed. The next sound was as
usual. An output that is off does not start in that state (F-89).

**F-97 The stall of F-43 lasts until the output is opened anew** (VM, December 2026). It had been taken to pass after 6 s.
The acceptance run found the output at 2 callbacks a second for 25 s after a change to 96 kHz, until the
next change. In 70 changes it occurred 4 times, each time to 96 kHz. Left alone, the output was at 0-28 % of its callbacks 30 s later (2
of 2); opened anew, it was at 100 % at once (2 of 2). The watchdog did not see it because callbacks still came. Now
the router also restarts an output that plays less than half of its rate (SPEC 5.1): in 80 changes it did so
3 times, and no stall remained when it was looked at 5.5 s after the change.

**F-98 In 30 min the VM's output misses frames, with and without the router** (VM, December 2026). One sound of 30 min, twice:

| | Late | Lost | Missed | Off the target |
|---|---|---|---|---|
| Run 1, in the acceptance run | 788 | 0 | 17680, at 23 moments | at the most 0.3 frames |
| Run 2 | 0 | 0 | 788, at one moment | 0.4 |

At each of the 24 moments the system log has "skipping cycle due to overload" for the router's process. In 16 of the 23, and in run
2, the client of the virtual device skipped in the same millisecond, though it is another process on another
device. In run 2 a third program, a bare client of the same output that has nothing to do with this project, skipped
in that millisecond, too, so there the whole machine had paused. For the other 7 moments of run 1 only the router's own entries
exist, so that the machine was the cause is likely but not shown. Without the router, the bare client missed 960
frames once in 30 min, together with a player on another device. The frames of run 1 were late when the client's skip
used up more than the margin. The short checks
of the router failed on the VM once in four runs for the same reason: router and client skipped in the same millisecond.
Nothing like it occurred on the Mac.

**F-99 The targets of SPEC 9 at the end of Phase 1.** Mac: USB DAC at 44.1 kHz with a drift of about 38 ppm.

| Target | Mac | VM |
|---|---|---|
| No late, lost or skipped frame at starts, output running | met: 0 in 20 starts | met: 0 in 20 starts |
| The same during 30 min | met: 0, also no missed frame and no restart, in two runs; every second within 0.35 ms | **not met** in run 1 of F-98 (788 late), met in run 2; frames missed in both |
| Latency at a start ±2 frames, or ± the wander of 20 | met: -12.6 to +12.1 | met: -0.5 to +0.5 |
| ±5 frames in the mean of many starts, USB | met: +1.5, +1.0 (20 each) | |
| Latency during a sound within ±1 ms | met: 0.38 ms at worst, also under load and with other buffers; **not met** in the first long sound on an output that was never measured: 1.17 ms (F-93) | met: 0.01 ms |
| Same latency in all modes | met | met |
| Idle sleep not prevented in any mode | met in all three (F-90) | cannot be tested |
| Recovery within 5 s, without user action | met: at most 1.7 s; 0.5 s after a real sleep | met since F-97; before that a stalled output did not recover |

Decision (28 December 2026): the two misses are accepted and the targets stay as they are. The VM's numbers are for
information only, since it is known to behave oddly; a newer real Mac still has to be tested.

**F-100 Listening check** (Mac, USB DAC, the user, 28 December 2026). In the mode `on-demand` the user reported no problem
with: starts, stops and changes of track in ordinary apps; sounds in quick succession (alert sounds); volume and
mute; files with 6 and 8 channels in QuickTime Player, where a voice names each channel; the speaker setup in Audio MIDI
Setup; rate changes during a sound. Left and right were correct. Front and back cannot be told apart, as expected from a
plain downmix. In the 12 minutes of this part the router counted no late and no lost frame, and followed 5 rate changes.

**F-101 A very short sound that has to start the output is lost as a whole** (same check). In `apps`, with no listed
app running, which is the same as `on-demand`, the first alert sound after a pause could not be heard at all. The
router had skipped 69 to 71 ms at such starts, as in F-88. Then the system's sound "Tink", which has 90 % of its
energy in the first 19 ms and nothing audible after 70 ms, was played six times, each 16 s after the last:

| Mode | Silence before the sound | Heard |
|---|---|---|
| `always` | none | yes |
| `on-demand` | none | **no** |
| `on-demand` | 50, 100, 200, 400 ms | yes, all four |

So the DAC itself adds no noticeable loss to what the router counts. Other system sounds last longer and lose
only their beginning: 11 of the 14 have more than 30 % of their energy after 70 ms.

Decision (28 December 2026): `on-demand` stays the default. The device is meant for music and video, where system sounds
are rather unwanted, and `apps` is there for whoever needs the beginning.

**F-102 Unplugging the output** (Mac, USB DAC, by hand). The router waited and the virtual device stayed. After the DAC was
plugged in again the router played at once, at the same rate, and the next sound was within 0.22 ms of the target, with no late or
lost frame.

## Screen Sharing

**F-103 The test Mac's screen can be watched and operated from the VM through Screen Sharing** (28 December
2026; the VM's Screen Sharing app, driven in the background by an agent's computer-use tools; the Mac on macOS
12.7.6).

- The picture is sharp enough to read small text. Clicks and menus work. The first click on a window that is
  not in front only brings it to the front.
- Text sent as a whole arrives as a row of "a": probably because the tool posts it with key code 0
  and Screen Sharing passes on key codes only. Single key presses arrive correctly.
- `screensharingd` holds `PreventSystemSleep` and `UserIsActive` while somebody is connected. After the window
  was closed the first was released within 20 s, the second 15 s after the first. So a connection prevents
  sleep, and has to be closed before a sleep test.
- Screen Sharing that is only turned on does not prevent sleep: 10 min after the visit the display went off, and
  31 s later the Mac entered sleep "due to 'Idle Sleep'".
- `screencapture` over ssh is no substitute. It exits with 0, but the picture shows the wallpaper and the menu
  bar without any window, because the ssh session has no permission to record the screen. It also
  opens a dialog on the Mac that asks for this permission for `sshd-keygen-wrapper`, that is, for everything that comes over ssh.

## Binaural rendering

**F-104 Data and code that may be shipped** (read on the publishers' pages, 28 December 2026; the license
texts themselves have to be checked when the files are added).

| Item | License | Content |
|---|---|---|
| SADIE II database, University of York ([Zenodo 12092466](https://zenodo.org/records/12092466)) | Apache 2.0; the dataset has to be referenced | HRIRs of two dummy heads (D1 KU100, D2 KEMAR) and 18 people, SOFA and WAV at 44.1, 48 and 96 kHz; room responses (BRIR) on a 50-point grid |
| TH Köln KU100 far-field HRIRs ([Zenodo 3928297](https://zenodo.org/records/3928297)) | CC BY 3.0 | One dummy head; headphone compensation filters |
| TH Köln room responses, as listed by sofacoustics.org | none stated there | Not to be shipped on that basis |
| [libmysofa](https://github.com/hoene/libmysofa) | BSD 3-clause; contains a k-d tree and a resampler by others, whose licenses have to be checked | Reads SOFA from a file or from memory; needs zlib, which macOS has |

libmysofa has had vulnerabilities (CVE-2020-6860, "smaller security bug fixes" in 1.2), and its latest
release, 1.3.5, hardens the parser against malformed input. SOFA files are HDF5 files, a complex format.

**F-105 The licenses as delivered agree with F-104.** libmysofa 1.3.5: BSD 3-clause for the library, for the
k-d tree (John Tsiombikas) and for the resampler (from Speex: Jean-Marc Valin and Thorvald Natvig; two headers
name the Xiph.Org Foundation); one header is in the public domain. The k-d tree and the resampler are not
compiled. SADIE II 2-2: the Apache License 2.0 as a file of its own, with no copyright notice filled in.

**F-106 Of the sandboxes for `sandbox_init`, only a profile given as text works on macOS 27.3.** The named
profiles (`pure-computation`, `no-write`, `no-internet`) get the calling process killed with SIGKILL;
`kSBXProfilePureComputation` is gone from the SDK. `(version 1)(deny default)` works: descriptors that are
already open stay usable, `open` fails.

**F-107 libmysofa 1.3.5 still has memory errors on damaged files.** 3000 files, made by damaging eight real SOFA
files at random, went through the import. Without sanitizers 396 were accepted, the others refused, and
nothing crashed. With AddressSanitizer the import process ended three times with a memory error inside the
library; the program that had started it was never affected. The eight are from the library's test files. As
they are, the HRIRs from CIPIC, LISTEN, MIT (KEMAR), TH Köln and ARI (`hrtf_c_nh898`) are accepted, like the HRIRs
and room responses of SADIE II; `fail-issue-72`, `-77` and `-79` are refused with a message.

**F-108 The responses of SADIE II** (subjects D1 and D2, 48 kHz).

- They ring before the sound, at about a tenth of the peak for up to 0.4 ms. On the horizontal plane, the
  sample in which the louder ear first reaches a tenth of the peak varies irregularly between 72 and 98 from
  direction to direction. That in which it first reaches half of it lies between 89 at the side and 101 in
  front, as the way around the head demands; only within 15° of straight behind up to 110. Taking the tenth as
  the arrival made the rendering up to 0.5 ms later than declared.
- The room responses have 50 directions. Their 0.3 s are 14,400 samples; zeros follow.
- The room, taken from 3 ms after the direct sound, has 7.6 to 14.5 dB less energy than the direct sound of the
  speakers' directions, both ears together. At the default amount of 0.5 that is 13.7 to 20.5 dB; the
  synthetic room with its default settings has 11 to 14 dB less.
- With the synthetic room and all eight channels at full scale with the worst possible signs, the output could
  reach +28 dB; with the measured one +26 dB, without a room +21 dB (level as the downmix at a gain of
  0.5). Real signals stay far below: an 8-channel test file peaked at -13 to -19 dB (see F-118).

**F-109 Time of a render callback of the convolver** (`vspk-convolver-bench`: 8 channels, responses of 0.3 s,
512 frames per callback at the pace of an output, realtime scheduling, 9 s per rate, two runs). Processor time
in percent of the buffer's duration, mean and 99.9th percentile:

| Rate | Block | Mac, mean | Mac, 99.9 % | VM, mean | VM, 99.9 % |
|---|---|---|---|---|---|
| 44.1 kHz | 256 | 5.0 | 6.0-7.5 | 7 | 13-15 |
| 48 kHz | 256 | 5.7 | 14.3-14.6 | 8 | 15-17 |
| 88.2 kHz | 512 | 15 | 17-26 | 20 | 33-36 |
| 96 kHz | 512 | 17 | 20-21 | 22 | 37-43 |
| 176.4 kHz | 1024 | 37 | 44 | 44 | 88 |
| 192 kHz | 1024 | 41-42 | 49-56 | 45 | 96-97 |

- In these runs no callback took longer than its buffer, but on the VM the slowest ones at 192 kHz come close.
- The convolver itself is not the reason for that: called without pauses, the same code on the VM needs 2 % at
  44.1 kHz and 18 % at 192 kHz (Mac: 3 and 40 %), with a 99.9th percentile of 25 % (Mac 45 %). Between
  callbacks the processor slows down and forgets, and the VM shares its processors with the host.
- Block size, Mac: at 192 kHz, 256 frames take 96 % in the mean, 512 take 45 %, 1024 take 41 % and spread
  less. At 96 kHz, 256 take 21 %, 512 take 17 %, 1024 take 19 %.
- Without realtime scheduling the means are the same, but the 99.9th percentile was up to twice as high (Mac).
- The tests of `dsp/` pass on macOS 12 on the Mac too, including the sandbox of F-106.
- Above 96 kHz F-128 replaced the blocks.

**F-128 Missed frames at 176.4 and 192 kHz, and blocks of several sizes above 96 kHz** (M11). On the Mac, with binaural
rendering in the installed daemon, the output skipped IO cycles at 192 kHz: three single ones in 2 min with buffers of 512 frames, and
53,841 frames in 1 min with 1024 frames and 4 busy threads, as single cycles or a few together in nearly every second. At 176.4 kHz it was 1640 in 12 s
under load. With the downmix none were missed at 192 kHz, neither in 2 min nor in 1 min under load. Up to 96 kHz none were either.

Then a daemon that recorded every render callback, each case 3 times for 60 s, in changing order, with one block of 1024
as until then ("before") and with several ("after"). At 192 kHz a buffer of 512 frames lasts 2667 us, and one of 1024 lasts 5333:

| Buffer | Busy threads | Before: mean, longest (us) | Skipped cycles in the 3 runs | After: mean, longest (us) | Skipped |
|---|---|---|---|---|---|
| 512 | 0 | 1074-1122, 2297 | 0, 0, 0 | 379-462, 1211 | 0, 0, 0 |
| 512 | 4 | 1534-1645, 2720 | 3, 1, 0 | 725-765, 1584 | 0, 0, 0 |
| 1024 | 0 | 2156-2172, 3219 | 0, 0, 0 | 786-809, 2029 | 0, 0, 0 |
| 1024 | 4 | 3089-3551, 5293 | 0, 1, 0 | 1367-1905, 3321 | 0, 0, 0 |

- Before every skipped cycle the callback had taken 2528 to 2720 us, or 5293, of processor time: about the whole buffer. Its elapsed time was the same,
  so it was not held up but computed. The thread had its realtime priority (97) all the time, and the system reported no limit of the
  processor's speed.
- So the same work takes up to 2.5 times as long as in the mean without load. The two processors of this Mac run two threads each, which share it, and the
  clock changes. The screen saver makes it worse; in the benchmark it doubled the time at every rate. Nobody knew whether it had run in the
  first measurement.

One block size does not suit both ends of the responses: with small blocks the end is expensive, with large ones the start, which is
applied without FFTs. Above 96 kHz there are now blocks of 256 frames, of 1024 from sample 2048 on, and of 4096 from sample 8192 on. Processor time as in
F-109, in percent of the buffer's duration, before and after:

| Rate | Mac, mean | Mac, 99.9 % | VM, mean | VM, 99.9 % |
|---|---|---|---|---|
| 176.4 kHz | 36.7, 14.7 | 44, 18-19 | 46, 20 | 72-78, 42-47 |
| 192 kHz | 41.4, 16.4 | 45, 20-21 | 48-49, 21-22 | 79-80, 48-49 |

Not everything is solved. The installed daemon with the new blocks, 35 s per run, buffers of 512 and 1024 frames, 176.4 and 192 kHz (Mac):

| | Runs with missed frames |
|---|---|
| Without the screen saver, 0 or 4 busy threads | 0 of 5, besides the 12 of 60 s above |
| Screen saver, no busy thread | 1 of 4: 1104 frames |
| Screen saver and 4 busy threads | 7 of 14: 532 to 9888 frames |
| The same with the downmix, 192 kHz | 0 of 3 |
| The same at 48 and at 96 kHz | 0 of 1 each |

- Under load the daemon took 23 to 31 % of a processor in 9 runs, with missed frames in 1, and 42 to 48 % in 9 others of the same kind, with
  missed frames in 6. So the processor was slower then; the system did not say so.
- Other sizes on the Mac at 192 kHz: 256 and 1024 take 23 %, 256 and 2048 19 %. A first block of 128 saves another 1 to 2 %, but the
  99.9th percentile rises to 22-47 %.
- At 96 kHz and below nothing has changed, because the sound was judged there (F-114 to F-117): the output is the same to the bit (both, noise on 8 channels with
  any callback sizes). For that the memory of both had to be aligned alike: the FFT of Accelerate rounds the last bit differently on
  arm64 if its data does not start at a multiple of 64 bytes, so the version before did not always give the same bits either.

## Daemon

From M8, 28 December 2026. "Before the merge" is the state before the DSP of M7 was merged; the merge changed nothing in the
router, the driver, the broker, the daemon or their tests.

**F-110 The daemon plays again by itself within 5 s** (`tests/daemon-live.sh`, both, before and after the merge) after a
crash, a new start of its job, a start without the output, a killed broker, and the end of another router. It keeps its
settings each time, and its clients are connected again. After a real logout and login (Mac, USB DAC, `always`, merged build)
launchd started a new daemon in the second of the login. When looked at 17 s later it was playing, with the settings from
before; a sound played after that had no late or lost frame.

**F-111 Processor changes cannot be heard in the recording** (both). In six changes of the gain during a sound no
frame was late or lost, and the sharpest bend in the recorded sine was 1.00 times that of the sine itself.

**F-112 What the daemon costs** (both): 0.2-0.6 % of a processor while it plays, 0.6-1.4 % with a client that shows levels
25 times a second. The state came once a second. A LaunchAgent started from the executable of an app bundle got no icon in
the Dock.

**F-113 The live tests of Phase 1 with the daemon installed** (`tests/acceptance.sh`, before the merge). On the Mac all parts passed,
idle sleep only after a correction of the test: the Mac does not fall asleep while its display is on, and since its screen
no longer locks, the display stayed on for the 10 min of the settings. On the VM everything passed but `load`, `buffers` and the
sound of 30 min, which missed frames; `load` passed when repeated. The system log has "skipping cycle due to overload" at these
times, for the router, the player or both. Late frames (772) came once, while the player on the virtual device skipped dozens of cycles.
To find out whether M8 was the cause, the part `buffers` (9 min) ran with both routers on the same day:

| Router | Runs | With missed frames |
|---|---|---|
| Before M8 | 3 | 2 |
| M8 | 4 | 3 |

So this is F-86 and F-98 again, and there is no sign that M8 made it worse; so few runs would not show a small difference. Three plain
players without the router, two of them on this output, skipped nothing in 9 min.

**F-120 A setting that came right after the start of the daemon crashed it** (macOS 27, the first version of the daemon). Clients could
connect before the daemon had loaded its settings and queued its first router. If one chose an output then, the daemon built a
router for it, and after that its first one: two routers, with one processor between them. AddressSanitizer shows the render callback of
the one using the processor that was freed for the other. Installed, it crashed in 4 of 4 starts with `vspk set --mode always` right after
the first answer, and in none with 0.05 s between them; on the Mac it never did. Now the daemon listens only when it has done
both (SPEC 11). What a client sends before that waits at launchd: `vspk set` directly after `launchctl bootstrap` was
accepted each time. With that, no crash in 20 starts of `tests/daemon-live.sh` on each machine, nor in 20 (VM) and 10 (Mac) on
each of two outputs in a loop of its own.

**F-121 A dispatch source for a signal only sees what comes after its registration**, which happens some time after
`dispatch_resume` returns. With SIGTERM ignored from before that, 13 of 300 signals sent in the first moments of a process were lost (VM). In
the daemon that meant that it went on after `launchctl bootout`; once it was still there after 2 min, and launchd had not
killed it. With a handler that writes to a pipe none of 1500 was lost, and the job ended within 3 s in 20 of 20 tries, 0 to
0.19 s after its start (both).

On the VM two of three whole runs of `tests/daemon-live.sh` with these changes lost frames in one sound, each in another part. In the
first the player and the daemon skipped a cycle in the same millisecond (F-86); for the second, with 512 late frames, the log
shows no cause. The part that failed there ran 8 times each with the daemon before and after the changes, in turns: 1 failure
before, none after. So nothing points to the changes, but so few runs would not show a small difference. On the Mac the one
whole run passed.

**F-122 The daemon could crash at its end while clients were connected**, first seen once in the unit tests (VM). What XPC delivers is
put on the server's queue once more, so requests and the answers to updates could still wait there when the end had begun, and then
looked for a daemon that was already going. With 60 subscribers and constant changes the test crashed in 10 of 12 runs, in both ways.
Now nothing is handled any more from the first step of the end on: no crash in 40 runs, nor in 120 runs of the whole
`daemon_test` under load and 24 with AddressSanitizer. Installed, the job was unloaded 20 times on each machine while 5 clients got
levels: it ended within 3 s each time, without a crash report. The live tests now look for new crash reports, because launchd
hides such a crash.

## Listening

F-114 to F-117 are the judgments of one listener, the user, on 28 December 2026, with headphones on the test Mac's
USB DAC. The versions were rendered offline (`vspk render`), made equally loud (BS.1770) and played in
random order under names that said nothing. The material was made for this (`dsp/tools/listening.sh`): a voice
that goes around the listener, music, a film scene with voices, rain, footsteps and an explosion, and stereo music.
Except in F-115, the head is the KU100.

**F-114 The calculated room at an amount of 0.5 has the best balance.**

| Material | Versions | Judgment |
|---|---|---|
| Voice | none, calculated 0.5, measured 0.5 | Calculated: the most spacious. All sound natural |
| Music | the same | Measured: the most natural. In all, a melody on the left seems close to the ear |
| Film | the same | Measured: front and rear differ most. The explosion, the same signal in four channels, has no distance or direction in any |
| Music | calculated 0.25, calculated 0.5, measured 0.5 | Calculated 0.5: the best balance. Measured: open, but perhaps tiring in the long run |

The user chose the calculated room at 0.5.

**F-115 The KU100 was chosen over the KEMAR**, both with the calculated room.

| Material | Judgment |
|---|---|
| Stereo music | KU100: more distance, a little blurred. KEMAR: clear, but closer to the ear; slightly preferred |
| Film | KU100 "by far". KEMAR: too close, tiring |

A voice from each of the seven directions, once each in random order, the whole played twice, angles 30°, 100° and
145°: with either head 5 of 7 were named correctly, and front left and side left were confused.

**F-116 Speakers at 22°, 100° and 150°.** For the voice these were preferred to 30/100/145° and 30/90/135°. For
stereo music, 22° was preferred to 30° ("clearly in front, but narrower"; 30° "close to the ear") and to 26°, though not
strongly. In the test with seven directions nothing was named wrongly with these angles, but with little confidence:
left and right were clear, the rear ones were taken for rear and the front ones "perhaps" for front, and front and
side were hard to tell apart; the listener said nothing about the center. The user accepts this as the default. The
heads are not the listener's own; another HRTF can be imported (SPEC 5.9).

**F-117 LFE at 0 dB.** Of the explosion without the LFE channel, with it at 0 dB and at +6 dB, the last was a little unnatural, as
the bass stood out. The first two were equally good. The user chose 0 dB, so that nothing is lost that is only in this
channel.

**F-118 Ordinary material does not clip with the final defaults** (48 kHz, gain 0.5). Peaks of the output:

| Material | As made, peaks at -3.1 dB | Raised to full scale | 9 dB more, input clipped at full scale |
|---|---|---|---|
| Film | -4.5 dB | -1.4 dB | +4.9 dB, 2670 samples clipped |
| Music, 8 channels | -7.4 dB | -4.3 dB | +2.0 dB, 74 samples |
| Stereo music | -8.3 dB | -5.2 dB | +0.7 dB, 26 samples |
| Voice | -11.4 dB | -8.3 dB | -1.6 dB |

The largest possible output is +28.4 dB, for eight full-scale signals with the worst signs. The user kept the gain, with
which stereo is as loud as in the downmix.

**F-119 Binaural rendering in the installed daemon** (`tests/daemon-live.sh`, both).

- A tone on L alone is in both ears, with the downmix only in the left one. Changing the rendering, the amount of room
  and the HRTF during a sound lost no frame and delayed none, and neither did a client's import of a SOFA file.
- With a damaged file for the chosen HRTF the daemon played within 5 s of its start, with the shipped one, and
  said so. After a change of the output's rate during a sound (44.1 and 48 kHz; on the VM 48 and 96 kHz) it played
  again, binaurally, within 8 s.
- It takes 4 to 6 % of a processor with a sound on one channel (downmix: 0.4 to 0.6 %, as in F-112), 5 to 7 % with
  sounds on all eight.
- The live tests of recovery and of the modes, whose routers use the downmix, still pass on both.
- Not tested live: a damaged shipped HRTF, which needs a broken app bundle. The unit tests cover it. The 30 min run and load
  followed in M11 (F-129).

**F-123 A change of an angle is in use after 0.1 to 0.5 s** (both), measured from the call of `vspk_control_set` until the
levels of the output changed, with a tone on L and the front speakers going from 5 to 60° and back:

| Room | Mac, 44.1 kHz | VM, 48 kHz |
|---|---|---|
| 0.5 | 0.42 to 0.46 s | 0.14 to 0.18 s |
| 0 | 0.09 to 0.16 s | not measured |

It is the time that the responses take to build, and all of them are built, whichever angle has changed. The levels come
every 0.04 s, and the output's latency of about 0.03 s comes on top; after a movement of a slider the app also waits 0.15 s.
The old responses play on meanwhile: no frame was late or lost in these changes, about a dozen in each run, nor
with sliders dragged back and forth in the app during a sound on eight channels.

**F-124 A SwiftUI slider moves by a tenth of its range with VoiceOver** (macOS 27.3). With whole degrees that was 5.5°, rounded
differently up and down, so one step up and one down did not come back to the same angle. The app now sets the step itself, 1°.
The sliders are drawn without an `NSView` of their own there, so a test in the process cannot find them that way.

**F-125 The user set the angles by ear in the app** (28 December 2026, on the Mac with headphones on the USB DAC), with 22/100/150° to
compare with. Asked about the change of the sound, clicks and breaks, and about the look and use of the app's part,
they had no complaint. When they stopped, the angles were 22/100/145°, and no frame had been late or lost.

## Acceptance of Phase 2

From M11, 29 December 2026.

**F-126 ThreadSanitizer and `mach_vm_deallocate`** (Xcode 27.3, VM). Its wrapper of `mach_vm_deallocate` really unmaps first and clears the
sanitizer's own records of that memory after. If another thread allocates at the same address in between, the records of the new memory
are damaged, and the test crashes in `__tsan::MetaMap`, then or later. The three crash reports of the test runs until then fit this. A small program
without vspk, in which one thread maps and unmaps 1 MB while others allocate, crashed there in 4 of 4 runs of at most 10 s. The wrapper of
`munmap` clears first and unmaps after: with it 3 of 3 runs went well, with about 135,000 maps each. So test builds for
ThreadSanitizer unmap with `munmap` (`protocol/tests/tsan_map.c`); no report is suppressed. After that, with a load average of
about 10, 15 of 15 runs of `daemon_test-tsan`, 15 of 15 of `modes_test-tsan`, and 30 of 30 of `daemon_test` passed. `daemon_test` had failed once
before M11 with its output lost, and that has not come back or been explained.

**F-127 The VM stops now and then, for up to 0.1 s, also without vspk.** `vspk-witness` has nothing to do with vspk. It has threads with
realtime scheduling that only sleep for 5 ms again and again, and a silent client of an output.

- With the daemon, binaural rendering and no other load, the output missed frames in three seconds of 12 min: 4608, 1456 (and 323
  frames were late) and 1104. In the same milliseconds both sleeping threads of the witness woke up to 78, 24 and 11 ms late, and its client
  skipped 4096 and 1024 frames in the first two. In the first, the system log has the player, the daemon and the witness as skipping
  within 1 ms.
- Without vspk installed and with nothing else to do, a witness with IO buffers of 64 frames skipped cycles 12 times in 8 min on the output of the VM, and
  another one on `NullAudioDevice_UID` 9 times, 7 of these in the same millisecond as the first. Each time it was 100 to 308 frames, that is
  2 to 7 ms. With 512 frames such short stops go unnoticed: none in 10 min, though the threads woke up 7 ms late once.
- Only once in these 8 min did a sleeping thread notice, too. With a single processor of the VM stopped, the others go on.
  So a router with small buffers can miss frames while most of the machine runs; it did, 704 frames with buffers of 64 in one second in which a
  witness with 512 frames saw nothing.
- In the acceptance runs, with buffers of 64 frames in the router and in the witness, the router missed frames at 4 moments: 124, 284 and 232 frames while the
  witness was stopped too, and 200 while it was not.
- In the 30 min of the acceptance run frames were missed at two moments (1555 and 836, with 593 late). At both, all four sleeping threads and the
  client of the witness had stopped, for up to 62 and 16 ms.

Without vspk there is no router that could hold anything up, so these stops come from below the guest system. The
host's load cannot be seen from inside. The live tests use this: with a witness of 64 frames beside the router, frames that went wrong
in a second in which it was stopped too, and for long enough, are reported as a pause, all others as a failure
(`tests/router_stats.py`, TESTING 3).

**F-129 The targets of SPEC 9 at the end of Phase 2, with binaural rendering in the installed daemon** (`tests/acceptance.sh`). Mac: USB DAC at
44.1 kHz with a drift of about 38 ppm, if no other rate is named.

| Target | Mac | VM, 48 kHz |
|---|---|---|
| No late, lost or skipped frame at starts, output running | met: 0 | met: 0 |
| The same during 30 min | met: 0, also no missed frame and no restart | **not met**: 593 late and 2391 missed at two moments, at which the VM had stopped (F-127) |
| Latency at a start, ± the wander on USB, else ±2 frames | met: -18.1 to +14.8 frames | met |
| ±5 frames in the mean of 20 starts, USB | met: -1.3 (`vspk run`) | |
| Latency during a sound within ±1 ms | met: 0.39 ms at worst in 30 min, 0.36 ms under load and with buffers of 64 to 2048 | met: below 0.01 ms |
| Same latency in all modes | met (`vspk run`) | met (`vspk run`) |
| Idle sleep not prevented in any mode, with the app open | met in all three | cannot be tested |
| Time of a callback, mean, 512 frames | met: 4.9 to 17.1 % up to 96 kHz, 16.4 % at 192 kHz | no target: 8 to 29 %, 21 % at 192 kHz |
| Recovery within 5 s, without user action | met in every check, 0.96 s after a dark wake with the daemon | met in every check |

- With 4 or 8 busy threads, 120 s each, and with other buffers, no frame was late, lost or missed on the Mac up to 96 kHz. At 176.4 and 192 kHz 632 and
  832 were missed in 12 s with 4 busy threads (F-128); the screen saver was seen running shortly after.
- Binaural rendering at 44.1 kHz took 3.6 % of a processor in the 30 min.
- A dark wake and a real sleep during a sound, with the daemon and the app open: the sound went on by itself.
- The VM offers 48 and 96 kHz only, so every other rate was tested on the Mac alone.

**F-130 Channels and modes with real players** (Mac, VLC 3, recorded with `vspk dump` while a voice went from one channel to the next).

- VLC with a FLAC file of 8 channels, and `afplay` with a WAV file of 8: each voice only on its own channel.
- VLC plays the side channels of a 5.1 file (AAC) on the rear speakers (Rls and Rrs, 145°), not on the side ones (Ls and Rs, 100°). That is VLC's
  choice; the other channels were right.
- VLC mixes up the channels of MOV files with uncompressed sound of 6 or 8 channels, and of AAC files in Apple's 7.1 order. In the first case the
  result is what comes out if the order in the file is taken for VLC's own, so this happens before the sound gets to the device.
- In the mode `apps` with VLC on the list and the daemon, the output ran as soon as VLC was open, without a sound, and stopped within 5 s
  of its end with a hold time of 2 s. Safari, which was not on the list, did not start it.
- QuickTime Player with a MOV file of 8 channels, uncompressed: each voice only on its own channel.

**F-131 The app with the real daemon, operated by hand** (VM, if not named otherwise).

- The arrow keys move the sliders of the angles by 3° each, and the daemon has the new value at once. As in every app on macOS, sliders only get
  the keyboard focus if "Keyboard navigation" is on in the system settings, which it is not by default. The fields beside them always do.
- "For certain apps": an app added from the menu "Add App" while it was open turned the output on, and off again after the hold time once it was
  closed. The window said so both times.
- With the USB DAC unplugged for 25 s during a sound (Mac, by the user), the window showed that the output was missing, and the sound came back without any
  action within the 5 s of SPEC 9, as the user saw it.
- A film with a flash and a beep at the same moment looked and sounded in sync (Mac, by the user, QuickTime Player).
- A voice that goes around on 7 channels was heard in the directions shown on the screen, and a film scene with 8 channels without dropouts or
  noise (the same). The daemon missed no frame meanwhile. The ear alone would not prove the directions: the user pointed out that a bad
  contact of the plug gives wrong ones that sound plausible. The recording of the same film (F-130) shows the order of the channels.
- Some minutes of music and video as usual, with Safari and VLC open, had nothing to complain about, and no frame was missed (the same).
- VoiceOver on macOS 12 spoke the names and values of the controls, and moved the slider of an angle by 1° each (the same).

## Buffers and the cost of rendering

From study S1, 29 December 2026, on the Mac with the USB DAC. The installed daemon rendered binaurally, room 0.5, with quiet tones on
8 channels if nothing else is said, from a player with IO buffers of 512 frames. A run is one sound of 12 s; the margin was 256. A changed daemon
recorded the time of every render callback. Four conditions, in changing order: **idle**; **load**, 4 busy threads; **saver**, the
screen saver Monterey; **both**. 231 runs in all. "Longest" is the longest callback in percent of the buffer's duration, from the second second
of a run on; missed frames are counted from the beginning. The branch `claude/s1-buffers-prototype` has the scripts and the changed daemon.

**F-132 At 176.4 and 192 kHz frames are missed only with load and screen saver together, and 2048 frames nearly prevent it.**

| Rate | Buffer | Idle: longest | Load | Saver | Both | Both: runs with missed frames |
|---|---|---|---|---|---|---|
| 176.4 kHz | 512 | 23 % | 64 % | 87 % | 95 % | 3 of 3: 544 to 2284 frames |
| | 1024 | 17 % | 27 % | 51 % | 65 % | 0 of 3 |
| | 2048 | 33 % | 28 % | 59 % | 91 % | 0 of 5 |
| | 4096 | 14 % | 22 % | 44 % | 88 % | 0 of 5 |
| 192 kHz | 512 | 36 % | 60 % | 89 % | 95 % | 3 of 3: 1700 to 2702 |
| | 1024 | 20 % | 66 % | 61 % | 104 % | 3 of 3: 1244 to 5472 |
| | 2048 | 36 % | 57 % | 55 % | 102 % | 1 of 9: 14836 |
| | 4096 | 36 % | 53 % | 50 % | 94 % | 0 of 5 |

Three runs per case; in the column "both" with 2048 and 4096 frames two more of 60 s for each rate, and at 192 kHz with 2048 four more from F-134, two of
them with a player of 128 frames. Those four had six short sounds before one of 10 s, and all seven sounds count. In the other three conditions no run missed a frame, 3 of 3 in every case.

- The cause is computing time alone, as in F-128. Each of the 30 skipped cycles in the runs of 12 s followed a callback that had taken 81 to 113 % of its
  buffer in processor time. No callback before a skipped cycle had been interrupted for more than 16 us. So the longest callback shows how much is in reserve.
- The same work takes a different time in each condition. In the mean of a run: idle 12 to 16 % of the buffer, load 21 to 42 %, saver 23 to 38 %, both 37 to 55 %. The
  system reported no limit of the processor's speed. The screen saver alone doubles the time, though it needs little of the processor itself.
- Above 1024 frames the longest callback does not get shorter in proportion: with both, single callbacks of 4096 frames (21 ms) took 94 % too.
  The slow phases last longer than a buffer. So 4096 frames cost 21 to 23 ms more latency than 2048, and these runs show at most a small gain in reserve.
- The run at 192 kHz with 2048 frames missed seven cycles within 11 s, after callbacks of 97 to 102 %. Eight channels at 192 kHz are not safe on
  this Mac with any buffer; larger ones only make it rare.
- F-128 had one run of four with missed frames with the screen saver alone. Here there was none in 24, but with 512 frames up to 89 % were used.

**F-133 Up to 48 kHz 128 frames are enough, at 96 kHz 512 are at the limit.** Longest callback, and runs with missed frames if there were any:

| Rate | Buffer | Idle | Load | Saver | Both |
|---|---|---|---|---|---|
| 48 kHz | 128 | 11 % | 16 % | 40 % | 53 % |
| | 256 | 12 % | 14 % | 29 % | 41 % |
| | 512 | 11 % | 13 % | 22 % | 29 % |
| | 1024 | | | | 23 % |
| 96 kHz | 128 | 38 % | 66 % | 99 %, 2 of 2 | 164 %, 2 of 2 |
| | 256 | 44 % | 34 % | 72 % | 99 %, 1 of 2: 284 frames |
| | 512 | 32 % | 56 % | 52 % | 101 %, 2 of 5: 584 and 556 |
| | 1024 | | | | 54 % |
| | 2048 | | | | 76 % |

Two runs per case, with both conditions 5 at 96 kHz with 512 frames, 3 with 1024 and 2048, 3 at 48 kHz with 256, and 1 with 1024. With both, 88.2 kHz missed none in 2 runs each
with 512 (85 %) and 1024 frames (64 %), nor did 44.1 kHz in 1 run each with 256 (39 %) and 1024 (22 %).

- So today's 512 frames can miss at 96 kHz too. F-128 had not seen that in its one run with load and screen saver there.
- At 96 kHz the convolver has blocks of 512 frames. A smaller buffer gets the work in smaller pieces, but nothing averages a slow phase.

**F-134 The margin of 256 frames does not have to grow with the rate.** It covers delays of the player, not of the router. The fewest frames that were
written ahead of what a callback needed ("ahead"), and the fewest to spare at the start of a sound on a running output ("spare", which includes the margin):

| Rate | Player's buffer | Runs | Ahead | Spare |
|---|---|---|---|---|
| 44.1 kHz | 512 | 2 | 790 | 378 |
| 48 kHz | 128 | 6 | 364 | 275 |
| | 512 | 32 | 727 | 273 |
| 88.2 kHz | 512 | 4 | 689 | 554 |
| 96 kHz | 512 | 33 | 666 | 263 |
| 176.4 kHz | 512 | 71 | 599 | 304 |
| 192 kHz | 128 | 5 | 101 | 294 |
| | 512 | 77 | 590 | 258 |

- With 512 frames in the player nothing was late or lost in any run, in any condition. What a player uses up hardly changes with the rate if counted in
  frames, since it depends on its buffer, which is given in frames too. At 192 kHz 590 frames are 3.1 ms.
- One more run did have late frames: 11727, at 192 kHz with a player of 128 frames (0.67 ms) and both conditions. That player skipped cycles itself, by the system
  log hundreds of times, and was up to 9114 frames (47 ms) behind. No sensible margin helps with that: 5.3 ms at every rate would be 1024 frames
  at 192 kHz, 4 ms more latency for every sound.
- Idle, and with load alone, at the least 257 frames were left even with that player.
- Not measured: starts right after a change of the rate (F-42) at high rates.

**F-135 Leaving out silent channels saves about 60 % of the time with stereo sound, and changes no bit.** A prototype of the convolver keeps for every block of
input which channels have sound in it, and leaves out the FFTs, the multiplications and the direct part of the others. When a sound ends, the work goes down step by step
while the end of the room dies away. The work of a block is known when it begins, and is spread evenly as before. `vspk-convolver-bench` on the idle Mac, 512 frames, two
runs of 5 s, mean and longest callback in percent of the buffer:

| Rate | Before, 8 channels | 8 | 6 | 2 | 2, and all 8 in every other half second |
|---|---|---|---|---|---|
| 48 kHz | 5.7, 7.1 | 5.7, 7.2 | 4.4, 5.6 | 2.3, 3.3 | 4.0, 7.5 |
| 96 kHz | 16.8, 19.8 | 16.9, 18.7 | 12.7, 14.6 | 5.9, 7.4 | 11.2, 18.0 |
| 192 kHz | 16.4, 21.6 | 16.4, 19.3 | 12.8, 18.1 | 6.1, 7.5 | 11.3, 21.1 |

- With sound on all channels nothing is lost, and the longest callback while channels come and go is about as long as with all 8.
- The output is the same **to the bit** as before: 20 random patterns of 3 s in which channels start, pause and end, at 44.1, 48, 96, 176.4 and 192 kHz, with fixed and
  random callback sizes, on arm64 and x86_64. The unit tests also compare with the direct computation and check that a channel that has died away
  takes no work.
- In the installed daemon, with load and screen saver, 12 s per run (longest callback, runs with missed frames):

| Rate | Buffer | 8 channels | 6 channels | 2 channels |
|---|---|---|---|---|
| 176.4 kHz | 512 | 87 %, 0 of 1 | 90 %, 1 of 2 | 69 %, 0 of 4 |
| | 1024 | 61 %, 0 of 1 | 88 %, 0 of 2 | 60 %, 0 of 4 |
| | 2048 | 75 %, 0 of 1 | | 29 %, 0 of 4 |
| 192 kHz | 512 | 98 %, 1 of 1 | 100 %, 2 of 2 | 88 %, 2 of 4 |
| | 1024 | 93 %, 1 of 1 | 63 %, 0 of 2 | 52 %, 0 of 4 |
| | 2048 | 86 %, 0 of 1 | | 48 %, 0 of 4 |

- So for stereo music 1024 frames are enough at both rates, with 40 % of the time or more in reserve. With 6 channels a quarter is saved.

**F-136 Proposal for the three steps, the default and the margin.** The buffer in frames, and the reported latency on the USB DAC, which includes the 0.5 ms of the
rendering (calculated for 512 frames at 44.1 kHz and 2048 at 88.2 kHz, otherwise as shown by the daemon):

| Output's rate | Low latency | Middle | Stable | Today: 512 |
|---|---|---|---|---|
| 44.1 kHz | 256: 21.0 ms | 512: 32.6 ms | 1024: 55.9 ms | 32.6 ms |
| 48 kHz | 256: 19.5 ms | 512: 30.2 ms | 1024: 51.5 ms | 30.2 ms |
| 88.2 kHz | 512: 18.1 ms | 1024: 29.7 ms | 2048: 52.9 ms | 18.1 ms |
| 96 kHz | 512: 16.8 ms | 1024: 27.5 ms | 2048: 48.8 ms | 16.8 ms |
| 176.4 kHz | 1024: 16.6 ms | 2048: 28.2 ms | 4096: 51.4 ms | 10.8 ms |
| 192 kHz | 1024: 15.5 ms | 2048: 26.2 ms | 4096: 47.5 ms | 10.2 ms |

- This is the starting point of the roadmap, confirmed: 512 frames up to 48 kHz, 1024 up to 96 and 2048 above, with half and twice of it. Each step is about the same time
  at every rate: 15 to 21, 26 to 33 and 48 to 56 ms.
- **Default: middle.** Compared with today it changes nothing up to 48 kHz, and costs 11 to 12 ms at 88.2 and 96 kHz and 16 to 17 ms at 176.4 and 192 kHz. For that, the
  missed frames of F-132 and F-133 go, but for one run in nine with 8 channels at 192 kHz in the worst condition.
- **Low latency** saves 11 to 12 ms up to 48 kHz. At 88.2 and 96 kHz it is what there is today, and above that it is 5 to 6 ms slower than today, since
  512 frames missed some there in 7 of 8 runs with 8 channels, load and screen saver. With silent channels left out, stereo missed nothing with it at 176.4 and 192 kHz
  (96 kHz was not tried); with 8 channels, frames may be missed at 96 and 192 kHz with load and screen saver together. 128 frames would work at 48 kHz (14.2 ms); whoever wants that has the CLI.
- **Stable** is hardly better than the middle in these runs at 176.4 and 192 kHz. It may help on slower machines, which were not measured.
- **Margin: 256 frames at every rate**, as before (F-134).
- Clamp the size to what the device allows: the range was 14 to 4096 frames here (F-91). The largest target, 8737 frames at 192 kHz, is below half the ring, 16384. At 8 to 32 kHz the
  steps would be long in time (512 frames are 64 ms at 8 kHz), and a device that offers only such rates should get smaller ones; not measured.
- Leaving out silent channels does more for the reserve than a larger buffer, and costs no latency. M13 should do both.

## Settings for each HRTF

**F-150 Angles and room change with the HRTF** (VM, 2026-12-29, virtual sound device at 48 and 96 kHz).

- `tests/daemon-live.sh`, all of it in one run: 133 checks passed. The HRTF went to and fro 5 times during a sound, each time with its own angles
  and room, without a late or lost frame. After a new start of the daemon the values were as before.
- With the chosen file damaged at the start, the shipped HRTF stood in and the setting with its angles stayed.
- An HRTF imported again kept its values. Deleted and then imported, it had the defaults.
- The daemon took 9.8 % of a processor with binaural rendering and 0.4 % with plain stereo, with a tone on one channel.

**F-151 A change that is under way in the app stays with its HRTF** (VM, 2026-12-29, the app with the real daemon, `settings.plist` read every 5 ms).

- 44° typed for the front speakers and not entered, then another HRTF chosen: the file had the new HRTF first and, 0.1 s later, the 44° for the
  old one. The new one kept its own.
- The same with a slider: its value came 2.6 s after the new HRTF and went to the old one. The app was built for this with a wait of 3 s
  instead of 0.15 s for the slider to rest, since the tool that operated it needs longer than 0.15 s from the slider to the list. In the app as
  it is, the slider's value was therefore saved before the HRTF changed, for the old one too.

**F-152 Angles and room change with the HRTF on the Mac as well** (2026-12-29, USB DAC at 44.1 and 48 kHz). The same run as in F-150: 133 checks
passed, without a late or lost frame when the HRTF went to and fro during a sound. The daemon took 4.6 % of a processor with binaural rendering and
0.6 % with plain stereo.

**F-153 The app on macOS 12 keeps the values apart as well** (Mac, 2026-12-29, the app with the real daemon, operated through Screen Sharing).

- Each of three HRTFs showed its own angles and room as soon as it was chosen.
- 47° typed for the front speakers and not entered, then another HRTF chosen: saved 45 ms after the new HRTF, for the old one. A slider moved
  just before was saved 1.5 s before the HRTF changed, for the old one too, so its wait of 0.15 s was over by then (F-151).
- The chosen HRTF removed: the shipped one came back with its own values, in one change of the file. Imported again, it had the defaults.
- The window with the licenses lists libmysofa, NullAudio and SADIE II only.

## Silent channels and buffer steps

**F-160 The convolver of M13 gives the same bits as the one before, and takes no longer with sound on all channels.** Two programs with the old and the new
source played 120 random patterns of 3 s in which channels start, pause and end, at 44.1 to 192 kHz, with fixed and random callback sizes, on arm64 and
x86_64: no bit differs.

- That holds only if both get memory with the same alignment and callbacks of the same sizes. Otherwise the last bit differs even between two runs of the
  old one, because the functions of Accelerate take another path then. The unit test therefore allocates everything with one alignment.
- `vspk-convolver-bench` on the Mac, 192 kHz, 8 channels, 2048 frames, old and new in turn: idle 15.8 and 15.8 % of the buffer in the mean of 4 runs; with load and screen
  saver 52.5 and 51.5 % in the mean of 10 runs of 7 s, longest callback 81 and 83 %.

**F-161 Every step works at every rate on both machines** (2026-12-29, installed daemon with binaural rendering, `tests/endurance-checks.sh --only steps`). For each of 18
combinations on the USB DAC and 6 on the VM's output, which offers 48 and 96 kHz only: the step chosen during a sound, three starts, and a sound of 8 s on 8 channels.

| Reported latency, USB DAC | 44.1 kHz | 48 | 88.2 | 96 | 176.4 | 192 |
|---|---|---|---|---|---|---|
| Low latency | 21.0 ms | 19.5 | 18.0 | 16.8 | 16.5 | 15.5 |
| Standard | 32.6 ms | 30.1 | 29.6 | 27.5 | 28.1 | 26.1 |
| Stable | 55.8 ms | 51.5 | 52.8 | 48.8 | 51.4 | 47.5 |

- The 8 channels carried silence, which the convolver leaves out since M13, so this showed the steps but not the cost of rendering. F-181 repeats it with sound.
- No frame was late, lost or missed, and every one-second mean of the latency was within 0.44 ms of the target. The output had the frames of SPEC 5.1 each time, and the latency that the
  state had named before the step was chosen.
- After a change of the rate during a sound the output played with the size for the new rate within 8 s, and after a change of the step within 5 s.
- A step and a number of frames are there again after a new start of the daemon.
- `tests/daemon-live.sh`, all of it: 153 checks passed on the VM and 166 on the Mac. With a tone on one channel the daemon took 3.0 % of a processor on the VM and
  1.4 % on the Mac with binaural rendering, where it had been 9.8 and 4.6 % (F-150, F-152).
- At the least 755 frames were written ahead of what a callback needed on the Mac, 594 on the VM.

**F-162 The results of S1 at 176.4 and 192 kHz hold, but at 192 kHz the step Standard misses frames more often than F-132 suggests** (Mac, USB DAC, installed daemon with
the time recording of S1, 12 s per run, load and screen saver together). Longest callback, and runs with missed frames:

| Rate | Step | 8 channels | 2 channels |
|---|---|---|---|
| 176.4 kHz | Low latency, 1024 | 87 %, 1 of 3: 1152 frames | 43 %, 0 of 3 |
| | Standard, 2048 | 69 %, 0 of 3 | 34 %, 0 of 3 |
| | Stable, 4096 | 75 %, 0 of 3 | 28 %, 0 of 3 |
| 192 kHz | Low latency, 1024 | 118 %, 3 of 3: 2132 to 3459 | 51 %, 0 of 3 |
| | Standard, 2048 | 111 %, 3 of 9: 4520 to 13656 | 34 %, 0 of 3 |
| | Stable, 4096 | 96 %, 0 of 9 | 34 %, 0 of 3 |

- **Stereo sound misses nothing with any step**, and about half of the time or more is in reserve.
- With 8 channels at 192 kHz, Standard missed frames in 3 of 9 runs here and in 1 of 9 in S1: 4 of 18 together. The convolver is not slower than then (F-160).
  The runs differ that much by themselves: the first three missed nothing, three of the next six did.
- Stable missed nothing in these 9 runs nor in the 5 of S1. So it does help at 192 kHz, more than F-136 could tell, though up to 96 % of a buffer was used.
- Idle, with load alone and with the screen saver alone, 18 runs with 8 channels, one for each step, rate and condition: none missed a frame. The longest callbacks took 37, 36 and 62 %.
- No frame was late or lost in any run.

**F-163 The app as it was works with the new protocol** (VM, 2026-12-29). With the step Stable, chosen with the CLI, it showed 51 ms at 48 kHz, as the daemon reported.

## Microphone permission

**F-40 Outputs that also have an input trigger the microphone prompt** when a client starts IO,
whichever API it uses and even with input disabled (VM; nine variants). While the dialog is up,
the start call blocks. Denying does not stop output. Output-only devices never prompt.

**F-41 Hardened runtime without the `com.apple.security.device.audio-input` entitlement** is
denied silently, without a dialog or a delay, if the process is its own responsible process
(LaunchAgent or app). A program started from a terminal is attributed to the terminal (VM).

## Speaker setup in Audio MIDI Setup

Study S2, December 2026, on the VM (macOS 27.3) and the Mac (macOS 12.7). Both gave the same results except where a system is named. The setup
was chosen in Audio MIDI Setup ("Configure Speakers") or set through the HAL as Audio MIDI Setup does it, and the channels were read from
recordings with `vspk dump`, with a tone of its own on each channel.

**F-140 coreaudiod keeps the setup itself, and the driver never hears of it.** `kAudioDevicePropertyPreferredChannelLayout`
and `kAudioDevicePropertyPreferredChannelsForStereo` of the device are settable for clients although the driver says they are not.
coreaudiod stores the values in `/Library/Preferences/Audio/com.apple.audio.SystemSettings.plist` under the device's UID and from then on
answers with them instead of the driver's. A prototype in which the driver declares both settable and logs every call
made no difference: it was not called once, neither for a change nor at a start. So nothing in the driver has to change to read the setup,
and nothing in it can prevent one.

**F-141 Any client can read, watch and set the setup.** An ordinary process of the user got one notification for each property
(`srnd` and `dch2`, output scope) when Audio MIDI Setup applied a setup, and then read the new values. On the Mac only `srnd` came, since the stereo pair stayed 1 and 2. The daemon could therefore follow it
as a client of the HAL, without a change of the shared memory protocol. After a restart of coreaudiod
the listener has to be registered again with the new object (F-32).

**F-142 The setup survives** a restart of coreaudiod, the device being hidden and returning, and the installation of another driver with the same UID.
It is right as soon as the device is there again. Uninstalling the driver does not remove it from macOS's settings (as in
F-54). A stored setup cannot be deleted through the HAL, only replaced by one with the driver's labels. A later version of the driver with
another layout would thus not get through on a machine with a stored one.

A new login is only half tested. After a hard restart of the Mac (F-148) with a new login the stored entry was still there, but its values were the
driver's own at that time, so this does not show that a different setup comes back. It is to be expected: the entry is in a file of the
system, not of the user, and coreaudiod reads it again at each of its starts.

**F-143 What Audio MIDI Setup offers for the 8 channels.** It recognizes the driver's layout as "7.1 Rear Surround".

| Setup | Labels of the channels 1 to 8 afterwards |
|---|---|
| (the driver's), 7.1 Rear Surround | L R C LFE Ls Rs Rls Rrs |
| Stereo, 2.0 Surround (macOS 12 only) | L R - - - - - - |
| Quadraphonic | L R - - Ls Rs - - |
| 5.1 Surround | L R C LFE Ls Rs - - |
| 6.1 Surround | L R C LFE Ls Rs Cs - |
| 7.1 Surround | L R C LFE Ls Rs **Lc Rc** |
| Hexagonal | L R C **Cs** Ls Rs - - |
| Octagonal | L R C **Cs** Ls Rs **Lw Rw** |
| 5.1.2 | refused: "Overlapping Channels" |

- On macOS 12 the list is the same but for "2.0 Surround". Of its entries, 5.1, 7.1, 7.1 Rear and 2.0 were applied there, with the labels of this table.
- "-" is the label `Unknown`. The number of channels stays 8.
- The entry that reads like the usual one, "7.1 Surround", is the old cinema layout with five speakers in front. Its Lc and Rc are the channels that this
  project renders behind the listener, and the Cs of Hexagonal and Octagonal is the one rendered as LFE, through a low-pass.
- Changes among 7.1 Rear, 5.1 and Stereo work directly. From Octagonal, 7.1 Rear was refused with "Overlapping Channels" as well: some speakers have no channel then,
  and the user has to assign them by hand.

**F-144 Clients with a layout lose the channels that the setup lacks.** They are neither mixed down nor moved (AUHAL, `vspk-tone`).

| Client | 7.1 Rear | 5.1 | Quadraphonic | Stereo |
|---|---|---|---|---|
| 8 channels without a layout | all 8, 1:1 | all 8, 1:1 | all 8, 1:1 | all 8, 1:1 |
| Stereo | L R | L R | L R | L R |
| 5.1 (two orders) | L R C LFE Ls Rs | L R C LFE Ls Rs | L R Ls Rs | **L R only** |
| 7.1 (MPEG and WAVE order) | all 8 | L R C LFE Ls Rs | L R Ls Rs | **L R only** |

The assignment by label (F-10) still works for every channel the setup has. With "Stereo", the dialog of a film from such a client is gone.

**F-145 Players that use AVFoundation mix down to the setup themselves**, before the sound gets to the driver. QuickTime Player, `AVPlayer` and
a `WKWebView` (the engine of Safari) gave the same result with AAC files. On the Mac this holds for `AVPlayer` and QuickTime Player; of the
`WKWebView` there is only stereo with 7.1 Rear (F-148). Safari itself was not tested on either system.

| Material | 7.1 Rear | 5.1 | Stereo |
|---|---|---|---|
| Stereo | L R | L R | L R |
| 5.1 | L R C LFE Ls Rs | L R C LFE Ls Rs | L + 0.71 C + 0.71 Ls, right alike, no LFE |
| 7.1 | all 8 | rear mixed into the side channels at 0.71 | L + 0.71 (C + Ls + Rls), right alike, no LFE |

- QuickTime Player follows a change during playback, checked 1 s after it, in both directions.
- Stereo material plays on L and R with every setup, so for music a setup changes nothing.
- 5.1 material whose surround channels are labeled Rls and Rrs, like a WAV file with the usual channel mask 0x3F, plays on the rear speakers with 7.1 Rear, also in
  `AVPlayer`. With 5.1 it plays on the side ones, at 0.71.

**F-146 Recommendation: do not follow the setup.** This holds for both systems. It can be done, with a listener in the daemon and no change of driver
or protocol, but it gives the user nothing.

- *Channels that apps send*: macOS already sees to that, without us. The project cannot improve on it, and every setup but 7.1 Rear Surround takes channels away: the
  player folds the surround into stereo before it is rendered binaurally, or the channels are lost. The one use of a smaller setup, 5.1 for films in VLC (F-147),
  works without us as well.
- *Speakers in the app*: showing fewer speakers would present this loss as a feature.
- *Angles by label*: the labels say which channel is which, not where the listener wants it. The app sets the angles already, and the unusual setups would need
  directions that it does not have (Lc, Rc, Cs, Lw, Rw).
- *Computation*: silent channels are left out anyway (M13), and a stereo song is silent on the other six with any setup.

What is worth having is small: **a hint when the stored setup is neither 7.1 Rear Surround nor 5.1**. Someone who once chose "Stereo" or "7.1 Surround" for Virtual Speakers gets worse sound,
for good, and nothing says why. 5.1 is left out because it can be a sensible choice (F-147). Nothing is ever set back without the user. The daemon would read the property and listen for it, the state would get a flag, and the app
a line with a button that sets 7.1 Rear Surround again, which any client may do (F-141). This could be a part of M15 instead of an M14.

**F-147 VLC plays 5.1 on the side speakers if the setup is 5.1** (Mac, VLC 3 with its default settings, WAV and AAC files).

| Material | 7.1 Rear | 5.1 | Stereo |
|---|---|---|---|
| Stereo | L R | L R | L R |
| 5.1 | L R C LFE, **surround on Rls Rrs** | L R C LFE, **surround on Ls Rs** | L + 0.71 (C + Ls), right alike, no LFE |
| 7.1 | all 8 | side and rear on Ls Rs, at 0.5 each | L + 0.71 C + 0.25 (Ls + Rls), right alike, no LFE |

- This explains F-130. VLC reads the setup when it opens the output. Its log says "swapping Surround and RearSurround channels for 7.1 Rear Surround", and it opens an
  output with all 7.1 channels, on whose rear speakers it puts the surround of 5.1. With the setup 5.1 it finds only one pair and uses it.
- So whoever wants the surround of 5.1 films in VLC at the side (100° instead of 145°) can choose "5.1 Surround" in Audio MIDI Setup. The price is
  that 7.1 material loses its separate rear channels, in every player that mixes down, and altogether in clients like those of F-144.
- `AVPlayer` with the AAC file puts the surround of 5.1 on Ls and Rs with both setups.

**F-148 Both machines seemed to freeze during a run with the `WKWebView` player.** For the Mac F-149 explains it; for the VM the cause is not known. The Mac's log ends 0.5 s after the player had opened its second
file (5.1 AAC, setup 7.1 Rear), and half a second after a change of the display's power state. The VM, which showed the Mac's screen through Screen Sharing and evaluated
recordings at that moment, froze as well. Both had to be restarted by hand. There was no panic report and no error in the logs. Neither the player nor this project's driver is shown to be
at fault. The run was not repeated. QuickTime Player, tried after that with Screen Sharing closed, played without trouble.

**F-149 A screen saver that a script ends leaves the screen locked and black, with only the pointer moving** (Mac, macOS 12.7, 2026-12-29). It looks like a freeze, but the
system runs and answers over ssh. It happened twice after tests that had started `ScreenSaverEngine` with `open` and ended it by asking it to quit.

- The screen saver locks the screen even if no password is required after it (`sysadminctl -screenLock status` says "off"). `loginwindow` takes the lock away when it is told that
  the user has become active. In its log that message is missing after a screen saver that was told to quit: over 50 starts and ends in half an hour left the lock in
  place all the time, and keys went to a lock screen that showed nothing.
- At the first time the screen had been locked for two hours, since 15:14, when the user restarted the Mac at 17:13. So the player in F-148 was not the reason.
- What helps, without a restart or a password: `pmset displaysleepnow`, some seconds, `caffeinate -u -t 5`. The user becomes inactive and active again, and the lock went at once.
- The state is in `CGSSessionScreenIsLocked` of `ioreg -n Root -d1`, which is there only while the screen is locked. `IOConsoleLocked` stayed "No".

## Design of the app and the hint

**F-170 "Stereo" in Audio MIDI Setup of macOS 12 does not change the setup that apps see** (Mac, macOS 12.7, 2026-12-29). From "7.1 Rear Surround", "Stereo" was applied
and the dialog showed it again when it was opened anew, but the stored layout stayed L R C LFE Ls Rs Rls Rrs. The choice is only in Audio MIDI Setup's own settings
(`audioDevice.speakerConfigurationMode`). So no channels are lost, and that the app gives no hint is right. "2.0 Surround" there is the entry with the effect that "Stereo" has on
macOS 27 (F-143).

**F-171 After a refused choice, Audio MIDI Setup refuses others that work otherwise.** On the Mac "5.1.2 Atmos Surround" was refused with "Overlapping Channels" (F-143). "7.1 Surround",
chosen next in the same dialog, then had no channel for Lc and Rc and was refused as well, although it can be applied from "7.1 Rear Surround". "5.1 Surround" and "Quadraphonic"
worked after that. The button of the app does not depend on this: it writes the layout itself.

**F-172 The daemon hears of a new setup from any process and has it again after a restart of `coreaudiod`.** With the app open on the Mac, "Quadraphonic" from Audio MIDI Setup
brought the hint into the window by the next picture of the screen, about a second later. After a restart of `coreaudiod` the state named the same setup within 7 s, and the hint was still there. The button set the driver's
layout, and the hint went. With "5.1 Surround" there is no hint, as decided.

**F-173 Music at full scale can come a little above it, and the levels turn red.** A song with its peak at exactly 0 dB (44.1 kHz, 24 bit, decoded: never above 1.0) stayed
at or below 1.0000 in the ring when `afplay` played it. VLC 3.0.24 with its default settings, at a volume of 100 %, gave up to 1.0129 = +0.11 dB within 9 s of the same place.
Its own resampling is the likely reason, but this was not isolated. The levels are right, but so small an excess in float samples says little: the router clips only what is above
full scale after rendering. A tolerance of 1 dB was considered; the user decided to keep red from 0 dB on.

## Acceptance of Phase 3

**F-180 A program that starts at the moment a device appears can miss it for good** (Mac, macOS 12.7, 2026-12-29). `vspk-tone --wait-present` did not
see Virtual Speakers for 5 s, though coreaudiod had activated it 0.5 s after the setting. In the system log the program's own HAL was still being set up
then, for about 20 ms ("HALC_Object_PropertyListener: not initialized"), and the device came within that time. The notification was lost, and the program's
list of devices stayed as it was. Neither the driver nor the daemon can do anything about that in a foreign program. The test tool now lets a new process take over every second.

**F-181 The targets of SPEC 9 at the end of Phase 3** (2026-12-29, `tests/acceptance.sh`, installed daemon with binaural rendering and sound on all 8
channels unless named otherwise). Mac: USB DAC at 44.1 kHz with a drift of about 38 ppm, if no other rate is named. All 22 parts passed on the Mac at the first
attempt. For the VM see F-182.

| Target | Mac | VM, 48 kHz |
|---|---|---|
| No late, lost or skipped frame at starts, output running | met: 0 in 20 starts (`vspk run`) | met in the repeated runs, not in the first one (F-182) |
| The same during 30 min | met: 0, also no missed frame and no restart | **not met**: 512 late and 4809 missed in five seconds, in each of which the witness was stopped too (F-127) |
| Latency at a start, ± the wander on USB, else ±2 frames | met: -17.8 to +11.6 frames in 39 of 40 starts, and -27.2 in one, of 30 allowed before the output's rate is measured | met: -0.5 to +0.5 |
| ±5 frames in the mean of 20 starts, USB | met: +0.8 and, with 8 busy threads, +2.0; -0.2 with `vspk run` | |
| Latency during a sound within ±1 ms | met: 0.36 ms at worst in 30 min, 0.35 ms under load, 0.33 ms with buffers of 64 to 2048, 0.46 ms with the steps; right after a restart 0.75 ms (`vspk run`) | met: 0.01 ms |
| Same latency in all modes | met (`vspk run`) | met (`vspk run`) |
| Idle sleep not prevented in any mode, with the app open | met in all three | cannot be tested |
| Time of a callback, mean, 512 frames | met: 5.0 to 16.8 % up to 96 kHz, 14.6 % at 176.4, 16.5 % at 192 | no target |
| The same with the frames of Standard, where these are not 512 | met: 13.2 % at 88.2 kHz, 15.4 % at 96, 14.0 % at 176.4, 15.9 % at 192 | no target |
| Recovery within 5 s, without user action | met in every check, 0.98 s after a dark wake with the daemon | met in the repeated runs (F-182) |

- With real sound on 8 channels, too, all 18 combinations of step and rate on the Mac and 6 on the VM played without a late, lost or missed frame, each for 8 s alone and 8 s
  with busy threads. The latencies are those of F-161.
- In the 30 min the daemon took 3.8 % of a processor on the Mac at 44.1 kHz. At 192 kHz it took 2.8 % with sound on one channel and 15.4 % on 8.

**F-182 Four parts failed once on the VM and passed four times after that** (2026-12-29). In the first acceptance run frames were missed in the parts driver, router and
daemon, and after a change to 96 kHz in the part recovery the output did not call back at its usual rate. None of these parts has a witness.

- Recovery shows what F-43 describes.
- In the router and daemon parts the player and the router skipped cycles within 1 ms of each other, as in a pause of the machine (F-127). In the driver part, which has no
  router, the player did. Both belong to vspk, so this does not prove a pause.
- The four parts were repeated four times with `vspk-witness` beside them, without a device. Nothing failed. The witness was stopped several times, for up to 71 ms.
- So the cause of the first failures is likely but not proven. The Mac has not shown them.
- "Out of bounds host time" of coreaudiod is no sign of trouble on the VM: it comes from the virtual output's clock, with a period of 260 ms where the driver's
  is 16384 frames, and as often in parts that passed.

**F-183 A cursor rectangle did not give the hand over the speakers, and SwiftUI's views bring back the arrow** (Mac, macOS 12.7, 2026-12-30, seen by the
user). In the view from above the pointer became an open hand only over the speaker that had been clicked. Over the others, and during every drag, it was the
arrow.

- The view had a cursor rectangle (`addCursorRect`) over each speaker. Why AppKit did not follow it was not looked into. The app now sets the pointer itself at
  every movement over a speaker, and turns the window's cursor rectangles off while one is held.
- That was not enough for a drag. In a trace of `-[NSCursor set]` during a real one, AppKit sent `cursorUpdate` at nearly every step. A view that does not handle it
  passes it on to the view around it, and at the end the arrow is set. The content view of the window now stops it there while a hand is shown. In the same drag
  the system's pointer (`NSCursor.currentSystem`) then stayed the closed hand, also away from the speaker.
- Mouse events that the program sends to itself do not show this, since the window server sends no `cursorUpdate` for them.

**F-184 The user tried Phase 3 on the Mac** (2026-12-30, headphones on the USB DAC at 44.1 kHz). The list to go through was: stereo music; a film with 8 channels in QuickTime Player
and VLC, with a voice that names each channel; its flashes and beeps for sync; two HRTFs with different angles, switched during a sound; each buffer step; the
pointer and VoiceOver, if there was time. Only the pointer was wrong (F-183); the user reported no problem with the rest. They did not say which points they tried one by one.

## Rejected alternatives

| | Alternative | Why not |
|---|---|---|
| R-1 | POSIX shared memory created by the driver | Works, but any local process could read or inject audio without a permission prompt. |
| R-2 | `StartIO` waits for the output | F-20, F-21. |
| R-3 | Controlling the ring fill to a learned level | Quantized by the IO buffer, relearned after every start, latency differs between starts. |
| R-4 | Trimming the ring after a slow start | Audible skip about a second into the sound. |
| R-5 | A margin that covers the output's start | Start time is unbounded across devices (F-26). |
| R-6 | Hiding the device while the output is unplugged | Clients do not survive a removal (F-33), and state tracking is complex. |
| R-7 | Resampling in the router | Not needed with slaving and rate following (F-13, F-35). |
| R-8 | A root daemon as the router | Works and survives logout, but a root process doing audio is a poor fit for a per-user app, and it cannot follow apps in the user's session. |
| R-9 | A second virtual device for system sounds, where the start delay becomes latency | Needs its own ring, configuration and rendering without a fixed latency, for sounds that are not important enough and gain nothing from virtual speakers. |
| R-10 | DSP as plug-ins (Audio Units or an interface of our own) | Few Audio Units take 8 channels and return 2; the open source SPARTA suite lists builds as VST, VST3 and LV2 only. Foreign code would run with the router's right to the audio, needs library validation turned off, and cannot be held to the realtime rules. Their windows would force the router to be a GUI app. Data serves the purpose: SOFA files for the HRTF, and `vspk_processor` for programs that embed the library. |
| R-11 | The router as a menu bar app | Only plug-in windows would have needed it (R-10). As a LaunchAgent the router runs without the app, restarts by itself after a crash, and is its own responsible process (F-41). |
| R-12 | `SMAppService` to register the daemon | Needs macOS 13. The driver and the broker need an installation by root in any case, which can place the agent's job too; Apple's engineers also advise to keep installer packages and `launchctl` for that. |
| R-13 | A measured room | The room responses of SADIE II were compared with the calculated room (F-114). They would have needed 0.9 MB more of data and fit one head only, not HRTFs that the user imports. |

## Not tested

- Real hardware on macOS newer than 12; Bluetooth outputs; outputs with input on real hardware.
- Developer ID and notarized signing.
- Listening on outputs other than the USB DAC, and commercial multichannel films or games: only test files with 6 and 8 channels.
- VoiceOver on macOS newer than 12.
- Another HRTF chosen by the CLI while a speaker is dragged with the pointer; a refused change shown while another tab of the app is open, on a real screen.
- The pointer over the speakers with a real mouse on macOS newer than 12.
- A 30 min run with a drifting output on Apple silicon or on a macOS after 12.
- An output that refuses a rate, and a jump in a client's sample time: only in simulation.
- The broker's checks for code of the other architecture (Rosetta is not installed on the VM).
