#!/usr/bin/env python3
import csv
import signal
import sys
import time

import can

OUTPUT_CSV = "imu_can_log.csv"
CAN_CHANNEL = "can0"
CAN_BUSTYPE = "socketcan"
TARGET_ID = 0x100


running = True


def handle_sigint(sig, frame):
    global running
    running = False


def decode_frame(msg: can.Message):
    data = msg.data
    if len(data) < 8:
        return None

    x = int.from_bytes(data[0:2], byteorder="little", signed=True)
    y = int.from_bytes(data[2:4], byteorder="little", signed=True)
    z = int.from_bytes(data[4:6], byteorder="little", signed=True)
    sample_counter = int.from_bytes(data[6:8], byteorder="little", signed=False)
    return x, y, z, sample_counter


def main():
    signal.signal(signal.SIGINT, handle_sigint)

    bus = can.interface.Bus(channel=CAN_CHANNEL, interface=CAN_BUSTYPE)

    with open(OUTPUT_CSV, "w", newline="", encoding="utf-8") as f:
        writer = csv.writer(f)
        writer.writerow(["host_time_s", "can_id", "x", "y", "z", "sample_counter"])

        print(f"Listening on {CAN_CHANNEL}, filtering ID 0x{TARGET_ID:03X}")
        print(f"Logging to {OUTPUT_CSV}")
        print("Press Ctrl+C to stop.")

        while running:
            msg = bus.recv(timeout=1.0)
            if msg is None:
                continue

            if msg.arbitration_id != TARGET_ID:
                continue

            decoded = decode_frame(msg)
            if decoded is None:
                continue

            x, y, z, sample_counter = decoded
            host_time_s = time.time()

            writer.writerow([host_time_s, hex(msg.arbitration_id), x, y, z, sample_counter])
            f.flush()

            print(f"X={x:6d} Y={y:6d} Z={z:6d} CNT={sample_counter:5d}")

    print("Stopped.")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        pass
