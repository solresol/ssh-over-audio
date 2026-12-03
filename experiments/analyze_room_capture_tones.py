#!/usr/bin/env python3
"""Measure modem-tone levels in saved room-link WAV captures.

This is an offline calibration tool. It only reads PCM files and never opens
an audio device. Long random/hopped packets visit every physical modem tone,
so high-percentile levels provide a useful estimate of the combined
loudspeaker, room, microphone, and input-processing response.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from scipy.io import wavfile


FIRST_TONE_HZ = 620.0
TONE_SPACING_HZ = 145.0
TONE_COUNT = 16
WINDOW_SECONDS = 0.040
HOP_SECONDS = 0.020
PERCENTILES = (50, 90, 99)


@dataclass
class Measurement:
    path: Path
    sample_rate: int
    seconds: float
    levels_dbfs: dict[int, np.ndarray]
    response_db: np.ndarray


def read_mono(path: Path) -> tuple[int, np.ndarray]:
    sample_rate, raw = wavfile.read(path)
    samples = raw.astype(np.float64)
    if samples.ndim == 2:
        samples = np.mean(samples, axis=1)
    if np.issubdtype(raw.dtype, np.integer):
        scale = max(abs(np.iinfo(raw.dtype).min), np.iinfo(raw.dtype).max)
        samples /= scale
    elif not np.issubdtype(raw.dtype, np.floating):
        raise ValueError(f"unsupported WAV sample type: {raw.dtype}")
    return int(sample_rate), samples


def measure(path: Path) -> Measurement:
    sample_rate, samples = read_mono(path)
    window_frames = round(WINDOW_SECONDS * sample_rate)
    hop_frames = round(HOP_SECONDS * sample_rate)
    if len(samples) < window_frames:
        raise ValueError(f"capture is shorter than {WINDOW_SECONDS:.3f}s")

    frequencies = FIRST_TONE_HZ + TONE_SPACING_HZ * np.arange(TONE_COUNT)
    times = np.arange(window_frames, dtype=np.float64) / sample_rate
    basis = np.exp(-2j * np.pi * times[:, None] * frequencies[None, :])
    window = np.hanning(window_frames)
    amplitude_scale = max(np.sum(window) / 2.0, 1e-12)
    starts = range(0, len(samples) - window_frames + 1, hop_frames)
    amplitudes = np.array(
        [
            np.abs((samples[start : start + window_frames] * window) @ basis)
            / amplitude_scale
            for start in starts
        ]
    )
    levels = {
        percentile: 20.0
        * np.log10(np.percentile(amplitudes, percentile, axis=0) + 1e-12)
        for percentile in PERCENTILES
    }
    response = levels[99] - np.median(levels[99])
    return Measurement(
        path=path,
        sample_rate=sample_rate,
        seconds=len(samples) / sample_rate,
        levels_dbfs=levels,
        response_db=response,
    )


def format_values(values: np.ndarray) -> str:
    return " ".join(f"{value:+6.1f}" for value in values)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Measure the 16 production modem tones in saved WAV files."
    )
    parser.add_argument("capture", type=Path, nargs="+")
    args = parser.parse_args()

    measurements = []
    for path in args.capture:
        if not path.is_file():
            parser.error(f"capture not found: {path}")
        measurements.append(measure(path))

    frequencies = FIRST_TONE_HZ + TONE_SPACING_HZ * np.arange(TONE_COUNT)
    print("tone       " + " ".join(f"{tone:6d}" for tone in range(TONE_COUNT)))
    print("frequency  " + " ".join(f"{value:6.0f}" for value in frequencies))
    for measurement in measurements:
        print(
            f"\n{measurement.path} rate={measurement.sample_rate} "
            f"seconds={measurement.seconds:.3f}"
        )
        for percentile in PERCENTILES:
            print(
                f"p{percentile:02d} dBFS   "
                + format_values(measurement.levels_dbfs[percentile])
            )
        print("p99 relative" + format_values(measurement.response_db))

    if len(measurements) > 1:
        aggregate = np.median(
            np.array([item.response_db for item in measurements]), axis=0
        )
        print("\nmedian relative response across captures")
        print(format_values(aggregate))


if __name__ == "__main__":
    main()
