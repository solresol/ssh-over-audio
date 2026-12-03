#!/usr/bin/env python3
"""Decode the clocked binary-FSK acoustic benchmark."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
from pathlib import Path

import numpy as np
from scipy import signal
from scipy.io import wavfile


FREQUENCIES = np.array([900.0, 1800.0])
MODES = (
    (1, 0.02500, 16),
    (2, 0.01250, 32),
    (3, 0.00625, 64),
)


def make_preamble() -> np.ndarray:
    state = 0xBADC0FFE
    chips = []
    for _ in range(64):
        state = xorshift32(state)
        chips.append(state & 1)
    return np.asarray(chips, dtype=np.uint8)


@dataclass
class Result:
    mode: int
    sync_matches: int
    sync_chips: int
    chip_ms: float
    bit_errors: int
    total_bits: int
    crc_ok: bool
    header_ok: bool
    raw_bps: float
    payload_bps: float
    payload_bytes_per_second: float
    duration: float


def xorshift32(state: int) -> int:
    state ^= (state << 13) & 0xFFFFFFFF
    state ^= state >> 17
    state ^= (state << 5) & 0xFFFFFFFF
    return state & 0xFFFFFFFF


PREAMBLE = make_preamble()


def crc16_ccitt(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (
                crc << 1
            ) & 0xFFFF
    return crc


def make_frame(mode: int, payload_size: int) -> bytes:
    frame = bytearray(
        b"SOA" + bytes((2, mode)) + payload_size.to_bytes(2, "big")
    )
    state = 0x6D616E63 ^ mode
    for _ in range(payload_size):
        state = xorshift32(state)
        frame.append(state & 0xFF)
    crc = crc16_ccitt(frame)
    frame.extend(crc.to_bytes(2, "big"))
    return bytes(frame)


def bytes_to_bits(data: bytes) -> np.ndarray:
    return np.unpackbits(np.frombuffer(data, dtype=np.uint8))


def manchester_encode(bits: np.ndarray) -> np.ndarray:
    chips = np.empty(len(bits) * 2, dtype=np.uint8)
    chips[0::2] = 1 - bits
    chips[1::2] = bits
    return chips


def bits_to_bytes(bits: np.ndarray) -> bytes:
    usable = len(bits) - len(bits) % 8
    return np.packbits(bits[:usable]).tobytes()


def load_audio(path: Path) -> tuple[int, np.ndarray]:
    sample_rate, audio = wavfile.read(path)
    if audio.ndim == 2:
        audio = np.mean(audio.astype(np.float64), axis=1)
    else:
        audio = audio.astype(np.float64)
    audio /= max(1.0, np.max(np.abs(audio)))
    audio = signal.sosfiltfilt(
        signal.butter(
            6,
            (650.0, 2050.0),
            btype="bandpass",
            fs=sample_rate,
            output="sos",
        ),
        audio,
    )
    return sample_rate, audio


def tone_energies(
    audio: np.ndarray, sample_rate: int, analysis_frames: int
) -> np.ndarray:
    position = np.arange(analysis_frames)
    window = signal.windows.tukey(analysis_frames, alpha=0.2)
    energies = []
    for frequency in FREQUENCIES:
        kernel = (
            window
            * np.exp(-2j * np.pi * frequency * position / sample_rate)
        )[::-1]
        matched = signal.fftconvolve(audio, kernel, mode="valid")
        energies.append(np.abs(matched) ** 2)
    energies = np.asarray(energies)
    scale = np.percentile(energies, 99.0, axis=1, keepdims=True)
    scale[scale == 0] = 1.0
    return energies / scale


def find_preamble(
    energies: np.ndarray,
    sync_pattern: np.ndarray,
    nominal_chip_frames: int,
    analysis_frames: int,
    search_start: int,
    search_end: int,
) -> tuple[int, int, int]:
    best = (-np.inf, -1, 0, nominal_chip_frames)
    stride_step = max(1, nominal_chip_frames // 160)
    for stride in range(
        round(0.82 * nominal_chip_frames),
        round(1.03 * nominal_chip_frames) + 1,
        stride_step,
    ):
        offset = max(0, (stride - analysis_frames) // 2)
        candidate_step = max(1, stride // 36)
        candidates = np.arange(
            search_start, search_end, candidate_step, dtype=np.int64
        )
        locations = (
            candidates[:, None]
            + offset
            + np.arange(len(sync_pattern))[None, :] * stride
        )
        valid = locations[:, -1] < energies.shape[1]
        candidates = candidates[valid]
        locations = locations[valid]
        if not len(candidates):
            continue
        received = np.argmax(energies[:, locations], axis=0)
        matches = np.sum(received == sync_pattern[None, :], axis=1)
        signed_energy = np.log(energies[1, locations] + 1e-20) - np.log(
            energies[0, locations] + 1e-20
        )
        expected_sign = 2.0 * sync_pattern.astype(np.float64) - 1.0
        correlation = np.sum(
            signed_energy * expected_sign[None, :],
            axis=1,
        )
        index = int(np.argmax(correlation))
        candidate_matches = int(matches[index])
        candidate_correlation = float(correlation[index])
        if candidate_correlation > best[0] or (
            candidate_correlation == best[0]
            and abs(stride - nominal_chip_frames)
            < abs(best[3] - nominal_chip_frames)
        ):
            best = (
                candidate_correlation,
                candidate_matches,
                int(candidates[index]),
                stride,
            )
    return best[2], best[3], best[1]


def decode_mode(
    audio: np.ndarray,
    sample_rate: int,
    mode: int,
    chip_seconds: float,
    payload_size: int,
    search_start: int,
    first: bool,
) -> tuple[Result, int]:
    nominal = round(chip_seconds * sample_rate)
    analysis_frames = max(48, round(0.70 * nominal))
    energies = tone_energies(audio, sample_rate, analysis_frames)
    expected_frame = make_frame(mode, payload_size)
    # The alternating preamble alone is periodic and permits several plausible
    # clock rates. Extend acquisition with the Manchester-coded fixed magic,
    # protocol version, and mode bytes from the frame header.
    sync_pattern = np.concatenate(
        [
            PREAMBLE,
            manchester_encode(bytes_to_bits(expected_frame[:5])),
        ]
    )
    search_end = min(
        len(audio) - 1,
        search_start + round((12.0 if first else 5.0) * sample_rate),
    )
    start, stride, sync_matches = find_preamble(
        energies,
        sync_pattern,
        nominal,
        analysis_frames,
        search_start,
        search_end,
    )

    expected_bits = bytes_to_bits(expected_frame)
    data_chips = len(expected_bits) * 2
    offset = max(0, (stride - analysis_frames) // 2)
    locations = (
        start
        + offset
        + (len(PREAMBLE) + np.arange(data_chips)) * stride
    )
    # Decode every Manchester pair by its change in relative carrier energy.
    # This suppresses a fixed preference for one carrier in the
    # speaker-room-microphone response.
    first_locations = locations[0::2]
    second_locations = locations[1::2]
    first_difference = np.log(
        energies[1, first_locations] + 1e-20
    ) - np.log(energies[0, first_locations] + 1e-20)
    second_difference = np.log(
        energies[1, second_locations] + 1e-20
    ) - np.log(energies[0, second_locations] + 1e-20)
    received_bits = (second_difference > first_difference).astype(np.uint8)

    decoded = bits_to_bytes(received_bits)
    body = decoded[:-2]
    received_crc = int.from_bytes(decoded[-2:], "big")
    header_ok = (
        body[:3] == b"SOA"
        and body[3:5] == bytes((2, mode))
        and int.from_bytes(body[5:7], "big") == payload_size
    )
    crc_ok = received_crc == crc16_ccitt(body)
    bit_errors = int(np.count_nonzero(received_bits != expected_bits))
    total_chips = len(PREAMBLE) + data_chips
    duration = total_chips * stride / sample_rate
    raw_bps = 0.5 * sample_rate / stride
    payload_bps = 8 * payload_size / duration
    result = Result(
        mode=mode,
        sync_matches=sync_matches,
        sync_chips=len(sync_pattern),
        chip_ms=1000 * stride / sample_rate,
        bit_errors=bit_errors,
        total_bits=len(expected_bits),
        crc_ok=crc_ok,
        header_ok=header_ok,
        raw_bps=raw_bps,
        payload_bps=payload_bps,
        payload_bytes_per_second=payload_bps / 8,
        duration=duration,
    )
    cursor = start + total_chips * stride + round(0.5 * sample_rate)
    return result, cursor


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("recording", type=Path)
    parser.add_argument("--max-mode", type=int, default=3)
    args = parser.parse_args()

    sample_rate, audio = load_audio(args.recording)
    cursor = 0
    results = []
    for index, (mode, chip_seconds, payload_size) in enumerate(MODES):
        if mode > args.max_mode:
            break
        result, cursor = decode_mode(
            audio,
            sample_rate,
            mode,
            chip_seconds,
            payload_size,
            cursor,
            first=index == 0,
        )
        results.append(result)

    print(
        "mode  chip    sync   BER        CRC  raw bit/s  "
        "payload bit/s  payload B/s  duration"
    )
    for result in results:
        print(
            f"{result.mode:>4}  {result.chip_ms:>5.2f}ms  "
            f"{result.sync_matches:>3}/{result.sync_chips:<3}  "
            f"{result.bit_errors:>3}/{result.total_bits:<4}  "
            f"{'yes' if result.crc_ok else 'NO ':>3}  "
            f"{result.raw_bps:>9.2f}  {result.payload_bps:>13.2f}  "
            f"{result.payload_bytes_per_second:>11.2f}  "
            f"{result.duration:>7.3f}s"
        )


if __name__ == "__main__":
    main()
