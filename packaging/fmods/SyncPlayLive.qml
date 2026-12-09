import QtQuick 2.0

// SyncPlay - CarPlay Direct (revision 29). While the SyncPlay USB test
// runs, the probe offers the iPhone's CarPlay screen live for about 100 s:
// a local server (an MPEG-TS stream and raw H.264) and a transport stream
// file in RAM that grows (/fs/tmpfs). Each button plays one route with Qt
// Multimedia, the path that replayed the r28 recording; the owner reports
// which shows CarPlay, and how late. The video is never written to the
// drive. Texts are in French for the vehicle owner.
Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string infoPath: "file:///fs/tmpfs/syncplay-carplay-info.txt"
    property string filePath: "file:///fs/tmpfs/syncplay-live.ts"
    property string host: "127.0.0.1"
    property string liveState: ""
    property string livePort: "7100"
    property string summary: "En attente du test SyncPlay…"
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
        liveState = field(text, "live")
        if (field(text, "live_port") !== "")
            livePort = field(text, "live_port")
        if (liveState === "ready") {
            summary = "Direct disponible (" + field(text, "width") + "×" + field(text, "height") +
                      "). Touche une source. Serveur : " +
                      (field(text, "live_http") === "listening" ? "ouvert" : "fermé") +
                      ", fichier : " + field(text, "live_file") + "."
        } else if (liveState === "ended") {
            summary = "La session est finie. Refais le test SyncPlay pour un nouveau direct."
        } else {
            summary = "En attente du test SyncPlay : branche la clé et l'iPhone, puis reviens ici " +
                      "quand le Moniteur indique « direct »."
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

    function sourceFor(index) {
        if (index === 0)
            return "http://" + host + ":" + livePort + "/live.ts"
        if (index === 1)
            return filePath
        return "http://" + host + ":" + livePort + "/live.h264"
    }

    function stopPlayback() {
        if (backend.item)
            backend.item.stop()
        backend.source = ""
    }

    function play(index) {
        stopPlayback()
        if (liveState !== "ready") {
            notice = "Le direct n'est pas encore disponible."
            return
        }
        notice = ""
        backend.setSource(Qt.resolvedUrl("CarPlayLivePlayback.qml"),
                          { "source": sourceFor(index), "label": routes.get(index).name })
    }

    onVisibleChanged: {
        if (!visible)
            stopPlayback()
    }

    ListModel {
        id: routes
        ListElement { name: "Direct réseau" }
        ListElement { name: "Direct fichier" }
        ListElement { name: "Direct H.264" }
        ListElement { name: "Arrêter" }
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
        anchors.bottomMargin: 12
        anchors.leftMargin: 12
        anchors.rightMargin: 12

        Text {
            id: summaryText
            objectName: "liveSummary"
            anchors.top: parent.top
            anchors.left: parent.left
            anchors.right: parent.right
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            color: "#E5E7EB"
            font.pixelSize: 16
            text: screen.summary
        }

        Rectangle {
            anchors.fill: backend
            color: "#000000"
            border.color: "#293647"
        }

        Loader {
            id: backend
            objectName: "liveBackend"
            anchors.top: summaryText.bottom
            anchors.topMargin: 6
            anchors.bottom: statusText.top
            anchors.bottomMargin: 6
            anchors.left: parent.left
            anchors.right: parent.right

            onLoaded: item.start()
            onStatusChanged: {
                if (status === Loader.Error)
                    screen.notice = "Qt Multimedia n'a pas pu se charger."
            }
        }

        Text {
            id: statusText
            objectName: "liveStatus"
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.bottom: controls.top
            anchors.bottomMargin: 6
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.Wrap
            maximumLineCount: 2
            elide: Text.ElideRight
            color: "#FBBF24"
            font.pixelSize: 15
            text: screen.notice !== "" ? screen.notice :
                  (backend.item ? backend.item.statusText : "")
        }

        Row {
            id: controls
            anchors.horizontalCenter: parent.horizontalCenter
            anchors.bottom: parent.bottom
            spacing: 10

            Repeater {
                model: routes
                Rectangle {
                    objectName: "liveControl" + index
                    width: 180
                    height: 46
                    radius: 4
                    color: control.pressed ? "#3b82f6" : (index === 3 ? "#4B5563" : "#244980")
                    Text {
                        anchors.centerIn: parent
                        text: name
                        color: "white"
                        font.pixelSize: 17
                    }
                    MouseArea {
                        id: control
                        anchors.fill: parent
                        onClicked: {
                            if (index < 3) {
                                screen.play(index)
                            } else {
                                screen.stopPlayback()
                                screen.notice = "Arrêté."
                            }
                        }
                    }
                }
            }
        }
    }
}
