# SyncPlay

Native wired Apple CarPlay for **first-generation Ford SYNC 3** head units (QNX 6.5, TI OMAP5432 APIM), running on the APIM itself, over the car's **original USB hub**. It needs no CarPlay hub upgrade, no dongle and no phone app.

SyncPlay is an independent research project. It is not affiliated with or endorsed by Ford or Apple. CarPlay and iPhone are trademarks of Apple Inc.

> **Status: experimental and working on one car.** It has been tested on one 2016 Ford Edge (APIM `GB5T-14G371-CFC` / `GB5T-14G380-BC`, SYNC `3.4.23188`) with one iPhone. Other G-Series APIMs probably behave the same, but nobody has tested them yet. **Help is very welcome:** see [Help wanted](#help-wanted).

![SyncPlay running CarPlay with Google Maps on a 2016 Ford Edge SYNC 3 Gen1 screen](docs/images/carplay-on-sync3.jpg)

*CarPlay running natively on the stock SYNC 3 Gen1 screen of a 2016 Edge (street names blurred).*

## Why this exists

My 2016 Edge has a first-generation SYNC 3. Ford never enabled CarPlay on these units without swapping the USB media hub for a newer CarPlay-capable one. That's $100+ for a part, plus the hassle, for something the APIM should be able to do on its own. I didn't want to buy another hub.

The idea came from two open-source projects:
- [**ChairPlay**](https://github.com/NumberOneBot/ChairPlay), a CarPlay receiver that runs on a plain Windows PC.
- [**DiPlay**](https://github.com/shihabal3amri/DiPlay), whose GPL-3.0 receiver core does wired CarPlay with the head unit kept as USB **host**.

That second point was the key. If a PC or an Android tablet can be the CarPlay head unit while staying USB host, then the SYNC 3 APIM, a QNX computer with a hardware H.264 decoder that is already USB host on the stock hub, should be able to do it too. SyncPlay is that experiment, rewritten in C for QNX 6.5 and running entirely on the APIM.

## What works today

- Plug the iPhone into the car's normal USB port. CarPlay appears full screen about **4–6 s** later.
- Touch through the factory touchscreen.
- The hardware H.264 decoder (TI DCE) draws the picture straight to a QNX Screen window at 800×480 and 30 fps.
- **Installed service.** After a one-time install from a USB drive, CarPlay starts on every plug with no drive in the car.
- Ford's own iPod/USB stack is paused only while CarPlay owns the iPhone, and is always resumed afterwards. Phone calls stay on Ford's Bluetooth.
- **Sound (new, revision 64, not yet confirmed in a car).** CarPlay audio arrives as 48 kHz PCM and is written to the same ALSA device that SYNC's Bluetooth and USB sources use.

## What it needs

- A SYNC 3 Gen1 APIM with [FMods](https://syncdb.fmods.net/manuals/getting-started) (USB autoinstall) and **Custom Apps Loader 2.4** from SyncDB.
- A dedicated FAT32 USB drive.
- **Your own MFi accessory identity.** CarPlay requires the head unit to answer Apple's MFi authentication. SyncPlay signs in software, but **ships no identity and never will**. You must supply your own key and certificate:

  ```
  <drive root>/SyncPlayIdentity/<name>.pk8   (PKCS#8 private key)
  <drive root>/SyncPlayIdentity/<name>.p7b   (PKCS#7 certificate)
  ```

  Never post, share or commit these files. The repository's `.gitignore` excludes them, and SyncPlay never prints or copies them.

## Install (Custom Apps Loader app)

1. Extract `SyncPlay-r66-carplay.zip` to the root of the empty USB drive. Add your `SyncPlayIdentity/` folder.
   *Optional:* also extract `SyncPlay-r66-monitor.zip` onto the same drive to get the **SyncPlay Monitor** app (see below).
2. **iPhone unplugged**, SYNC running, vehicle parked: insert the drive. The first insertion installs the **CarPlay** app (and the Monitor, if you added it) into Custom Apps. With FMods Tools 3.2 or later, FMods' progress screen shows the install; remove the drive when it says so and SYNC restarts by itself. With older FMods Tools, wait for the on-screen message, remove the drive and restart SYNC yourself (hold Power + Seek Up until the screen goes black).
3. Insert the drive again and leave it in. Plug in the iPhone and tap **Trust** on the iPhone the first time. The drive creates `SyncPlayPair/`, which holds the pairing keys. Keep that folder private too.
4. CarPlay opens. To leave, hold the top-left corner for 1.5 s, or unplug the iPhone.

**Optional: no drive in the car.** Once step 3 works, create an empty file `SyncMyMod/install-service` on the drive. Insert it with the iPhone unplugged and wait for "CarPlay installed". Then remove the drive; SYNC restarts by itself (older FMods Tools: restart it yourself). The service then runs from `/fs/images/fmods_apps_data/SyncPlay` and survives restarts.

**Stop or uninstall.**
- A drive with an empty `SyncPlay-disable` file at its root stops the service.
- `SyncMyMod/uninstall-service` (instead of `install-service`) removes it completely.
- `SyncPlay-no-audio` at the root turns the audio off.
- `SyncPlay-no-source` at the root keeps SYNC's current audio source. By default, since revision 66, CarPlay's sound switches SYNC to FMods' virtual audio source (`srcvirtutility`, FMods Tools 3.3 or later).
- The CarPlay tile is removed like any Custom App: long-press it.

Reports (`SyncPlay*.txt`) are written to the drive. They contain timings and states, never keys, addresses or screen content. Attach them when you report a problem.

### SyncPlay Monitor (optional)

A small Custom App that shows what SyncPlay is doing, so you never have to guess:
- **Drive read. SyncPlay is running.** SYNC found the drive and the script started.
- **Installing…**: leave the drive in and the iPhone unplugged.
- **Installed. Restart SYNC now.**, with a yellow *SYNC restart needed* badge, tells you exactly when to restart. **Already up to date.** means no restart is needed.
- iPhone steps: plug in, tap Trust, unlock, replug. It also tells you when CarPlay is running.
- **File access: OK** at the bottom confirms that your SYNC lets apps read files.

Open it from Custom Apps while the drive is in. It also works with the installed service.

## How it works

```
iPhone ──USB (original hub)──► APIM (QNX 6.5)
  1. vendor request 0x52 + USB configuration 6 (Apple's CarPlay mode)
  2. USBMUX → lockdown pairing → TLS → iAP2 over the carkit stream
  3. iAP2 identification + MFi authentication (software signer)
  4. CDC NCM Ethernet over USB, IPv6 link-local
  5. AirPlay: pair-setup / pair-verify, /info, SETUP, encrypted screen stream (H.264)
  6. dce-test --play: TI DCE hardware decode → QNX Screen window, touch back over AirPlay
```

- `diagnostics/usb-host-probe.c`: the receiver (USB, iAP2, NCM, AirPlay session). It runs as root from the FMods script.
- `diagnostics/dce-test.c`: the player (TI DCE decode, Screen window, PCM audio mixer).
- `core/`: portable protocol pieces (iAP2, USBMUX, lockdown, NCM, AirPlay crypto, pairing and receiver), with host fixtures in `tests/`.
- `packaging/fmods/`: the FMods scripts, the installed service, the Ford pause hook (`oem-pause.sh`) and the Custom Apps QML app (`SyncPlayCarPlay.qml`).

The AirPlay receiver pieces are ported from [DiPlay](https://github.com/shihabal3amri/DiPlay) and xcertplay (GPL-3.0). Each ported file names its upstream file and commit. See [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

## Help wanted

These are the open problems, roughly in order of impact. Detail and evidence are in [docs/STATUS.md](docs/STATUS.md).

1. **CarPlay as a real Entertainment source.** Today CarPlay is a Custom App. We want a CarPlay tile in *Entertainment Sources*, next to AM/FM/SiriusXM/CD/Bluetooth, with proper **audio focus** and the steering-wheel SRC button. Knowledge of Ford's HMI QML (`/fs/mp/fordhmi/qml/hmimedia`) and its audio manager is needed.
2. **Picture stutter.** Some sessions show NCM stream resyncs: damaged USB bulk reads and skipped bytes, which break pictures. We need someone who knows QNX `io-usb` / `libusbdi` bulk transfers on OMAP5.
3. **Slow start when Ford grabs the iPhone first.** If `mm-ipod` claims the phone before SyncPlay does, the start takes about 15 s instead of 5 s. We need a clean way to keep `usblauncher` / `mm-ipod` off an iPhone that is about to do CarPlay.
4. **Audio on the car.** Confirm that the PCM path (since revision 64) is heard with each SYNC source selected, and measure clock drift.
5. **Other APIMs.** Testing on other Gen1 part numbers and SYNC versions, and on Gen2 if anyone is brave.
6. **Wireless CarPlay.** This is the original goal. The research notes are in [docs/WIRELESS_TRANSPORT.md](docs/WIRELESS_TRANSPORT.md).

Please read [CONTRIBUTING.md](CONTRIBUTING.md) first, especially the safety rules.

## Build

Host fixtures (Linux or WSL, a C compiler, OpenSSL 3 headers):

```sh
sh tools/dev/run-probe-fixture.sh plain      # the full receiver against a simulated iPhone (10–15 min)
sh tests/dce-test-fixture.sh                 # the player against fake libdce/libscreen/libasound
sh tests/airplay-fixtures.sh                 # AirPlay crypto, pairing, receiver and screen units
node scripts/test-host.mjs                   # host mock tests
```

QNX 6.5 ARMv7 build (Docker): see [toolchain/README.md](toolchain/README.md). You need your own QNX 6.5 SDK sysroot, which is not included.

```sh
sh scripts/qnx-docker-build.sh <out-dir> 'bash /src/toolchain/build-usb-host-probe.sh /out'
python3 -I tools/dev/build-probe-archive.py "$PWD" <out-dir> SyncPlay-qnx-usb-probe-build.zip
pwsh ./scripts/New-LocalPackage.ps1 -Kind fmods-usb-carkit-ncm -QnxProbeArchive artifacts/SyncPlay-qnx-usb-probe-build.zip
```

## Safety

SyncPlay does not flash anything, change VMCU or calibration, send CAN messages or change Ford's networking. Its only persistent change is the optional service: one line in FMods' `startup_gf.sh` (backed up first) and its own folder, which uninstall removes. Use it parked first, and at your own risk. If SYNC gets stuck, hold **Power + Seek Up** to restart it.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md). The QNX SDK, TI and Ford software that SyncPlay talks to at run time are not part of this repository.
