# SPDX-License-Identifier: GPL-3.0-or-later
"""Read the plists tests/airplay-receiver-fixture.c writes with Python's plistlib:
the writer's sample (every type and size class), the /info plist and the
session SETUP answer."""
import plistlib, sys
sample = plistlib.load(open(sys.argv[1], "rb"))
assert sample["short"] == "abc" and sample["long"] == "a string longer than fifteen"
assert sample["empty"] == "" and sample["blob"] == bytes(range(1, 18)) + bytes(3)
assert (sample["zero"], sample["byte"], sample["short_int"], sample["word"]) == (0, 255, 256, 65536)
assert sample["big"] == 0x615203A4E2 and sample["negative"] == -1.0
assert sample["yes"] is True and sample["no"] is False
assert sample["nested"] == {"inner": {}} and sample["many"] == list(range(300)) and sample["none"] == []
info = plistlib.load(open(sys.argv[2], "rb"))
assert list(info) == ["sourceVersion", "features", "statusFlags", "model", "manufacturer",
    "deviceID", "bluetoothIDs", "name", "rightHandDrive", "keepAliveLowPower",
    "keepAliveSendStatsAsBody", "modes", "extendedFeatures", "displays", "hidDevices"], list(info)
assert info["features"] == 0x615653AEE2 & ~0x10004540A00
assert info["bluetoothIDs"] == [info["deviceID"]] and info["statusFlags"] == 4
assert [r["resourceID"] for r in info["modes"]["resources"]] == [1, 2]
assert info["modes"]["appStates"][1] == {"appStateID": 1, "speechMode": -1.0}
display = info["displays"][0]
assert (display["widthPixels"], display["heightPixels"], display["type"]) == (800, 480, 110)
assert display["viewAreas"] == [{"widthPixels": 800, "heightPixels": 480, "originXPixels": 0,
    "originYPixels": 0, "safeArea": {"widthPixels": 800, "heightPixels": 480, "originXPixels": 0,
    "originYPixels": 0, "drawUIOutsideSafeArea": True}}]
hid = info["hidDevices"]
assert [h["uuid"] for h in hid] == ["2a2a2a2a", "2a2a2a2b", "2a2a2a2c", "2a2a2a2d"]
assert all(h["displayUUID"] == display["uuid"] for h in hid)
assert [len(h["hidDescriptor"]) for h in hid] == [109, 70, 40, 57], [len(h["hidDescriptor"]) for h in hid]
setup = plistlib.load(open(sys.argv[3], "rb"))
assert setup == {"timingPort": 7011, "eventPort": 7010,
    "enabledFeatures": ["iAPChannel", "viewAreas"]}, setup
assert list(setup) == ["timingPort", "eventPort", "enabledFeatures"]
streams = plistlib.load(open(sys.argv[3] + ".streams", "rb"))
assert streams == {"streams": [{"type": 110, "dataPort": 7020}]}, streams
print("airplay plists read by plistlib")
