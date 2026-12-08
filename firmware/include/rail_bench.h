#pragma once
// FW 3.7.61: bench check for the switched-rail pin park (bus_park.h), serial
// console command `railpark` (LOG_ENABLED builds). Measures VCC_SW through
// R6 / GPIO36 with the rail off, first with the pins as the awake firmware
// leaves them (what 3.7.60 slept with), then after the real railOff(); probes
// the OLED; then parks + isolates again and restarts (the next boot must
// release the holds: the OLED comes back). Never returns.
void railParkBench();
