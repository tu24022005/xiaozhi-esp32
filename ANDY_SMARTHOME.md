# Andy Home V3.2 – ESP32-S3 N16R8

This is a local, low-voltage educational model, not a certified alarm, lock or fire suppression system.
- Web and Android read the same ESP32 HTTP API (port 8080), one-second status refresh, mDNS and persistent pairing. No Firebase or Internet port forwarding.
- Android speech uses the device recognizer (Vietnamese). Recognized allowlisted commands are sent once directly to the paired ESP32. No second execution button. Unknown/ambiguous commands do not execute. Physical output/door position is not verified.
- On first setup, isolate loads, verify electrical compatibility and relay polarity, test servo unloaded and sensor polarity/ADC baseline. Configuration is saved in NVS and re-applied after networking starts; outputs remain off at boot. Do not enable a broken or unverified servo.
- GPIO8 fan1, GPIO9 fan2, GPIO10 pump (relay IN3), GPIO11 active-high buzzer driver, GPIO12 SG90 PWM, GPIO1 MQ-2 ADC with appropriate voltage divider, GPIO2 flame DO with 3.3V-safe signal. 5V relay coil/servo supply separate, appropriate hardware default-off bias and common ground where needed.
- MQ-2 ADC raw 0–4095, not ppm. Sensor input limits and calibration must be checked; no open flame or combustible gas testing. Model alarm and history indicate signals only. History is shared in RAM (32 events, clears on restart).
- Pump demonstration has a single-pulse mode and a supervised session mode, manually armed, 10 minutes maximum, up to three fresh simulated flame edges, max approximately 5s each, at least 20 seconds rest. Both require a valid gas threshold and no gas fault/alarm. No unattended or real fire/gas testing. Manual pump limit approximately 30s. Gas fault/alarm stops loads. No unattended automatic suppression. Use only low-voltage model equipment.
- Firmware image is merged at 0x0 for the ESP32-S3 N16R8 board. Do not erase unnecessarily; isolate hardware before flashing. Verify serial boot, Wi-Fi, then pair using the private serial key. Rotate any exposed key.
- CI builds a test-signed APK (vn.andy.smarthome); incompatible signing keys require uninstall of the previous app and re-pairing. 

## V3.1
- Vietnamese Android voice supports up to six well-defined commands per utterance; rejects unknown/ambiguous/conflicting clauses. Executes sequentially, does not retry uncertain network results. On connection failure remaining commands are not sent.
- Activity view shares the last 32 processed commands in RAM on the ESP32 (independent of alarm history): web, app, voice, Andy MCP and selected automatic events. Status reports GPIO/PWM command acceptance, not physical motion. Voice batch IDs group submissions. Both histories reset on reboot. No new GPIO mappings.

## V3.2
- Live sensor settings preserve an unsaved draft during polling, and verified settings can be updated without disabling monitoring when all loads are off and there are no active alarms or pump sessions. Failed validation preserves the previous settings. The Android V3.1 WebView loads the same firmware UI, so an APK replacement is not required.
- The supervised automatic pump session shows remaining time, runs and cooldown. It cancels on invalid gas readings, gas threshold approach, network loss, all-off, cancellation or timeout. Held signals never retrigger; never persists across boot. Test only simulated electrical inputs on an isolated low-voltage water model, never open flame or combustible gas.
