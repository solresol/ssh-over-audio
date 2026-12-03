# IMPROVEMENTS.md

*Analysis date: 2026-07-11*

ssh-over-audio aims to tunnel SSH over non-TCP transports, focused on spread-spectrum audio transmission. As of today it is an early-stage skeleton: a single Go module (`audioproxy`, Go 1.21.5) whose `audioproxy/main.go` is 23 lines — `main()` initializes PortAudio, spawns two goroutines that are empty TODO stubs (`microphoneReader`, `audioWriter`), prints "audioproxy placeholder", and exits. No modem, no framing, no SSH plumbing exists yet. The last commits (adding portaudio) are from the Sweep-bot era; the working tree is clean.

## Bugs & Fixes

1. **`main()` exits immediately** — `audioproxy/main.go` launches `microphoneReader()` and `audioWriter()` as goroutines and then returns, so even once they are implemented they will never run. Add a `sync.WaitGroup`, channel, or `signal.NotifyContext` wait before exit.
2. **PortAudio errors ignored** — `portaudio.Initialize()` returns an error that is discarded. On a machine without an audio device (e.g. CI) this fails silently. Check and report it.
3. **`go.mod` marks portaudio as `// indirect`** although it is imported directly in `main.go`. Run `go mod tidy` to fix. Also consider bumping `go 1.21.5` (EOL) to a current toolchain (1.23+).

## Core Missing Functionality (the real roadmap)

The project name promises far more than the code delivers. Suggested implementation order:

1. **Implement the two stubs**: real PortAudio input/output streams with a ring buffer of samples (the comments already specify 100 ms read / 50 ms write chunks).
2. **Modem layer**: start with a simple, debuggable modulation (AFSK/FSK at ~300–1200 baud) before attempting spread spectrum (DSSS with a PN sequence). Keep the modulator/demodulator pure functions over `[]float32` so they can be unit-tested without audio hardware.
3. **Framing & reliability**: preambles for symbol sync, CRC per frame, ARQ or FEC (e.g. convolutional/Reed–Solomon) — audio channels are lossy and SSH's TCP-like expectations need a reliable byte stream underneath.
4. **SSH integration**: expose the audio link as a local TCP listener (`localhost:2222` → audio → remote `sshd`) or as a `ProxyCommand`-compatible stdin/stdout binary — the latter is much simpler and idiomatic (`ssh -o ProxyCommand='audioproxy client' host`).
5. **Loopback mode**: a `--loopback` flag that pipes modulator straight into demodulator (no sound card) is the single most valuable dev/test feature to build early.

## Testing

- There are zero tests. Once the modem is pure-function code, add `go test` coverage: modulate→demodulate round trips, round trips with injected noise/attenuation/clock drift, CRC rejection.
- `.github/workflows/build.yml` exists; ensure it runs `go vet` and `go test ./...`, and installs the portaudio C dev headers (`libportaudio2 portaudio19-dev` on ubuntu runners) or gates hardware-dependent code behind a build tag so CI can test the DSP core without a sound card.

## Documentation

- `README.md` is two lines. Add: project goal and threat/usage model (why audio? air-gapped links? radios? phone lines?), architecture sketch (audio I/O → modem → framing → SSH), build prerequisites (PortAudio system library — CGo dependency worth calling out for macOS `brew install portaudio`), and usage examples once a CLI exists.
- Document the intended spread-spectrum design (chip rate, PN sequence, bandwidth) even as a draft — it will drive every implementation decision.

## Housekeeping / Modernization

- **Remove `sweep.yaml`** (and the sweep issue template): Sweep AI is defunct and the config is dead weight from 2023-era commits.
- Move the module to the repo root or rename module path to `github.com/solresol/ssh-over-audio/audioproxy` so `go install` works naturally.
- Add a `.gitignore` for built binaries.
- No secrets or credentials found in the repo — nothing to remediate there.

## Quick Wins

- `go mod tidy` + toolchain bump (5 minutes).
- Block `main()` on a signal and check the `Initialize()` error (10 minutes).
- Delete `sweep.yaml` (1 minute).
- Write the loopback modem skeleton with one round-trip test — this converts the repo from placeholder to a working proof of concept and unblocks everything else.
