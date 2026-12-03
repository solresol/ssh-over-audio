#!/usr/bin/env python3
"""Measure content timing and carrier pitch in Yeti comparison recordings.

The Haiku transmitter emits a 7.25-second reference pattern with 1.25-second
997 Hz bursts beginning at 1, 3, and 5 seconds. This script fits an affine
mapping from reference time to recording time and estimates the pitch inside
the three fitted tone regions. A timeline scale below one means that the
content arrived compressed in time; it does not, by itself, imply that the
audio sample clock ran fast.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from scipy.io import wavfile
from scipy.optimize import minimize
from scipy.signal import butter, hilbert, sosfiltfilt, stft


REFERENCE_FREQUENCY_HZ = 997.0
REFERENCE_TONE_STARTS_SECONDS = np.array([1.0, 3.0, 5.0])
REFERENCE_TONE_DURATION_SECONDS = 1.25
REFERENCE_EDGE_SECONDS = 0.025
REFERENCE_DURATION_SECONDS = 7.25


@dataclass
class Measurement:
    label: str
    path: Path
    correlation: float
    timeline_scale: float
    offset_seconds: float
    tone_starts_seconds: np.ndarray
    pitches_hz: np.ndarray

    @property
    def mean_spacing_seconds(self) -> float:
        return float(np.mean(np.diff(self.tone_starts_seconds)))

    @property
    def mean_pitch_hz(self) -> float:
        return float(np.mean(self.pitches_hz))


def read_mono(path: Path) -> tuple[int, np.ndarray]:
    sample_rate, samples = wavfile.read(path)
    if samples.ndim == 2:
        samples = samples.astype(np.float64).mean(axis=1)
    else:
        samples = samples.astype(np.float64)
    peak = np.max(np.abs(samples))
    if peak:
        samples /= peak
    return int(sample_rate), samples


def tone_envelope(
    times: np.ndarray, scale: float, offset_seconds: float
) -> np.ndarray:
    reference_times = (times - offset_seconds) / scale
    envelope = np.zeros_like(reference_times)
    for start in REFERENCE_TONE_STARTS_SECONDS:
        relative = reference_times - start
        active = (relative >= 0.0) & (
            relative < REFERENCE_TONE_DURATION_SECONDS
        )
        envelope[active] = 1.0

        fade_in = active & (relative < REFERENCE_EDGE_SECONDS)
        envelope[fade_in] = 0.5 - 0.5 * np.cos(
            np.pi * relative[fade_in] / REFERENCE_EDGE_SECONDS
        )

        fade_out = active & (
            relative
            > REFERENCE_TONE_DURATION_SECONDS - REFERENCE_EDGE_SECONDS
        )
        fade_time = (
            REFERENCE_TONE_DURATION_SECONDS - relative[fade_out]
        )
        envelope[fade_out] = 0.5 - 0.5 * np.cos(
            np.pi * fade_time / REFERENCE_EDGE_SECONDS
        )
    return envelope


def normalized_correlation(left: np.ndarray, right: np.ndarray) -> float:
    left = left - np.mean(left)
    right = right - np.mean(right)
    denominator = np.linalg.norm(left) * np.linalg.norm(right)
    if denominator == 0:
        return 0.0
    return float(np.dot(left, right) / denominator)


def fit_timeline(
    sample_rate: int, samples: np.ndarray
) -> tuple[float, float, float]:
    frequencies, times, spectrum = stft(
        samples,
        fs=sample_rate,
        nperseg=4096,
        noverlap=3072,
        boundary=None,
        padded=False,
    )
    tone_band = (frequencies >= 960.0) & (frequencies <= 1035.0)
    energy = np.sqrt(np.sum(np.abs(spectrum[tone_band]) ** 2, axis=0))
    energy = np.log1p(100.0 * energy / max(np.median(energy), 1e-12))

    def objective(parameters: np.ndarray) -> float:
        scale, offset = parameters
        if scale < 0.75 or scale > 1.10 or offset < -1.0:
            return 10.0
        if offset + scale * REFERENCE_DURATION_SECONDS > times[-1] + 1.0:
            return 10.0
        template = tone_envelope(times, scale, offset)
        return -normalized_correlation(energy, template)

    candidates: list[tuple[float, float, float]] = []
    for scale in np.linspace(0.80, 1.05, 51):
        for offset in np.linspace(0.0, min(3.0, times[-1]), 61):
            score = -objective(np.array([scale, offset]))
            candidates.append((score, scale, offset))
    _, initial_scale, initial_offset = max(candidates)

    result = minimize(
        objective,
        np.array([initial_scale, initial_offset]),
        method="Nelder-Mead",
        options={"xatol": 1e-5, "fatol": 1e-6},
    )
    scale, offset = result.x
    correlation = -float(result.fun)
    return float(scale), float(offset), correlation


def estimate_pitch(
    sample_rate: int,
    samples: np.ndarray,
    scale: float,
    offset_seconds: float,
) -> np.ndarray:
    sos = butter(
        6,
        [850.0, 1150.0],
        btype="bandpass",
        fs=sample_rate,
        output="sos",
    )
    filtered = sosfiltfilt(sos, samples)
    phase = np.unwrap(np.angle(hilbert(filtered)))
    instantaneous_frequency = np.diff(phase) * sample_rate / (2.0 * np.pi)

    pitches = []
    for reference_start in REFERENCE_TONE_STARTS_SECONDS:
        # Stay clear of the fades and any buffer-boundary damage near an edge.
        start = offset_seconds + scale * (reference_start + 0.20)
        end = offset_seconds + scale * (
            reference_start + REFERENCE_TONE_DURATION_SECONDS - 0.20
        )
        start_index = max(0, int(start * sample_rate))
        end_index = min(len(instantaneous_frequency), int(end * sample_rate))
        region = instantaneous_frequency[start_index:end_index]
        region = region[(region >= 900.0) & (region <= 1100.0)]
        pitches.append(float(np.median(region)) if len(region) else np.nan)
    return np.array(pitches)


def measure(label: str, path: Path) -> Measurement:
    sample_rate, samples = read_mono(path)
    scale, offset, correlation = fit_timeline(sample_rate, samples)
    starts = offset + scale * REFERENCE_TONE_STARTS_SECONDS
    pitches = estimate_pitch(sample_rate, samples, scale, offset)
    return Measurement(
        label=label,
        path=path,
        correlation=correlation,
        timeline_scale=scale,
        offset_seconds=offset,
        tone_starts_seconds=starts,
        pitches_hz=pitches,
    )


def parse_recording(value: str) -> tuple[str, Path]:
    if "=" in value:
        label, raw_path = value.split("=", 1)
    else:
        raw_path = value
        label = Path(value).stem
    path = Path(raw_path).expanduser()
    if not path.is_file():
        raise argparse.ArgumentTypeError(f"recording not found: {path}")
    return label, path


def main() -> None:
    parser = argparse.ArgumentParser(
        description=(
            "Fit the 997 Hz three-burst reference pattern to Yeti WAV files."
        )
    )
    parser.add_argument(
        "recording",
        type=parse_recording,
        nargs="+",
        metavar="[LABEL=]WAV",
    )
    args = parser.parse_args()

    measurements = [
        measure(label, path) for label, path in args.recording
    ]

    print(
        "| Recording | Correlation | Timeline scale | "
        "Tone spacing (s) | Mean pitch (Hz) |"
    )
    print("| --- | ---: | ---: | ---: | ---: |")
    for item in measurements:
        print(
            f"| {item.label} | {item.correlation:.3f} | "
            f"{item.timeline_scale:.4f} | {item.mean_spacing_seconds:.3f} | "
            f"{item.mean_pitch_hz:.1f} |"
        )

    print()
    for item in measurements:
        starts = ", ".join(f"{value:.3f}" for value in item.tone_starts_seconds)
        pitches = ", ".join(f"{value:.1f}" for value in item.pitches_hz)
        print(
            f"{item.label}: offset={item.offset_seconds:.3f} s; "
            f"starts=[{starts}] s; pitches=[{pitches}] Hz; "
            f"path={item.path}"
        )


if __name__ == "__main__":
    main()
