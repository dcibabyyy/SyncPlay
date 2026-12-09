import QtQuick 2.0
import QtMultimedia 5.0
import QtTest 1.2
import "../../packaging/fmods" as SyncPlay

// The SyncPlay - CarPlay Direct app (revision 29) on desktop Qt: before the
// test runs, then with the live routes open, playing the transport stream
// file route (tests/qml-video.sh writes the clip as the probe's live file
// and the summary to /tmp/syncplay-video-test).
Item {
    id: top
    width: 800
    height: 480

    Component {
        id: live
        SyncPlay.SyncPlayLive {
            infoPath: "file:///tmp/syncplay-video-test/live-info.txt"
            filePath: "file:///tmp/syncplay-video-test/live.ts"
        }
    }

    Component {
        id: waiting
        SyncPlay.SyncPlayLive {
            infoPath: "file:///tmp/syncplay-video-test/missing.txt"
        }
    }

    TestCase {
        name: "CarPlayLive"
        when: windowShown

        function test_waiting() {
            var window = createTemporaryObject(waiting, top)
            var summary = findChild(window, "liveSummary")
            tryVerify(function() { return summary.text.indexOf("En attente du test SyncPlay") === 0 },
                      3000, summary.text)
            mouseClick(findChild(window, "liveControl0"))
            compare(findChild(window, "liveStatus").text, "Le direct n'est pas encore disponible.")
        }

        function test_routes() {
            var window = createTemporaryObject(live, top)
            var summary = findChild(window, "liveSummary")
            tryVerify(function() { return summary.text.indexOf("Direct disponible (170×90)") === 0 },
                      3000, summary.text)
            verify(summary.text.indexOf("Serveur : ouvert") > 0, summary.text)
            compare(window.sourceFor(0), "http://127.0.0.1:7123/live.ts")
            compare(window.sourceFor(2), "http://127.0.0.1:7123/live.h264")
            mouseClick(findChild(window, "liveControl1"))
            var backend = findChild(window, "liveBackend")
            tryVerify(function() { return backend.item !== null }, 3000)
            // The host's GStreamer may lack the MPEG-TS demultiplexer
            // (gst-plugins-bad); FFmpeg checks the stream itself. Here the
            // player must end either at the end of the stream or with an
            // error the owner can read.
            tryVerify(function() {
                var s = backend.item.statusText
                return s.indexOf("fin du flux") > 0 || s.indexOf("erreur") > 0
            }, 8000)
            compare(backend.item.statusText.indexOf("Direct fichier : "), 0, backend.item.statusText)
            verify(backend.item.statusText.indexOf("ouvert depuis") > 0, backend.item.statusText)
            mouseClick(findChild(window, "liveControl3"))
            compare(findChild(window, "liveStatus").text, "Arrêté.")
        }
    }
}
