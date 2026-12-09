import QtQuick 2.0

// SyncPlay Monitor (optional app, revision 65). It shows whether SYNC read
// the SyncPlay drive, what the drive is doing, and when SYNC must be
// restarted. The drive's script, the installed service and the receiver
// write their state to /fs/tmpfs/syncplay-usb-status.txt (RAM, cleared when
// SYNC restarts); this screen reads it twice a second.
Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string statusPath: "file:///fs/tmpfs/syncplay-usb-status.txt"
    property string checkPath: "file:///fs/tmpfs/syncplay-monitor-check.txt"
    property string lastContent: ""
    property bool fresh: false
    property string fileCheck: "Checking file access…"
    property string headline: "Waiting for the SyncPlay drive."
    property string advice: "Insert the SyncPlay USB drive. This screen changes as soon as SYNC reads it."
    property color accent: "#9CA3AF"
    property bool restartNeeded: false
    property int secondsSinceChange: 0

    function field(text, name) {
        var lines = text.replace(/\r/g, "").split("\n")
        for (var i = 0; i < lines.length; ++i) {
            if (lines[i].indexOf(name + "=") === 0)
                return lines[i].substring(name.length + 1)
        }
        return ""
    }

    readonly property string restartAdvice:
        "Remove the drive, then restart SYNC: hold Power and Seek Up until the screen goes black."

    function show(text) {
        var state = field(text, "state")
        var detail = field(text, "detail")
        secondsSinceChange = 0
        restartNeeded = false
        if (state === "script_started") {
            headline = "Drive read. SyncPlay is running."
            advice = "Keep the drive plugged in and wait for the next step."
            accent = "#60A5FA"
        } else if (state === "installing" || state === "service") {
            headline = "Installing…"
            advice = "Do not plug in the iPhone and do not remove the drive."
            accent = "#FBBF24"
        } else if (state === "theme") {
            headline = "Copying files (read-only)…"
            advice = "Do not remove the drive."
            accent = "#FBBF24"
        } else if (state === "waiting_iphone") {
            headline = "Ready. Plug in your iPhone."
            advice = "Unlocked, in the car's USB port."
            accent = "#34D399"
        } else if (state === "trust_iphone") {
            headline = "Tap Trust on the iPhone."
            advice = "Then enter your passcode. This is needed only once."
            accent = "#FBBF24"
        } else if (state === "unlock_iphone") {
            headline = "Unlock your iPhone."
            advice = "CarPlay continues as soon as it is unlocked."
            accent = "#FBBF24"
        } else if (state === "replug_iphone") {
            headline = "Unplug and replug the iPhone."
            advice = "Once. Leave the drive where it is."
            accent = "#FBBF24"
        } else if (state === "iphone_found" || state === "attached" || state === "request_sent") {
            headline = "Connecting to the iPhone…"
            advice = "Do not touch anything."
            accent = "#60A5FA"
        } else if (state === "direct") {
            headline = "CarPlay is running."
            advice = "Open the CarPlay app."
            accent = "#34D399"
        } else if (state === "dce_test") {
            headline = "Testing the video decoder…"
            advice = "About 30 seconds."
            accent = "#60A5FA"
        } else if (state === "finished") {
            if (detail.indexOf("uninstalled") >= 0) {
                headline = "SyncPlay service removed."
                advice = restartAdvice
                restartNeeded = true
                accent = "#34D399"
            } else if (detail.indexOf("installed") >= 0) {
                headline = "Installed. Restart SYNC now."
                advice = restartAdvice
                restartNeeded = true
                accent = "#34D399"
            } else if (detail.indexOf("up to date") >= 0) {
                headline = "Already up to date."
                advice = "You can remove the drive. No restart needed."
                accent = "#34D399"
            } else if (detail.indexOf("failed") >= 0 || detail.indexOf("stopped") >= 0) {
                headline = "Stopped."
                advice = "Remove the drive and check the SyncPlay report on it. Result: " +
                         (detail !== "" ? detail : "see the report")
                accent = "#F87171"
            } else {
                headline = "CarPlay session ended."
                advice = "Unplug and replug the iPhone to start again."
                accent = "#9CA3AF"
            }
        } else {
            headline = "State: " + state
            advice = detail
            accent = "#9CA3AF"
        }
    }

    function poll() {
        var request = new XMLHttpRequest()
        request.onreadystatechange = function() {
            if (request.readyState !== XMLHttpRequest.DONE)
                return
            var text = request.responseText
            if (text !== "" && text !== lastContent) {
                fresh = lastContent !== ""
                lastContent = text
                show(text)
            }
        }
        try {
            request.open("GET", statusPath, true)
            request.send()
        } catch (error) {
        }
    }

    // Write a token and read it back, so the screen states whether this
    // SYNC build lets apps read files at all.
    function checkFiles() {
        var token = "syncplay-" + String(new Date().getTime())
        try {
            var writer = new XMLHttpRequest()
            writer.open("PUT", checkPath, true)
            writer.onreadystatechange = function() {
                if (writer.readyState !== XMLHttpRequest.DONE)
                    return
                var reader = new XMLHttpRequest()
                reader.onreadystatechange = function() {
                    if (reader.readyState !== XMLHttpRequest.DONE)
                        return
                    fileCheck = reader.responseText.indexOf(token) === 0 ?
                        "File access: OK" : "File access: FAILED (the Monitor cannot show anything)"
                }
                reader.open("GET", checkPath, true)
                reader.send()
            }
            writer.send(token)
        } catch (error) {
            fileCheck = "File access: FAILED (" + error + ")"
        }
    }

    Timer {
        interval: 500
        running: true
        repeat: true
        triggeredOnStart: true
        onTriggered: screen.poll()
    }

    Timer {
        interval: 1000
        running: screen.fresh
        repeat: true
        onTriggered: screen.secondsSinceChange += 1
    }

    Component.onCompleted: checkFiles()

    Text {
        id: title
        anchors.top: parent.top
        anchors.topMargin: 84
        anchors.horizontalCenter: parent.horizontalCenter
        text: "SyncPlay Monitor"
        color: "#E5E7EB"
        font.pixelSize: 24
    }

    Rectangle {
        anchors.top: title.bottom
        anchors.topMargin: 24
        anchors.horizontalCenter: parent.horizontalCenter
        width: parent.width - 80
        height: 200
        radius: 12
        color: "#1F2937"
        border.color: screen.accent
        border.width: 4

        Text {
            id: headlineText
            objectName: "monitorHeadline"
            anchors.top: parent.top
            anchors.topMargin: 28
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: 24
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: screen.headline
            color: screen.accent
            font.pixelSize: 34
            font.bold: true
        }

        Text {
            anchors.top: headlineText.bottom
            anchors.topMargin: 18
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: 24
            horizontalAlignment: Text.AlignHCenter
            wrapMode: Text.WordWrap
            text: screen.advice
            color: "#E5E7EB"
            font.pixelSize: 22
        }
    }

    Rectangle {
        objectName: "monitorRestart"
        visible: screen.restartNeeded
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 104
        anchors.horizontalCenter: parent.horizontalCenter
        width: restartText.width + 40
        height: 40
        radius: 20
        color: "#FBBF24"

        Text {
            id: restartText
            anchors.centerIn: parent
            text: "SYNC restart needed"
            color: "#111827"
            font.pixelSize: 20
            font.bold: true
        }
    }

    Text {
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 72
        anchors.horizontalCenter: parent.horizontalCenter
        text: screen.fileCheck + (screen.fresh ? "   ·   updated " +
              screen.secondsSinceChange + " s ago" : "")
        color: "#9CA3AF"
        font.pixelSize: 16
    }
}
