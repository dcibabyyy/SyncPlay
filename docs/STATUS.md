# Status

Revision 66 (December 2026). Revision 66 shows installs on FMods' progress screen, restarts SYNC by itself after an install, and switches SYNC to FMods' virtual audio source while CarPlay plays sound. Revision 65 put every on-screen text in English and added the optional SyncPlay Monitor app. This page summarizes the evidence from the development car. The detailed per-revision development log is not public because it contains car-specific reports. Older documents in `docs/` describe the original wireless plan; the wired path below is what works today.

## Vehicle evidence

Test car: 2016 Ford Edge Sport AWD. APIM assembly `GB5T-14G371-CFC`, hardware `GB5T-14G380-BC`, SYNC `3.4.23188`, original USB hub, one iPhone. See [HARDWARE_PROFILE.md](HARDWARE_PROFILE.md).

| Milestone | Revision | Result on the car |
|---|---|---|
| Local H.264 and PCM playback from a Custom App | early | Passed |
| USBMUX and lockdown pairing on the original hub | r12–r14 | Passed |
| TLS session and carkit service, wired iAP2 link | r15–r16 | Passed |
| iAP2 identification declaring CarPlay | r17 | Passed |
| MFi authentication, signed in software on the APIM (about 16 ms) | r18 | Passed; the iPhone then announced CarPlay availability |
| CDC NCM link and CarPlayStartSession, then AirPlay over NCM | r20–r27 | Passed |
| Encrypted screen stream (H.264 800×480), first live CarPlay picture | r28–r29 | Passed |
| TI DCE hardware decoder in its own Screen window, touch | r38 | Passed |
| Always-on drive mode, full screen | r46–r50 | Passed |
| Installed service (no drive in the car) | r49–r62 | Passed |
| CarPlay sound (48 kHz PCM to ALSA card 1 device 1) | r64 | **Not yet tested on the car** |
| FMods installer screen, automatic restart, virtual audio source | r66 | **Not yet tested on the car** |

### Start time

Timeline of a typical session when Ford's stack does not interfere, measured from the moment the iPhone is plugged in:

| Step | Time |
|---|---|
| iPhone attached | 0.0 s |
| Re-enumerated after vendor request `0x52` | 1.1 s |
| Configuration 6 selected (Ford's USB launcher paused) | 1.6 s |
| USBMUX open | 3.1 s (about 1.6 s since r63) |
| Lockdown, TLS, iAP2, identification, MFi | 3.6 s |
| NCM up, CarPlayStartSession | 3.9 s |
| AirPlay session set up | 5.1 s |
| First screen frame shown | about 5.9 s (about 4.5 s expected since r63) |

When Ford's `mm-ipod` claims the iPhone first, the start takes about 15 s.

### Known issues

- **NCM stream damage.** One 4-minute session logged 62 stream resyncs (131 kB skipped). This shows as broken or stuttering pictures. Since r62 the probe bounds its waits and logs why each session ends.
- **Ford's stack race.** See the start-time note above.
- **60 fps** made the picture worse on this APIM; the receiver asks for 30 fps.
- **Audio focus.** The r64 audio uses the device SYNC's Bluetooth and USB sources use. It is expected to be heard with one of those sources selected; FM, AM, SiriusXM and CD probably mute it. If an audio session ends before its first picture, audio turns itself off until SYNC restarts.

## Local evidence

Every revision passes, before it goes to the car:
- the full receiver fixture (`tools/dev/run-probe-fixture.sh plain`, a simulated iPhone over a fake `libusbdi`);
- the player fixture (`tests/dce-test-fixture.sh`);
- the AirPlay unit fixtures;
- the QML app tests (`tests/qml/`);
- a QNX 6.5 ARMv7 build ([QNX_TOOLCHAIN.md](QNX_TOOLCHAIN.md)).
