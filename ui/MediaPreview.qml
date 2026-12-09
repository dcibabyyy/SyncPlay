import QtQuick 2.0
import QtQuick.Window 2.1
import QtMultimedia 5.0

Window {
    id: window
    title: "SyncPlay local media probe"
    width: 800
    height: 480
    minimumWidth: 420
    minimumHeight: 240
    color: "#111827"
    visible: true
    onClosing: {
        video.stop()
        tone.stop()
    }

    Video {
        id: video
        objectName: "mediaVideo"
        anchors.fill: parent
        anchors.margins: 12
        anchors.bottomMargin: 78
        source: "../fixtures/test-pattern.mp4"
        fillMode: VideoOutput.PreserveAspectFit
    }

    Audio {
        id: tone
        objectName: "mediaTone"
        source: "../fixtures/test-tone.wav"
    }

    Text {
        color: "#f3f4f6"
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: controls.top
        anchors.bottomMargin: 5
        text: video.errorString || tone.errorString
    }

    Row {
        id: controls
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 12
        spacing: 8

        Repeater {
            model: ["Play H.264", "Play PCM", "Exit probe"]
            Rectangle {
                objectName: "mediaControl" + index
                width: 120
                height: 44
                radius: 4
                color: button.pressed ? "#3b82f6" : "#244980"
                Text {
                    anchors.centerIn: parent
                    color: "white"
                    text: modelData
                }
                MouseArea {
                    id: button
                    anchors.fill: parent
                    onClicked: {
                        video.stop()
                        tone.stop()
                        if (index === 0) video.play()
                        else if (index === 1) tone.play()
                        else window.close()
                    }
                }
            }
        }
    }
}
