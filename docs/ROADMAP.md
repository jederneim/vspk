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
| M6 | One-command test run, endurance, acceptance | planned |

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

Not specified yet; each needs its own spec first.

- **DSP**: binaural rendering behind the processor interface (SPEC 5.5), HRTF loading, headroom.
- **Router app**: menu bar app in Swift on the C API; output, mode and app selection; start at
  login.
- **Installer and uninstaller**: Developer ID signing, notarization, the release requirement for
  routers, upgrades between protocol versions.
- **System sound device** (undecided): a second virtual device that never cuts off the beginning
  but gives no latency guarantee, by letting the start delay become latency. Useful only if
  `on-demand` is a common choice and its losses are audible in alert sounds. M5 measured 4-125 ms, depending on
  the output, and recommends against the device (FINDINGS F-88 and after); the user decides.

## Working in sessions

- One milestone is one session (M3 may be two). Start from the milestone's section here, the
  spec sections it names, and `CLAUDE.local.md`.
- Hardware is exclusive: only one session at a time installs or tests on a machine. A parallel
  session (M3a) works in its own worktree and runs unit tests only.
- Use subagents within a session for independent pieces: reading reference code, writing tests
  from the spec without seeing the implementation, and reviewing the finished diff, especially
  realtime code and the driver's locking.
- At the end of a session: tests pass, the status table above is updated, new measurements are
  in FINDINGS.md, changed decisions are in SPEC.md, everything is committed.
