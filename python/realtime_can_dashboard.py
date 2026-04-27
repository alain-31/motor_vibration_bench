#!/usr/bin/env python3
import argparse
import collections
import math
import threading

import can
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.animation import FuncAnimation
from matplotlib.gridspec import GridSpec


# =========================
# Theme / colors
# =========================
FIG_BG = "#2b2b2b"
AX_BG = "#1e1e1e"
TEXT_COLOR = "#f0f0f0"
GRID_COLOR = "#555555"

LINE_COLOR = "#55aaff"
PEAK_COLOR = "#ffcc66"

GAUGE_ARC_COLOR = "#7a7a7a"
GAUGE_TICK_COLOR = "#f0f0f0"
GAUGE_NEEDLE_COLOR = "#ff8800"
GAUGE_CENTER_COLOR = "#ff8800"


# =========================
# Line widths / sizes
# =========================
TIME_LINE_WIDTH = 1.3
FFT_LINE_WIDTH = 1.3
PEAK_MARKER_SIZE = 5

GRID_WIDTH = 0.6

GAUGE_ARC_WIDTH = 6
GAUGE_TICK_WIDTH_MAJOR = 1.5
GAUGE_TICK_WIDTH_MINOR = 0.75
GAUGE_NEEDLE_WIDTH = 2.3
GAUGE_CENTER_MARKER_SIZE = 6


# =========================
# Gauge scale
# =========================
PPM_GAUGE_MIN = 900
PPM_GAUGE_MAX = 2100
PPM_TICK_STEP = 100


def decode_vibration_frame(msg: can.Message):
    if len(msg.data) < 8:
        return None

    x = int.from_bytes(msg.data[0:2], byteorder="little", signed=True)
    y = int.from_bytes(msg.data[2:4], byteorder="little", signed=True)
    z = int.from_bytes(msg.data[4:6], byteorder="little", signed=True)
    counter = msg.data[6]
    flags = msg.data[7]

    return x, y, z, counter, flags


def decode_ppm_frame(msg: can.Message):
    if len(msg.data) < 2:
        return None

    return int.from_bytes(msg.data[0:2], byteorder="little", signed=False)


class SharedState:
    def __init__(self, axis: str, maxlen: int):
        self.axis = axis
        self.values = collections.deque(maxlen=maxlen)
        self.counters = collections.deque(maxlen=maxlen)
        self.ppm_us = 1000
        self.running = True
        self.lock = threading.Lock()

    def push_vibration(self, x: int, y: int, z: int, counter: int):
        v = {"x": x, "y": y, "z": z}[self.axis]

        with self.lock:
            self.values.append(v)
            self.counters.append(counter)

    def set_ppm(self, ppm_us: int):
        with self.lock:
            self.ppm_us = ppm_us

    def snapshot(self):
        with self.lock:
            return (
                np.array(self.values, dtype=np.float64),
                np.array(self.counters, dtype=np.int32),
                int(self.ppm_us),
            )

    def stop(self):
        self.running = False


def can_reader_thread(state: SharedState, channel: str, vib_id: int, ppm_id: int):
    bus = can.interface.Bus(channel=channel, interface="socketcan")

    while state.running:
        msg = bus.recv(timeout=0.5)

        if msg is None:
            continue

        if msg.arbitration_id == vib_id:
            decoded = decode_vibration_frame(msg)

            if decoded is None:
                continue

            x, y, z, counter, _flags = decoded
            state.push_vibration(x, y, z, counter)

        elif msg.arbitration_id == ppm_id:
            ppm = decode_ppm_frame(msg)

            if ppm is not None:
                state.set_ppm(ppm)


def ppm_to_angle_deg(ppm_us: int):
    ppm_clamped = max(PPM_GAUGE_MIN, min(PPM_GAUGE_MAX, ppm_us))
    ratio = (ppm_clamped - PPM_GAUGE_MIN) / float(PPM_GAUGE_MAX - PPM_GAUGE_MIN)

    return 180.0 - 180.0 * ratio


def style_cartesian_axis(ax):
    ax.set_facecolor(AX_BG)
    ax.tick_params(colors=TEXT_COLOR)

    ax.xaxis.label.set_color(TEXT_COLOR)
    ax.yaxis.label.set_color(TEXT_COLOR)
    ax.title.set_color(TEXT_COLOR)

    for spine in ax.spines.values():
        spine.set_color(GRID_COLOR)


def main():
    parser = argparse.ArgumentParser(description="Realtime CAN vibration dashboard")
    parser.add_argument("--channel", default="can0", help="SocketCAN channel")
    parser.add_argument("--vib-id", default="0x100", help="CAN ID for vibration frames")
    parser.add_argument("--ppm-id", default="0x101", help="CAN ID for PPM/throttle frames")
    parser.add_argument("--axis", choices=["x", "y", "z"], default="y", help="Axis to display")
    parser.add_argument("--fs", type=float, default=500.0, help="Sampling frequency in Hz")
    parser.add_argument("--seconds", type=float, default=4.0, help="Displayed buffer length in seconds")
    parser.add_argument("--remove-mean", action="store_true", help="Remove DC offset before FFT")
    args = parser.parse_args()

    vib_id = int(args.vib_id, 0)
    ppm_id = int(args.ppm_id, 0)
    maxlen = int(args.fs * args.seconds)

    state = SharedState(axis=args.axis, maxlen=maxlen)

    reader = threading.Thread(
        target=can_reader_thread,
        args=(state, args.channel, vib_id, ppm_id),
        daemon=True,
    )
    reader.start()

    fig = plt.figure(figsize=(12, 7), facecolor=FIG_BG)
    gs = GridSpec(
        2,
        2,
        width_ratios=[3.5, 1.6],
        height_ratios=[1.0, 1.2],
        figure=fig,
    )

    ax_time = fig.add_subplot(gs[0, 0])
    ax_fft = fig.add_subplot(gs[1, 0])
    ax_gauge = fig.add_subplot(gs[:, 1], projection="polar")

    # =========================
    # Time signal plot
    # =========================
    line_time, = ax_time.plot([], [], lw=TIME_LINE_WIDTH, color=LINE_COLOR)

    ax_time.set_title(f"Time Signal - Axis {args.axis.upper()}")
    ax_time.set_xlabel("Sample")
    ax_time.set_ylabel("Amplitude")
    ax_time.grid(True, color=GRID_COLOR, alpha=0.45, linewidth=GRID_WIDTH)

    style_cartesian_axis(ax_time)

    # =========================
    # FFT plot
    # =========================
    line_fft, = ax_fft.plot([], [], lw=FFT_LINE_WIDTH, color=LINE_COLOR)

    peak_marker, = ax_fft.plot(
        [],
        [],
        marker="o",
        linestyle="None",
        color=PEAK_COLOR,
        markersize=PEAK_MARKER_SIZE,
    )

    peak_text = ax_fft.text(
        0.02,
        0.92,
        "",
        transform=ax_fft.transAxes,
        color=TEXT_COLOR,
    )

    ax_fft.set_title("Live FFT Spectrum")
    ax_fft.set_xlabel("Frequency (Hz)")
    ax_fft.set_ylabel("Magnitude")
    ax_fft.grid(True, color=GRID_COLOR, alpha=0.45, linewidth=GRID_WIDTH)

    style_cartesian_axis(ax_fft)

    # =========================
    # Gauge
    # =========================
    ax_gauge.set_facecolor(FIG_BG)
    ax_gauge.set_theta_zero_location("E")
    ax_gauge.set_theta_direction(1)
    ax_gauge.set_thetamin(0)
    ax_gauge.set_thetamax(180)
    ax_gauge.set_ylim(0, 1.2)
    ax_gauge.set_yticks([])
    ax_gauge.set_xticks([])
    ax_gauge.grid(False)
    ax_gauge.spines["polar"].set_visible(False)
    ax_gauge.set_title("Throttle / PPM", va="bottom", fontsize=12, color=TEXT_COLOR)

    arc = np.deg2rad(np.linspace(180, 0, 240))

    ax_gauge.plot(
        arc,
        np.full_like(arc, 1.0),
        lw=GAUGE_ARC_WIDTH,
        color=GAUGE_ARC_COLOR,
        solid_capstyle="round",
    )

    for ppm in range(PPM_GAUGE_MIN, PPM_GAUGE_MAX + 1, PPM_TICK_STEP):
        angle_deg = ppm_to_angle_deg(ppm)
        theta = math.radians(angle_deg)

        is_major = (ppm % 500 == 0)
        tick_r0 = 0.80 if is_major else 0.86
        tick_lw = GAUGE_TICK_WIDTH_MAJOR if is_major else GAUGE_TICK_WIDTH_MINOR
        label_r = 1.11 if is_major else 1.06
        label_size = 9 if is_major else 7

        ax_gauge.plot(
            [theta, theta],
            [tick_r0, 1.0],
            lw=tick_lw,
            color=GAUGE_TICK_COLOR,
        )

        ax_gauge.text(
            theta,
            label_r,
            f"{ppm}",
            ha="center",
            va="center",
            fontsize=label_size,
            color=TEXT_COLOR,
        )

    needle_line, = ax_gauge.plot(
        [],
        [],
        lw=GAUGE_NEEDLE_WIDTH,
        color=GAUGE_NEEDLE_COLOR,
    )

    needle_center, = ax_gauge.plot(
        [0],
        [0],
        marker="o",
        linestyle="None",
        color=GAUGE_CENTER_COLOR,
        markersize=GAUGE_CENTER_MARKER_SIZE,
    )

    ppm_text = ax_gauge.text(
        math.radians(90),
        0.35,
        "",
        ha="center",
        va="center",
        fontsize=14,
        color=TEXT_COLOR,
    )

    status_text = fig.text(
        0.02,
        0.98,
        "",
        fontsize=10,
        va="top",
        color=TEXT_COLOR,
    )

    def update(_frame):
        values, counters, ppm_us = state.snapshot()

        status_text.set_text(
            f"CAN={args.channel}  vib=0x{vib_id:03X}  ppm=0x{ppm_id:03X}  "
            f"axis={args.axis.upper()}  fs={args.fs:.0f} Hz  samples={values.size}"
        )

        angle_deg = ppm_to_angle_deg(ppm_us)
        theta = math.radians(angle_deg)

        needle_line.set_data([theta, theta], [0.0, 0.78])
        needle_center.set_data([theta], [0.0])
        ppm_text.set_text(f"{ppm_us} us")

        if values.size < 16:
            return (
                line_time,
                line_fft,
                peak_marker,
                peak_text,
                needle_line,
                needle_center,
                ppm_text,
                status_text,
            )

        x_time = np.arange(values.size)

        line_time.set_data(x_time, values)
        ax_time.set_xlim(0, max(values.size - 1, 1))

        vmin = float(np.min(values))
        vmax = float(np.max(values))
        pad = max(1.0, 0.1 * max(1.0, vmax - vmin))
        ax_time.set_ylim(vmin - pad, vmax + pad)

        sig = values.copy()

        if args.remove_mean:
            sig = sig - np.mean(sig)

        n = sig.size
        window = np.hanning(n)
        spectrum = np.fft.rfft(sig * window)
        freqs = np.fft.rfftfreq(n, d=1.0 / args.fs)
        mag = np.abs(spectrum)

        line_fft.set_data(freqs, mag)
        ax_fft.set_xlim(0, args.fs / 2.0)

        fft_max = float(np.max(mag)) if mag.size else 1.0
        ax_fft.set_ylim(0, fft_max * 1.1 if fft_max > 0 else 1.0)

        if mag.size > 1:
            peak_idx = int(np.argmax(mag[1:]) + 1)
            peak_f = float(freqs[peak_idx])
            peak_m = float(mag[peak_idx])

            peak_marker.set_data([peak_f], [peak_m])
            peak_text.set_text(f"Peak: {peak_f:.1f} Hz")
        else:
            peak_marker.set_data([], [])
            peak_text.set_text("")

        return (
            line_time,
            line_fft,
            peak_marker,
            peak_text,
            needle_line,
            needle_center,
            ppm_text,
            status_text,
        )

    # Keep a reference to the animation object.
    # Without this variable, Matplotlib may garbage-collect the animation,
    # which can make curves and gauge needle disappear.
    ani = FuncAnimation(fig, update, interval=100, blit=False)

    try:
        plt.tight_layout(rect=[0, 0, 1, 0.96])
        plt.show()
    finally:
        state.stop()


if __name__ == "__main__":
    main()
