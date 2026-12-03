# 2026-08-15 MacBook/Windows physical calibration

This session was explicitly authorised for physical audio testing. The room
contained intermittent dog barking and ordinary household noise. The Mac used
the Yeti as input; its outputs were tested separately through the Wonderboom
and built-in MacBook Air loudspeakers. Windows used the ATR2x WDM-KS input and
output. The exact transmitted and received WAVs are retained under the ignored
`experiments/captures/2026-08-15/` directory.

The selected link identities were exchanged out of band. Each deterministic
single-frame test fixed the session and hop epoch, and `send --capture` saved
the exact modulated reference rather than attempting to reconstruct it later.

## Noise floor

| Input | Duration | Peak | RMS | Best false keyed preamble |
| --- | ---: | ---: | ---: | ---: |
| Mac Yeti | 10.46 s | -28.79 dBFS | -49.57 dBFS | 9/31 |
| Windows ATR2x | 9.98 s | -32.82 dBFS | -40.77 dBFS | 9/31 |

Neither baseline falsely acquired the receiver-specific 31-symbol preamble.
The peak/RMS figures include broadband room transients, so they are not a
stationary modem-band noise estimate.

## Single-frame profile results

| Direction and source | Profile | Epoch | Payload | Result | Decoder evidence |
| --- | --- | ---: | ---: | --- | --- |
| Mac to Windows, Wonderboom | `room24` | 0 | 32 | Exact | 31/31 preamble, 14 ambiguous nibbles, 4 repaired bytes |
| Mac to Windows, Wonderboom | `room24` | 7 | 96 | Exact | 31/31 preamble, 36 ambiguous nibbles, 19 repaired bytes |
| Mac to Windows, MacBook | `room24` | 1 | 32 | Exact | 31/31 preamble, 2 ambiguous nibbles, 1 repaired byte |
| Mac to Windows, MacBook | `fast` | 2 | 32 | Exact | 31/31 preamble, 1 ambiguous nibble, 1 repaired byte |
| Mac to Windows, MacBook | `fast` | 7 | 96 | Exact | 31/31 preamble, 4 ambiguous nibbles, 4 repaired bytes |
| Windows to Mac | `room30` | 3 | 40 | Failed | 29/31 preamble, 54 ambiguous nibbles, erasure decode failed |
| Windows to Mac | `room36` | 0 | 40 | Exact | 29/31 preamble, 47 ambiguous nibbles, 24 repaired bytes |
| Windows to Mac | `room36` | 6 | 40 | Exact | 29/31 preamble, 38 ambiguous nibbles, 18 repaired bytes |
| Windows to Mac | bootstrap | 6 | 2 | Exact | 30/31 preamble, 16 ambiguous nibbles, 1 repaired byte |

The built-in MacBook loudspeakers were substantially cleaner than the
Wonderboom in the current geometry and made the 18 ms `fast` profile usable for
96-byte forward frames. The reverse direction retained the earlier 36 ms
boundary. A maximum `fast` forward frame lasts 21.08 seconds; a maximum
`room36` reply lasts 33.59 seconds.

## Current spectral path

The analyser measured the 99th-percentile level at each modem tone in paired
reference/received WAVs. Because the reference is flat to about 0.2 dB across
the tones, the normalised received levels are a direct path-response estimate
for these long hopped packets.

| Tone Hz | 620 | 765 | 910 | 1055 | 1200 | 1345 | 1490 | 1635 | 1780 | 1925 | 2070 | 2215 | 2360 | 2505 | 2650 | 2795 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| MacBook to Windows, relative dB | -1.3 | -0.2 | +0.4 | -0.8 | +5.4 | +6.8 | +3.9 | +1.2 | -5.5 | -0.5 | +1.2 | -5.6 | -10.5 | -6.5 | +0.2 | +3.2 |
| Windows to Mac, relative dB | -6.1 | -3.6 | +3.8 | +4.5 | +7.7 | +7.8 | +1.3 | -2.1 | -12.2 | +0.1 | -3.8 | +0.7 | -2.8 | -2.2 | +4.9 | -0.1 |

The Windows-to-Mac response no longer resembles the 2026-08-06 placement:
tone 8 at 1,780 Hz now has the deepest notch. The earlier simulator preset is
therefore retained as historical evidence and the new placement is represented
by separate `macbook-to-windows` and `windows-to-macbook` scenarios.

## Virtual fit

The current presets reuse the production waveform and receiver. They add the
measured directional response and gain, band limits, room taps, phase
dispersion, timing/content edits, stationary noise, and rare deterministic
shaped noise bursts. They do not inject errors after demodulation.

For seed `20260815`:

| Scenario and profile | Payload | Result |
| --- | ---: | --- |
| MacBook to Windows, `fast` | 96 | 8/8 epochs; zero repairs in the stationary fixed corpus |
| Windows to Mac, `room30` | 40 | 4/8 epochs |
| Windows to Mac, `room36` | 40 | 8/8 epochs, mean 29.75 ambiguous nibbles and 15.88 repaired bytes |
| Windows to Mac, `room36` transient corpus | 40 | 19/20 packets |

The simulated fitted response is within about 3 dB of the paired physical
response at each tone. That is adequate to reproduce the symbol-rate boundary
and repair load, but it is not a complete room identification. In particular,
the current tests do not estimate the arrival times or spectrum of individual
dog barks, nor microphone AGC or loudspeaker nonlinearity.

## Integrated SSH observations

The first integrated attempt exposed handshake phase loss: Windows decoded the
bootstrap `HELLO`, but the acknowledgement sent on the selected return profile
failed, leaving the initiator retrying bootstrap while the listener waited on
the data profile. Control acknowledgements now use bootstrap, and retries
alternate bootstrap and the requested forward profile.

The second attempt completed the revised handshake, exchanged exact OpenSSH
banners, reached `SSH2_MSG_KEXINIT`, and delivered transport sequences 1
through 20 before the user paused physical testing because the room noise was
about to change. This included the 1,568-byte client KEX proposal in sixteen
96-byte fragments plus one 32-byte tail, and 760 bytes of the server proposal
in nineteen 40-byte fragments. Sequence 21 had begun but was deliberately
interrupted. Authentication and `hostname` were therefore not reached.

Five sequence numbers needed retransmission: sequence 4 needed one retry,
sequence 13 needed four, sequence 14 needed one, and sequences 15 and 16 needed
two each. A complete corrupt reply originally consumed almost the full
110-second receive timeout before retransmission; stop-and-wait receivers now
return that confirmed failure immediately. A separate `room45` profile retains
the long-frame parity of `room36` and passes 8/8 current virtual epochs. An
optional listener `--turnaround-guard` will allow the next authorised session
to distinguish ordinary room noise from microphone/front-end recovery after
the Mac has just played a loud forward packet.
