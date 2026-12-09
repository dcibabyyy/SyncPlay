import QtQuick 2.0
import QtWebSockets 1.0

Item {
    id: link
    property string address
    property string code
    property int port: 8765
    property var peer: null
    property bool verified: false
    property string errorText: server.errorString
    property string endpoint: server.url.toString()

    WebSocketServer {
        id: server
        host: link.address
        port: link.port
        name: "SyncPlay Link Test"
        listen: link.address !== "" && !link.verified
        accept: listen
        onClientConnected: {
            if (link.peer || link.verified) {
                webSocket.active = false
            } else {
                link.peer = webSocket
            }
        }
    }

    Connections {
        target: link.peer
        onTextMessageReceived: {
            if (message === "syncplay:" + link.code) {
                link.peer.sendTextMessage("syncplay-ok:" + link.code)
                confirmDelay.restart()
            } else {
                link.peer.active = false
                link.peer = null
            }
        }
        onStatusChanged: {
            if (!confirmDelay.running && (status === WebSocket.Closed || status === WebSocket.Error)) {
                link.peer = null
            }
        }
    }

    Timer {
        id: confirmDelay
        interval: 500
        onTriggered: {
            link.verified = true
            var client = link.peer
            link.peer = null
            if (client) client.active = false
        }
    }
}
