#!/usr/bin/env python3
import argparse
import csv
from pathlib import Path

import matplotlib.pyplot as plt
import numpy as np


def read_csv_columns(path: Path):
    """Read host_time_s, x, y, z from the CAN logger CSV."""
    times = []
    x_values = []
    y_values = []
    z_values = []

    with open(path, "r", encoding="utf-8", newline="") as f:
        reader = csv.DictReader(f)

        required = {"host_time_s", "x", "y", "z"}
        missing = required.difference(reader.fieldnames or [])
        if missing:
            raise SystemExit(f"Missing CSV columns: {sorted(missing)}")

        for row in reader:
            try:
                times.append(float(row["host_time_s"]))
                x_values.append(float(row["x"]))
                y_values.append(float(row["y"]))
                z_values.append(float(row["z"]))
            except ValueError:
                # Ignore malformed lines instead of crashing during quick bench tests.
                continue

    return (
        np.array(times, dtype=np.float64),
        np.array(x_values, dtype=np.float64),
        np.array(y_values, dtype=np.float64),
        np.array(z_values, dtype=np.float64),
    )


def estimate_sampling_frequency(times: np.ndarray) -> float:
    """Estimate sampling frequency from host timestamps."""
    if times.size < 2:
        raise SystemExit("Not enough timestamps to estimate sampling frequency.")

    dt = np.diff(times)
    dt = dt[dt > 0.0]

    if dt.size == 0:
        raise SystemExit("Invalid timestamps: cannot estimate sampling frequency.")

    # Median is more robust than mean if the PC has occasional timing jitter.
    median_dt = float(np.median(dt))
    return 1.0 / median_dt


def select_signal(axis: str, x: np.ndarray, y: np.ndarray, z: np.ndarray) -> np.ndarray:
    if axis == "x":
        return x
    if axis == "y":
        return y
    if axis == "z":
        return z
    if axis == "xy_norm":
        return np.sqrt(x * x + y * y)
    if axis == "xyz_norm":
        return np.sqrt(x * x + y * y + z * z)

    raise SystemExit(f"Unsupported axis: {axis}")


def compute_fft(signal: np.ndarray, fs: float, remove_mean: bool):
    if signal.size < 8:
        raise SystemExit("Not enough samples in CSV.")

    working = signal.astype(np.float64, copy=True)

    if remove_mean:
        working = working - np.mean(working)

    n = working.size
    window = np.hanning(n)
    windowed = working * window

    spectrum = np.fft.rfft(windowed)
    freqs = np.fft.rfftfreq(n, d=1.0 / fs)

    # Simple amplitude-like scaling. Good enough for comparison/diagnostic plots.
    magnitude = np.abs(spectrum) * 2.0 / np.sum(window)

    return freqs, magnitude


def main():
    parser = argparse.ArgumentParser(description="FFT analysis of IMU CAN log")
    parser.add_argument("csv_file", help="CSV file produced by can_logger_fixed.py")
    parser.add_argument(
        "--axis",
        choices=["x", "y", "z", "xy_norm", "xyz_norm"],
        default="xy_norm",
        help="Signal to analyze",
    )
    parser.add_argument(
        "--fs",
        type=float,
        default=None,
        help="Sampling frequency in Hz. If omitted, estimated from host_time_s.",
    )
    parser.add_argument(
        "--keep-mean",
        action="store_true",
        help="Keep DC offset. By default, the mean is removed before FFT.",
    )
    parser.add_argument(
        "--max-freq",
        type=float,
        default=None,
        help="Optional max frequency shown on the plot.",
    )
    args = parser.parse_args()

    csv_path = Path(args.csv_file)
    times, x, y, z = read_csv_columns(csv_path)

    if times.size < 8:
        raise SystemExit("Not enough valid rows in CSV.")

    fs = args.fs if args.fs is not None else estimate_sampling_frequency(times)
    signal = select_signal(args.axis, x, y, z)

    freqs, magnitude = compute_fft(
        signal=signal,
        fs=fs,
        remove_mean=not args.keep_mean,
    )

    if magnitude.size > 1:
        peak_idx = int(np.argmax(magnitude[1:]) + 1)
    else:
        peak_idx = 0

    peak_freq = freqs[peak_idx]
    peak_mag = magnitude[peak_idx]

    duration_s = times[-1] - times[0]

    print(f"CSV file      : {csv_path}")
    print(f"Samples       : {signal.size}")
    print(f"Duration      : {duration_s:.3f} s")
    print(f"Signal        : {args.axis}")
    print(f"Sampling freq : {fs:.2f} Hz")
    print(f"Freq resolution: {fs / signal.size:.3f} Hz/bin")
    print(f"Peak freq     : {peak_freq:.2f} Hz")
    print(f"Peak magnitude: {peak_mag:.2f}")

    plt.figure(figsize=(10, 5))
    plt.plot(freqs, magnitude)
    plt.xlabel("Frequency (Hz)")
    plt.ylabel("Magnitude")
    plt.title(f"FFT Spectrum - {args.axis}")
    plt.grid(True)

    if args.max_freq is not None:
        plt.xlim(0.0, args.max_freq)
    else:
        plt.xlim(0.0, fs / 2.0)

    plt.tight_layout()
    plt.show()


if __name__ == "__main__":
    main()
