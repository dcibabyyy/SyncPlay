import QtQuick 2.0

Rectangle {
    id: probe
    color: "#111827"
    signal exitRequested()
    property bool showExitButton: true

    property int frameNumber: 0
    property int lastFrameNumber: 0
    property int updatesPerSecond: 0
    property real touchX: -1
    property real touchY: -1
    property real fittedScale: Math.max(0, Math.min(width / 640, (height - 108) / 360))

    Text {
        anchors.horizontalCenter: parent.horizontalCenter
        anchors.top: parent.top
        anchors.topMargin: 12
        color: "#f3f4f6"
        text: "SyncPlay graphics probe"
        font.pixelSize: 20
    }

    Rectangle {
        id: imageArea
        anchors.centerIn: parent
        width: 640 * probe.fittedScale
        height: 360 * probe.fittedScale
        color: "#202b42"
        clip: true

        Row {
            anchors.fill: parent
            Repeater {
                model: ["#f1f5f9", "#facc15", "#22d3ee", "#22c55e", "#ec4899", "#ef4444", "#2563eb", "#171717"]
                Rectangle {
                    width: imageArea.width / 8
                    height: imageArea.height
                    color: modelData
                }
            }
        }

        Rectangle {
            width: Math.max(2, imageArea.width / 80)
            height: parent.height
            x: (parent.width - width) * ((probe.frameNumber % 120) / 119)
            color: "#ffffff"
            border.color: "#111827"
        }

        Rectangle {
            visible: probe.touchX >= 0 && probe.touchY >= 0
            x: probe.touchX * imageArea.width - width / 2
            y: probe.touchY * imageArea.height - height / 2
            width: 22
            height: 22
            radius: 11
            color: "transparent"
            border.color: "#ffffff"
            border.width: 3
        }

        MouseArea {
            anchors.fill: parent
            onPressed: {
                probe.touchX = Math.max(0, Math.min(1, mouse.x / width))
                probe.touchY = Math.max(0, Math.min(1, mouse.y / height))
            }
            onPositionChanged: {
                if (pressed) {
                    probe.touchX = Math.max(0, Math.min(1, mouse.x / width))
                    probe.touchY = Math.max(0, Math.min(1, mouse.y / height))
                }
            }
        }
    }

    Text {
        anchors.left: parent.left
        anchors.leftMargin: 12
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 15
        color: "#f3f4f6"
        font.pixelSize: 14
        text: "Updates/s " + probe.updatesPerSecond + "   Touch " +
              (probe.touchX < 0 ? "—" : probe.touchX.toFixed(3) + ", " + probe.touchY.toFixed(3))
    }

    Rectangle {
        anchors.right: parent.right
        anchors.bottom: parent.bottom
        anchors.margins: 8
        visible: probe.showExitButton
        width: 132
        height: 44
        radius: 4
        color: closeButton.pressed ? "#3b82f6" : "#244980"
        Text {
            anchors.centerIn: parent
            text: "Exit probe"
            color: "#ffffff"
            font.pixelSize: 16
        }
        MouseArea {
            id: closeButton
            anchors.fill: parent
            onClicked: probe.exitRequested()
        }
    }

    Timer {
        interval: 33
        repeat: true
        running: probe.visible
        onTriggered: probe.frameNumber++
    }

    Timer {
        interval: 1000
        repeat: true
        running: probe.visible
        onTriggered: {
            probe.updatesPerSecond = probe.frameNumber - probe.lastFrameNumber
            probe.lastFrameNumber = probe.frameNumber
        }
    }
}
