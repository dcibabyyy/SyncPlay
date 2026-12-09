import QtQuick 2.0
import QtQuick.Window 2.0

Window {
    id: window
    title: "SyncPlay graphics probe"
    width: 800
    height: 480
    minimumWidth: 360
    minimumHeight: 200
    visible: true

    GraphicsProbe {
        anchors.fill: parent
        onExitRequested: window.close()
    }
}
