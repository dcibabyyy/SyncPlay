import QtQuick 2.0

// SyncPlay - Video CarPlay (revision 28). The USB probe receives the
// iPhone's CarPlay screen stream and records about 20 seconds of it into
// /fs/tmpfs/syncplay-carplay.mp4 (RAM: never on the drive, erased by a
// restart), with a summary in /fs/tmpfs/syncplay-carplay-info.txt. This app
// replays it with Qt Multimedia. It is a delayed replay, not live CarPlay.
// Texts are in French for the vehicle owner.
Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string videoPath: "file:///fs/tmpfs/syncplay-carplay.mp4"
    property string infoPath: "file:///fs/tmpfs/syncplay-carplay-info.txt"
    property string recordState: ""
    property string summary: "Looking for a recorded video…"
    property string notice: ""

    function field(text, name) {
        var lines = text.replace(/\r/g, "").split("\n")
        for (var i = 0; i < lines.length; ++i) {
            if (lines[i].indexOf(name + "=") === 0)
                return lines[i].substring(name.length + 1)
        }
        return ""
    }

    function describe(text) {
        recordState = field(text, "state")
        if (recordState === "recorded") {
            var seconds = (Number(field(text, "duration_ms")) / 1000).toFixed(1)
            summary = "CarPlay video recorded: " + field(text, "frames") + " pictures, " +
                      seconds + " s, " + field(text, "width") + "×" + field(text, "height") +
                      " (H.264 profile " + field(text, "profile") + ")."
        } else if (recordState === "waiting" || recordState === "recording") {
            summary = "Recording… Wait for the end of the test in the Monitor."
        } else if (recordState === "failed") {
            summary = "The recording failed. The report on the drive says why."
        } else {
            summary = "No video. Run the SyncPlay test with the iPhone first, then come back here."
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
            describe("")
        }
    }

    function stopPlayback() {
        if (backend.item)
            backend.item.stop()
        backend.source = ""
    }

    function play() {
        stopPlayback()
        if (recordState !== "recorded") {
            notice = "No video to play yet."
            return
        }
        notice = ""
        backend.setSource(Qt.resolvedUrl("CarPlayVideoPlayback.qml"), { "source": videoPath })
    }

    onVisibleChanged: {
        if (!visible)
            stopPlayback()
    }

    Timer {
        interval: 1000
        running: true
        repeat: true
        triggeredOnStart: true
        onTriggered: screen.poll()
    }

    Item {
        anchors.fill: parent
        anchors.topMargin: 68
        anchors.bottomMargin: 16
        anchors.leftMargin: 16
        anchors.rightMargin: 16

        Text {
            id: summaryText
            objectName: "videoSummary"
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: "#E5E7EB"
            font.pixelSize: 18
            text: screen.summary
        }

        Rectangle {
            anchors.fill: backend
            color: "#000000"
            border.color: "#293647"
        }

        Loader {
            id: backend
            objectName: "videoBackend"
            anchors.top: summaryText.bottom
            anchors.topMargin: 8
            anchors.bottom: statusText.top
            anchors.bottomMargin: 8
            anchors.left: parent.left
            anchors.right: parent.right

            onLoaded: item.start()
            onStatusChanged: {
                if (status === Loader.Error)
                    screen.notice = "Qt Multimedia could not be loaded."
            }
        }

        Text {
            id: statusText
            objectName: "videoStatus"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: controls.top
            anchors.bottomMargin: 8
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            color: "#FBBF24"
            font.pixelSize: 16
            text: screen.notice !== "" ? screen.notice :
                  (backend.item ? backend.item.statusText : "")
        }

        Row {
            id: controls
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            spacing: 12

            Repeater {
                model: ["Play the CarPlay video", "Stop"]
                Rectangle {
                    objectName: "videoControl" + index
                    width: index === 0 ? 260 : 140
                    height: 48
                    radius: 4
                    color: control.pressed ? "#3b82f6" : "#244980"
                    Text {
                        anchors.centerIn: parent
                        text: modelData
                        color: "white"
                        font.pixelSize: 18
                    }
                    MouseArea {
                        id: control
                        anchors.fill: parent
                        onClicked: {
                            if (index === 0) {
                                screen.play()
                            } else {
                                screen.stopPlayback()
                                screen.notice = "Stopped."
                            }
                        }
                    }
                }
            }
        }
    }
}
