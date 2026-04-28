# STM32 Bare-Metal Motor Vibration Bench — CAN Acquisition

## What it does

This project implements a bare-metal motor vibration bench on STM32F303.

- A brushless motor is driven via an ESC (PWM control)
- An ADXL345 accelerometer (SPI) measures vibrations on a rigid metallic support
- The STM32 acquires acceleration data at fixed rate
- Samples are transmitted over a CAN bus (SocketCAN compatible)
- A Linux PC receives frames and performs signal analysis (FFT)

---

## System architecture

```text
PWM generator (manual / STM32)
        |
        v
ESC → BLDC Motor
        |
        v
Metal support → ADXL345 (SPI)
        |
        v
STM32F303 (bare-metal)
    |-- SPI (sensor acquisition)
    |-- CAN (data transmission)
        |
        v
USB CAN dongle (gs_usb)
        |
        v
Linux PC (SocketCAN)
    |-- candump / SavvyCAN
    |-- python-can + FFT
```

---

## Power architecture — motor vs measurement isolation

Driving a BLDC motor introduces high current spikes, switching noise and EMI from the ESC.

To avoid corrupting measurements and protect the system, the setup is split into two independent subsystems:

### Subsystem 1 (power)

```text
LiPo → ESC → BLDC motor
```

### Subsystem 2 (measurement)

```text
5V regulated → STM32 → IMU → CAN → PC
```

### Design principles

- electrical separation between power and measurement domains
- avoid injecting motor noise into sensors
- protect USB / PC interface

### Benefits

- cleaner vibration signals
- improved stability
- safer debugging

---

## Measurement principle

The accelerometer measures mechanical vibrations transmitted through the metal support.

Typical observed components:

- fundamental frequency (motor rotation)
- harmonics
- broadband noise
- structural resonances

---

## SPI — ADXL345 acquisition

The ADXL345 is used in SPI mode.

### Data format

```text
X0 X1 Y0 Y1 Z0 Z1
```

- 16-bit signed values per axis
- little-endian

---

## CAN protocol (detailed)

CAN (Controller Area Network) is a robust multi-master communication bus.

- differential signaling (CAN_H / CAN_L)
- message-based communication
- arbitration via identifier
- error detection + retransmission

Bitrate used: **500 kbit/s**

---

## CAN frame structure (standard 11-bit ID)

A CAN frame is composed of multiple fields:

```text
| SOF | ID | RTR | IDE | r0 | DLC | DATA | CRC | ACK | EOF |
```

### Header fields

```text
SOF  : 1 bit   (Start Of Frame)
ID   : 11 bits (identifier)
RTR  : 1 bit
IDE  : 1 bit
r0   : 1 bit
DLC  : 4 bits
```

Header size:

- 19 bits including SOF
- 18 bits excluding SOF

### Data field

```text
DATA : 0 to 8 bytes (0–64 bits)
```

Important:

A CAN frame does not always contain 8 bytes.  
8 bytes is the maximum payload in classical CAN.

### Remaining fields

```text
CRC : 15 bits + 1 delimiter
ACK : 2 bits
EOF : 7 bits
```

### Full frame overview

```text
[ HEADER ~19 bits ] → [ DATA 0–64 bits ] → [ CRC + ACK + EOF ]
```

---

## Identifier (ID)

- 11-bit in standard CAN
- range: `0x000 → 0x7FF`
- lower value = higher priority

Important:

**The ID is part of the header, not the payload.**

---

## Example (candump)

```text
123  [4]  11 22 33 44
```

- `123` → ID
- `[4]` → DLC
- `11 22 33 44` → data

---

## Frame format used in this project

```text
ID: 0x100

Byte 0–1 : X axis (int16)
Byte 2–3 : Y axis (int16)
Byte 4–5 : Z axis (int16)
Byte 6   : sample counter
Byte 7   : reserved
```

### Notes

- fixed frame size (DLC = 8) for simplicity
- signed 16-bit data
- little-endian encoding

---

## Number of nodes on a CAN bus

- theoretical maximum: about 110 nodes
- practical systems: typically 2 to 20 nodes

This project uses a minimal setup:

```text
STM32 ↔ PC (via USB-CAN adapter)
```

---

## Important constraint — termination

A CAN bus requires:

- **2 termination resistors (120 Ω)**
- placed at both ends of the bus

Without termination:

- signal reflections
- transmission errors
- error frames

---

## CAN tools (Linux)

### Install

```bash
sudo apt install can-utils
```

### Interface setup

```bash
sudo ip link set can0 up type can bitrate 500000
```

### Basic commands

```bash
candump can0
cansend can0 123#11223344
cangen can0
cansniffer can0
```

### Filter by ID

```bash
candump can0,100:7FF
```

---

## Graphical analysis

### SavvyCAN

SavvyCAN can be used for:

- real-time visualization
- filtering
- logging

Connection:

```text
SocketCAN → can0
```

---

## Python analysis (FFT)

```bash
pip install python-can numpy matplotlib
```

Example:

```python
import can
import numpy as np

bus = can.interface.Bus(channel='can0', bustype='socketcan')

data = []

for msg in bus:
    x = int.from_bytes(msg.data[0:2], 'little', signed=True)
    data.append(x)

    if len(data) > 1024:
        spectrum = np.fft.fft(data)
        print("FFT computed")
        data = []
```

---

## Hardware

- STM32F303 Nucleo
- BLDC motor (A2212)
- ESC
- ADXL345 IMU
- USB CAN adapter

---

## Mechanical setup

- rigid metal bracket
- IMU directly fixed to metal
- avoid flexible materials

---

## Project structure

```text
04_motor_vibration_bench/
├── build.sh
├── flash.sh
├── Core/
│   ├── main.c
│   ├── spi.c
│   ├── can.c
├── Drivers/
├── Linker/
├── README.md
```

---

## Why this project matters

This project integrates:

- sensor acquisition (SPI)
- real-time embedded processing
- CAN communication
- Linux integration (SocketCAN)
- signal processing (FFT)
- mechanical system behavior

It represents a complete embedded measurement chain, similar to real-world diagnostic systems.

## Useful CAN commands 

Clean Restart

```
sudo ip link set can0 down
sudo ip link set can0 type can bitrate 500000
sudo ip link set can0 up
```

Show CAN interface status (ERROR-ACTIVE -> CAN running normally)

```
ip -details link show can0
```

Display packets

```
candump can0
```
