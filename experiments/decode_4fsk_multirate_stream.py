#!/usr/bin/env python3
"""Decode and benchmark the Haiku multi-rate 4-FSK acoustic stream."""

from __future__ import annotations

import argparse
import json
from dataclasses import asdict, dataclass
from pathlib import Path

import numpy as np
from scipy import signal
from scipy.io import wavfile


FREQUENCIES = np.array([800.0, 1200.0, 1600.0, 2000.0])
PREAMBLE_SYMBOLS = 64
MODES = (
    (1, 0.0400, 32),
    (2, 0.0200, 64),
    (3, 0.0100, 128),
    (4, 0.0050, 256),
    (5, 0.0025, 256),
)


@dataclass
class Result:
    mode: int
    symbol_ms: float
    start_seconds: float
    sync_matches: int
    sync_symbols: int
    symbol_errors: int
    data_symbols: int
    bit_errors: int
    data_bits: int
    crc_ok: bool
    header_ok: bool
    raw_bps: float
    payload_bytes: int
    transmission_seconds: float
    payload_bps: float
    payload_bytes_per_second: float
    acquisition_seconds: float


def xorshift32(state: int) -> int:
    state ^= (state << 13) & 0xFFFFFFFF
    state ^= state >> 17
    state ^= (state << 5) & 0xFFFFFFFF
    return state & 0xFFFFFFFF


def make_preamble() -> np.ndarray:
    state = 0xC0DEC0DE
    symbols = []
    for _ in range(PREAMBLE_SYMBOLS):
        state = xorshift32(state)
        symbols.append(state & 0x03)
    return np.asarray(symbols, dtype=np.uint8)


def make_payload(mode: int, size: int) -> bytes:
    state = 0x5A17C0DE ^ mode
    payload = bytearray()
    for _ in range(size):
        state = xorshift32(state)
        payload.append(state & 0xFF)
    return bytes(payload)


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
    header = b"SOA" + bytes((1, mode)) + payload_size.to_bytes(2, "big")
    body = header + make_payload(mode, payload_size)
    return body + crc16_ccitt(body).to_bytes(2, "big")


def bytes_to_symbols(data: bytes) -> np.ndarray:
    symbols: list[int] = []
    for byte in data:
        symbols.extend(
            ((byte >> 6) & 3, (byte >> 4) & 3, (byte >> 2) & 3, byte & 3)
        )
    return np.asarray(symbols, dtype=np.uint8)


def symbols_to_bytes(symbols: np.ndarray) -> bytes:
    usable = len(symbols) - len(symbols) % 4
    grouped = symbols[:usable].reshape(-1, 4).astype(np.uint8)
    values = (
        (grouped[:, 0] << 6)
        | (grouped[:, 1] << 4)
        | (grouped[:, 2] << 2)
        | grouped[:, 3]
    )
    return values.tobytes()


def matched_tone_energies(audio: np.ndarray, sample_rate: int, frames: int) -> np.ndarray:
    position = np.arange(frames)
    window = signal.windows.tukey(frames, alpha=0.25)
    energies = []
    for frequency in FREQUENCIES:
        kernel = (
            window * np.exp(-2j * np.pi * frequency * position / sample_rate)
        )[::-1]
        matched = signal.fftconvolve(audio, kernel, mode="valid")
        energies.append(np.abs(matched) ** 2)
    energy_array = np.asarray(energies)
    # The speaker, room, and microphone can give the four carriers very
    # different gains. Equalise each matched-filter channel by a robust upper
    # percentile before comparing them as symbols.
    scale = np.percentile(energy_array, 99.0, axis=1, keepdims=True)
    scale[scale == 0] = 1.0
    return energy_array / scale


def decode_at(
    energies: np.ndarray,
    start: int,
    symbol_frames: int,
    symbol_count: int,
) -> np.ndarray:
    starts = start + np.arange(symbol_count) * symbol_frames
    if starts[-1] >= energies.shape[1]:
        raise ValueError("recording ends before the complete frame")
    return np.argmax(energies[:, starts], axis=0).astype(np.uint8)


def find_preamble(
    energies: np.ndarray,
    preamble: np.ndarray,
    symbol_frames: int,
    search_start: int,
    search_end: int,
) -> tuple[int, int]:
    last_start = min(
        search_end,
        energies.shape[1] - len(preamble) * symbol_frames - 1,
    )
    step = max(1, symbol_frames // 24)
    candidates = np.arange(search_start, last_start, step, dtype=np.int64)
    if not len(candidates):
        raise ValueError("empty preamble search window")

    offsets = np.arange(len(preamble), dtype=np.int64) * symbol_frames
    locations = candidates[:, None] + offsets[None, :]
    predicted = np.argmax(energies[:, locations], axis=0)
    matches = np.sum(predicted == preamble[None, :], axis=1)
    best_coarse = int(candidates[int(np.argmax(matches))])

    fine_start = max(search_start, best_coarse - step)
    fine_end = min(last_start, best_coarse + step + 1)
    fine_candidates = np.arange(fine_start, fine_end, dtype=np.int64)
    fine_locations = fine_candidates[:, None] + offsets[None, :]
    fine_predicted = np.argmax(energies[:, fine_locations], axis=0)
    fine_matches = np.sum(fine_predicted == preamble[None, :], axis=1)
    best_index = int(np.argmax(fine_matches))
    return int(fine_candidates[best_index]), int(fine_matches[best_index])


def count_bit_errors(received: np.ndarray, expected: np.ndarray) -> int:
    xor = np.bitwise_xor(received, expected)
    return int(np.sum((xor & 1) + ((xor >> 1) & 1)))


def load_audio(path: Path) -> tuple[int, np.ndarray]:
    sample_rate, audio = wavfile.read(path)
    if audio.ndim == 2:
        audio = np.mean(audio.astype(np.float64), axis=1)
    else:
        audio = audio.astype(np.float64)
    peak = np.max(np.abs(audio))
    if peak:
        audio /= peak
    audio = signal.sosfiltfilt(
        signal.butter(
            6,
            (600.0, 2200.0),
            btype="bandpass",
            fs=sample_rate,
            output="sos",
        ),
        audio,
    )
    return sample_rate, audio


def decode_recording(path: Path) -> list[Result]:
    sample_rate, audio = load_audio(path)
    preamble = make_preamble()
    results: list[Result] = []
    cursor = 0

    for mode, symbol_seconds, payload_size in MODES:
        symbol_frames = round(symbol_seconds * sample_rate)
        frame = make_frame(mode, payload_size)
        expected_data = bytes_to_symbols(frame)
        energies = matched_tone_energies(audio, sample_rate, symbol_frames)

        search_start = max(0, cursor)
        search_end = min(
            len(audio) - 1,
            search_start + round((12.0 if mode == 1 else 4.0) * sample_rate),
        )
        start, sync_matches = find_preamble(
            energies,
            preamble,
            symbol_frames,
            search_start,
            search_end,
        )
        received_data = decode_at(
            energies,
            start + PREAMBLE_SYMBOLS * symbol_frames,
            symbol_frames,
            len(expected_data),
        )
        decoded_frame = symbols_to_bytes(received_data)
        body, received_crc_bytes = decoded_frame[:-2], decoded_frame[-2:]
        received_crc = int.from_bytes(received_crc_bytes, "big")
        header_ok = (
            len(body) >= 7
            and body[:3] == b"SOA"
            and body[3] == 1
            and body[4] == mode
            and int.from_bytes(body[5:7], "big") == payload_size
        )
        crc_ok = received_crc == crc16_ccitt(body)

        symbol_errors = int(np.count_nonzero(received_data != expected_data))
        bit_errors = count_bit_errors(received_data, expected_data)
        total_symbols = PREAMBLE_SYMBOLS + len(expected_data)
        transmission_seconds = total_symbols * symbol_frames / sample_rate
        raw_bps = 2 * sample_rate / symbol_frames
        payload_bps = 8 * payload_size / transmission_seconds
        results.append(
            Result(
                mode=mode,
                symbol_ms=1000 * symbol_frames / sample_rate,
                start_seconds=start / sample_rate,
                sync_matches=sync_matches,
                sync_symbols=PREAMBLE_SYMBOLS,
                symbol_errors=symbol_errors,
                data_symbols=len(expected_data),
                bit_errors=bit_errors,
                data_bits=2 * len(expected_data),
                crc_ok=crc_ok,
                header_ok=header_ok,
                raw_bps=raw_bps,
                payload_bytes=payload_size,
                transmission_seconds=transmission_seconds,
                payload_bps=payload_bps,
                payload_bytes_per_second=payload_bps / 8,
                acquisition_seconds=PREAMBLE_SYMBOLS
                * symbol_frames
                / sample_rate,
            )
        )
        cursor = start + total_symbols * symbol_frames + round(
            0.5 * sample_rate
        )

    return results


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("recording", type=Path)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args()

    results = decode_recording(args.recording)
    if args.json:
        print(json.dumps([asdict(result) for result in results], indent=2))
        return

    print(
        "mode  symbol  sync   BER          CRC  raw bit/s  "
        "payload bit/s  payload B/s  duration"
    )
    for result in results:
        print(
            f"{result.mode:>4}  {result.symbol_ms:>5.1f}ms  "
            f"{result.sync_matches:>2}/{result.sync_symbols:<2}  "
            f"{result.bit_errors:>4}/{result.data_bits:<5}  "
            f"{'yes' if result.crc_ok else 'NO ':>3}  "
            f"{result.raw_bps:>9.1f}  {result.payload_bps:>13.1f}  "
            f"{result.payload_bytes_per_second:>11.2f}  "
            f"{result.transmission_seconds:>7.3f}s"
        )


if __name__ == "__main__":
    main()
