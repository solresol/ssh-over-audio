# Deterministic channel simulator

The simulator runs the production packet waveform and receiver entirely in
memory. It does not contain a second, simplified modem: each trial calls the
same modulation, acquisition, timing recovery, de-hopping, erasure decoding,
CRC, and packet parser used by the physical audio link.

Every trial reports its derived seed, transmit and recovered hop epochs,
acquisition score, timing scale, repair counts, and delivery result. A failed
seed can therefore be replayed exactly with the same executable.

The original two directional room presets are calibrated from the 2026-08-06
physical profile sweep and saved Windows-to-Yeti WAVs. Two additional presets
retain the changed 2026-08-15 MacBook/Windows placement rather than overwriting
that earlier evidence. All four model the waveform path; they do not insert
symbol or packet errors after demodulation.

## Quick use

Run the required regression channels:

```sh
./audiomodem simulate \
  --scenario regression \
  --seed 20260802 \
  --trials 20 \
  --payload-bytes 24 \
  --profile bootstrap
```

Run every current channel preset, including exploratory channels:

```sh
./audiomodem simulate --scenario all --seed 1 --trials 20
```

Sweep a fixed corpus across every hopping epoch (here `--trials` is the
number of payloads per epoch):

```sh
./audiomodem simulate \
  --scenario windows-to-yeti \
  --profile room36 \
  --payload-bytes 40 \
  --seed 20260806 \
  --trials 2 \
  --epoch-sweep
```

Use `--epoch N` instead when replaying one particular hop epoch. Optional
`--expect-correct-at-least RATE` and `--expect-correct-at-most RATE` turn an
exploratory run into an exit-status assertion for automated testing.

Save the first failed received waveform for offline replay:

```sh
./audiomodem simulate \
  --scenario phone-narrowband \
  --seed 95 \
  --trials 1 \
  --capture /tmp/phone-failure.wav

./audiomodem decode \
  --capture /tmp/phone-failure.wav \
  --identity sim-receiver-4d9c7a \
  --profile bootstrap
```

Use `--capture-first received.wav` to retain the first received waveform even
when it decodes successfully. This is useful for comparing the combined
simulated tone response with a saved physical capture.

`make test` runs clean/timing-discontinuity unit tests plus a short deterministic
simulation regression.

## Presets

| Scenario | Impairments | Test status |
| --- | --- | --- |
| `clean` | None | Must deliver every packet. |
| `clock-drift` | 0.3% timeline error, voice-band filtering, noise, multipath, variable leading latency | Required regression; at least 95% correct. |
| `stream-mild` | Periodic short content drops and repeats, voice-band filtering, noise, multipath, quantisation | Required regression; at least 95% correct. |
| `haiku-usb` | One 480-frame content block removed in sixteen, preserving carrier pitch and producing a content-timeline scale near the measured 0.94 | Exploratory calibration channel. |
| `phone-narrowband` | 300-3,400 Hz filtering, resampling, 20 ms random frame drops/repeats, noise, echo, and coarse quantisation | Exploratory; intended to expose work needed before a real mobile-call test. |
| `collision` | `stream-mild` plus an overlapping, independently seeded packet for the same listener | Exploratory. A valid foreign session is counted separately and must be rejected by the link layer. |
| `wonderboom-to-windows` | Wonderboom-to-ATR2x directional gain, band limiting, moderate per-tone response and four-tap room tail | Empirical calibration channel; `room24` must carry the eight-epoch 96-byte corpus. |
| `windows-to-yeti` | Measured 16-tone response, ATR2x/Yeti gain, four-tap room tail, flat-magnitude phase dispersion, band limiting, and short periodic content drops/repeats | Empirical calibration channel; reproduces the 18/24/30/36/45 ms directional boundary and high repair load. |
| `macbook-to-windows` | 2026-08-15 MacBook-speaker/ATR2x response and level, room taps, background noise, and rare shaped room-noise bursts | Current-placement calibration; `fast` carries the 96-byte fixed epoch sweep. |
| `macbook-to-windows-20260818` | Four paired 2026-08-18 MacBook-speaker/ATR2x captures fitted as a separate response and gain state | `fast` carries all 16 packets in the two-payload-per-epoch regression; preserves measured cross-day variation instead of averaging it away. |
| `windows-to-macbook` | 2026-08-15 ATR2x-speaker/Yeti response, including the new 1,780 Hz notch, reduced room dispersion, buffer edits, and rare shaped room-noise bursts | Current-placement calibration; `room30` delivers 4/8 fixed epochs, while `room36` delivers 8/8 and 19/20 in the transient-noise corpus. |

The simulator always fails if a CRC-valid packet with the transmitted session
is delivered with the wrong sequence or payload, even for exploratory presets.
A foreign CRC-valid collision is reported as `foreign`, not as successful
delivery of the intended packet.

Summaries separate acquisition, incomplete-frame, header, erasure-code, and
post-code integrity failures. They also report mean ambiguous nibbles and
repair counts. With `--epoch-sweep`, one additional summary is emitted per
epoch so deterministic hop-path weaknesses remain visible.

## Room-link calibration regression

`make test-calibration` runs deterministic, device-free assertions for both
saved physical placements. The original seven are:

- Wonderboom-to-Windows `room24`, 96 bytes: all eight epochs deliver;
- Windows-to-Yeti `fast`, 32 bytes: no epoch delivers;
- Windows-to-Yeti `room24` and `room30`, 32 bytes: no more than five of eight
  epochs deliver;
- Windows-to-Yeti `room36`, 40 bytes: at least six of eight epochs deliver;
- a second `room36` corpus must retain intermittent post-acquisition failures,
  delivering between four and six of eight epochs;
- Windows-to-Yeti `room`, 40 bytes: at least six of eight epochs deliver.

The 2026-08-15 additions require:

- MacBook-to-Windows `fast`, 96 bytes: at least seven of eight epochs deliver;
- Windows-to-MacBook `room30`, 40 bytes: no more than five of eight epochs;
- Windows-to-MacBook `room36`, 40 bytes: at least six of eight epochs;
- Windows-to-MacBook `room45`, 40 bytes: at least seven of eight epochs;
- a 20-packet `room36` corpus with deterministic transient room-noise bursts:
  between 85% and 99% delivery, so the noise mechanism cannot silently become
  either harmless or catastrophic.

The 2026-08-18 addition requires the four physically successful hop epochs to
generalise to a 16-packet virtual `fast` sweep: two payloads at every epoch,
all delivered exactly. This is a delivery-boundary regression, not a claim
that the stationary model reproduces the observed repair-count distribution.

These broad constraints preserve the measured directional threshold while
allowing decoder improvements to move individual epoch outcomes. The source
measurements and current virtual corpus are recorded in
[`experiments/2026-08-06-room-calibration.md`](experiments/2026-08-06-room-calibration.md),
[`experiments/2026-08-15-macbook-windows-calibration.md`](experiments/2026-08-15-macbook-windows-calibration.md),
and [`experiments/2026-08-18-macbook-speaker-calibration.md`](experiments/2026-08-18-macbook-speaker-calibration.md).

## Why the Haiku model removes content

The 2026-07-31 comparison found a content-timeline scale near 0.94 while a
997 Hz carrier retained approximately the correct pitch. A simple fast sample
clock would shorten the pattern and raise the pitch. The `haiku-usb` preset
therefore removes periodic content blocks rather than globally resampling the
waveform. It is a controlled approximation of skipped, overwritten, or
misordered playback buffers, not a claim about the driver's precise internal
failure.

## Current boundary

The presets cover the repeatable mechanisms observed so far: asymmetric
content loss, clock mismatch, timing discontinuities, multi-tap room echoes,
measured per-tone response, frequency-band restriction, stationary and short
transient noise, quantisation, latency, and collisions. They do not yet
implement a real AMR/EVS codec,
voice-activity detection, automatic gain control, nonlinear loudspeaker
distortion, time-varying room geometry, or adaptive echo cancellation.
Recorded physical captures remain necessary for calibration, and passing
simulation never substitutes for an explicitly authorised room or live-call
acceptance test.
