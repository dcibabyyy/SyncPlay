import QtQuick 2.0
import QtMultimedia 5.0

// The CarPlay picture and its touch surface (revision 30). Plays the live
// file and maps touches on the picture to CarPlay pixels (800x480): the
// picture keeps its aspect ratio, so touches outside it are ignored. Kept
// apart from SyncPlayCarPlay.qml so a missing Qt Multimedia only fails
// this Loader.
Item {
    id: carplay

    property string source
    // Revision 38: false in direct mode (touch surface only).
    property bool playMedia: true
    property int carWidth: 800
    property int carHeight: 480
    property string problem: {
        if (videoSurface.status === Loader.Error)
            return "The video output could not be loaded."
        if (player.error !== MediaPlayer.NoError)
            return "Player error: " + (player.errorString || player.error)
        return ""
    }
    property string stateText: {
        switch (player.status) {
        case MediaPlayer.Loading: return "loading"
        case MediaPlayer.Buffering: return "buffering"
        case MediaPlayer.Stalled: return "stalled"
        case MediaPlayer.Buffered: return "playing " + (player.position / 1000).toFixed(0) + " s"
        case MediaPlayer.EndOfMedia: return "end of stream"
        case MediaPlayer.InvalidMedia: return "media refused"
        }
        return "…"
    }
    // slot 0-1, down, x, y in CarPlay pixels; isMove
    signal touched(var points, bool isMove)
    signal stopped()
    // Revision 31: status changes for the report.
    signal playerEvent(string status, int code, string error, real position)

    function statusName() {
        switch (player.status) {
        case MediaPlayer.NoMedia: return "none"
        case MediaPlayer.Loading: return "loading"
        case MediaPlayer.Loaded: return "loaded"
        case MediaPlayer.Buffering: return "buffering"
        case MediaPlayer.Stalled: return "stalled"
        case MediaPlayer.Buffered: return "playing"
        case MediaPlayer.EndOfMedia: return "ended"
        case MediaPlayer.InvalidMedia: return "refused"
        }
        return "unknown"
    }

    function start() {
        if (!playMedia)
            return
        videoSurface.setSource(Qt.resolvedUrl("MediaVideoOutput.qml"), { "source": player })
    }

    function stop() {
        player.stop()
    }

    // The picture's rectangle inside this item (PreserveAspectFit).
    function pictureRect() {
        var scale = Math.min(width / carWidth, height / carHeight)
        var w = carWidth * scale, h = carHeight * scale
        return { "x": (width - w) / 2, "y": (height - h) / 2, "scale": scale }
    }

    // Revision 49: the full-screen player shows CarPlay 1:1 on the whole
    // display, so a touch goes to CarPlay at its place on the screen.
    property bool screenSpace: false

    function toCar(point) {
        if (screenSpace) {
            var s = carplay.mapToItem(null, point.x, point.y)
            return { "x": Math.round(s.x), "y": Math.round(s.y) }
        }
        var r = pictureRect()
        return {
            "x": Math.round((point.x - r.x) / r.scale),
            "y": Math.round((point.y - r.y) / r.scale)
        }
    }

    // On the picture, edges included (before rounding).
    function inside(point) {
        if (screenSpace)
            return true
        var r = pictureRect()
        var x = (point.x - r.x) / r.scale, y = (point.y - r.y) / r.scale
        return x >= 0 && y >= 0 && x <= carWidth && y <= carHeight
    }

    // Slots follow the touch area's point ids: the first finger down takes
    // slot 0, a second one slot 1.
    property var slots: ({})

    function report(touchPoints, isMove, cancel) {
        var points = []
        for (var i = 0; i < touchPoints.length; ++i) {
            var t = touchPoints[i]
            var key = "" + t.pointId
            if (slots[key] === undefined) {
                var used = []
                for (var k in slots)
                    used.push(slots[k])
                var free = used.indexOf(0) < 0 ? 0 : (used.indexOf(1) < 0 ? 1 : -1)
                if (free < 0 || (t.pressed && !inside(t)))
                    continue
                slots[key] = free
            }
            var p = toCar(t)
            var down = t.pressed && !cancel
            points.push({ "slot": slots[key], "down": down,
                          "x": Math.max(0, Math.min(carWidth - 1, p.x)),
                          "y": Math.max(0, Math.min(carHeight - 1, p.y)) })
            if (!down)
                delete slots[key]
        }
        if (points.length > 0)
            touched(points, isMove)
    }

    MediaPlayer {
        id: player
        autoLoad: false
        muted: true
        source: carplay.source
        onStatusChanged: {
            carplay.playerEvent(carplay.statusName(), player.error, player.errorString,
                                player.position)
            if (status === MediaPlayer.EndOfMedia || status === MediaPlayer.InvalidMedia)
                carplay.stopped()
        }
        onErrorChanged: {
            carplay.playerEvent("error", player.error, player.errorString, player.position)
            if (error !== MediaPlayer.NoError)
                carplay.stopped()
        }
    }

    Loader {
        id: videoSurface
        anchors.fill: parent
        onLoaded: player.play()
    }

    MultiPointTouchArea {
        objectName: "carplayTouch"
        anchors.fill: parent
        minimumTouchPoints: 1
        maximumTouchPoints: 2
        mouseEnabled: true
        onPressed: carplay.report(touchPoints, false, false)
        onUpdated: carplay.report(touchPoints, true, false)
        onReleased: carplay.report(touchPoints, false, false)
        onCanceled: carplay.report(touchPoints, false, true)
    }
}
