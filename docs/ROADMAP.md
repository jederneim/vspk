# Roadmap

What each step delivers and when it is done. Behavior is defined in [SPEC.md](SPEC.md); how to
deploy and test is in [TESTING.md](TESTING.md).

## Phase 1

| | Milestone | Status |
|---|---|---|
| M0 | Foundation: build, protocol, deployment | done 2026-12-26 |
| M1 | Broker | done 2026-12-26 |
| M2 | Driver | done 2026-12-26 |
| M3 | Router library and CLI, `always` mode | done 2026-12-26 |
| M4 | Rate following and recovery | done 2026-12-27 |
| M5 | `on-demand` and `apps` modes | done 2026-12-27 |
| M6 | One-command test run, endurance, acceptance | done 2026-12-28, with two misses accepted (F-99) |

```
M0 ──> M1 ──> M2 ──────────> M3 ──> M4 ──> M5 ──> M6
        └──> M3a (no hardware) ──┘
```

### M0 Foundation

- CMake project: universal build, warnings as errors, ad-hoc signing, CTest.
- Protocol header (SPEC 3): layout, messages, ring and time line functions.
- Unit tests of the header in C and C++, including a two-thread stress test that checks content
  while the writer laps the reader, also under ThreadSanitizer. ThreadSanitizer does not model
  the fences; no suppression is needed, but a separate test hunts for missing ones (F-44).
- Privileged wrapper `devctl`, its setup and removal scripts, and the deploy script (TESTING
  1-2).
- Removal of the prototype's leftovers from the test machines, as a one-time step of the setup
  script.

**Done when** the user has run the setup once on each machine, and after that a placeholder
broker job and driver bundle can be installed and removed on both without any prompt, leaving no
files behind.

### M1 Broker

- Policy as a pure function with unit tests for every row, including those that cannot be
  produced from outside (coreaudiod's uid, an unsafe `router.req`).
- Attach with roles, code requirement, one router, liveness port, notifications, saved state.
- Test client that attaches in any role, tries to write through a monitor mapping, and exits
  cleanly or by crash.

**Done when**, on both machines, every refusal and grant a user process can cause (SPEC 3.1) is
covered by an automated test, a write through a monitor mapping faults, the state survives a
broker restart, and a client attaches again after the broker is killed.

### M2 Driver

- Device as in SPEC 4: identity, layout, presence, rates, volume and mute, ring writer, clock,
  replacement of the mapping.
- Tone generator for 1-8 channels and layouts, and a WAV analyzer.
- The deploy script's check that the broker granted the driver's attach (TESTING 2).

**Done when**, on both machines, the broker admits the real driver; the device shows the
specified name and UIDs; every channel of the tested layouts lands in its ring channel; the
device appears and disappears with the configuration; volume and mute survive a coreaudiod
restart; the driver recovers from a killed broker during IO; and a test client that fills the
memory with garbage does not crash the driver.

### M3 Router library and CLI

Can be split into two sessions:

- **M3a**, no hardware, may run in parallel with M2: ring reader with anchoring, rate estimator,
  latency controller, downmix, gain ramp. All are pure code with injected time, tested by
  simulation (drift, jitter, late starts).
- **M3b**: AUHAL output, attach, C API, CLI (`devices`, `run`, `status`, `dump`, `unconfigure`),
  statistics, recording, module map with a small Swift compile test.

**Done when**, on both machines in `always` mode, 20 of 20 starts are on target with 0 late
frames; the recorded output has the expected levels; volume and mute act on it; and on the test
Mac's drifting output the latency stays within ±1 ms for 5 min.

### M4 Rate following and recovery

- Rate changes in both directions, output removal and return, sleep and wake, dark wake.
- Every row of the failure table (SPEC 8), each with a script.
- Record the spare frames of each start after a rate change (F-42). On the VM, wait for a normal
  callback rate before judging one (F-43).

**Done when** every row passes on both machines, as far as each can produce the event.
Unplugging the output needs the user once; the VM may stand in with a simulated removal.

### M5 Modes

- `on-demand` with hold time, `apps` with app watching, mode changes at run time.
- Measure how much of a sound's beginning is lost per output, cold and after a long idle.
- Verify app watching under a LaunchAgent on both systems, using a small test app.

**Done when** the mode transitions are covered by a script, the latency is the same in all
modes, idle sleep really happens on the test Mac in each mode, and the measured losses are in
FINDINGS.md with a recommendation on the system sound device.

### M6 Acceptance

- One command that builds, deploys, runs all layers on both machines and prints a summary.
- 30 min runs with drift and under CPU load; other IO buffer sizes.
- A listening check by the user with real apps (stereo and multichannel), for clicks at starts,
  stops and rate changes, and a look at the speaker setup in Audio MIDI Setup.

**Done when** the targets in SPEC 9 are met and recorded in FINDINGS.md, and no **(verify)**
mark is left in SPEC.md.

## Phase 2

Binaural rendering, a daemon in the user's session, and an app for the settings. There are no DSP plug-ins and
no menu bar app (FINDINGS R-10, R-11).

| | Milestone | Status |
|---|---|---|
| M7 | DSP: convolver, IR builder, HRTF import | done 2026-12-28 |
| M8 | Daemon, control protocol, one executable | done 2026-12-28 |
| M9 | Voicing: HRTF, room, LFE, level | done 2026-12-28 |
| M10 | App | done 2026-12-28 |
| M10b | Angles of the speakers | done 2026-12-28 |
| M11 | Acceptance | done 2026-12-29, with a limit at 176.4 and 192 kHz accepted (F-128, F-129) |

```
M7 ──> M9 ──┐
M8 ──┬─^────┼──> M11      M9 needs M7 and M8
     └> M10 ┘             M7 and M8 can run in parallel
```

M10b was added after M9 and M10 and comes before M11, so that the acceptance covers it.

While M7 and M8 run in parallel, the machines belong to M8. M7 measures only when M8 does not use them. M7
stays within new files under `dsp/`, `third_party/` and the import command; M8 changes the library, the CLI
and the deployment.

### M7 DSP

SPEC 5.9, FINDINGS F-104.

- Convolver behind the `Processor` interface.
- libmysofa, vendored at a fixed version with its licenses checked; `import-hrtf`; the internal format and its checks.
- The shipped HRTF candidates (SADIE II D1 and D2), converted by a tool in the repository, with license and
  reference in `LICENSES/`.
- IR builder with both kinds of room, and offline rendering of a WAV file.

**Done when** the convolver agrees with a direct computation for any sequence of callback sizes; the
compiler's check of the realtime rules passes (F-72); damaged and random SOFA files and internal files never
crash anything but the import process, also under sanitizers; every rate from 44.1 to 192 kHz works; and the
callback times are measured on both machines and recorded in FINDINGS.md.

### M8 Daemon

SPEC 5.5 (change of processor, levels), 5.7, 7, 11, 12; TESTING 1.

- Library: change of the processor while running, levels, waiting for a missing output and for another router.
- `vspk daemon`, settings, control protocol and client library, `vspk set`, `status`.
- `VSPK_DEV_COMMANDS` and the preset `release`.
- `devctl` version 3 and the deploy script; the app's bundle with `vspk` inside as a placeholder for M10. The
  user runs the setup once more on each machine.

**Done when**, on both machines, the daemon plays again without user action after a new login, a crash, a
start with the output missing, and a killed broker; settings survive all of these; a change of the processor
during a sound causes no late or lost frame and no click; the variant without development commands passes its
tests; and the live tests of Phase 1 still pass.

### M9 Voicing

SPEC 5.9. Needs the user's ears, so prepare everything first: files rendered offline, then the real thing
through the daemon.

- Compare D1 and D2, synthetic and measured room, amounts of room, angles, LFE gain, with music, film and a
  voice that names each channel.
- Tests in which the listener does not know which version plays, where possible, and always announced, so that
  a lost sound is not taken for a wrong keystroke.
- Connect the DSP with the daemon's settings, and remove the candidates that were not chosen.

**Done when** the user has decided on the defaults, front and rear can be told apart at least as well as the
user finds acceptable, worst-case levels do not clip in ordinary material, and the decisions are in
FINDINGS.md and SPEC 5.9.

### M10 App

SPEC 13, TESTING 3.1.

**Done when** every item of SPEC 13 works on macOS 12 and on the VM, the first by a visit through Screen
Sharing; the app survives a daemon that restarts or is not there; and the user has seen it.

### M10b Angles of the speakers

SPEC 5.9 (angles), 7, 11, 13. The user tuned the angles by ear in M9 and wants to be able to do so in the app.

- The three angles as settings from end to end: settings file, control protocol, `vspk set` and `status`, daemon, app.
- The defaults go back from those of one listener (F-116) to 30/100/145°.
- A settings file without the angles is read as before, with the defaults for them.

**Done when**, on both machines, a change in the app or by `vspk set` during a sound is heard without a lost
frame or a click, survives a new start of the daemon, and can be reset; and the user has tried it.

### M11 Acceptance

- `tests/acceptance.sh` covers the daemon and binaural rendering.
- 30 min with drift, load and all rates, with binaural rendering; sleep in all modes with the daemon and the app open.
- A visit by the user with real apps: stereo, multichannel films, video in sync.

**Done when** the targets in SPEC 9 are met with binaural rendering, and no **(planned)** mark is left in SPEC.md.

## Phase 3

Refinement of what Phase 2 delivered: a clearer app, settings that belong to an HRTF, and more reserve at high
sample rates. Three studies come first, because the milestones depend on what they find.

Decided by the user on 2026-12-29:

- The angles and the amount of room belong to the **HRTF** and change with it. Output, mode, buffer, and the choice
  between binaural and downmix are common to all.
- The buffer is chosen in **three steps of time**, not of frames, so that a high rate does not shorten it. The CLI
  keeps the choice in frames. The steps are those of F-136, and **the middle one is the default**, although it adds 11 to 12 ms
  at 88.2 and 96 kHz and 16 to 17 ms at 176.4 and 192 kHz.
- The angles stay **alike for left and right**.
- The speaker setup of Audio MIDI Setup is **not followed** (M14). The app gives a hint instead if it takes channels away (M15).

| | Milestone | Needs | Machines | Status |
|---|---|---|---|---|
| S1 | Study: buffers and the cost of rendering | | test Mac | done 2026-12-29 (F-132 to F-136) |
| S2 | Study: speaker setup in Audio MIDI Setup | | VM; test Mac after S1 | done 2026-12-29 (F-140 to F-148) |
| S3 | Study: design of the app | | none | done 2026-12-29, now SPEC 13 |
| M12 | Settings for each HRTF | | both, after S1 and S2 | done 2026-12-29 (F-150 to F-153) |
| M13 | Silent channels, three buffer steps | S1, M12 | both | done 2026-12-29 (F-160 to F-163) |
| M14 | Following the speaker setup | | | withdrawn 2026-12-29 (F-146) |
| M15 | New design of the app, hint about the speaker setup | S2, S3, M13 | both | done 2026-12-29 (F-170 to F-173) |
| M16 | Acceptance | all | both | done 2026-12-30 (F-180 to F-184), with a limit at 192 kHz under load accepted (F-162) |

```
S1 ───┐
M12 ──┴─> M13 ──┐
S2 ─────────────┼─> M15 ──> M16
S3 ─────────────┘
```

S1, S2, S3 and M12 run in parallel. From M12 on, one milestone at a time changes the code, since they touch the
same files. The prototypes of the studies are not merged, only their findings.

### S1 Buffers and the cost of rendering

- At 176.4 and 192 kHz with sound on 8 channels: missed frames and latency with buffers of 512, 1024, 2048 and 4096
  frames, with load and screen saver apart from each other (F-128 mixed them). At 48 and 96 kHz also 128 and 256.
- Whether the margin of 256 frames should be a time too.
- A prototype of the convolver that leaves out silent channels: time of a callback with 2, 6 and 8 channels sounding.

Starting point for the steps: the middle one is 512 frames up to 48 kHz, 1024 up to 96 kHz and 2048 above; the
others are half and twice that, within what the device allows.

**Done when** FINDINGS.md has the measurements, a proposal for the three steps and the default, and what leaving out
silent channels saves. The user decides on the default, since it may cost latency.

### S2 Speaker setup in Audio MIDI Setup

- Which setups can be chosen for Virtual Speakers, and what happens to `kAudioDevicePropertyPreferredChannelLayout`
  then, with the property settable in the driver and not.
- Whether another process is told of the change, and whether the choice survives a restart of coreaudiod and a new login.
- On which channels QuickTime Player, VLC and Safari play then, also with regard to the side channels in F-130.

If the daemon can read the setup as an ordinary client of the HAL, the shared memory protocol need not change.

**Done when** FINDINGS.md says how it could be done and whether it is worthwhile. Saving work is not the reason for
it: leaving out silent channels (M13) does that without any setup.

### S3 Design of the app

- Two or three designs as pictures, one chosen by the user, and its view of the speakers from above as a prototype to try.
- Covers the tabs, the view from above, choice, import and removal of an HRTF, the room, the levels, the three buffer steps,
  and speakers that a setup leaves out.
- Limits: SwiftUI of macOS 12, the smallest window of 440 by 360, dark mode, keyboard and VoiceOver.

Starting point: a tab "Speakers" that shows what belongs to the chosen HRTF, with the HRTF at the top, the listener in a circle of
speakers, and the room.

**Done when** the user has chosen, and there is a draft of SPEC 13 with pictures.

### M12 Settings for each HRTF

- Settings file, daemon, control protocol, CLI and the app's model; the app looks as before.
- An old settings file is read, and its values belong to the HRTF chosen in it. An HRTF used for the first time starts with
  the defaults. Its values go when it is deleted and stay when it is imported again.
- An angle or room that is still under way in the app when the HRTF changes must not end up with the other HRTF.
- If the shipped HRTF stands in for a damaged one, it is played with its own values.
- The list of open source licenses no longer has the project itself in it.

**Done when** all of this is tested, and on both machines a change of the HRTF during a sound changes the values with it without
a late or lost frame.

### M13 Silent channels, three buffer steps

- The convolver leaves out channels that are silent and have died away. The output is the same as before, from the first
  sample of a channel to the end of its room.
- The three steps from the settings file to the CLI, chosen anew at every rate, with the middle one as the default. The margin
  stays 256 frames at every rate (F-134). In frames, within what the device allows:

  | Output's rate | Low latency | Middle | Stable |
  |---|---|---|---|
  | up to 48 kHz | 256 | 512 | 1024 |
  | 88.2 and 96 kHz | 512 | 1024 | 2048 |
  | 176.4 and 192 kHz | 1024 | 2048 | 4096 |

**Done when** every step works at every rate on both machines, and the results of S1 at 176.4 and 192 kHz are confirmed.

### M14 Following the speaker setup

Withdrawn by the user on 2026-12-29, after S2. It could be done, but macOS and the players already act on the setup before the
sound gets to the driver, so following it gives the user nothing (F-146). What remains is the hint in M15.

### M15 New design of the app

- The design that the user chose in S3 out of three, as a prototype to try: the tabs "Output", "Speakers" and "Operation", with "Speakers"
  as the settings of the chosen HRTF and a view from above (SPEC 13). Not chosen: a list of the HRTFs beside a smaller circle, and one
  page with the output, a large circle and the HRTF together.
- The three steps of the buffer, with the latency of each.
- **Hint about the speaker setup**: if the setup stored for Virtual Speakers is neither "7.1 Rear Surround" nor "5.1 Surround", the
  app says so, with a button that sets "7.1 Rear Surround". 5.1 is left out because it has a use with VLC (F-147). Nothing is set back
  without the user. The daemon reads the setup as a client of the HAL, listens for changes, also after a restart of coreaudiod (F-141),
  and reports it in its state; the driver and the shared memory protocol stay as they are.

**Done when** the chosen design is there, every item of SPEC 13 works on both machines, and the user has tried it.

### M16 Acceptance

**Done when** `tests/acceptance.sh` covers what is new, the targets in SPEC 9 are met, and the user has listened with real
apps.

## Phase 4

Not specified yet.

- **Installer and uninstaller**: Developer ID signing, notarization, upgrades between protocol versions,
  `vspk` on the `PATH`.
- **Release requirement for routers**: team and signing identifier, only for builds without development
  commands (SPEC 7.1), and without the test client.
- **Settings of the rendering as a file**: export and import in JSON, with a version of the format, so that later versions
  can read old files; what is missing gets its default. It holds the angles, the room and which HRTF: the shipped one, or
  the SHA-256 of the SOFA file. The hash decides; the path is only a hint where to look, since files move and a path contains the
  user's name. The daemon has to keep both when it imports a SOFA file, which it does not do yet. The daemon's own
  `settings.plist` stays what it starts with.
- **Angles for left and right separately**, if there is a need.

Withdrawn: a second virtual device for system sounds, which would never cut off the beginning but
give no latency guarantee (FINDINGS R-9).

## Working in sessions

- One milestone is one session (M3 may be two), started from a coordinating session that keeps these documents
  and checks the results. Start from the milestone's section here, the
  spec sections it names, and `CLAUDE.local.md`.
- Hardware is exclusive: only one session at a time installs or tests on a machine. A parallel
  session (M3a, M7) works in its own worktree and runs unit tests only.
- Use subagents within a session for independent pieces: reading reference code, writing tests
  from the spec without seeing the implementation, and reviewing the finished diff, especially
  realtime code and the driver's locking.
- At the end of a session: tests pass, the status table above is updated, new measurements are
  in FINDINGS.md, changed decisions are in SPEC.md, everything is committed.
