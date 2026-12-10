[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('development', 'diagnostic', 'fmods-probe', 'fmods-media-probe', 'fmods-network-probe', 'fmods-monitor', 'fmods-network-report', 'fmods-wired-usb-report', 'fmods-btstack-report', 'fmods-iap2-client-report', 'fmods-usb-host-report', 'fmods-native-probe', 'fmods-http-probe', 'fmods-bluetooth-probe', 'fmods-bluetooth-api-report', 'fmods-signer-selftest', 'fmods-usb-inventory', 'fmods-usb-carplay-request', 'fmods-usb-carplay-select', 'fmods-usb-usbmux-query', 'fmods-usb-takeover', 'fmods-usb-lockdown-pair', 'fmods-usb-lockdown-session', 'fmods-usb-carkit-iap2', 'fmods-usb-carkit-identify', 'fmods-usb-carkit-authenticate', 'fmods-usb-carkit-control', 'fmods-usb-carkit-ncm')]
    [string] $Kind,
    [string] $OutputDirectory = (Join-Path (Split-Path -Parent $PSScriptRoot) 'artifacts'),
    [string] $QnxProbeArchive = (Join-Path (Split-Path -Parent $PSScriptRoot) 'artifacts/SyncPlay-qnx-armv7-probes.zip')
)

$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $PSScriptRoot
$isFModsPackage = $Kind -in @('fmods-probe', 'fmods-media-probe', 'fmods-network-probe', 'fmods-monitor')
$isFModsReport = $Kind -in @('fmods-network-report', 'fmods-wired-usb-report', 'fmods-btstack-report', 'fmods-iap2-client-report', 'fmods-usb-host-report')
$isNativeProbe = $Kind -in @('fmods-native-probe', 'fmods-http-probe', 'fmods-bluetooth-probe', 'fmods-bluetooth-api-report', 'fmods-signer-selftest', 'fmods-usb-inventory', 'fmods-usb-carplay-request', 'fmods-usb-carplay-select', 'fmods-usb-usbmux-query', 'fmods-usb-takeover', 'fmods-usb-lockdown-pair', 'fmods-usb-lockdown-session', 'fmods-usb-carkit-iap2', 'fmods-usb-carkit-identify', 'fmods-usb-carkit-authenticate', 'fmods-usb-carkit-control', 'fmods-usb-carkit-ncm')
$paths = @('LICENSE', 'THIRD_PARTY_NOTICES.md')
if ($isNativeProbe) {
    $nativePayload = @{}
    $probeZip = [IO.Compression.ZipFile]::OpenRead((Resolve-Path -LiteralPath $QnxProbeArchive).Path)
    try {
        $manifestEntry = $probeZip.GetEntry('SHA256SUMS')
        if (!$manifestEntry -or $manifestEntry.Length -gt 8192) { throw 'Invalid QNX probe manifest.' }
        $reader = [IO.StreamReader]::new($manifestEntry.Open())
        try { $probeManifest = $reader.ReadToEnd() } finally { $reader.Dispose() }
        $probeNames = switch ($Kind) {
            'fmods-http-probe' { 'syncplay-qnx-http-link' }
            'fmods-bluetooth-probe' { 'syncplay-qnx-socket-probe' }
            'fmods-bluetooth-api-report' { 'syncplay-qnx-elf-api-probe' }
            'fmods-signer-selftest' { 'syncplay-qnx-signer-selftest' }
            'fmods-usb-inventory' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carplay-request' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carplay-select' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-usbmux-query' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-takeover' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-lockdown-pair' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-lockdown-session' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carkit-iap2' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carkit-identify' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carkit-authenticate' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carkit-control' { 'syncplay-qnx-usb-host-probe' }
            'fmods-usb-carkit-ncm' { @('syncplay-qnx-usb-host-probe', 'syncplay-qnx-dce-test') }
            default { @('syncplay-qnx-hello', 'syncplay-qnx-socket-probe') }
        }
        foreach ($name in $probeNames) {
            $entry = $probeZip.GetEntry($name)
            if (!$entry -or $entry.Length -lt 52 -or $entry.Length -gt 4194304) {
                throw "Missing or invalid QNX probe $name."
            }
            $stream = $entry.Open()
            $buffer = [IO.MemoryStream]::new()
            try {
                $stream.CopyTo($buffer)
                $probe = $buffer.ToArray()
            } finally {
                $buffer.Dispose()
                $stream.Dispose()
            }
            $hash = [Convert]::ToHexString([Security.Cryptography.SHA256]::HashData($probe))
            if ($probeManifest -notmatch "(?im)^$hash  $([regex]::Escape($name))\r?$" -or
                [BitConverter]::ToUInt32($probe, 0) -ne 0x464c457f -or
                $probe[4] -ne 1 -or $probe[5] -ne 1 -or
                [BitConverter]::ToUInt16($probe, 18) -ne 40 -or $probe[39] -ne 5 -or
                ![Text.Encoding]::ASCII.GetString($probe).Contains("/usr/lib/ldqnx.so.2`0")) {
                throw "Hash or ARM QNX format mismatch for $name."
            }
            $nativePayload.Add($name, $probe)
        }
    } finally {
        $probeZip.Dispose()
    }
    $paths = @('DONTINDX.MSA', 'packaging/fmods/autoinstall-native-probe.sh') + @($nativePayload.Keys)
    if ($Kind -eq 'fmods-bluetooth-probe') {
        $socketProbe = [Text.Encoding]::ASCII.GetString($nativePayload['syncplay-qnx-socket-probe'])
        if (!$socketProbe.Contains("native_euid=%lu")) { throw 'Rebuild the QNX socket probe with the identity mode.' }
        $paths += @('diagnostics/collect.sh', 'diagnostics/bluetooth-context.sh')
    }
    if ($Kind -eq 'fmods-bluetooth-api-report') {
        $apiProbe = [Text.Encoding]::ASCII.GetString($nativePayload['syncplay-qnx-elf-api-probe'])
        if (!$apiProbe.Contains('mapping_inventory=%s')) { throw 'Rebuild the QNX ELF probe with mapping support.' }
    }
    if ($Kind -eq 'fmods-signer-selftest') {
        # The payload statically links the QNX SDK's OpenSSL, so ship the notice with it.
        $signerProbe = [Text.Encoding]::ASCII.GetString($nativePayload['syncplay-qnx-signer-selftest'])
        if (!$signerProbe.Contains('SyncPlay signer self-test started.')) { throw 'Rebuild the QNX signer self-test.' }
        $paths += 'THIRD_PARTY_NOTICES.md'
    }
    if ($Kind -in @('fmods-usb-inventory', 'fmods-usb-carplay-request', 'fmods-usb-carplay-select', 'fmods-usb-usbmux-query', 'fmods-usb-takeover', 'fmods-usb-lockdown-pair', 'fmods-usb-lockdown-session', 'fmods-usb-carkit-iap2', 'fmods-usb-carkit-identify', 'fmods-usb-carkit-authenticate', 'fmods-usb-carkit-control', 'fmods-usb-carkit-ncm')) {
        # Since revision 13 the probe statically links the QNX SDK's OpenSSL
        # and GPL-3.0 code ported from DiPlay, so ship the license and notices.
        $usbProbe = [Text.Encoding]::ASCII.GetString($nativePayload['syncplay-qnx-usb-host-probe'])
        if (!$usbProbe.Contains('usb_probe_revision=66')) { throw 'Rebuild the QNX USB host probe (revision 66).' }
        if ($Kind -eq 'fmods-usb-carkit-ncm') {
            $dceTest = [Text.Encoding]::ASCII.GetString($nativePayload['syncplay-qnx-dce-test'])
            if (!$dceTest.Contains('dce_test=started revision:64')) { throw 'Rebuild the QNX decoder test (revision 64).' }
        }
        $paths += @('LICENSE', 'THIRD_PARTY_NOTICES.md')
        if ($Kind -in @('fmods-usb-takeover', 'fmods-usb-lockdown-pair', 'fmods-usb-lockdown-session', 'fmods-usb-carkit-iap2', 'fmods-usb-carkit-identify', 'fmods-usb-carkit-authenticate', 'fmods-usb-carkit-control', 'fmods-usb-carkit-ncm')) { $paths += @('diagnostics/usb-context.sh', 'diagnostics/oem-pause.sh') }
        if ($Kind -eq 'fmods-usb-carkit-ncm') {
            $paths += @(
                # Revision 30: only SyncPlay - CarPlay is shipped; the r28 and r29
                # apps stay on the APIM until removed in Custom Apps Loader.
                'carplay-app:packaging/fmods/autoinstall-probe.sh', 'carplay-app:packaging/fmods/SyncPlayCarPlay.qml',
                'carplay-app:packaging/fmods/CarPlayScreen.qml', 'carplay-app:packaging/fmods/MediaVideoOutput.qml',
                'carplay-app:packaging/fmods/CarPlay_Icon_active.png', 'carplay-app:packaging/fmods/CarPlay_Icon_activepressed.png',
                # Revision 65: the optional SyncPlay Monitor (drive read, install
                # progress, when to restart SYNC); its folder can be left out.
                'monitor-app:packaging/fmods/autoinstall-probe.sh', 'monitor-app:packaging/fmods/SyncPlayMonitor.qml',
                'monitor-app:packaging/fmods/Icon_active.png', 'monitor-app:packaging/fmods/Icon_activepressed.png',
                'diagnostics/media-context.sh', 'diagnostics/lib-copy.sh',
                # Revision 35: the decoder program and its synthetic clip; since r38 the
                # program also runs as the direct player beside the probe (no dce-only).
                'tests/fixtures/dce-clip.h264',
                # Revision 46: the always-on marker (the drive stays in the car).
                'always-on',
                # Revision 49: the installed service (no drive afterwards).
                'packaging/fmods/service-install.sh', 'packaging/fmods/syncplay-service.sh', 'install-service',
                # Revision 53: the read-only theme copy (script only since r54:
                # the install drive installs and nothing else).
                'packaging/fmods/theme-collect.sh',
                # Revision 63: collect once more (theme and the HMI's QML).
                'collect-theme'
            )
        }
    }
} elseif ($isFModsReport) {
    $paths = @('DONTINDX.MSA')
    $paths += switch ($Kind) {
        'fmods-network-report' { @('diagnostics/collect.sh', 'packaging/fmods/autoinstall-network-report.sh') }
        'fmods-wired-usb-report' { 'packaging/fmods/autoinstall-wired-usb-report.sh' }
        'fmods-btstack-report' { 'packaging/fmods/autoinstall-btstack-report.sh' }
        'fmods-iap2-client-report' { 'packaging/fmods/autoinstall-iap2-client-report.sh' }
        'fmods-usb-host-report' { 'packaging/fmods/autoinstall-usb-host-report.sh' }
    }
} elseif ($isFModsPackage) {
    $paths = @(
        'DONTINDX.MSA', 'packaging/fmods/autoinstall-probe.sh',
        'packaging/fmods/Icon_active.png', 'packaging/fmods/Icon_activepressed.png'
    )
    if ($Kind -eq 'fmods-network-probe') {
        $paths += @(
            'packaging/fmods/SyncPlayNetworkProbe.qml', 'packaging/fmods/NetworkListener.qml',
            'packaging/fmods/wifi-snapshot.sh'
        )
    } elseif ($Kind -eq 'fmods-monitor') {
        $paths += 'packaging/fmods/SyncPlayMonitor.qml'
    } elseif ($Kind -eq 'fmods-media-probe') {
        $paths += @(
            'packaging/fmods/SyncPlayMediaProbe.qml', 'packaging/fmods/MediaPlaybackProbe.qml',
            'packaging/fmods/MediaVideoOutput.qml', 'fixtures/test-video.mp4', 'fixtures/test-tone.wav'
        )
    } else {
        $paths += @('packaging/fmods/SyncPlayProbe.qml', 'ui/GraphicsProbe.qml')
    }
} elseif ($Kind -eq 'diagnostic') {
    $paths += @('diagnostics/README.md', 'diagnostics/collect.sh', 'diagnostics/socket-probe.c')
} else {
    $paths += @(
        '.gitattributes', '.gitignore', 'CONTRIBUTING.md', 'README.md', 'docs/STATUS.md',
        'REPOSITORY_AUDIT.md', 'core/mock-session.mjs', 'core/accessory-auth.c', 'core/accessory-auth.h',
        'core/iap2-link-frame.c', 'core/iap2-link-frame.h', 'core/iap2-link.c', 'core/iap2-link.h', 'core/iap2-control.c', 'core/iap2-control.h', 'core/identity-loader.c', 'core/identity-loader.h', 'core/ncm.c', 'core/ncm.h', 'core/airplay-crypto.c', 'core/airplay-crypto.h', 'core/airplay-pairing.c', 'core/airplay-pairing.h', 'core/bplist.c', 'core/bplist.h', 'core/airplay-receiver.c', 'core/airplay-receiver.h', 'core/airplay-screen.c', 'core/airplay-screen.h', 'core/mp4-writer.c', 'core/mp4-writer.h', 'core/mpegts.c', 'core/mpegts.h', 'core/usbmux.c', 'core/usbmux.h', 'core/lockdown-pair.c', 'core/lockdown-pair.h', 'core/lockdown-tls.c', 'core/lockdown-tls.h',
        'core/local-identity-provider.c', 'core/local-identity-provider.h',
        'platform/host/mock-demo.mjs', 'platform/posix/lan-listener.c', 'platform/posix/lan-listener.h',
        'platform/posix/http-link-probe.c',
        'platform/qnx/hello.c', 'diagnostics/README.md', 'diagnostics/collect.sh', 'diagnostics/bluetooth-context.sh',
        'diagnostics/socket-probe.c', 'tests/diagnostics-fixture.sh',
        'diagnostics/elf-api-probe.c',
        'docs/ARCHITECTURE_COMPARISON.md', 'docs/AUTHENTICATION_ANALYSIS.md', 'docs/COMPATIBILITY_MATRIX.md',
        'docs/FORD_RESEARCH.md', 'docs/HARDWARE_PROFILE.md', 'docs/QNX_TOOLCHAIN.md',
        'docs/RISK_REGISTER.md', 'docs/ROADMAP.md', 'docs/SOURCES.md',
        'docs/UPSTREAM_CARPLAY.md', 'docs/UPSTREAM_RESEARCH.md', 'docs/WIRELESS_TRANSPORT.md',
        'packaging/fmods/README.md', 'packaging/fmods/autoinstall-probe.sh',
        'packaging/fmods/SyncPlayProbe.qml', 'packaging/fmods/SyncPlayMonitor.qml', 'packaging/fmods/Icon_active.png',
        'packaging/fmods/Icon_activepressed.png', 'packaging/fmods/SyncPlayMediaProbe.qml',
        'packaging/fmods/MediaPlaybackProbe.qml', 'packaging/fmods/MediaVideoOutput.qml',
        'packaging/fmods/SyncPlayNetworkProbe.qml', 'packaging/fmods/NetworkListener.qml',
        'packaging/fmods/wifi-snapshot.sh', 'packaging/fmods/phone-link-test.html',
        'packaging/fmods/autoinstall-network-report.sh', 'packaging/fmods/autoinstall-native-probe.sh',
        'packaging/fmods/autoinstall-wired-usb-report.sh',
        'packaging/fmods/autoinstall-btstack-report.sh',
        'packaging/fmods/autoinstall-iap2-client-report.sh',
        'packaging/fmods/autoinstall-usb-host-report.sh', 'tests/usb-host-report-fixture.sh', 'diagnostics/usb-host-probe.c', 'tests/usb-host-probe-fixture.sh', 'tests/usbmux-fixture.c', 'tests/takeover-wrapper-fixture.sh', 'diagnostics/usb-context.sh', 'diagnostics/oem-pause.sh', 'tests/fake-usbdi.c', 'tests/fake-usbdi/sys/usbdi.h', 'tests/fake-usbdi/sys/usb100.h',
        'scripts/check-environment.mjs', 'scripts/New-LocalPackage.ps1', 'scripts/test-diagnostics.sh',
        'scripts/fetch-upstream.mjs', 'scripts/upstream-lock.json',
        'toolchain/README.md', 'toolchain/build-toolchain.sh', 'toolchain/build-hello.sh',
        'toolchain/inspect-elf.sh', 'toolchain/verify-qnx.sh', 'toolchain/qnx-compiler.sh',
        'toolchain/build-network-probes.sh', 'toolchain/build-signer-selftest.sh', 'toolchain/build-usb-host-probe.sh',
        'toolchain/targets/edge-2016-g-series.sh',
        'toolchain/patches/gcc-preserve-qnx-arm-eabi.patch',
        'scripts/test-host.mjs', 'tests/mock-session.test.mjs',
        'tests/accessory-auth-fixture.c', 'tests/local-identity-fixture.c', 'tests/iap2-link-frame-fixture.c', 'tests/iap2-link-fixture.c', 'tests/iap2-control-fixture.c', 'tests/identity-loader-fixture.c', 'tests/ncm-fixture.c', 'tests/airplay-crypto-fixture.c', 'tests/airplay-pairing-fixture.c', 'tests/airplay-receiver-fixture.c', 'tests/airplay-screen-fixture.c', 'tests/mpegts-fixture.c', 'tests/qml/tst_carplay_live.qml', 'packaging/fmods/SyncPlayLive.qml', 'packaging/fmods/CarPlayLivePlayback.qml', 'tests/qml/tst_carplay_app.qml', 'packaging/fmods/SyncPlayCarPlay.qml', 'packaging/fmods/CarPlayScreen.qml', 'diagnostics/media-context.sh', 'diagnostics/lib-copy.sh', 'diagnostics/dce-test.c', 'diagnostics/dce-api.h', 'diagnostics/screen-api.h', 'tests/fake-libdce.c', 'tests/fake-libscreen.c', 'tests/player-feed.c', 'tests/dce-test-fixture.sh', 'tests/fixtures/dce-clip.h264', 'tests/fixtures/dce-clip.crc', 'third_party/ti-xdais/ti/xdais/xdas.h', 'third_party/ti-xdais/ti/xdais/ialg.h', 'third_party/ti-xdais/ti/xdais/dm/xdm.h', 'third_party/ti-xdais/ti/xdais/dm/ivideo.h', 'third_party/ti-xdais/ti/xdais/dm/ividdec3.h', 'tests/h264-sample.c', 'tests/h264-sample.h', 'tests/fixtures/screen-sample.h264', 'tests/qml/tst_carplay_video.qml', 'tests/qml-video.sh', 'packaging/fmods/SyncPlayVideo.qml', 'packaging/fmods/CarPlayVideoPlayback.qml', 'tests/airplay-fixtures.sh', 'tests/airplay-plist-check.py', 'tests/airplay-controller.c', 'tests/airplay-controller.h', 'tests/signer-selftest.c', 'tests/lockdown-pair-fixture.c',
        'tests/lan-listener-fixture.c',
        'tests/qml/tst_graphics_probe.qml', 'tests/qml/tst_media_preview.qml',
        'scripts/make-media-fixtures.mjs', 'fixtures/README.md',
        'fixtures/test-pattern.mp4', 'fixtures/test-tone.wav', 'fixtures/test-video.mp4',
        'ui/README.md', 'ui/GraphicsProbe.qml', 'ui/LauncherPreview.qml', 'ui/MediaPreview.qml'
    )
}

$paths = $paths | Sort-Object -CaseSensitive
$null = New-Item -ItemType Directory -Path $OutputDirectory -Force
$archiveName = switch ($Kind) {
    'fmods-probe' { 'SyncPlay-fmods-probe-r2.zip' }
    'fmods-http-probe' { 'SyncPlay-fmods-http-probe-r2.zip' }
    'fmods-bluetooth-probe' { 'SyncPlay-fmods-bluetooth-context.zip' }
    'fmods-bluetooth-api-report' { 'SyncPlay-fmods-ford-mapped-api-report.zip' }
    'fmods-btstack-report' { 'SyncPlay-fmods-btstack-clients-report.zip' }
    'fmods-wired-usb-report' { 'SyncPlay-fmods-wired-usb-report-r3.zip' }
    'fmods-usb-inventory' { 'SyncPlay-fmods-usb-inventory-r66.zip' }
    'fmods-usb-carplay-request' { 'SyncPlay-fmods-usb-carplay-request-r66.zip' }
    'fmods-usb-carplay-select' { 'SyncPlay-fmods-usb-carplay-select-r66.zip' }
    'fmods-usb-usbmux-query' { 'SyncPlay-fmods-usb-usbmux-query-r66.zip' }
    'fmods-usb-takeover' { 'SyncPlay-fmods-usb-takeover-r66.zip' }
    'fmods-usb-lockdown-pair' { 'SyncPlay-fmods-usb-lockdown-pair-r66.zip' }
    'fmods-usb-lockdown-session' { 'SyncPlay-fmods-usb-lockdown-session-r66.zip' }
    'fmods-usb-carkit-iap2' { 'SyncPlay-fmods-usb-carkit-iap2-r66.zip' }
    'fmods-usb-carkit-identify' { 'SyncPlay-fmods-usb-carkit-identify-r66.zip' }
    'fmods-usb-carkit-authenticate' { 'SyncPlay-fmods-usb-carkit-authenticate-r66.zip' }
    'fmods-usb-carkit-control' { 'SyncPlay-fmods-usb-carkit-control-r66.zip' }
    'fmods-usb-carkit-ncm' { 'SyncPlay-fmods-usb-carkit-ncm-r66.zip' }
    default { "SyncPlay-$Kind.zip" }
}
$destination = Join-Path $OutputDirectory $archiveName
$staged = Join-Path $OutputDirectory ([guid]::NewGuid().ToString() + '.tmp')
$fixedTime = [DateTimeOffset]::new(2000, 1, 1, 0, 0, 0, [TimeSpan]::Zero)

try {
    $file = [IO.File]::Open($staged, 'CreateNew')
    try {
        $archive = [IO.Compression.ZipArchive]::new($file, 'Create', $true)
        try {
            $checksums = foreach ($path in $paths) {
                $entryPath = $path
                if ($path.StartsWith('video-app:') -or $path.StartsWith('live-app:') -or $path.StartsWith('carplay-app:') -or $path.StartsWith('monitor-app:')) {
                    # Revision 28: SyncMyMod/video-app/ installs SyncPlay - Video CarPlay.
                    # Revision 29: SyncMyMod/live-app/ installs SyncPlay - CarPlay Direct.
                    # Revision 30: SyncMyMod/carplay-app/ installs SyncPlay - CarPlay.
                    $appTag = $path.Substring(0, $path.IndexOf('-app:'))
                    $sourcePath = $path.Substring($appTag.Length + 5)
                    $content = [IO.File]::ReadAllBytes((Join-Path $projectRoot $sourcePath))
                    if ($sourcePath -eq 'packaging/fmods/autoinstall-probe.sh') {
                        $entryPath = "SyncMyMod/$appTag-app/autoinstall.sh"
                        $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                        $screenProfile = "app_package=screen`n"
                        if (!$text.Contains($screenProfile)) { throw 'Missing probe package profile.' }
                        $content = [Text.Encoding]::UTF8.GetBytes($text.Replace($screenProfile, "app_package=$appTag`n"))
                    } else {
                        # Revision 50: the CarPlay app's own icon is shipped as Icon_*.png.
                        $entryPath = "SyncMyMod/$appTag-app/app/" + ((Split-Path -Leaf $sourcePath) -replace '^CarPlay_', '')
                    }
                } elseif (($isFModsPackage -or $isFModsReport -or $isNativeProbe) -and $path -eq 'DONTINDX.MSA') {
                    $content = [byte[]]::new(0)
                } elseif ($isNativeProbe -and $path -eq 'collect-theme') {
                    $entryPath = 'SyncMyMod/collect-theme'
                    $content = [byte[]]::new(0)
                } elseif ($isNativeProbe -and $path -eq 'install-service') {
                    $entryPath = 'SyncMyMod/install-service'
                    $content = [byte[]]::new(0)
                } elseif ($isNativeProbe -and $path -eq 'always-on') {
                    $entryPath = 'SyncMyMod/always-on'
                    $content = [byte[]]::new(0)
                } elseif ($isNativeProbe -and $path -eq 'dce-only') {
                    $entryPath = 'SyncMyMod/dce-only'
                    $content = [byte[]]::new(0)
                } elseif ($isNativeProbe -and $path -eq 'tests/fixtures/dce-clip.h264') {
                    $entryPath = 'SyncMyMod/dce-clip.h264'
                    $content = [IO.File]::ReadAllBytes((Join-Path $projectRoot $path))
                } elseif ($isNativeProbe -and $nativePayload.ContainsKey($path)) {
                    $entryPath = "SyncMyMod/payload/$path"
                    $content = $nativePayload[$path]
                } else {
                    $source = Join-Path $projectRoot $path
                    $content = [IO.File]::ReadAllBytes($source)
                }
                if ($isNativeProbe -and $path -eq 'packaging/fmods/autoinstall-native-probe.sh') {
                    $entryPath = 'SyncMyMod/autoinstall.sh'
                    $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                    $profile = switch ($Kind) {
                        'fmods-http-probe' { 'http' }
                        'fmods-bluetooth-probe' { 'bluetooth' }
                        'fmods-bluetooth-api-report' { 'bluetooth_api' }
                        'fmods-signer-selftest' { 'signer' }
                        'fmods-usb-inventory' { 'usb_inventory' }
                        'fmods-usb-carplay-request' { 'usb_carplay' }
                        'fmods-usb-carplay-select' { 'usb_select' }
                        'fmods-usb-usbmux-query' { 'usb_usbmux' }
                        'fmods-usb-takeover' { 'usb_takeover' }
                        'fmods-usb-lockdown-pair' { 'usb_pair' }
                        'fmods-usb-lockdown-session' { 'usb_session' }
                        'fmods-usb-carkit-iap2' { 'usb_iap2' }
                        'fmods-usb-carkit-identify' { 'usb_identify' }
                        'fmods-usb-carkit-authenticate' { 'usb_authenticate' }
                        'fmods-usb-carkit-control' { 'usb_control' }
                        'fmods-usb-carkit-ncm' { 'usb_ncm' }
                        default { 'native' }
                    }
                    if ($profile -ne 'native') {
                        $nativeProfile = "probe_kind=native`n"
                        if (!$text.Contains($nativeProfile)) { throw 'Missing native probe profile.' }
                        $text = $text.Replace($nativeProfile, "probe_kind=$profile`n")
                    }
                    $content = [Text.Encoding]::UTF8.GetBytes($text)
                } elseif ($isNativeProbe -and $path -in @('packaging/fmods/service-install.sh', 'packaging/fmods/syncplay-service.sh', 'packaging/fmods/theme-collect.sh')) {
                    $entryPath = 'SyncMyMod/' + (Split-Path -Leaf $path)
                    $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                    $content = [Text.Encoding]::UTF8.GetBytes($text)
                } elseif ($Kind -in @('fmods-bluetooth-probe', 'fmods-usb-takeover', 'fmods-usb-lockdown-pair', 'fmods-usb-lockdown-session', 'fmods-usb-carkit-iap2', 'fmods-usb-carkit-identify', 'fmods-usb-carkit-authenticate', 'fmods-usb-carkit-control', 'fmods-usb-carkit-ncm') -and $path.StartsWith('diagnostics/')) {
                    $entryPath = 'SyncMyMod/' + (Split-Path -Leaf $path)
                    $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                    $content = [Text.Encoding]::UTF8.GetBytes($text)
                } elseif ($isFModsReport -and $path -ne 'DONTINDX.MSA') {
                    $entryPath = if ($path -eq 'diagnostics/collect.sh') { 'SyncMyMod/collect.sh' } else { 'SyncMyMod/autoinstall.sh' }
                    $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                    $content = [Text.Encoding]::UTF8.GetBytes($text)
                } elseif ($isFModsPackage -and $path -ne 'DONTINDX.MSA') {
                    if ($path -eq 'packaging/fmods/autoinstall-probe.sh') {
                        $entryPath = 'SyncMyMod/autoinstall.sh'
                        $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                        $profile = switch ($Kind) {
                            'fmods-media-probe' { 'media' }
                            'fmods-network-probe' { 'network' }
                            'fmods-monitor' { 'monitor' }
                            default { 'screen' }
                        }
                        if ($profile -ne 'screen') {
                            $screenProfile = "app_package=screen`n"
                            if (!$text.Contains($screenProfile)) { throw 'Missing probe package profile.' }
                            $text = $text.Replace($screenProfile, "app_package=$profile`n")
                        }
                        $content = [Text.Encoding]::UTF8.GetBytes($text)
                    } else {
                        $entryPath = 'SyncMyMod/app/' + (Split-Path -Leaf $path)
                        if ($path.EndsWith('.sh')) {
                            $text = [Text.Encoding]::UTF8.GetString($content).Replace("`r`n", "`n")
                            $content = [Text.Encoding]::UTF8.GetBytes($text)
                        }
                    }
                }
                $entry = $archive.CreateEntry($entryPath)
                $entry.LastWriteTime = $fixedTime
                $entryStream = $entry.Open()
                try { $entryStream.Write($content, 0, $content.Length) }
                finally { $entryStream.Dispose() }
                $algorithm = [Security.Cryptography.SHA256]::Create()
                try { $hash = [BitConverter]::ToString($algorithm.ComputeHash($content)).Replace('-', '').ToLowerInvariant() }
                finally { $algorithm.Dispose() }
                "$hash  $entryPath"
            }
            $manifest = $archive.CreateEntry('SHA256SUMS')
            $manifest.LastWriteTime = $fixedTime
            $writer = [IO.StreamWriter]::new($manifest.Open(), [Text.UTF8Encoding]::new($false))
            try { $writer.Write(($checksums -join "`n") + "`n") }
            finally { $writer.Dispose() }
        } finally { $archive.Dispose() }
    } finally { $file.Dispose() }
    Move-Item -LiteralPath $staged -Destination $destination -Force
    if ($Kind -eq 'fmods-network-probe') {
        $page = [IO.File]::ReadAllBytes((Join-Path $projectRoot 'packaging/fmods/phone-link-test.html'))
        [IO.File]::WriteAllBytes((Join-Path $OutputDirectory 'SyncPlay-iPhone-Link-Test.html'), $page)
        $address = 'data:text/html;base64,' + [Convert]::ToBase64String($page)
        [IO.File]::WriteAllText((Join-Path $OutputDirectory 'SyncPlay-iPhone-Safari.txt'), $address)
    }
    Get-Item -LiteralPath $destination
} finally {
    if (Test-Path -LiteralPath $staged) { Remove-Item -LiteralPath $staged }
}
