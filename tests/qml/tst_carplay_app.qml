import QtQuick 2.0
import QtMultimedia 5.0
import QtTest 1.2
import "../../packaging/fmods" as SyncPlay

// The SyncPlay - CarPlay app (revision 30) on desktop Qt. No probe listens
// here (tests/qml-video.sh writes a summary naming port 7123, unused), so
// /start fails and the app plays the live file the summary names; touches
// map from the picture to CarPlay pixels and are sent one request at a
// time (each fails here, which the app counts).
Item {
    id: top
    width: 800
    height: 480

    Component {
        id: app
        SyncPlay.SyncPlayCarPlay {
            infoPath: "file:///tmp/syncplay-video-test/live-info.txt"
        }
    }

    Component {
        id: waiting
        SyncPlay.SyncPlayCarPlay {
            infoPath: "file:///tmp/syncplay-video-test/missing.txt"
        }
    }

    Component {
        id: refused
        SyncPlay.SyncPlayCarPlay {
            infoPath: "file:///tmp/syncplay-video-test/recorded-info.txt"
            videoPath: "file:///tmp/syncplay-video-test/carplay.mp4"
        }
    }

    Component {
        id: direct
        SyncPlay.SyncPlayCarPlay {
            infoPath: "file:///tmp/syncplay-video-test/direct-info.txt"
        }
    }

    SignalSpy {
        id: touchSpy
        signalName: "touched"
    }

    TestCase {
        name: "CarPlayApp"
        when: windowShown

        function test_waiting() {
            var window = createTemporaryObject(waiting, top)
            var notice = findChild(window, "carplayNotice")
            tryVerify(function() { return notice.text.indexOf("CarPlay is starting") === 0 },
                      3000, notice.text)
            compare(findChild(window, "carplayBackend").item, null)
        }

        // Revision 33: a refused live file, the recording written: the app
        // plays the recorded MP4 once (file "mp4"), then goes back to live.
        function test_mp4_check_after_refusal() {
            var window = createTemporaryObject(refused, top)
            var backend = findChild(window, "carplayBackend")
            tryVerify(function() { return window.fileName === "mp4" && backend.item !== null &&
                                          backend.item.source === window.videoPath }, 8000,
                      window.fileName)
            verify(window.mp4Tested)
            tryVerify(function() { return !window.testingMp4 }, 9000)
            tryVerify(function() { return backend.item !== null &&
                                          backend.item.source === "file:///tmp/syncplay-video-test/bogus.ts" },
                      5000)
        }

        // Revision 38: with the direct player, the app loads the touch
        // surface without a player and sends its view every second.
        function test_direct_mode() {
            var window = createTemporaryObject(direct, top)
            var backend = findChild(window, "carplayBackend")
            tryVerify(function() { return window.direct && backend.item !== null }, 5000)
            compare(backend.item.playMedia, false)
            compare(backend.item.source, "")
            tryVerify(function() { return window.viewsSent >= 2 }, 5000)
            var p = backend.item.toCar({ "x": 400, "y": 240 })
            compare(p.x, 400)
            compare(p.y, 240)
        }

        function test_plays_and_maps_touches() {
            var window = createTemporaryObject(app, top)
            var backend = findChild(window, "carplayBackend")
            tryVerify(function() { return backend.item !== null }, 5000)
            compare(backend.item.source, "file:///tmp/syncplay-video-test/live.ts")
            // Revision 51: the title bar is hidden, so the picture is the
            // whole 800x480 app, mapped 1:1.
            compare(backend.width, 800)
            compare(backend.height, 480)
            var p = backend.item.toCar({ "x": 400, "y": 240 })
            compare(p.x, 400)
            compare(p.y, 240)
            p = backend.item.toCar({ "x": 0, "y": 0 })
            compare(p.x, 0)
            compare(p.y, 0)
            verify(!backend.item.inside({ "x": -20, "y": 200 }))

            touchSpy.target = backend.item
            touchSpy.clear()
            backend.item.report([{ "pointId": 7, "pressed": true, "x": 400, "y": 240 }], false, false)
            backend.item.report([{ "pointId": 7, "pressed": true, "x": 401, "y": 241 },
                                 { "pointId": 9, "pressed": true, "x": 800, "y": 480 }], true, false)
            backend.item.report([{ "pointId": 7, "pressed": false, "x": 401, "y": 241 }], false, false)
            backend.item.report([{ "pointId": 9, "pressed": true, "x": 800, "y": 480 }], false, true)
            compare(touchSpy.count, 4)
            var first = touchSpy.signalArguments[0][0]
            compare(first.length, 1)
            compare(first[0].slot, 0)
            compare(first[0].down, true)
            compare(first[0].x, 400)
            compare(first[0].y, 240)
            var second = touchSpy.signalArguments[1][0]
            compare(second.length, 2)
            compare(second[1].slot, 1)
            compare(second[1].x, 799)
            compare(second[1].y, 479)
            compare(touchSpy.signalArguments[1][1], true)
            compare(touchSpy.signalArguments[2][0][0].down, false)
            // A cancelled finger is reported up.
            compare(touchSpy.signalArguments[3][0][0].slot, 1)
            compare(touchSpy.signalArguments[3][0][0].down, false)

            // No probe here: the requests fail, one at a time, and are counted.
            tryVerify(function() { return window.touchErrors >= 2 && !window.touchBusy &&
                                          window.touchQueue.length === 0 }, 5000)
            verify(window.touchesSent === 0)
        }
    }
}
