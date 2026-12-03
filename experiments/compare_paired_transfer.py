#!/usr/bin/env python3
"""Compare speaker-room-microphone transfer from paired modem WAV files.

Each group supplies separate glob patterns for exact transmitted references
and their received room captures. Files are paired after removing a terminal
``-tx`` or ``-rx`` from the stem. The analysis is offline and never opens an
audio device.
"""

from __future__ import annotations

import argparse
import glob
from dataclasses import dataclass
from pathlib import Path

import numpy as np

from analyze_room_capture_tones import TONE_COUNT, format_values, measure


@dataclass
class TransferGroup:
    label: str
    attenuations_db: np.ndarray
    responses_db: np.ndarray


def pair_key(path: Path) -> str:
    stem = path.stem
    for suffix in ("-tx", "-rx"):
        if stem.endswith(suffix):
            return stem[: -len(suffix)]
    return stem


def expand(pattern: str) -> list[Path]:
    return sorted(Path(path) for path in glob.glob(pattern))


def load_group(label: str, tx_pattern: str, rx_pattern: str) -> TransferGroup:
    tx_paths = {pair_key(path): path for path in expand(tx_pattern)}
    rx_paths = {pair_key(path): path for path in expand(rx_pattern)}
    if not tx_paths:
        raise ValueError(f"{label}: no transmit captures matched {tx_pattern!r}")
    if not rx_paths:
        raise ValueError(f"{label}: no receive captures matched {rx_pattern!r}")
    if tx_paths.keys() != rx_paths.keys():
        missing_rx = sorted(tx_paths.keys() - rx_paths.keys())
        missing_tx = sorted(rx_paths.keys() - tx_paths.keys())
        raise ValueError(
            f"{label}: unmatched pairs; missing rx={missing_rx}, "
            f"missing tx={missing_tx}"
        )

    attenuations = []
    responses = []
    for key in sorted(tx_paths):
        tx = measure(tx_paths[key]).levels_dbfs[99]
        rx = measure(rx_paths[key]).levels_dbfs[99]
        transfer = rx - tx
        attenuations.append(float(np.median(transfer)))
        responses.append(transfer - np.median(transfer))
    return TransferGroup(
        label=label,
        attenuations_db=np.asarray(attenuations),
        responses_db=np.asarray(responses),
    )


def main() -> None:
    parser = argparse.ArgumentParser(
        description="Compare transfer response in paired modem WAV captures."
    )
    parser.add_argument(
        "--group",
        action="append",
        nargs=3,
        metavar=("LABEL", "TX_GLOB", "RX_GLOB"),
        required=True,
        help="label and quoted glob patterns for paired tx and rx WAVs",
    )
    args = parser.parse_args()

    try:
        groups = [load_group(*definition) for definition in args.group]
    except ValueError as error:
        parser.error(str(error))

    for group in groups:
        median_response = np.median(group.responses_db, axis=0)
        residuals = group.responses_db - median_response
        response_stability = float(np.sqrt(np.mean(residuals**2)))
        attenuation_stability = float(np.std(group.attenuations_db))
        print(
            f"group={group.label} pairs={len(group.attenuations_db)} "
            f"median_attenuation_db={np.median(group.attenuations_db):.2f} "
            f"attenuation_std_db={attenuation_stability:.2f} "
            f"within_group_response_rms_std_db={response_stability:.2f} "
            f"response_spread_db={np.ptp(median_response):.2f}"
        )
        print("relative_response_db " + format_values(median_response))

    for left_index, left in enumerate(groups):
        left_response = np.median(left.responses_db, axis=0)
        for right in groups[left_index + 1 :]:
            right_response = np.median(right.responses_db, axis=0)
            difference = left_response - right_response
            print(
                f"comparison={left.label}-vs-{right.label} "
                f"response_rms_difference_db="
                f"{np.sqrt(np.mean(difference**2)):.2f} "
                f"response_max_difference_db={np.max(np.abs(difference)):.2f}"
            )


if __name__ == "__main__":
    main()
