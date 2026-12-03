# 2026-08-18 built-in MacBook speaker calibration

This physical session was explicitly authorised after the Wonderboom had been
turned off. The MacBook Air built-in speakers sent to the Windows ATR2x WDM-KS
input across the room. The Yeti remained the Mac input, but this session did
not retest the Windows-to-Mac direction. Exact transmitted references and raw
received WAVs are retained under the ignored
`experiments/captures/2026-08-18/` directory.

## Baselines

| Input | Duration | Peak | RMS | Best false keyed preamble |
| --- | ---: | ---: | ---: | ---: |
| Mac Yeti | 12.39 s | -18.58 dBFS | -43.89 dBFS | 9/31 |
| Windows ATR2x | 14.16 s | -26.23 dBFS | -40.90 dBFS | 10/31 |

Neither quiet-room baseline acquired the current receiver-keyed 31-symbol
preamble. The Windows baseline's median modem-band level was about -98 dBFS,
although nonstationary p99 levels ranged from -73.6 to -90.8 dBFS. Peak and
whole-file RMS values therefore should not be interpreted as stationary white
noise.

## Repeated physical frames

All trials used the `fast` profile, the same deterministic 96-byte payload,
and independent fixed sessions. The four epochs sample half of the eight hop
permutations without extending the audible test unnecessarily.

| Epoch | Session | Result | Preamble | Ambiguous nibbles | Repaired bytes | Received peak | Received RMS |
| ---: | ---: | --- | ---: | ---: | ---: | ---: | ---: |
| 0 | 1800 | Exact | 31/31 | 1 | 1 | -33.88 dBFS | -41.41 dBFS |
| 2 | 1802 | Exact | 31/31 | 6 | 6 | -35.76 dBFS | -40.69 dBFS |
| 4 | 1804 | Exact | 31/31 | 3 | 2 | -35.44 dBFS | -40.91 dBFS |
| 6 | 1806 | Exact | 31/31 | 2 | 2 | -36.85 dBFS | -42.40 dBFS |

The result is 4/4 exact 96-byte frames at 18 ms per symbol, with a mean 2.75
repaired bytes. No physical SSH session was attempted; these were bounded
calibration frames.

## Speaker and placement comparison

The transfer analyser subtracts each exact transmitted p99 tone level from its
paired received level, then normalises the 16-tone result. This avoids
mistaking differences in generated packet spectra for the room response.

| Path and date | Median attenuation | Relative-response spread |
| --- | ---: | ---: |
| MacBook to Windows, four 2026-08-18 pairs | -34.54 dB | 15.80 dB |
| MacBook to Windows, long 2026-08-15 pair | -31.60 dB | 17.23 dB |
| Wonderboom to Windows, long 2026-08-15 pair | -39.71 dB | 14.98 dB |

| Tone Hz | 620 | 765 | 910 | 1055 | 1200 | 1345 | 1490 | 1635 | 1780 | 1925 | 2070 | 2215 | 2360 | 2505 | 2650 | 2795 |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| MacBook 2026-08-18, relative dB | +0.5 | -0.8 | +1.5 | +3.1 | +7.3 | +4.9 | +0.4 | -1.0 | +1.6 | -0.4 | -5.0 | -1.1 | -2.1 | +0.6 | -8.5 | -6.3 |
| MacBook 2026-08-15, relative dB | -1.5 | -0.2 | +0.4 | -0.7 | +5.3 | +6.7 | +4.0 | +1.1 | -5.6 | -0.5 | +1.1 | -5.6 | -10.5 | -6.4 | +0.2 | +3.1 |
| Wonderboom 2026-08-15, relative dB | +0.1 | -3.3 | +1.9 | +0.2 | -0.1 | -6.5 | -0.3 | -0.8 | +0.3 | +4.5 | +2.8 | +0.9 | +0.7 | -5.7 | -10.4 | -6.6 |

The fresh four-pair response varied by only 0.10 dB RMS within the session,
and its per-capture attenuation varied by 0.62 dB. It is therefore a stable
measurement of this particular state. Nevertheless, its response differs
from the earlier MacBook state by 5.24 dB RMS (9.41 dB maximum) and from the
Wonderboom state by 4.62 dB RMS (11.40 dB maximum). On 2026-08-15, a separate
same-payload-size comparison put the MacBook path 8.87 dB above the
Wonderboom path. Loudspeaker choice matters, but the cross-day MacBook change
shows that placement and room state matter too.

The comparison is reproducible with:

```sh
python3 experiments/compare_paired_transfer.py \
  --group macbook-20260818 \
    'experiments/captures/2026-08-18/u2w-macbook-fast-*-tx.wav' \
    'experiments/captures/2026-08-18/u2w-macbook-fast-*-rx.wav' \
  --group macbook-20260815 \
    'experiments/captures/2026-08-15/u2w-macbook-fast-e7-*-tx.wav' \
    'experiments/captures/2026-08-15/u2w-macbook-fast-e7-*-rx.wav' \
  --group wonderboom-20260815 \
    'experiments/captures/2026-08-15/u2w-wonderboom-room24-e7-*-tx.wav' \
    'experiments/captures/2026-08-15/u2w-wonderboom-room24-e7-*-rx.wav'
```

## Simulator consequences

`macbook-to-windows-20260818` preserves this room state separately from the
2026-08-15 preset. It uses the production modulator and decoder, fitted path
gain and 16-tone response, inherited room taps, and a stationary noise floor
derived from the ATR2x baseline. A retained simulated frame matches the median
physical relative response within 1.2 dB at every tone and 0.67 dB RMS.

The deterministic virtual regression sends two 96-byte payloads at each of
the eight epochs. All 16 deliver at `fast`, averaging 0.06 repaired bytes per
frame. That is far below the physical mean of 2.75, so the preset should be
used as a dated delivery-boundary calibration rather than as a statistical
claim about error rates. The source was also copied to the Windows machine;
its SHA-256 matched the Mac source, the native UCRT64 build completed, and a
device-free trial of the new scenario delivered exactly.

The next physical calibration priority is repeated quiet and noisy baselines
plus paired frames without moving either endpoint. That will allow
nonstationary event rates, time dispersion, and day-to-day state transitions
to be fitted from observations instead of guessed.
