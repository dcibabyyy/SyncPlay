import QtQuick 2.0

// SyncPlay - CarPlay (revision 30). While the SyncPlay USB test runs, the
// probe writes the iPhone's CarPlay screen into a transport stream file in
// RAM (/fs/tmpfs) and listens on 127.0.0.1 for this app: GET /start gives
// a fresh file that begins at the live edge, GET /touch?p=slot,down,x,y
// sends a touch to the iPhone. The app plays the file full width with Qt
// Multimedia (QNX mm-renderer, the route that showed CarPlay live in r29)
// and forwards touches on the picture, in CarPlay pixels (800x480). The
// video is never written to the drive. Revision 65: texts in English.
// Revision 31: every change of the player's status goes to the probe
// (GET /event) so the report can explain a stop, and restarts back off
// (1, 2, 4, then 8 s; at most 20; the count resets after 10 s of play).
// Revision 32: the probe answers /start once the new file begins at a
// fresh key frame and holds about 2 s of content; a 503 (not ready) means
// try again later, not play the previous file.
// Revision 33: after the first refused live file, once the probe's 20 s
// recording is written, the app plays that MP4 (the file SyncPlay - Video
// CarPlay plays) for a few seconds and reports it (file:mp4): accepted
// means the live file was at fault, refused means the player is stuck.
Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#000000"

    property string infoPath: "file:///fs/tmpfs/syncplay-carplay-info.txt"
    property string videoPath: "file:///fs/tmpfs/syncplay-carplay.mp4"
    property bool recorded: false
    property bool mp4Tested: false
    property bool testingMp4: false
    property bool mp4Running: false
    // Revision 38: the probe runs the direct player (player= in the summary):
    // the hardware decoder shows CarPlay in a window of its own over this
    // app's picture; the app plays nothing, keeps the touch surface (the
    // window lets touches through) and tells the probe, once a second while
    // it is in front, where its picture is (GET /view). Without it the
    // window hides itself within 2.5 s.
    property bool direct: false
    property int viewsSent: 0
    property string lastStatus: ""
    property string host: "127.0.0.1"
    property string livePort: "7100"
    property string liveState: ""
    property string liveFile: ""
    property string notice: "CarPlay is starting…"   // revision 61: no test wording at start
    property bool starting: false
    property int restarts: 0
    property string fileName: ""
    property int touchesSent: 0
    property int touchErrors: 0
    // Touch states waiting to be sent: one request at a time; a move
    // replaces a queued move, presses and releases are kept in order.
    property var touchQueue: []
    property bool touchBusy: false

    function field(text, name) {
        var lines = text.replace(/\r/g, "").split("\n")
        for (var i = 0; i < lines.length; ++i) {
            if (lines[i].indexOf(name + "=") === 0)
                return lines[i].substring(name.length + 1)
        }
        return ""
    }

    function describe(text) {
        // Revision 58: a read that comes back empty (the file being
        // replaced at that moment) is not news. r57 took it for "CarPlay
        // gone": the view stopped, the player hid the picture after 2.5 s
        // (black), and the next read showed "en attente de l'image".
        if (text === undefined || text.indexOf("live=") < 0)
            return
        recorded = field(text, "state") === "recorded"
        var player = field(text, "player")
        direct = player === "listening" || player === "connected"
        var state = field(text, "live")
        if (field(text, "live_port") !== "")
            livePort = field(text, "live_port")
        if (field(text, "live_path") !== "")
            liveFile = field(text, "live_path")
        if (state === liveState)
            return
        var wasLive = liveState === "ready"
        liveState = state
        // Revision 51: the iPhone unplugged ends the session; leave the app.
        if (wasLive && state === "ended") {
            leave()
            return
        }
        if (state === "ready" && direct) {
            notice = "CarPlay: waiting for the picture…"
            stopPlayback()
            backend.setSource(Qt.resolvedUrl("CarPlayScreen.qml"), { "source": "", "playMedia": false })
            sendView(true)
        } else if (state === "ready") {
            notice = "Opening CarPlay…"
            start()
        } else if (state === "ended") {
            notice = waitingText()
            stopPlayback()
        } else {
            notice = waitingText()
        }
    }

    // Revision 51: the title bar is hidden (as in the Quake II app), so the
    // app leaves through the Custom Apps loader's back(), which that app
    // calls too; the picture is hidden first.
    function leave() {
        sendView(false)
        try {
            back()
        } catch (error) {
            notice = "To leave, use a SYNC button."
        }
    }

    // Revision 48: the drive's state, so the owner never needs the
    // Monitor: what to do or what is happening, in this app.
    property string statusPath: "file:///fs/tmpfs/syncplay-usb-status.txt"
    property string usbState: ""
    property string usbDetail: ""
    property string fullscreenPath: "file:///fs/tmpfs/syncplay-fullscreen.txt"
    property bool fullscreen: false

    function waitingText() {
        if (usbState === "waiting_iphone")
            return "Plug in your iPhone."
        if (usbState === "trust_iphone")
            return "On the iPhone, tap “Trust” and enter your passcode."
        if (usbState === "unlock_iphone")
            return "Unlock your iPhone."
        if (usbState === "replug_iphone")
            return "Unplug and replug the iPhone."
        if (usbState === "direct")
            return "CarPlay is coming…"
        // Revision 63: an install drive ends in "finished" too; say so
        // instead of asking for a replug.
        if (usbState === "finished" && usbDetail.indexOf("uninstalled") >= 0)
            return "CarPlay removed. Remove the drive and restart SYNC."
        if (usbState === "finished" && usbDetail.indexOf("installed") >= 0)
            return "CarPlay installed. Remove the drive and restart SYNC."
        if (usbState === "finished" && usbDetail.indexOf("up to date") >= 0)
            return "CarPlay is already up to date. You can remove the drive."
        if (usbState === "finished")
            return "CarPlay stopped. Unplug and replug the iPhone."
        if (usbState === "installing" || usbState === "service")
            return "Installing…"
        if (usbState !== "" && usbState !== "script_started")
            return "Connecting to the iPhone…"
        // Revision 55: no status yet (SYNC just started): the installed
        // service is starting; no drive involved any more.
        return "CarPlay is starting…"
    }

    function pollStatus() {
        var request = new XMLHttpRequest()
        request.onreadystatechange = function() {
            if (request.readyState !== XMLHttpRequest.DONE)
                return
            if (request.responseText.indexOf("state=") < 0)
                return                       // revision 58: an empty read is not news
            screen.usbState = screen.field(request.responseText, "state")
            screen.usbDetail = screen.field(request.responseText, "detail")
            if (screen.liveState !== "ready")
                screen.notice = screen.waitingText()
        }
        try {
            request.open("GET", statusPath, true)
            request.send()
        } catch (error) {
        }
        // Revision 49: the player says when its picture is full screen.
        var full = new XMLHttpRequest()
        full.onreadystatechange = function() {
            if (full.readyState !== XMLHttpRequest.DONE)
                return
            screen.fullscreen = full.responseText.indexOf("1") === 0
            if (backend.item && backend.item.screenSpace !== undefined)
                backend.item.screenSpace = screen.fullscreen
        }
        try {
            full.open("GET", fullscreenPath, true)
            full.send()
        } catch (error) {
        }
    }

    function poll() {
        var request = new XMLHttpRequest()
        request.onreadystatechange = function() {
            if (request.readyState === XMLHttpRequest.DONE)
                screen.describe(request.responseText)
        }
        try {
            request.open("GET", infoPath, true)
            request.send()
        } catch (error) {
        }
    }

    function base() {
        return "http://" + host + ":" + livePort
    }

    // Ask for a fresh file at the live edge, then play it. Without an
    // answer, play the file the summary names.
    function start() {
        if (starting || liveState !== "ready")
            return
        starting = true
        notice = "Opening CarPlay…"
        var request = new XMLHttpRequest()
        request.onreadystatechange = function() {
            if (request.readyState !== XMLHttpRequest.DONE)
                return
            screen.starting = false
            if (request.status === 503) {
                screen.notice = "CarPlay is getting ready…"
                screen.playerStopped()
                return
            }
            var file = request.status === 200 ? screen.field(request.responseText, "file") : ""
            if (file === "")
                file = screen.liveFile
            if (file === "") {
                screen.notice = "The CarPlay stream is not ready (" + request.status + ")."
                return
            }
            screen.play("file://" + file)
        }
        try {
            request.open("GET", base() + "/start", true)
            request.send()
        } catch (error) {
            starting = false
            if (liveFile !== "")
                play("file://" + liveFile)
        }
    }

    function play(url, name) {
        stopPlayback()
        notice = ""
        fileName = name !== undefined ? name :
                   url.substring(url.lastIndexOf("-") + 1, url.lastIndexOf("."))
        backend.setSource(Qt.resolvedUrl("CarPlayScreen.qml"), { "source": url })
    }

    function stopPlayback() {
        if (backend.item)
            backend.item.stop()
        backend.source = ""
    }

    // The player stopped (end of a file, or an error): start again at the
    // live edge, waiting longer each time.
    function playerStopped() {
        // A refusal signals twice (error, then status): the old player's
        // signals are ignored until the MP4 is playing.
        if (testingMp4) {
            if (mp4Running)
                endMp4Test()
            return
        }
        if (liveState === "ready" && !mp4Tested && recorded &&
                (lastStatus === "refused" || lastStatus === "error")) {
            startMp4Test()
            return
        }
        if (liveState !== "ready" || restarts >= 20 || retry.running)
            return
        retry.interval = Math.min(8000, 1000 * Math.pow(2, Math.min(restarts, 3)))
        restarts++
        retry.start()
    }

    function startMp4Test() {
        mp4Tested = true
        testingMp4 = true
        mp4Running = false
        retry.stop()
        stopPlayback()
        notice = "Checking the player…"
        mp4Delay.restart()
    }

    function runMp4Test() {
        play(videoPath, "mp4")
        mp4Running = true
        mp4Timer.restart()
    }

    function endMp4Test() {
        if (!testingMp4)
            return
        testingMp4 = false
        mp4Running = false
        mp4Timer.stop()
        stopPlayback()
        notice = "Opening CarPlay…"
        retry.interval = 1000
        retry.start()
    }

    function playerEvent(status, code, error, position) {
        lastStatus = status
        var request = new XMLHttpRequest()
        try {
            request.open("GET", base() + "/event?s=" + encodeURIComponent(status) +
                         "&c=" + code + "&p=" + Math.round(position) + "&f=" + fileName +
                         "&e=" + encodeURIComponent(error.substring(0, 150)), true)
            request.send()
        } catch (e) {
        }
        if (status === "playing")
            playing.restart()
        else
            playing.stop()
    }

    function touchUrl(points) {
        var parts = []
        for (var i = 0; i < points.length; ++i)
            parts.push(points[i].slot + "," + (points[i].down ? 1 : 0) + "," +
                       points[i].x + "," + points[i].y)
        return base() + "/touch?p=" + parts.join(";")
    }

    function sendTouch(points, isMove) {
        var url = touchUrl(points)
        var queue = touchQueue
        if (isMove && queue.length > 0 && queue[queue.length - 1].move)
            queue[queue.length - 1] = { "url": url, "move": true }
        else
            queue.push({ "url": url, "move": isMove })
        touchQueue = queue
        flushTouch()
    }

    function flushTouch() {
        if (touchBusy || touchQueue.length === 0)
            return
        var queue = touchQueue
        var next = queue.shift()
        touchQueue = queue
        touchBusy = true
        var request = new XMLHttpRequest()
        request.onreadystatechange = function() {
            if (request.readyState !== XMLHttpRequest.DONE)
                return
            if (request.status === 200)
                screen.touchesSent++
            else
                screen.touchErrors++
            screen.touchBusy = false
            screen.flushTouch()
        }
        try {
            request.open("GET", next.url, true)
            request.send()
        } catch (error) {
            touchErrors++
            touchBusy = false
        }
    }

    // Where the picture is on the screen, and whether the app is in front.
    function sendView(on) {
        var request = new XMLHttpRequest()
        var url = base() + "/view?on=" + (on ? 1 : 0)
        if (on && backend.item) {
            var r = backend.item.pictureRect()
            var p = backend.item.mapToItem(null, r.x, r.y)
            url += "&x=" + Math.round(p.x) + "&y=" + Math.round(p.y) +
                   "&w=" + Math.round(800 * r.scale) + "&h=" + Math.round(480 * r.scale)
        }
        try {
            request.open("GET", url, true)
            request.send()
            viewsSent++
        } catch (e) {
        }
    }

    onVisibleChanged: {
        if (!visible && direct)
            sendView(false)
        if (!visible) {
            stopPlayback()
            liveState = ""
        }
    }

    Timer {
        interval: 1000
        running: true
        repeat: true
        triggeredOnStart: true
        onTriggered: {
            screen.poll()
            screen.pollStatus()
            if (screen.direct && screen.visible && screen.liveState === "ready")
                screen.sendView(true)
        }
    }

    // Ten seconds of play reset the restart count.
    Timer {
        id: playing
        interval: 10000
        onTriggered: screen.restarts = 0
    }

    // Revision 33: the MP4 check starts half a second after the refusal
    // (the refused player is gone by then) and lasts at most 6 s.
    Timer {
        id: mp4Delay
        interval: 500
        onTriggered: screen.runMp4Test()
    }

    Timer {
        id: mp4Timer
        interval: 6000
        onTriggered: screen.endMp4Test()
    }

    Timer {
        id: retry
        interval: 1000
        onTriggered: {
            screen.stopPlayback()
            screen.start()
        }
    }

    Loader {
        id: backend
        objectName: "carplayBackend"
        anchors.fill: parent

        onLoaded: {
            item.touched.connect(screen.sendTouch)
            item.stopped.connect(screen.playerStopped)
            item.playerEvent.connect(screen.playerEvent)
            item.start()
        }
        onStatusChanged: {
            if (status === Loader.Error)
                screen.notice = "Qt Multimedia could not be loaded."
        }
    }

    // Revision 51: hold the top-left corner 1.5 s to leave (above the
    // picture's touch surface; CarPlay's clock is there).
    MouseArea {
        id: exitCorner
        objectName: "carplayExitCorner"
        x: 0
        y: 0
        width: 90
        height: 90
        z: 10
        onPressed: exitHold.restart()
        onReleased: exitHold.stop()
        onCanceled: exitHold.stop()
        onExited: exitHold.stop()
    }

    Timer {
        id: exitHold
        interval: 1500
        onTriggered: screen.leave()
    }

    Text {
        objectName: "carplayExitHint"
        x: 8
        y: 8
        color: "#6B7280"
        font.pixelSize: 12
        text: "◤ 1.5 s: exit"
        visible: screen.liveState !== "ready"
    }

    Text {
        id: noticeText
        objectName: "carplayNotice"
        anchors.centerIn: parent
        width: parent.width - 40
        horizontalAlignment: Text.AlignHCenter
        wrapMode: Text.Wrap
        color: "#E5E7EB"
        font.pixelSize: 20
        visible: text !== ""
        text: screen.notice !== "" ? screen.notice :
              (backend.item && backend.item.problem !== "" ? backend.item.problem : "")
    }

    Text {
        objectName: "carplayStatus"
        anchors.left: parent.left
        anchors.bottom: parent.bottom
        anchors.margins: 4
        color: "#9CA3AF"
        font.pixelSize: 11
        visible: false   // revision 55: the counter is for tests only
        text: "touches " + screen.touchesSent + (screen.touchErrors > 0 ?
              " (errors " + screen.touchErrors + ")" : "") +
              (backend.item ? " · " + backend.item.stateText : "")
    }
}
