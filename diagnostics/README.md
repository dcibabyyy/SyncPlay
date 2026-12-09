# QNX capability snapshot

The project targets a 2016 Edge Sport AWD with the first-generation G-Series APIM, assembly `GB5T-14G371-CFC` and hardware `GB5T-14G380-BC` on SYNC `3.4.23188`. Ford Bezel Diagnostics already confirms those identifiers. The collector is for runtime capability evidence and requires an existing authorized entry point.

Run the collector only from an existing authorized shell or application entry point on the parked APIM, with stable power. It accepts zero arguments or one output format. It writes to stdout and neither writes a report file by itself nor uploads one. Do not run it through a firmware update mechanism.

After the entry point and writable export folder are confirmed, put the script in that folder through the authorized workflow. Run these commands from that folder. This makes the storage figure refer to the report destination's filesystem.

```sh
sh collect.sh --text > syncplay-hardware.txt
sh collect.sh --json > syncplay-hardware.json
```

Expect exit status 0 and the title `SyncPlay read-only QNX capability snapshot` in the first file. Expect a JSON object with `"schema": "1"` and `"os": "QNX"` in the second. If QNX or `awk` is unavailable, the collector exits with an error and the invocation's output file can be empty. If an optional command or an expected output format is unavailable, its fields can be `unknown`.

The collector uses fixed system paths and a fixed set of read-only invocations of `uname`, `getconf`, `pidin`, `df`, and `ifconfig`. It emits allowlisted hints and scalar values. It omits addresses, hostnames, mount names, process arguments, device identifiers and credentials. A hint does not prove that an application can use the service. Library checks cover only the standard paths in the script. `free_memory` preserves the unit suffix reported by `pidin`; an unsuffixed value is recorded as emitted.

Open both reports before sharing. Attach `syncplay-hardware.txt` and `syncplay-hardware.json` to a GitHub issue. Also state whether the shell or launcher was already available. Share only these two reports, with no raw system dumps or screenshots containing a VIN, wireless details, or paired-device identifiers.

CPU flags, exact Qt version, screen resolution, Wi-Fi bands/AP/coexistence, Bluetooth profiles and permissions, H.264 acceleration, microphone access and authorized CarPlay integration need further evidence. Use supported application interfaces or vendor specifications once identified. Do not start radio discovery, reconfigure an interface or open a microphone to fill a field in this collector.

## Focused network report

`sh collect.sh --network` emits the QNX release and architecture, plus evidence of a private IPv4 on a recognized Wi-Fi interface, the network stack, fixed library paths and installed utility names. It checks fixed Bluetooth PPS paths for existence and calls an installed BusyBox with `--list` to look for `nc`, `httpd` and `timeout`. The `libcrypto_so_2` field reports a filename match. `seen` indicates a direct match, `not_seen` a checked name or path with no match, and `unknown` unavailable command output. The FMods USB package writes the filtered output to `SyncPlay-network-report.txt`. [USB procedure](../packaging/fmods/README.md#usb-network-report)

The optional `socket-probe.c` can test permission to create IPv4 stream and datagram sockets. It immediately closes each descriptor and never binds, connects, opens a listener, or sends data. Build with the verified QNX cross-compiler and `-lsocket` only after the hello-world and target launcher gates clear. Its output alone cannot establish usable multicast, interface ownership or RFCOMM.
