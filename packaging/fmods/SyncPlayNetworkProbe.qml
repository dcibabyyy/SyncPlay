import QtQuick 2.0

Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string statusText: "Connect SYNC to your iPhone hotspot before starting."
    property string attempt: ""
    property string code: ""
    property var addresses: []

    function stopTest(message) {
        attempt = ""
        polling.stop()
        timeout.stop()
        listener.source = ""
        addresses = []
        statusText = message
    }

    function startTest() {
        stopTest("Reading the Wi-Fi address...")
        attempt = String(new Date().getTime())
        code = String(Math.floor(100000 + Math.random() * 900000))
        polling.ticks = 0
        polling.start()
        try {
            var request = new XMLHttpRequest()
            request.open("PUT", "file:///fs/tmpfs/commands", true)
            request.send("/fs/mp/fordhmi/qml/hmicustomapps/apps/SyncPlayNetworkProbe/wifi-snapshot.sh " + attempt)
        } catch (error) {
            stopTest("Wi-Fi details could not be requested.")
        }
    }

    function readReport(text, token) {
        if (attempt === "" || token !== attempt)
            return
        var lines = text.replace(/\r/g, "").split("\n")
        if (lines.shift() !== token)
            return
        polling.stop()
        if (lines[0] === "unavailable") {
            stopTest("The SYNC Wi-Fi address tool is unavailable.")
            return
        }
        var eligible = []
        for (var i = 0; i < lines.length; ++i) {
            var entry = lines[i]
            var octets = entry.split(".")
            if (octets.length !== 4 || !/^\d{1,3}(\.\d{1,3}){3}$/.test(entry))
                continue
            if (octets.some(function(value) { return Number(value) > 255 }))
                continue
            var first = Number(octets[0])
            var second = Number(octets[1])
            if (first === 10 || (first === 172 && second >= 16 && second <= 31) ||
                (first === 192 && second === 168)) {
                eligible.push(entry)
            }
        }
        if (eligible.length === 0) {
            stopTest("No private Wi-Fi address found.")
        } else if (eligible.length === 1) {
            listenOn(eligible[0])
        } else {
            addresses = eligible
            statusText = "Choose the address assigned by your hotspot."
        }
    }

    function listenOn(address) {
        addresses = []
        statusText = "Opening the test listener..."
        timeout.restart()
        listener.setSource(Qt.resolvedUrl("NetworkListener.qml"), { "address": address, "code": code })
    }

    onVisibleChanged: if (!visible) stopTest("Link test stopped.")

    Loader {
        id: listener
        objectName: "networkProbeListener"
        onLoaded: {
            if (item.endpoint)
                screen.statusText = "Test from the iPhone before the timer ends."
        }
        onStatusChanged: {
            if (status === Loader.Error) {
                timeout.stop()
                screen.statusText = "Qt WebSockets could not load on SYNC."
            }
        }
    }

    Connections {
        target: listener.item
        onEndpointChanged: {
            if (listener.item.endpoint)
                screen.statusText = "Test from the iPhone before the timer ends."
        }
        onVerifiedChanged: {
            if (listener.item.verified) {
                timeout.stop()
                screen.statusText = "Link verified. Your iPhone reached SYNC."
            }
        }
    }

    Timer {
        id: polling
        interval: 400
        repeat: true
        property int ticks: 0
        onTriggered: {
            if (++ticks > 10) {
                screen.stopTest("No Wi-Fi report from FMods Tools.")
                return
            }
            var token = screen.attempt
            try {
                var request = new XMLHttpRequest()
                request.onreadystatechange = function() {
                    if (request.readyState === XMLHttpRequest.DONE)
                        screen.readReport(request.responseText, token)
                }
                request.open("GET", "file:///fs/tmpfs/syncplay-wifi.txt", true)
                request.send()
            } catch (error) {
                screen.stopTest("Wi-Fi report could not be read.")
            }
        }
    }

    Timer {
        id: timeout
        interval: 90000
        onTriggered: screen.stopTest("Link test timed out.")
    }

    Column {
        id: content
        anchors.centerIn: parent
        width: parent.width - 48
        spacing: 12

        Text {
            width: parent.width
            color: "#f5f7ff"
            font.pixelSize: 20
            wrapMode: Text.Wrap
            horizontalAlignment: Text.AlignHCenter
            text: screen.statusText
        }
        Text {
            width: parent.width
            color: "#a7d4ff"
            font.pixelSize: 22
            horizontalAlignment: Text.AlignHCenter
            text: {
                if (!listener.item || listener.item.verified) return ""
                if (!listener.item.endpoint && listener.item.errorText)
                    return listener.item.errorText
                return listener.item.endpoint ? listener.item.address + "  Code " + screen.code : ""
            }
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 8
            Repeater {
                model: screen.addresses
                Rectangle {
                    width: 146
                    height: 44
                    radius: 4
                    color: "#244980"
                    Text { anchors.centerIn: parent; text: modelData; color: "white" }
                    MouseArea { anchors.fill: parent; onClicked: screen.listenOn(modelData) }
                }
            }
        }
        Row {
            anchors.horizontalCenter: parent.horizontalCenter
            spacing: 10
            Repeater {
                model: ["Start link test", "Stop"]
                Rectangle {
                    objectName: "networkControl" + index
                    width: 146
                    height: 56
                    radius: 4
                    color: "#244980"
                    Text { anchors.centerIn: parent; text: modelData; color: "white"; font.pixelSize: 16 }
                    MouseArea {
                        anchors.fill: parent
                        onClicked: {
                            if (index === 0) screen.startTest()
                            else screen.stopTest("Link test stopped.")
                        }
                    }
                }
            }
        }
    }
}
