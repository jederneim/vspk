# Virtual Speakers (vspk)

A virtual multichannel output device for macOS. What apps play to it is handed over
shared memory to a router, which renders it to two channels on a physical device. Phase 2 adds binaural
rendering, a per-user daemon and a settings app.

## Documents

- [docs/SPEC.md](docs/SPEC.md): what to build. The source of truth for behavior and names.
- [docs/ROADMAP.md](docs/ROADMAP.md): milestones, exit criteria, how sessions are split.
- [docs/TESTING.md](docs/TESTING.md): passwordless deployment, test layers, pass criteria.
- [docs/FINDINGS.md](docs/FINDINGS.md): measured facts (F-numbers) behind the design. Read
  the cited items before changing a decision that rests on them.
- `CLAUDE.local.md` (not tracked): the test Mac's address, devices and quirks. If it is
  missing (e.g. in a worktree), read it from the main checkout.

If the implementation has to differ from the spec, change the spec in the same series of
commits and say why. Add new measurements to FINDINGS.md under the next free number.

## Rules

- Comments, documents and commit messages are in English.
- Tracked files are self-contained: do not refer to files outside this repository. Copy or
  summarize what is needed.
- Tracked files never name the test Mac (host, user, device UIDs). Scripts take
  the ssh destination from `VSPK_REMOTE`.
- New source files start with `SPDX-License-Identifier: BSL-1.0`. Files derived from Apple's
  NullAudio sample use `BSL-1.0 AND MIT` and keep Apple's copyright (LICENSES/NullAudio.txt).
- The only third-party code allowed is libmysofa, vendored at a fixed version. Nothing but the `import-hrtf`
  process may call it (SPEC 5.9). License texts of everything shipped go to `LICENSES/`.
- Nothing in a release returns audio to other programs: commands that do are development commands (SPEC 7.1),
  and the control protocol carries none.
- Deployment target macOS 12.0, arm64 and x86_64.

### Realtime code

Applies to the driver's IO operations and `GetZeroTimeStamp`, and to the router's render
callback, including any processor it calls:

- No locks, allocation, system calls, logging, Objective-C or Swift.
- Never wait for the other side. Read shared memory with atomics; on bad data keep the last
  good value.
- The driver's `StartIO` never waits for the router (F-20).

### Commits

- One meaningful change per commit; the tree builds and its tests pass at each one.
- End the message with a trailer naming the tool and model actually used:
  `Assisted-by: <Tool>:<Model>`, e.g. `Assisted-by: Claude:claude-opus-5.6`.
- Do not add `Co-authored-by:` trailers.

## Test machines

The development VM and the test Mac are disposable, but shared: only one session at a time may
install the driver, restart coreaudiod or run hardware tests on a given machine. Privileged
steps go through the `devctl` wrapper (docs/TESTING.md); never ask for or handle a password.
