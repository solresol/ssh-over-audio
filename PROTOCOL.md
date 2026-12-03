# Acoustic link protocol

## Rendezvous

Each listener has a persistent identifier in
`~/.config/ssh-over-audio/identity`. The default is a normalised hostname plus
a random suffix. The listener prints it with:

```sh
./audiomodem identity
```

That identifier is passed to the initiator out of band. It derives the
receiver-specific acquisition and hopping patterns, but is not a secret key.
SSH supplies authentication, integrity, and encryption above the audio link.

Every physical transmission also chooses one of eight receiver-derived hop
epochs. The epoch is encoded by its acquisition pattern, so the receiver can
discover it without a separate cleartext field. A retry uses a different
epoch, moving deterministic frequency-path errors to different tones.

## Framing and timing

- 16 voice-band FSK tones span 620-2,795 Hz.
- A 31-symbol receiver-derived preamble supplies acquisition and initial clock
  scale.
- Two known timing pilots precede every data nibble. The receiver searches a
  bounded neighbourhood around the predicted pilot time and re-anchors each
  nibble, tolerating content-buffer drops/repeats without treating them as a
  global sample-clock change.
- Bootstrap symbols are 45 ms and each data nibble is sent three times with
  independently hopped tones. Data profiles use two copies at 45, 36, 30,
  24, or 18 ms; the profile is selected independently by direction. `room45`
  retains the long-frame parity of `room36`, unlike the older lower-parity
  `room` profile, for a robust return fallback.
- Frames carry type, profile, session, sequence, acknowledgement, complemented
  payload length, up to 96 payload bytes, and CRC-32.
- Systematic Cauchy parity repairs byte erasures. The measured 24 and 36 ms
  profiles can add up to 64 parity bytes on long frames; bounded CRC-aided
  list decoding considers alternatives actually observed among repetitions.

The physical room link is asymmetric. In the 2026-08-06 MacBook/Windows tests,
Wonderboom-to-ATR2x frames carried 96 payload bytes at 24 ms symbols, while
ATR2x-speaker-to-Yeti frames needed 36 ms symbols. On 2026-08-15 the MacBook
Air loudspeakers carried 96-byte frames with the 18 ms `fast` profile, but the
ATR2x-speaker-to-Yeti return still needed `room36`. Listener replies remain
limited to 40 bytes because the weaker return path accumulates many repaired
symbols and occasional complete failures.

## Link state

Communication begins on the bootstrap profile:

1. The initiator sends `HELLO` on bootstrap, including its own identifier and
   requested transmit and receive profile IDs.
2. The listener returns `HELLO_ACK` on bootstrap, then both ends install
   reciprocal transmit/receive profiles. Keeping both initial control frames
   on the strongest known profile prevents the peers changing phase before
   the acknowledgement is known to have arrived.
3. If acknowledgement is lost, initiator retries alternate between bootstrap
   and its requested transmit profile. A listener that never received the
   first `HELLO` can hear a later bootstrap attempt; a listener that received
   it and already changed phase can hear the intervening data-profile attempt.
   Duplicate `HELLO` frames are idempotent and receive a bootstrap reply.
4. The current physical-test build requires those directional profiles to be
   selected explicitly. An attempted in-band probe/fallback exchange exposed
   an ambiguous lost-acknowledgement state and was removed pending a numbered,
   retry-safe negotiation state machine.
5. Byte transport uses stop-and-wait sequence/acknowledgement frames. Duplicate
   input is not written to the stream, and cached replies are retransmitted.
   When the initiator has no new stream bytes but must drain a pending reply,
   it sends a padded `POLL`. Poll padding is ignored by the listener and exists
   only to give the acoustic frame the same parity depth as a full data frame.
6. Retries rotate hop epochs and cover a complete eight-epoch cycle.

When a complete frame is irrecoverable, the receiver discards only through its
decoded boundary. This allows a later retry in the rolling capture to win
acquisition instead of repeatedly selecting the earlier failed preamble. In
stop-and-wait mode the failure is returned to the caller immediately after two
consistent decode passes, because no later frame can arrive until the caller
retransmits.

The current link is deliberately half-duplex. Full duplex would require both
direction-specific spreading codes and adaptive cancellation of the known
local transmit waveform after estimating delay, clock drift, and the
speaker-room-microphone impulse response.

Listener transport accepts an experimental `--turnaround-guard SEC`. This
delays each reply by a bounded 0-10 seconds so a physical trial can test
whether the receiving microphone path needs to recover after local playback.
The default remains zero; the protocol does not assume an AGC mechanism until
the controlled comparison supports it.

## SSH interface

On the listener, attach the far side to the local SSH server:

```sh
./audiomodem bridge-listen --target 127.0.0.1:22
```

The target connection is deferred until the listener receives the first
transport data frame. Acoustic rendezvous and retry delays therefore cannot
consume the SSH server's pre-banner timeout.

On the initiating machine, OpenSSH invokes the modem directly through standard
input/output:

```sh
ssh \
  -o 'ProxyCommand=/absolute/path/audiomodem proxy-connect --peer LISTENER_ID --tx-profile room24 --rx-profile room36' \
  user@audio-link
```

`proxy-connect` normally reads up to 96 bytes from SSH for each transmitted
frame, while `bridge-listen` reads up to 40 bytes from its target. A physical
path that validates shorter frames but not the maximum can set a smaller local
transmit boundary with `--tx-chunk-bytes N` on either command. This changes
stream segmentation only; it does not change the acoustic framing limit or
need to be negotiated with the peer.

There is no client-side TCP listener or `127.0.0.1:2222` endpoint. Diagnostic
messages go to standard error so standard input/output remains a clean byte
stream for OpenSSH.
