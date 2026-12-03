# Test infrastructure

This file records the physical machines and audio paths available for
end-to-end testing. Keep stable inventory separate from dated observations:
attached devices, host addresses, and the selected system audio device can
change between test runs.

The project-wide success criteria and priority order are in
[DESIGN_GOALS.md](DESIGN_GOALS.md).
Keep machine names, addresses, and connection details in the gitignored
`LOCAL_MACHINES.md`.

## MacBook Air (macOS)

- **Role:** local development machine and one endpoint for over-the-air audio
  tests.
- **Audio inputs:**
  - Blue Yeti, reported by macOS as `Yeti Stereo Microphone`. This is the
    preferred microphone for initial tests.
  - Built-in `MacBook Air Microphone`. macOS enumerates it, but its acoustic
    usability with the laptop lid closed is not yet established.
- **Audio outputs:**
  - Built-in `MacBook Air Speakers`.
  - A Bluetooth Wonderboom can be powered on for tests. Do not assume it is
    connected or selected without checking it during the test run.
  - The Yeti also exposes a stereo output device, normally for its headphone
    monitor.

## Haiku / Windows dual-boot machine

- **Role:** second physical endpoint.
- **Haiku boot:**
  - Use the operating system and SSH host identity to distinguish the booted
    system.
  - A microphone is now attached through the USB audio path. Haiku's raw
    `multi_audio` interface reports one 48 kHz input channel, and it has
    captured transmissions played through the Wonderboom across the room.
  - Audio output is available through an Audio-Technica `ATR2x-USB` USB audio
    device, enumerated by Haiku as `USB Audio` and
    `/dev/audio/hmulti/usb/1`. A speaker is attached for playback.
  - `USB Audio` is the intended system-default output. After tests that change
    Media Kit routing, restore and verify `USB Audio`; do not leave HD Audio as
    the default.
- **Windows boot:**
  - Treat this as a separate SSH host identity from the Haiku boot because the
    machine dual-boots.
  - On 2026-08-02 it ran Windows build `10.0.22631.6199` and accepted
    key-based SSH.
  - The native MSYS2 UCRT64 build passed the deterministic regression and
    decoder self-tests. See [WINDOWS.md](WINDOWS.md) for the bundle setup.
  - PortAudio enumerates the ATR2x-USB through four Windows host APIs. From an
    SSH session, the usable duplex pair is `Windows WDM-KS/Microphone
    (ATR2x-USB)` and `Windows WDM-KS/Speakers (ATR2x-USB)`, both at 44.1 kHz;
    the nominal MME default capture endpoint fails to open.

## Access and test notes

- On 2026-07-30, a stale SSH alias pointed at the Windows address and timed
  out. Direct SSH to the Haiku hostname worked.
- Before an acoustic test, record the selected input/output devices, sample
  rates, and physical placement. Device presence alone does not prove that
  audio is routed through it.
- Start with brief, moderate-level tones and capture a quiet baseline before
  playback. Confirm reception from the recording (for example, by finding the
  transmitted frequency above the baseline), not merely from a successful
  playback command.

### 2026-07-30 audio smoke test

- macOS enumerated the Yeti as a two-channel, 44.1 kHz input and made it the
  default input device. A short capture from it succeeded.
- Haiku's system-default media output was `HD Audio`, not the USB interface.
  The USB driver could nevertheless be opened directly at
  `/dev/audio/hmulti/usb/1`.
- The USB driver identified itself as `USB Audio` and reported two output
  channels, one input channel, 44.1/48 kHz output, and 16-bit samples. Its
  speaker mixer was unmuted, with both output gains at -10.5 dB.
- Two four-second, 997 Hz test signals were written directly to the USB
  playback buffers. Both driver-level runs completed, first at amplitude 0.08
  and then at 0.25.
- The simultaneous Yeti recordings did **not** contain a sustained 997 Hz
  component that can be attributed to either playback run. The result
  therefore verifies Yeti capture and software-to-USB-driver playback
  separately, but not the complete USB speaker -> air -> Yeti path.
- At 18:14, a follow-up signal consisting of three one-second 997 Hz beeps was
  written directly to the USB device at amplitude 0.5. Greg heard the beeps.
  This confirms the USB driver -> ATR2x-USB -> speaker -> air path.
- A subsequent stereo recording selected the physical
  `Yeti Stereo Microphone` directly through AVFoundation, bypassing the
  separate `krisp microphone` virtual input. It detected all three 997 Hz
  bursts at 2.40-3.35, 3.80-4.80, and 5.25-6.15 seconds in the captured audio.
  Peaks were approximately -26 dBFS on both channels, compared with a median
  997 Hz level of -96.4 dBFS during the lead-in. This confirms the complete
  Haiku USB driver -> ATR2x-USB -> speaker -> air -> Yeti capture path.

### 2026-07-30 low-volume spread-spectrum exploration

- Receivers did not use a coordinated start time. Each packet began with a
  known preamble, and the decoder searched the complete Yeti recording for its
  correlation peak.
- A 14 kHz direct-sequence spread-spectrum packet at amplitude 0.05 carried
  `HAIKU` plus CRC-16. Greg heard it; the Yeti showed only a slight high-band
  energy increase and the frame did not decode.
- An 11-18 kHz binary chirp-spread packet at amplitude 0.05 was not among the
  transmissions Greg reported hearing. Its preamble and frame were too weak
  for a reliable decode.
- A 4-8 kHz binary chirp-spread packet at amplitude 0.01 was audible. Its
  preamble was acquired on both Yeti channels, but the payload failed CRC-16.
- A more robust 11-18 kHz packet used amplitude 0.10, a one-second preamble,
  200 ms data chirps, and 50 ms guard intervals. Its preamble produced the same
  start point on both Yeti channels. A noncoherent spectrogram-ridge decoder
  found a consistent up/down-chirp inversion; after resolving that ambiguity,
  the payload byte was correctly recovered as `0x48` (`H`). The received CRC-8
  byte was `0x9F` rather than `0xFF`, so the frame was not valid. Greg did not
  think he heard this fourth transmission.
- This exploration established that absolute inaudibility is not the useful
  optimisation target. Subsequent work should prioritise survival through a
  mobile telephone call and listener comfort, as specified in
  [DESIGN_GOALS.md](DESIGN_GOALS.md).

### 2026-07-30 voice-band comfort and stream tests

- Three short voice-band candidates were played at peak amplitude 0.025:
  two-frequency FSK, alternating chirps, and a four-tone sequence. The Yeti
  captured all three. Greg described all three as fine and even somewhat
  pleasant.
- A 4-FSK rate sweep then transmitted deterministic framed payloads at nominal
  raw rates of 50, 100, 200, 400, and 800 bit/s. Each frame included a
  preamble, header, payload, and CRC-16. All five modes passed in a noiseless
  software loopback. None produced a CRC-valid frame over the Haiku endpoint
  speaker -> room -> Yeti path.
- A second sweep used two-frequency FSK with Manchester coding to provide an
  explicit transition inside every data bit. Its nominal raw information rates
  and software-loopback payload rates were:

  | Raw rate | Payload | Acquisition | Framed payload rate |
  | ---: | ---: | ---: | ---: |
  | 20 bit/s | 16 bytes | 1.60 s | 1.38 bytes/s |
  | 40 bit/s | 32 bytes | 0.80 s | 3.56 bytes/s |
  | 80 bit/s | 64 bytes | 0.40 s | 8.30 bytes/s |

  All three frames passed CRC-16 in software loopback. None passed CRC over
  the acoustic path.
- With the current preamble, seven-byte header, and two-byte CRC, a frame
  carrying one payload byte has the following ideal timing before processing,
  acknowledgements, retransmissions, or SSH framing:

  | Raw rate | One-way frame time | Minimum stop-and-wait round trip |
  | ---: | ---: | ---: |
  | 20 bit/s | 5.60 s | 11.20 s |
  | 40 bit/s | 2.80 s | 5.60 s |
  | 80 bit/s | 1.40 s | 2.80 s |

- A final 20 bit/s retry replaced the periodic preamble with a non-periodic
  acquisition sequence and doubled the amplitude of the weaker 1,800 Hz
  carrier to 0.05 while retaining 0.025 at 900 Hz. The ordinary decoder
  acquired 121 of 144 known synchronisation chips but decoded 78 of 200 frame
  bits incorrectly. An oracle-aided diagnostic using the known complete frame
  found a better timing alignment but still had 31 errors in 200 bits and
  failed CRC-16.
- The final take initially appeared to show a fast Haiku sample clock: its
  nominal 11.605-second active frame occupied roughly 9.5 seconds in the
  recording while its carrier frequencies remained recognisable. The
  controlled comparison on 2026-07-31 below instead indicates skipped,
  overwritten, or misordered content buffers: clean tone pitch and playback
  wall time were preserved while the content pattern was shortened. A receiver
  still needs elastic timing recovery and discontinuity detection; a fixed
  symbol grid is insufficient.
- The demonstrated acoustic application goodput remains **0 bytes/s** because
  no complete frame has passed CRC. The software-loopback figures are
  engineering targets, not measured SSH throughput.
- The transmitters and offline decoders used for these tests are retained in
  [`experiments/`](experiments/). Round-trip latency, acknowledgements, and
  retransmission cost remain unmeasured until a return audio path exists.

### 2026-07-31 spread-spectrum sound audition

- A three-part deterministic spread-spectrum audition was played through
  Haiku endpoint's ATR2x-USB output and captured directly from the Yeti on the
  MacBook.
  Each part had a nominal duration of 4.8 seconds, with 1.5 seconds of silence
  between parts:

  | Order | Waveform | Parameters | Nominal raw rate | Peak amplitude |
  | ---: | --- | --- | ---: | ---: |
  | 1 | 16-ary cyclic chirp spread spectrum | 600-2,800 Hz; 160 ms symbols | 25 bit/s | 0.025 |
  | 2 | 16-ary cyclic chirp spread spectrum | 600-2,800 Hz; 40 ms symbols | 100 bit/s | 0.025 |
  | 3 | Direct-sequence spread spectrum | 1,700 Hz carrier; 1,200 chips/s; 32 chips/bit | 37.5 bit/s | 0.018 |

- Analysis of the generated 48 kHz PCM found 99.96%, 99.86%, and 96.33% of
  the respective signals' energy within 300-3,400 Hz. The two cyclic-chirp
  signals placed 98.89% and 97.94% within their intended 600-2,800 Hz band.
  The generated peak was 0.02499, so the source did not clip.
- The raw USB device was configured for 48 kHz for this test. The direct Yeti
  capture was two-channel, 44.1 kHz, and peaked at -32.9 dBFS. Playback and
  recording processes both returned success, and all three sections are
  visible in the recording.
- Native 48 kHz operation did not remove the content-timing anomaly. At a
  voice-band energy threshold halfway between the recorded signal and
  room-noise levels, the three nominal 4.8-second active sections occupied
  approximately 4.44, 4.46, and 4.44 seconds. Consecutive section starts were
  approximately 5.86 and 5.84 seconds apart rather than the nominal 6.30
  seconds. Thresholding makes the absolute active durations approximate, but
  the repeated start-to-start measurement indicates that the transmitted
  content timeline was about 7% short. The controlled comparison below
  distinguishes this from sample-clock acceleration.
- These signals contain deterministic data-like symbol sequences, but this was
  a listening comparison only. No spread-spectrum decoder was run, so this
  trial establishes physical capture but not data delivery or throughput.
- Greg described all three signals as fine and "kind of nice", with no
  objectionable variant. The recording was mostly dominated perceptually by
  Claire sniffing in the background while she had a cold. This is useful
  positive comfort evidence, but the substantial human background noise makes
  the capture unsuitable as a clean channel-performance or decoding
  benchmark.
- The transmitter is retained as
  [`experiments/haiku_spread_spectrum_audition.cpp`](experiments/haiku_spread_spectrum_audition.cpp).

### 2026-07-31 Haiku USB audio timing comparison

- The comparison used a nominal 7.25-second, 48 kHz pattern: three 1.25-second
  bursts of 997 Hz separated by 0.75 seconds of silence, with one second of
  silence at each end. The same generated pattern was sent through Haiku's
  Media Kit and three direct `multi_audio` buffer-handling variants, then
  recorded from the physical Yeti on the MacBook.
- A separate ten-second discarded Yeti capture reported 10.00 seconds of media
  for 10.01 seconds of elapsed capture time. This makes a roughly 6% MacBook
  recording-clock error an implausible explanation for the received pattern.
- The repeatable analyzer fitted an affine map from the reference pattern to
  each recording and estimated pitch in the centre of each fitted burst:

  | Haiku path | Process wall time | Fit correlation | Content-timeline scale | Burst spacing | Mean carrier pitch |
  | --- | ---: | ---: | ---: | ---: | ---: |
  | Media Kit to saved `USB Audio` output | 8.192 s | 0.948 | 0.9386 | 1.877 s | 997.0 Hz |
  | Raw, preceding cycle selected by cycle number | 7.363 s | 0.940 | 0.9399 | 1.880 s | 996.6 Hz |
  | Raw, preceding cycle advanced by played-frame counter | 7.405 s | 0.909 | 0.8590 | 1.718 s | 997.0 Hz |
  | Raw, current cycle selected by cycle number | 7.363 s | 0.944 | 0.9400 | 1.880 s | 1003.2 Hz |

- The Media Kit and clean raw-cycle recordings therefore agree: nominally
  two-second-separated content events arrived about 1.88 seconds apart, but a
  nominal 997 Hz carrier remained approximately 997 Hz. A playback oscillator
  running 6% fast would instead raise the carrier to about 1,057 Hz. Together
  with the near-expected raw process duration, the evidence indicates content
  buffers being skipped, overwritten, duplicated, or delivered out of order,
  followed or interspersed with extra silence. It does **not** indicate that
  the USB sample oscillator itself is running 6% fast.
- The equivalent result through Media Kit makes the custom raw client an
  insufficient explanation. Both paths ultimately use Haiku's USB
  `multi_audio` driver. Changing which reported buffer cycle the raw client
  fills did not repair the clean pattern; the counter-driven and current-cycle
  variants introduced additional content or phase damage.
- The driver returned two playback buffers and two recording buffers even when
  the raw-cycle test requested zero recording buffers. It generated 174-176
  recording-only exchanges during each 176-event playback run. Consequently,
  the current ATR2x-USB driver cannot be tested in a truly playback-only mode
  without a driver change.
- Driver-reported playback frame counters were continuous and showed no cycle
  skips in these runs, but the associated timestamps were not credible: three
  otherwise similar raw tests yielded zero elapsed driver time, 7.36 seconds,
  and 19.08 seconds. The acoustic reference pattern is therefore stronger
  evidence of delivered content timing than those timestamps.
- The recent kernel log did not record a steady-state USB missed-service or
  processed-buffer-overflow error during the comparison. It contained one
  generic buffer-processing error and zero-length cancelled transfers around
  intentional media-service stops and restarts. The lack of a specific
  steady-state log message does not explain away the repeatable acoustic
  corruption.
- Media Kit initially continued routing to HD Audio after the saved output was
  changed. Restarting Haiku's media services activated the `USB Audio` route.
  HD Audio was mistakenly restored after the comparison; on 2026-08-02 this
  was corrected. The saved and live default is now USB Audio, and both HD
  Audio and USB Audio consumer nodes are live.
- The transmitter and analyzer are retained as
  [`experiments/haiku_audio_timing_comparison.cpp`](experiments/haiku_audio_timing_comparison.cpp)
  and
  [`experiments/analyze_audio_timing_comparison.py`](experiments/analyze_audio_timing_comparison.py).
  The four WAV captures and execution logs are in `/tmp` on the MacBook and
  should be treated as ephemeral test artifacts.

### 2026-08-02 bidirectional modem and SSH transport trial

- The MacBook used `WONDERBOOM 2` as its 44.1 kHz output and
  `Yeti Stereo Microphone` as its 44.1 kHz input. Haiku used the ATR2x USB
  device's raw 48 kHz input and two-channel output.
- Haiku's PortAudio/Media Kit input opened but returned zero-valued captures.
  The working implementation therefore uses `/dev/audio/hmulti/usb/1`
  directly on Haiku. That raw device is exclusive: the media server and its
  add-on server were stopped for each modem run and restarted afterward.
- Both systems used persisted listener identifiers. The listener identifier
  determines the acquisition and hopping patterns. SSH handles authentication
  and encryption.
- CRC-valid, exact payloads were delivered in both directions. The final
  focused Haiku-to-MacBook trial delivered all 40 bytes of
  `0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcd`, repairing nine erased bytes.
- The ordinary macOS OpenSSH client was connected directly to `audiomodem`
  through `ProxyCommand`. No client-side TCP listening port was used. Haiku's
  listener attached the far end to its local `sshd` on port 22.
- The acoustic transport exchanged both OpenSSH banners and multiple binary
  key-exchange fragments in both directions. It reached
  `SSH2_MSG_KEXINIT`, but the authenticated command was not completed before
  work moved to deterministic simulation. This is evidence of SSH framing
  over the acoustic byte stream, not a completed SSH login.
- Repeatable failures included long-frame burst corruption, false timing-pilot
  locks, deterministic frequency-path errors on identical retries, and stale
  capture cleanup erasing the beginning of delayed retries. These observations
  drove per-nibble pilots, asymmetric 96/40-byte payload limits, hop epochs,
  idempotent link setup, and prefix-only capture cleanup.

### 2026-08-02 Windows modem and ProxyCommand trial

- The native UCRT64 executable used the ATR2x-USB microphone and speakers via
  `Windows WDM-KS`. MME and DirectSound capture failed from the SSH service;
  selecting the host API by name made the working route repeatable.
- The MacBook used the Yeti input and, after reconnecting it, `WONDERBOOM 2` output.
  The fallback MacBook speaker also delivered a valid HELLO, but with a higher
  error count.
- Windows decoded the acoustic HELLO, opened its local OpenSSH service, and
  returned the exact 33-byte `SSH-2.0-OpenSSH_for_Windows_9.5` banner. The
  ordinary macOS OpenSSH client accepted that banner through `ProxyCommand`.
- Windows then decoded an exact 96-byte binary client KEX frame and returned
  the first 40 bytes of its binary key exchange. This reached
  `SSH2_MSG_KEXINIT`; authentication and the requested command were not
  completed.
- Opening local `sshd` immediately after HELLO allowed its pre-banner timeout
  to expire during an acoustic retry. The bridge now defers the TCP connection
  until the first transport data frame is valid.
- Fast and room probes showed the same asymmetric boundary as Haiku. Shorter
  Wonderboom-to-Windows frames can validate, while Windows-to-Yeti
  acknowledgements at the shorter timing remain unreliable. Probes now retry across hop
  epochs and duplicate probes receive idempotent acknowledgements; bootstrap
  remains the demonstrated bidirectional profile.

### 2026-08-02 deterministic channel simulator

- The production modem now has an in-memory, seed-replayable simulator. It
  exercises the same waveform and decoder used by physical audio.
- The required regression presets cover a clean path, clock drift, and mild
  periodic content drops/repeats. Exploratory presets model the measured Haiku
  0.94 content timeline, a narrowband telephone path, and overlapping packets.
- The first clean seeded run exposed a deterministic false timing-pilot lock:
  one profile nibble was wrong even with no impairment. Restricting the
  per-nibble pilot search to half a symbol corrected the defect; the replay
  then passed 8/8 varied payload/epoch trials, and the initial four-trial
  regression passed every clean, drift, and mild-discontinuity packet.
- Simulator design, commands, presets, and limitations are documented in
  [`SIMULATOR.md`](SIMULATOR.md).

### 2026-08-06 Windows/Wonderboom physical profile sweep

- Source and Makefile hashes matched between the MacBook and the native Windows
  UCRT64 build. The MacBook used Yeti input and Wonderboom output. Windows used
  the ATR2x WDM-KS input/output pair.
- Single-frame tests established a directional threshold. Wonderboom-to-Windows
  delivered 32-byte frames at 24 ms symbols. Windows-to-Yeti failed at 18,
  24, and 30 ms, then delivered at 36 ms. The 45 ms room profile continued to
  work both ways.
- Selected-profile long-frame tests delivered exact 79-byte payloads in both
  directions. After increasing Cauchy parity, Wonderboom-to-Windows also delivered
  exact 96-byte payloads at the previously failing hop epochs 7 and 0;
  Windows-to-Yeti delivered an exact 40-byte payload at its previously
  failing epoch 0.
- Link state now carries independent transmit and receive profiles. The tested
  pair was `--tx-profile room24 --rx-profile room36` from the MacBook. At this
  stage `HELLO_ACK` used the requested return profile. The later 2026-08-15 trial
  showed that this can lose handshake phase and moved control replies back to
  bootstrap.
- An in-band profile-probe experiment exposed a phase ambiguity after a lost
  acknowledgement: the peers could enter different fallback phases. Explicit
  directional selection remains in place until negotiation has numbered,
  retry-safe phases.
- A rolling-capture defect repeatedly selected an earlier irrecoverable frame
  instead of a later retry. Failed frames now expose a consumed boundary, and
  the receiver discards only that prefix. A deterministic concatenated
  failed-frame/retry self-test covers the behaviour.
- Ordinary macOS OpenSSH through `ProxyCommand` accepted the exact Windows
  banner. With the asymmetric profiles it sent multiple 96-byte KEX chunks
  and received multiple 40-byte server KEX chunks. The authenticated
  `hostname` command was not completed during this run. Successful maximum
  frames still take about 35 seconds each, so stop-and-wait remains far below
  modem-era throughput even after the reliability improvement.

### 2026-08-07 directional virtual calibration

- No audio devices were opened. Existing room captures were analysed offline,
  and all protocol trials used the in-memory production waveform and decoder.
- Five saved Windows-to-Yeti captures show a stable roughly 15 dB spread
  across the 16 modem tones. Tones near 910, 1,345, and 1,780 Hz are favoured;
  tones near 765, 2,070, and 2,505 Hz are weak. This gives a waveform-level
  mechanism for confident, hop-dependent errors after room reflections.
- Directional simulator presets now include per-tone response, four-tap room
  tails, flat-magnitude phase dispersion, band limiting, low-level noise,
  timing scale, and short content drops/repeats. The simulator continues to
  call the production modulator and demodulator and does not inject decoded-
  symbol errors. The combined simulated 16-tone response is within 1.4 dB of
  every offline physical relative-tone measurement.
- The seed-20260806 epoch sweep delivered Windows-to-Yeti frames at 0/8
  (`fast`), 5/8 (`room24`), 5/8 (`room30`), 8/8 (`room36`), and 6/8 (`room`).
  A second 40-byte `room36` corpus delivered 5/8 and produced protected-body
  failures after successful acquisition, including failed frames with 21 and
  22 repaired bytes versus 23 in the selected physical example.
- `make test-calibration` now enforces broad directional thresholds. The saved
  evidence, exact spectral measurements, virtual corpus, and next physical
  calibration goals are in
  [`experiments/2026-08-06-room-calibration.md`](experiments/2026-08-06-room-calibration.md).

### 2026-08-15 MacBook/Windows physical calibration and SSH trial

- Baselines were retained for the Yeti and Windows ATR2x inputs. Household
  transients, including barking, peaked at -28.79 dBFS on the Yeti, but the
  best false receiver-keyed preamble was only 9/31.
- Every deterministic single-frame trial retained both the exact transmitted
  reference and raw received WAV. The MacBook loudspeakers were cleaner than
  the Wonderboom in the current placement and delivered an exact 96-byte
  `fast` frame. The reverse link failed at `room30` and delivered 40-byte
  `room36` frames with 18 to 24 repaired bytes.
- The current Windows-to-Mac spectral path has a deep 1,780 Hz notch and is
  materially different from the 2026-08-06 response. New dated-placement
  simulator presets preserve both calibrations. The current return preset
  delivers 4/8 `room30` epochs, 8/8 `room36` fixed epochs, and 19/20 `room36`
  frames in a deterministic transient-noise corpus.
- The first integrated trial found a handshake phase loss after a failed
  acknowledgement. `HELLO_ACK` now uses bootstrap, data-profile/bootstrap
  retries alternate, and duplicate control messages remain idempotent.
- The revised handshake completed in the second trial. OpenSSH exchanged exact
  banners and sustained repeated 96-byte client and 40-byte server KEX chunks
  over physical audio, including retry recovery in both directions. Sequences
  1 through 20 completed before physical testing was deliberately paused for
  a changing room-noise condition; authentication was not reached.
- A confirmed corrupt response could previously wait for the full 110-second
  outer deadline even though stop-and-wait made later progress impossible.
  Packet-mode receive now drops the corrupt frame boundary and returns the
  failure immediately so the caller can retransmit.
- A high-parity `room45` fallback and optional listener turnaround guard are
  ready for the next authorised physical session. The guard tests whether the
  Yeti/front end needs recovery time after hearing the local MacBook packet;
  it is configurable rather than assumed.
- Exact physical and virtual results, response tables, and evidence limits are
  in [`experiments/2026-08-15-macbook-windows-calibration.md`](experiments/2026-08-15-macbook-windows-calibration.md).

### 2026-08-18 built-in-speaker repeatability calibration

- With the Wonderboom off, the MacBook Air built-in speakers delivered four
  out of four exact 96-byte `fast` frames to the Windows ATR2x input at hop
  epochs 0, 2, 4, and 6. The frames needed one, six, two, and two repaired
  bytes respectively.
- The paired transfer response was stable to 0.10 dB RMS within the session,
  but differed from the 2026-08-15 MacBook state by 5.24 dB RMS. It differed
  from the saved Wonderboom state by 4.62 dB RMS. Simulator calibration must
  therefore retain dated room/placement states rather than attach one fixed
  response to each speaker model.
- `macbook-to-windows-20260818` matches the measured relative response within
  1.2 dB at every modem tone and has a baseline-derived stationary noise
  floor. Its 16-packet virtual epoch sweep preserves the observed `fast`
  delivery boundary, while deliberately not claiming a fitted repair-rate
  distribution from only four physical frames.
- The paired offline comparison is automated by
  `experiments/compare_paired_transfer.py`; detailed commands, measurements,
  and the next calibration priority are in
  [`experiments/2026-08-18-macbook-speaker-calibration.md`](experiments/2026-08-18-macbook-speaker-calibration.md).

### 2026-08-31 Debian Chromebook / Crostini trial

- The Chromebook Linux environment ran Debian 12 on x86-64. PortAudio built
  against the Debian packages and the full clean/discontinuous/retry self-test
  passed on the machine.
- An SSH login did not inherit `XDG_RUNTIME_DIR`. Setting it to
  `/run/user/1000` exposed PipeWire's `PCM Sink` and `PCM Source`. PortAudio
  enumerated `pipewire` and `default` as 44.1 kHz duplex devices; a three-second
  capture through the PipeWire ALSA plugin completed.
- The first physical Wonderboom-to-Chromebook bootstrap frame passed CRC and
  recovered the exact 23-byte test payload, repairing two erased bytes. The
  reverse Chromebook-speaker-to-Yeti bootstrap frame also passed CRC and
  recovered its exact test payload, repairing one byte.
- A 96-byte `fast` frame from the MacBook speakers and a 96-byte `room24` frame
  from the Wonderboom both acquired at 29/31 but failed body decoding with 82
  and 92 ambiguous nibbles respectively. Those Windows-tuned maximum-frame
  profiles therefore do not transfer unchanged to the Crostini capture path.
- Forty-byte `room36` frames passed CRC in both directions. The Chromebook-to-
  Yeti frame repaired ten bytes; the Wonderboom-to-Chromebook frame repaired
  thirteen. The Linux-safe integrated setting is consequently symmetric
  `room36` with 40-byte local transmit chunks.
- `--tx-chunk-bytes` now lets either transport endpoint lower its local TCP or
  stdio read size without changing the 96-byte protocol maximum. The previous
  96/40 role defaults remain unchanged.
- A real OpenSSH `ProxyCommand` run exchanged exact banners, completed
  Curve25519 key exchange, verified the same Ed25519 host-key fingerprint seen
  through the control tunnel, installed ChaCha20-Poly1305 keys, entered
  encrypted user authentication, and delivered an exact ECDSA public-key
  offer. That key was not in the copied `authorized_keys`, so the test daemon
  correctly rejected it before signature.
- The run also showed that the default SSH login grace period can expire
  during acoustic KEX even though the bridge defers TCP connection until the
  first data frame. A loopback-only test daemon with `LoginGraceTime=0`
  continued through encrypted authentication.
- Empty transport polls had only minimum parity and failed more often than
  data frames. They are now padded `POLL` packets: the listener ignores the
  padding rather than writing it to SSH, while the acoustic frame receives the
  same parity depth as a full 40-byte data frame. Serialization and the full
  modem self-test pass on macOS and Linux. The final RSA-authorized physical
  retry could not be run after the external TCP control tunnel on local port
  2222 disappeared; an authenticated `hostname` result is therefore still
  pending.
