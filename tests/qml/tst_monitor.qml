import QtQuick 2.0
import QtTest 1.2
import "../../packaging/fmods" as SyncPlay

// SyncPlay Monitor (revision 65) on desktop Qt. tests/qml-video.sh writes
// status files as the drive's script and the receiver would; the Monitor
// must show each one at once (the file lives in RAM, so whatever it holds
// belongs to this SYNC run) and say when SYNC must be restarted.
Item {
    id: top
    width: 800
    height: 480

    Component {
        id: missing
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/missing.txt" }
    }
    Component {
        id: started
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/monitor-started.txt" }
    }
    Component {
        id: installed
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/monitor-installed.txt" }
    }
    Component {
        id: uninstalled
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/monitor-uninstalled.txt" }
    }
    Component {
        id: current
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/monitor-current.txt" }
    }
    Component {
        id: trust
        SyncPlay.SyncPlayMonitor { statusPath: "file:///tmp/syncplay-video-test/monitor-trust.txt" }
    }

    TestCase {
        name: "Monitor"
        when: windowShown

        function headline(window) {
            return findChild(window, "monitorHeadline").text
        }

        function test_no_drive() {
            var window = createTemporaryObject(missing, top)
            wait(1200)
            compare(headline(window), "Waiting for the SyncPlay drive.")
            verify(!findChild(window, "monitorRestart").visible)
        }

        function test_drive_read() {
            var window = createTemporaryObject(started, top)
            tryVerify(function() { return headline(window) === "Drive read. SyncPlay is running." }, 3000,
                      headline(window))
            verify(!findChild(window, "monitorRestart").visible)
        }

        function test_installed() {
            var window = createTemporaryObject(installed, top)
            tryVerify(function() { return headline(window) === "Installed. Restart SYNC now." }, 3000,
                      headline(window))
            verify(findChild(window, "monitorRestart").visible)
        }

        function test_uninstalled() {
            var window = createTemporaryObject(uninstalled, top)
            tryVerify(function() { return headline(window) === "SyncPlay service removed." }, 3000,
                      headline(window))
            verify(findChild(window, "monitorRestart").visible)
        }

        function test_up_to_date() {
            var window = createTemporaryObject(current, top)
            tryVerify(function() { return headline(window) === "Already up to date." }, 3000,
                      headline(window))
            verify(!findChild(window, "monitorRestart").visible)
        }

        function test_trust() {
            var window = createTemporaryObject(trust, top)
            tryVerify(function() { return headline(window) === "Tap Trust on the iPhone." }, 3000,
                      headline(window))
        }
    }
}
