# 2026-08-06 room-link simulator calibration

This note separates physical observations from the deterministic virtual
corpus derived from them. No rate below is a population estimate: the physical
runs were selected trials, and each virtual rate is the fraction of eight hop
epochs for one fixed seed and payload corpus.

## Physical observations used as targets

The Wonderboom played into the Windows ATR2x microphone. The reverse path
used the Windows ATR2x output and the MacBook's Yeti microphone.

| Direction and profile | Payload | Observed result |
| --- | ---: | --- |
| Wonderboom to Windows, `room24` | 32 bytes | Exact delivery. |
| Wonderboom to Windows, `room24` | 96 bytes | Exact delivery at previously failing epochs 7 and 0 after stronger parity. |
| Windows to Yeti, `fast` | 32 bytes | Failed. |
| Windows to Yeti, `room24` | 32 bytes | Failed. |
| Windows to Yeti, `room30` | 32 bytes | Failed. |
| Windows to Yeti, `room36` | 32 and 79 bytes | Exact delivery. |
| Windows to Yeti, `room36` | 40 bytes | Exact epoch-0 delivery with 47 ambiguous nibbles and 23 repaired bytes; a later integrated epoch-6 frame failed after confident header corruption. |
| Both directions, `room` | selected frames | Reliable 45 ms fallback. |

This establishes a directional timing boundary, a substantial repair load at
the 36 ms edge, and hop/payload-dependent failures even when acquisition is
good. It does not establish a packet error probability.

## Spectral measurement from saved captures

The five saved Windows-to-Yeti WAVs were analysed offline with
`analyze_room_capture_tones.py`. For every 40 ms window the tool measures the
exact 16 production tone frequencies, takes the 99th-percentile level per
tone, normalises each capture by its median tone, and then takes the median
across captures.

| Tone | Hz | Relative dB |
| ---: | ---: | ---: |
| 0 | 620 | -4.8 |
| 1 | 765 | -7.3 |
| 2 | 910 | +5.4 |
| 3 | 1055 | -1.0 |
| 4 | 1200 | -0.2 |
| 5 | 1345 | +6.2 |
| 6 | 1490 | +3.1 |
| 7 | 1635 | -1.6 |
| 8 | 1780 | +6.6 |
| 9 | 1925 | +3.9 |
| 10 | 2070 | -8.3 |
| 11 | 2215 | -1.5 |
| 12 | 2360 | 0.0 |
| 13 | 2505 | -6.1 |
| 14 | 2650 | +2.6 |
| 15 | 2795 | +2.4 |

The roughly 15 dB spread is stable across symbol rates. A weak current tone
can therefore lose to a strong previous tone retained by room reflections,
creating a confident wrong decision rather than a simple low-SNR erasure.
The `windows-to-yeti` preset models this response with waveform-domain
peaking filters, multiple delayed room taps, short content drops/repeats,
flat-magnitude phase dispersion, band limiting, measured-scale gain, and
background noise. The combined simulated response, measured back through this
same analyser, is within 1.4 dB of every physical relative-tone measurement;
the equaliser coefficients alone are not treated as the response because the
echo taps also create spectral combing.

Reproduce the measurement without opening an audio device:

```sh
python3 experiments/analyze_room_capture_tones.py \
  /tmp/w2u-fast.wav \
  /tmp/w2u-room24.wav \
  /tmp/w2u-room30.wav \
  /tmp/w2u-room36.wav \
  /tmp/w2u-room.wav
```

## Deterministic virtual calibration corpus

Seed `20260806`, one payload per epoch:

| Direction and profile | Payload | Correct epochs | Mean ambiguous nibbles | Mean repaired bytes |
| --- | ---: | ---: | ---: | ---: |
| Wonderboom to Windows, `room24` | 96 | 8/8 | 0.00 | 0.00 |
| Windows to Yeti, `fast` | 32 | 0/8 | 52.50 | 0.00 |
| Windows to Yeti, `room24` | 32 | 5/8 | 34.25 | 17.50 |
| Windows to Yeti, `room30` | 32 | 5/8 | 16.25 | 10.62 |
| Windows to Yeti, `room36` | 40 | 8/8 | 33.75 | 16.50 |
| Windows to Yeti, `room` | 40 | 6/8 | 15.62 | 10.12 |

The mean repair count includes failed frames; a failure can report either zero
repairs (if erasure recovery itself failed) or repairs followed by a protected-
body integrity failure. A second `room36` corpus, seed `20260804`, delivers 5/8
epochs and includes failed frames with 21 and 22 repaired bytes, close to the
23-byte physical example. Its protected-body failures cover confident bad
magic/version, length-complement, and CRC outcomes after successful
acquisition.

`make test-calibration` enforces the broad boundary rather than exact epoch
outcomes. Exact epochs depend on payload contents as well as the hop mapping,
so hard-coding the one physical packet would overfit the simulator.

## Primary goals for the next authorised physical session

The next physical session should be designed first as simulator calibration,
then as a protocol demonstration:

1. Retain the exact transmitted reference WAV, received raw WAV, identity,
   profile, epoch, seed, serialized frame, device names, levels, and decoder
   log for every trial.
2. Record a silence baseline and a deterministic all-tones sequence in both
   directions. This separates stationary interference and frequency response
   from packet-content effects.
3. Send the same frame at every epoch and at several amplitudes. Repeat enough
   times to distinguish deterministic tone-path errors from variable buffer
   events.
4. Log input and output callback frame counts and timestamps. This will fit
   drop/repeat size and interval distributions instead of borrowing fixed
   values from a small number of failures.
5. Measure self-output at each local microphone, both alone and during a remote
   packet. Those captures can calibrate collision and echo-cancellation tests.
6. Add stepped-level and two-tone signals to identify AGC, compression, and
   loudspeaker nonlinearity before adding those mechanisms to the simulator.

Until those data exist, the directional presets are empirical stress models,
not identified transfer functions for the devices or the room.
