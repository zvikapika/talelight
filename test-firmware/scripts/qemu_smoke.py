#!/usr/bin/env python3
"""Smoke-test the hwtest firmware inside Espressif QEMU over a TCP serial port.

usage: SEQ=1|2|3 python3 scripts/qemu_smoke.py <4MB flash.bin> <qemu-system-xtensa> <logfile>

  QEMU: https://github.com/espressif/qemu/releases (qemu-xtensa-softmmu-*)
  flash.bin: esptool --chip esp32 merge-bin --fill-flash-size 4MB -o flash.bin \
             0x0 release/soundapp-hwtest-<ver>-factory.bin

Sends console commands and records everything the firmware prints. QEMU has no
SAR ADC (battery/rail hang in adc1_get_raw -> interrupt WDT), no Wi-Fi PHY
(assert in esp_phy_enable) and no deep sleep (rtc_sleep_pd fault), and no
I2C/SD/GPIO peripherals: those tests FAIL or crash there by design. SEQ 2/3
avoid the crashing ones. Read the log; this script does not judge it."""
import socket, subprocess, sys, time

flash, qemu, logf = sys.argv[1], sys.argv[2], sys.argv[3]
PORT = 5577
p = subprocess.Popen([qemu, "-nographic", "-machine", "esp32", "-m", "4M",
                      "-drive", f"file={flash},if=mtd,format=raw",
                      "-serial", f"tcp::{PORT},server,nowait", "-monitor", "none"],
                     stdout=subprocess.DEVNULL, stderr=subprocess.STDOUT)
time.sleep(1.5)
s = socket.create_connection(("127.0.0.1", PORT))
s.settimeout(0.2)
out = bytearray()

def pump(sec):
    t = time.time() + sec
    while time.time() < t:
        try:
            d = s.recv(65536)
            if d:
                out.extend(d)
        except socket.timeout:
            pass

def send(cmd, wait):
    s.sendall(cmd.encode() + b"\r\n")
    pump(wait)

CMDS = {
  "1": [
    ("help", 2), ("status", 2), ("chip", 3), ("battery", 3), ("xtal", 8),
    ("i2c", 5), ("profile tc", 1), ("vol 250", 1), ("vol 30", 1), ("board v9", 1), ("board v4.2", 1),
    ("leds 12", 1), ("nosuch", 1), ("wifi \"My Net\" s3cretPW", 25), ("summary", 2), ("spiffs", 25),
    ("profile tl", 1), ("knob", 1), ("", 2), ("summary", 2), ("clear", 1), ("summary", 1),
    ("sleep_timer", 15), ("summary", 2), ("status", 2),
  ],
  # QEMU has no SAR ADC (adc1_get_raw spins -> interrupt WDT) and no Wi-Fi PHY:
  # skip battery / rail / wifi.
  "2": [
    ("status", 1), ("vol 250", 1), ("vol", 1), ("rail x", 1), ("profile tc", 1), ("leds 0", 1), ("vol 40", 1),
    ("chip", 3), ("xtal", 8), ("spiffs", 60), ("tone_l", 3), ("", 2), ("din", 3), ("", 3),
    ("sleep_timer", 20), ("summary", 2), ("profile tl", 1), ("board v4.3", 1), ("knob", 2), ("", 2),
    ("encoder", 2), ("", 2), ("back", 2), ("", 2), ("sd", 10), ("oled", 4), ("summary", 3), ("clear", 1),
  ],
  "3": [
    ("profile tc", 1), ("spiffs", 90), ("spiffs", 60), ("summary", 2),
  ],
}
import os
seq = CMDS[os.environ.get("SEQ", "1")]
pump(8)  # boot
for cmd, wait in seq:
    send(cmd, wait)
s.close()
p.kill()
open(logf, "wb").write(bytes(out))
print(f"captured {len(out)} bytes -> {logf}")
