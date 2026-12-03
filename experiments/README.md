# Acoustic experiments

## Current room-link calibration

- `2026-08-06-room-calibration.md` records the physical profile boundary,
  offline tone-response measurements, deterministic simulator corpus, and the
  evidence to retain in the next authorised physical session.
- `2026-08-15-macbook-windows-calibration.md` records paired reference/receive
  captures, MacBook-versus-Wonderboom results, the current asymmetric profile
  boundary, spectral refit, transient-noise corpus, and integrated SSH trial.
- `2026-08-18-macbook-speaker-calibration.md` records four fresh paired
  MacBook-speaker/Windows captures, short-run repeatability, cross-speaker and
  cross-day differences, and the resulting dated simulator calibration.
- `analyze_room_capture_tones.py` reads existing PCM WAVs and reports the
  production modem-tone response. It never opens an audio device.
- `compare_paired_transfer.py` subtracts paired transmitted and received tone
  levels, reports path attenuation and repeatability, and compares dated or
  speaker-specific groups. It is also strictly offline.

These programs exercise the Haiku endpoint speaker -> room -> Yeti path without
claiming to be the eventual modem implementation.

## 4-FSK rate sweep

- `haiku_4fsk_multirate_stream.cpp` transmits framed 4-FSK data at nominal raw
  rates from 50 to 800 bit/s through Haiku's raw USB `multi_audio` device.
- `decode_4fsk_multirate_stream.py` performs offline acquisition and decoding
  from a Yeti WAV recording.

The 2026-07-30 acoustic sweep produced no CRC-valid frames. Treat its rates as
candidate signalling rates, not achieved throughput.

## Manchester-coded binary FSK

- `haiku_manchester_stream.cpp` sends Manchester-coded binary FSK at nominal
  raw information rates of 20, 40, and 80 bit/s. It uses 900 and 1,800 Hz
  carriers, a non-periodic acquisition sequence, a framed deterministic
  payload, and CRC-16.
- `decode_manchester_stream.py` estimates the received chip clock, decodes the
  frame, reports bit errors, and verifies its header and CRC.

Both tools use the same deterministic payload generation and CRC calculation,
so a recording can be compared bit for bit. The decoder requires NumPy and
SciPy.

## Haiku compilation

Copy the selected C++ source to the Haiku endpoint and compile it with:

```sh
g++ -std=c++17 -O2 \
  -I/boot/system/develop/headers \
  -I/boot/system/develop/headers/private \
  haiku_manchester_stream.cpp -o haiku_manchester_stream
```

The program writes directly to `/dev/audio/hmulti/usb/1`. That device path
comes from the tested Haiku USB-audio setup.

## Spread-spectrum sound audition

- `haiku_spread_spectrum_audition.cpp` plays three short, separated signals:
  16-ary cyclic chirp spread spectrum at 25 and 100 raw bit/s, followed by
  direct-sequence spread spectrum at 37.5 raw bit/s.
- The cyclic chirps occupy 600-2,800 Hz at peak amplitude 0.025. The more
  noise-like direct-sequence signal is centred on 1,700 Hz, uses 1,200
  chips/s, and has the lower peak amplitude 0.018.
- This program exists for comparative listening. Its deterministic symbol
  sequences could carry data, but no decoder or successful data transfer is
  claimed.
- Set `RAW_OUTPUT` to retain the generated 48 kHz signed 16-bit mono samples.
  Set `NO_PLAYBACK=1` to generate the raw file without using the USB device.

## Haiku audio timing comparison

- `haiku_audio_timing_comparison.cpp` generates three identical, separated
  997 Hz tone bursts in a nominal 7.25-second pattern.
- `analyze_audio_timing_comparison.py` fits that reference pattern to one or
  more Yeti recordings and reports the content-timeline scale, burst spacing,
  and carrier pitch. The analyzer requires NumPy and SciPy.
- `--media` sends the pattern through Haiku's Media Kit to the `USB Audio`
  consumer node. `--raw-cycle` and `--raw-counter` send it directly through
  `/dev/audio/hmulti/usb/1`, advancing the source according to playback buffer
  cycles or the driver's played-frame counter respectively. `--raw-current`
  tests the USB driver's named cycle instead of the preceding cycle used by
  Haiku's own `MultiAudioNode`.
- `--set-usb` and `--set-hd` change the saved Media Kit audio output. Haiku's
  current media services must be restarted before the mixer route reflects
  that selection; the timing procedure restores HD Audio afterward.
- Both raw modes report the requested and returned playback/record buffer
  configuration, actual sample format, duplicate record-only exchanges, cycle
  skips, frame-count discontinuities, driver timestamps, and wall duration.
- The current Haiku USB-audio driver returns and starts the recording stream
  even when `--raw-cycle` requests no recording buffers. Thus the two raw modes
  compare client-side playback-event policies; they cannot create genuinely
  playback-only and full-duplex driver configurations without changing the
  kernel driver.

Example analysis:

```sh
python3 analyze_audio_timing_comparison.py \
  media=/path/to/media.wav \
  raw-cycle=/path/to/raw-cycle.wav
```

## Evidence boundary

- A CRC-valid software loopback verifies the waveform and decoder agree.
- A visible spectrogram or partially recovered header does not establish a
  usable acoustic data channel.
- Throughput is zero for any acoustic mode that cannot deliver a complete
  CRC-valid frame.
- Bidirectional audio became available on 2026-08-02. Round-trip latency and
  retransmission behaviour now belong in the integrated modem and simulator;
  these earlier one-way experiment programs do not measure them.
