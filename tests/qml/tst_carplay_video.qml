import QtQuick 2.0
import QtMultimedia 5.0
import QtTest 1.2
import "../../packaging/fmods" as SyncPlay

// The SyncPlay - Video CarPlay app (revision 28) on desktop Qt: no info
// file, then a recorded MP4 written by the USB probe's MP4 writer
// (tests/qml-video.sh puts it and its summary in /tmp/syncplay-video-test).
Item {
    id: top
    width: 800
    height: 480

    Component {
        id: app
        SyncPlay.SyncPlayVideo {
            infoPath: "file:///tmp/syncplay-video-test/carplay-info.txt"
            videoPath: "file:///tmp/syncplay-video-test/carplay.mp4"
        }
    }

    Component {
        id: empty
        SyncPlay.SyncPlayVideo {
            infoPath: "file:///tmp/syncplay-video-test/missing.txt"
            videoPath: "file:///tmp/syncplay-video-test/missing.mp4"
        }
    }

    TestCase {
        name: "CarPlayVideo"
        when: windowShown

        function test_no_recording() {
            var window = createTemporaryObject(empty, top)
            var summary = findChild(window, "videoSummary")
            tryVerify(function() { return summary.text.indexOf("Aucune vidéo") === 0 }, 3000)
            mouseClick(findChild(window, "videoControl0"))
            compare(findChild(window, "videoStatus").text, "Pas encore de vidéo à lire.")
        }

        function test_replay_recording() {
            var window = createTemporaryObject(app, top)
            var summary = findChild(window, "videoSummary")
            tryVerify(function() { return summary.text.indexOf("Vidéo CarPlay enregistrée : 12 images") === 0 },
                      3000, summary.text)
            verify(summary.text.indexOf("170×90") > 0, summary.text)
            mouseClick(findChild(window, "videoControl0"))
            var backend = findChild(window, "videoBackend")
            tryVerify(function() { return backend.item !== null }, 3000)
            tryVerify(function() { return backend.item.finished }, 8000, backend.item.statusText)
            compare(backend.item.statusText.indexOf("Fin de la vidéo"), 0, backend.item.statusText)
            mouseClick(findChild(window, "videoControl1"))
            compare(findChild(window, "videoStatus").text, "Arrêté.")
        }
    }
}
