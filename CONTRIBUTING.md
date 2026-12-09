# Contributing to SyncPlay

Thanks for helping. Issues, car reports and pull requests are all welcome. Car reports are especially valuable from APIM part numbers or SYNC versions other than the one already tested.

## Safety rules (non-negotiable)

- Never flash, reformat or change the APIM's VMCU, calibration or boot services. Never send CAN messages. Never change Ford's networking.
- Anything that pauses a Ford process must always resume it, including on errors. Ford's USB launcher must never stay paused, or SYNC ignores USB drives until it restarts.
- Keep Ford's camera, parking and audio priority intact.
- Every persistent change needs a backup of what it replaces and a tested uninstall.
- Test parked, on stable power, first.

## Secrets

- **Never commit, attach or post an MFi identity** (`.pk8`, `.p7b`, `.der`), a lockdown pair record (`SyncPlayPair/`) or the AirPlay accessory seed (`airplay-accessory.bin`). `.gitignore` excludes them. Check `git status` before every commit anyway.
- Do not post iPhone serial numbers, UDIDs, MAC addresses or screenshots of private content. SyncPlay's reports are designed to leave these out. Check before attaching.
- Do not add Ford, QNX SDK, TI or Apple binaries, firmware or copyrighted HMI files to the repository.

## Code

- C99 for target code. It must build with the QNX 6.5 SDK (GCC 8.5 ARMv7) and pass the host fixtures with `-Wall -Wextra -Werror`.
- Code ported from GPL-3.0 projects (DiPlay, xcertplay) starts with a header naming the upstream file and exact commit, and keeps the upstream notices. Do not port AGPL-3.0 code.
- When you change the receiver, bump `usb_probe_revision` in `diagnostics/usb-host-probe.c` and `tests/usb-host-probe-fixture.sh`, and the expected revision in `scripts/New-LocalPackage.ps1`.
- Run before a pull request:

  ```sh
  sh tools/dev/run-probe-fixture.sh plain   # must end with "plain ok"
  sh tests/dce-test-fixture.sh
  sh tests/airplay-fixtures.sh
  ```

- Source and documentation are in English. Say in the pull request what you tested on a car, if anything, and with which APIM and SYNC version.

## Car reports

Attach the `SyncPlay*.txt` files from the drive, along with your APIM assembly and hardware part numbers (from Bezel Diagnostics), your SYNC version, and your iPhone model and iOS version.
