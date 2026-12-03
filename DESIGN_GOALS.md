# Design goals

## Purpose

Build an audio data channel that can eventually carry an interactive byte
stream, while first proving reliable delivery of small framed messages. The
important target is an acoustic path carried by an ordinary mobile telephone
call. The basic connection must not depend on ultrasonic transmission, but
endpoints may negotiate higher-frequency modes when the complete path supports
them.

The two co-primary requirements are call-path reliability and listener
comfort. A waveform that decodes but is irritating is not successful; neither
is a pleasant waveform that cannot deliver a valid frame.

## Priorities

### 1. Survive a mobile telephone call

- The baseline mode must work through a real handset microphone, mobile voice
  connection, remote handset speaker, and receiving microphone.
- It must tolerate speech-codec distortion, resampling, automatic gain
  changes, voice-activity/noise processing, echo control, frame loss, and
  acoustic room effects.
- The conservative baseline should assume an 8 kHz narrowband speech path and
  keep useful signal energy within approximately 300-3,400 Hz. A wideband mode
  may exploit extra bandwidth, but correct operation must not depend on
  frequencies above the narrowband voice channel.
- Laboratory band-limiting and codec tests are useful screening tools, but do
  not establish this goal. It requires successful end-to-end tests over actual
  calls.

### 2. Be comfortable for nearby listeners

- Complete inaudibility is not required. The signal may be noticeable.
- Avoid piercing or sustained pure tones, abrupt clicks, harsh wideband noise,
  and unnecessarily repetitive signalling.
- Use smooth attack and release envelopes, the lowest playback level that
  meets the reliability target, short transmissions, and bounded retry rates.
- Evaluate noticeability and annoyance separately. A quiet but grating signal
  is worse than a slightly more audible but benign one.
- Pain, headache, ear fatigue, or a desire to stop the test is an immediate
  failure condition. Tests should begin at a low level and never require
  headphone or speaker levels above those normally used for speech.

This is an engineering comfort goal, not a medical-safety claim. Any listening
test must allow the listener to stop immediately.

### 3. Synchronise and validate without a shared clock

- The receiver must find packet boundaries from the received audio; transmitter
  and receiver must not need coordinated start times.
- Packets should include a correlation-friendly acquisition preamble followed
  by known pilot/synchronisation symbols.
- Payload protection should combine interleaving with forward error correction
  or symbol repetition.
- Every delivered frame must pass a checksum or CRC. A plausible payload with a
  failed CRC is a failed transmission.
- Record false detections as well as missed or corrupted packets.

### 4. Adapt to the available acoustic channel

- Every connection must start in a conservative bootstrap mode that can
  establish and maintain the link through a 3GPP mobile voice connection.
- Once bidirectional communication is available, the endpoints should exchange
  capabilities and measured reception quality, then probe progressively wider
  bands, higher symbol rates, and higher carrier frequencies.
- Enhanced modes may use wideband speech frequencies, full-band audible audio,
  or ultrasound when both endpoints and the intervening acoustic path support
  them.
- A probe must be brief, identifiable as a probe, and reversible. User data
  should remain on the last confirmed mode until the receiver acknowledges
  that the candidate mode is reliable.
- Promotion should require repeated evidence of spare link margin. CRC errors,
  missing acknowledgements, or deteriorating channel measurements should cause
  a prompt fallback to the last reliable mode.
- Use hysteresis so that a marginal channel does not continually switch between
  modes.
- Preserve a robust control and recovery path. A failed high-bandwidth probe
  must never prevent the endpoints from returning to the bootstrap mode.
- Listener-comfort limits apply to every negotiated mode; extra available
  bandwidth is not permission to use a more irritating signal.

Adaptive operation depends on a return channel: a transmitter cannot know that
a probe decoded successfully without receiver feedback. Until bidirectional
audio is implemented, experiments may characterise candidate modes and record
receiver results, but automatic promotion and fallback remain a later
milestone.

### 5. Prefer reliability and comfort over throughput

- Low data rates and several seconds of acquisition are acceptable during the
  initial experiments.
- Increase the payload rate only after reliability and comfort have been
  demonstrated.
- Low perceived loudness remains desirable, but it is subordinate to call-path
  reliability and listener comfort.

### 6. Produce reproducible evidence

For every trial, record:

- waveform, occupied frequency band, sample rate, level, symbol timing, packet
  contents, error protection, and decoder version;
- transmitting and receiving devices, physical placement, call technology or
  codec when known, volume settings, and environmental conditions;
- bootstrap and negotiated modes, capability exchange, probe results, promotion
  or fallback decisions, and the measurements that caused each decision;
- acquisition result, bit errors, CRC result, packet success rate, and false
  detections; and
- the listener's separate ratings for audibility, distraction, and annoyance,
  plus any discomfort.

## Explicit non-goals

- Perfect inaudibility or covert communication.
- Requiring ultrasound, or frequencies that only wideband or full-band paths
  preserve, to establish or recover a connection.
- High throughput before the basic channel is reliable.
- Treating correlation, partial payload recovery, or a playback command as a
  successful transmission without a valid frame.

## Initial acceptance milestones

These are provisional and should be tightened as the test setup improves:

1. **Bench channel:** decode at least 19 of 20 short, CRC-protected packets
   after 8 kHz resampling, narrowband filtering, level changes, and injected
   short dropouts.
2. **Room acoustic path:** meet the same packet criterion from the Haiku endpoint
   speaker to the Yeti at a comfortable level.
3. **Live call path:** meet the same criterion in each of three separate mobile
   calls at ordinary speech-listening volume.
4. **Comfort:** no test is stopped for discomfort, and the required signal is
   rated no worse than mildly annoying on a five-point scale. Record the raw
   ratings rather than reporting only pass/fail.
5. **Adaptive link:** after bidirectional audio exists, start every test in the
   bootstrap mode, promote only after an acknowledged probe, and automatically
   return to the last reliable mode when the enhanced path is impaired.

## Next waveform direction

Start in the voice band rather than continuing the high-frequency sweep:

- compare low-rate, smoothly windowed FSK with smoothly windowed chirps in
  roughly the 600-2,800 Hz region;
- begin with a very short payload, a strong preamble, polarity pilots,
  interleaving, substantial redundancy, and a CRC;
- screen candidate sounds for comfort before running long reliability trials;
  and
- test a narrowband channel model before moving to a live call.

The first implementation should define named link profiles rather than trying
to vary every parameter continuously. A later bidirectional controller can
negotiate among a narrowband bootstrap profile, one or more audible enhanced
profiles, and an ultrasonic profile where the hardware permits it.

ITU-T V.21 and V.23 provide useful voice-band FSK baselines. The 3GPP eCall
in-band modem is a closer precedent for data specifically designed to survive
mobile speech codecs and frame loss. These are references to study, not
requirements to reproduce unchanged.

## Standards basis

- [3GPP TS 26.074](https://www.etsi.org/deliver/etsi_TS/126000_126099/126074/05.00.00_60/ts_126074v050000p.pdf)
  exercises narrowband AMR using test sweeps extending to 3,400 Hz.
- [ITU-T G.722.2](https://www.itu.int/rec/T-REC-G.722.2/)
  describes AMR-WB, intended for speech bandwidth of about 7 kHz.
- [3GPP TS 26.267](https://www.etsi.org/deliver/etsi_ts/126200_126299/126267/18.00.00_60/ts_126267v180000p.pdf)
  describes the eCall in-band modem and the distortions and frame losses
  encountered when transmitting data through a mobile voice channel.
- [ITU-T V.21](https://www.itu.int/rec/T-REC-V.21/en) and
  [ITU-T V.23](https://www.itu.int/rec/T-REC-V.23/en) are established
  low-rate voice-band modem references.
