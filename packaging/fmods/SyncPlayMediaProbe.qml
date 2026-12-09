import QtQuick 2.0

Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string notice: "Choose a video or sound test."

    function stopPlayback() {
        watchdog.stop()
        if (backend.item) {
            backend.item.stop()
        }
        backend.source = ""
    }

    function runTest(mode) {
        stopPlayback()
        notice = "Opening " + (mode === "video" ? "video" : "tone") + "..."
        watchdog.restart()
        backend.setSource(Qt.resolvedUrl("MediaPlaybackProbe.qml"), { "mode": mode })
    }

    onVisibleChanged: {
        if (!visible) {
            stopPlayback()
        }
    }

    Item {
        anchors.fill: parent
        anchors.topMargin: 68
        anchors.bottomMargin: 60
        anchors.leftMargin: 16
        anchors.rightMargin: 16

        Rectangle {
            anchors.fill: backend
            color: "#090e18"
            border.color: "#293647"
        }

        Loader {
            id: backend
            objectName: "mediaProbeBackend"
            anchors.top: parent.top
            anchors.bottom: controls.top
            anchors.bottomMargin: 44
            anchors.left: parent.left
            anchors.right: parent.right

            onLoaded: item.start()
            onStatusChanged: {
                if (status === Loader.Error) {
                    watchdog.stop()
                    screen.notice = "Qt Multimedia could not load."
                }
            }
        }

        Text {
            objectName: "mediaProbeStatus"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: controls.top
            anchors.bottomMargin: 8
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            color: "#f3f4f6"
            font.pixelSize: 16
            text: backend.item ? backend.item.statusText : screen.notice
        }

        Row {
            id: controls
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            anchors.bottomMargin: 8
            spacing: 10

            Repeater {
                model: ["Play video", "Play tone", "Stop"]
                Rectangle {
                    objectName: "mediaProbeControl" + index
                    width: 132
                    height: 48
                    radius: 4
                    color: control.pressed ? "#3b82f6" : "#244980"
                    Text {
                        anchors.centerIn: parent
                        text: modelData
                        color: "white"
                        font.pixelSize: 16
                    }
                    MouseArea {
                        id: control
                        anchors.fill: parent
                        onClicked: {
                            if (index === 2) {
                                screen.stopPlayback()
                                screen.notice = "Stopped."
                            } else {
                                screen.runTest(index === 0 ? "video" : "tone")
                            }
                        }
                    }
                }
            }
        }
    }

    Timer {
        id: watchdog
        interval: 8000
        onTriggered: {
            if (!backend.item || !backend.item.finished) {
                screen.stopPlayback()
                screen.notice = "Playback timed out."
            }
        }
    }
}
