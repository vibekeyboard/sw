#!/usr/bin/env python3
"""Test CDC serial communication with VibeKeyboard device."""
import serial
import time
import sys

PORT = "/dev/cu.usbmodem1234561"
if len(sys.argv) > 1:
    PORT = sys.argv[1]

print(f"Opening {PORT}...")
ser = serial.Serial(PORT, 115200, timeout=2)
time.sleep(0.5)  # Wait for device to recognize connection

print("Sending ping...")
ser.write(b'{"cmd":"ping"}\n')
ser.flush()

print("Waiting for response...")
for _ in range(10):
    line = ser.readline()
    if line:
        print(f"RX: {line.decode().strip()}")
    time.sleep(0.5)

ser.close()
print("Done.")
