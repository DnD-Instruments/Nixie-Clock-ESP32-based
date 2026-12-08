# Releases

| Date | Version | Contract | Profiles | Note |
|---|---|---|---|---|
| 2026-11-30 | 1.0.0-alpha | 1.0 | 801_0.1 | card created |
| 2026-11-30 | 1.0.1-alpha | 1.0 | 801_0.1 | SQW false warning, hw menu numbering, runtime counters saved every 5 min and before reboots |
| 2026-11-30 | 1.1.0-alpha | 1.0 | 801_0.1 | WiFi menu: select network by number from scan |
| 2026-11-30 | 1.2.0-alpha | 1.0 | 801_0.1 | WiFi menu: test connection after saving network |
| 2026-11-30 | 1.3.0-alpha | 1.0 | 801_0.1 | WiFi menu: w1/w2 <number> select network from scan, password prompt |
| 2026-11-30 | 1.4.0-alpha | 1.0 | 801_0.1 | Identity: pin command; firmware version at boot and in identity menu |
| 2026-11-30 | 1.4.1-alpha | 1.0 | 801_0.1 | Runtime counters: storage diagnostics, refuse service mark without date |
| 2026-11-30 | 1.5.0-alpha | 1.0 | 801_0.1 | Runtime counters CRC fix (counters persisted again), profiles table command |
| 2026-11-30 | 1.5.1-alpha | 1.0 | 801_0.1 | Soft digit transition without jitter, duration 0-600 ms saved; diag removed |
| 2026-11-30 | 1.6.0-alpha | 1.1 | 801_0.1 | Web interface: AP/STA network, web UI, journal, service, browser update, OTA always on; contract 1.1 |
| 2026-11-30 | 1.6.1-beta | 1.1 | 801_0.1 | OTA-safe sync, IN12A SemiBold digits and palette; maturity alpha -> beta |
| 2026-12-01 | 1.7.0-beta | 1.2 | 801_0.1 | Display sleep blanks lamps, wake by button/web until next interval, second bell interval, SD diagnostics; contract 1.2 |
| 2026-12-01 | 1.7.1-beta | 1.3 | 801_0.1 | Minute-based display sleep, 12/24 format, SD pins of board 0.1, encoder off on 0.1, I2S off when silent; contract 1.3 |
| 2026-12-01 | 1.7.2-beta | 1.3 | 801_0.1 | WAV chunk parser (SD melodies and greeting play), fresh log tail in web, lighter anode mesh |
| 2026-12-01 | 1.7.3-beta | 1.4 | 801_0.1 | Sound rework (live volume, per-alarm volume, greeting by number, bell sound), web file manager, instant wake by button, Wi-Fi/files as Device subpages; contract 1.4 |
| 2026-12-01 | 1.7.4-beta | 1.5 | 801_0.1 | Module-aware web (sound/light blocks inactive without the module), light sensor module flag; contract 1.5 |
| 2026-12-01 | 1.8.0-beta | 1.6 | 801_0.1 | One-time identity/PIN entry from web, classic chime logic, 44.1 kHz sound and file uploads, volume ceiling, counters reset cable-only; contract 1.6 |
| 2026-12-01 | 1.8.1-beta | 1.6 | 801_0.1 | Audio priorities (new sound cancels chime series, alarm over chime), alarm rings at least one minute, PIN-based identity |
| 2026-12-01 | 1.8.2-beta | 1.7 | 801_0.1 | Button/encoder stops any sound, greeting and alarm melody pickers from SD, PIN-based identity, product name, file manager auto-numbering; contract 1.7 |
| 2026-12-02 | 1.9.0-beta | 1.8 | 801_0.1 | Access password (first-run setup, change in web/cable), VEML7700 light sensor with auto-range, auto-brightness by frame PWM, config migration keeps settings; contract 1.8 |
| 2026-12-03 | 1.10.0-beta | 1.9 | 801_0.1 | LED strip, PWM 2 kHz without flicker/steps, min brightness 25%, alarm volume ramp, button LED and PM indicator, 12h without leading zero (time and alarms), SDMMC 20 MHz; contract 1.9 |
| 2026-12-03 | 1.10.1-beta | 1.9 | 801_0.1 | LED strip moved to GPIO15, lamps start/wake at sensor brightness without ramp-up |
| 2026-12-04 | 1.10.2-beta | 1.9 | 801_0.1 | Web home: backlight glow behind tubes, tap clock for backlight sliders, logo, 12h without leading zero |
| 2026-12-04 | 1.10.3-beta | 1.9 | 801_0.1 | Backlight preview lights lamps for 5 s while asleep, goodnight: anti-poison then fade then off, logo glow like tubes |
| 2026-12-04 | 1.11.0-beta | 1.10 | 801_0.1 | Web logins survive reboot/OTA, AP timer (5-60 min or unlimited, never reopens), AP/mDNS names from PIN, time page: zone by location or manual, DST rules check and table, Wi-Fi page reworked, power-on in sleep hours: 5 s then fade, display schedule edits apply at once; TEMPORARY motion sensor test on GPIO17 (button LED mirrors sensor even with lamps off) |
| 2026-12-04 | 1.12.0-beta | 1.11 | 801_0.1 | Motion sensor (GPIO17) relights schedule-blanked lamps for 1-60 min or until next interval, live sensor dot in web; test mode with button LED removed |
| 2026-12-05 | 1.12.1-beta | 1.12 | 801_0.1 | Vacation mode (lamps, backlight, sound, alarms, chimes, sensor off; exit by button/encoder/web), lamp PWM tick from hw timer on core 1 (no flicker during web traffic), web: separator before motion sensor, 12h blank lamp backlight off, softer dimmer glow, rounder tubes, alarms marked silenced in vacation |
| 2026-12-07 | 1.12.2-beta | 1.13 | 801_0.1 | No audio stutter while using the web (settings written to flash later, not during sound; audio above web priority, larger buffer), alarm preview fades like a real alarm, logarithmic 15 s fade-in from the set volume, full volume ceiling, `tone` test command and DMA underrun journal; flicker-hunt diagnostics removed; contract 1.13 |
| 2026-12-08 | 1.13.0-beta | 1.14 | 801_0.1 | Wi-Fi modes (connect / only for time sync / off) and network delete; fault tolerance: alarms and chimes survive a busy loop (catch-up ticks), power-dip recovery, OTA confirmed after 2 min of healthy work, degraded mode after 3 crash resets in a row, fast warm boot without night lamp show, config written from a snapshot, no SPIFFS auto-format, USB console never blocks; diagnostics: error journal with date, boot number and repeat count, crash cause from coredump, `diag` counters/memory/stacks, task heartbeats; contract 1.14 |
| 2026-12-08 | 1.14.0-beta | 1.15 | 801_0.1 | Offline build: libraries vendored in lib/, platform espressif32 7.0.1 pinned, local toolchain + pio_offline.cmd (docs/OFFLINE_BUILD.md); firmware signing (CRYPTO scheme open): ECDSA P-256 signature appended at build, verified by the clock at boot, shown in diag/journal; Wi-Fi SSID up to 32 and password up to 63 chars (settings migrated); ezTime's own NTP off (time only from ntp1..3); unused Time/Timezone libraries and analog light sensor stub removed; contract 1.15 |
| 2026-12-08 | 1.14.1-rc | 1.16 | 801_0.1 | Password brute-force guard: 3 wrong passwords in a row from one address lock login from it for 15 min (no delay in the main loop); release candidate: maturity beta -> rc; contract 1.16 |
