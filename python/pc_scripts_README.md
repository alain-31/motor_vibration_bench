# PC-side scripts for the motor vibration bench

## 1. Install dependencies

```bash
pip install python-can numpy matplotlib
```

## 2. Receive CAN data and log to CSV

```bash
python3 can_logger.py
```

This listens on `can0` and stores frames with ID `0x100` into:

```text
imu_can_log.csv
```

## 3. Analyze FFT spectrum

Example for Y axis at 500 Hz:

```bash
python3 fft_spectrum.py imu_can_log.csv --axis y --fs 500 --remove-mean
```

You can also analyze X or Z:

```bash
python3 fft_spectrum.py imu_can_log.csv --axis x --fs 500 --remove-mean
python3 fft_spectrum.py imu_can_log.csv --axis z --fs 500 --remove-mean
python3 fft_spectrum.py imu_can_log.csv --axis xy_norm --fs 500 --remove-mean
```


## 4. FFT real time display
Usage :
```bash
pip install python-can numpy matplotlib
python3 realtime_can_dashboard.py \
  --channel can0 \
  --vib-id 0x100 \
  --ppm-id 0x101 \
  --axis y \
  --fs 500 \
  --seconds 4 \
  --remove-mean
```