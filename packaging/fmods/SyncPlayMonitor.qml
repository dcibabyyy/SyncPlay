import QtQuick 2.0

// On-screen status for SyncPlay USB diagnostics. Open this app before the
// test. The USB wrapper and the native probe write their state to
// /fs/tmpfs/syncplay-usb-status.txt; this screen reads it twice a second and
// tells the owner what to plug in or remove. Messages are in French for the
// vehicle owner.
Rectangle {
    id: screen
    width: 800
    height: 480
    color: "#111827"

    property string statusPath: "file:///fs/tmpfs/syncplay-usb-status.txt"
    property string checkPath: "file:///fs/tmpfs/syncplay-monitor-check.txt"
    property string lastContent: ""
    property bool baselineTaken: false
    property bool fresh: false
    property string fileCheck: "Vérification de la lecture de fichiers…"
    property string headline: "En attente d'un test SyncPlay."
    property string advice: "Branche la clé USB du test. Ce message changera dès que le test démarre."
    property color accent: "#9CA3AF"
    property int secondsSinceChange: 0

    function field(text, name) {
        var lines = text.replace(/\r/g, "").split("\n")
        for (var i = 0; i < lines.length; ++i) {
            if (lines[i].indexOf(name + "=") === 0)
                return lines[i].substring(name.length + 1)
        }
        return ""
    }

    function show(text) {
        var state = field(text, "state")
        var detail = field(text, "detail")
        secondsSinceChange = 0
        if (state === "script_started") {
            headline = "Test démarré."
            advice = "Ne débranche pas la clé. Attends la prochaine consigne."
            accent = "#60A5FA"
        } else if (state === "waiting_iphone") {
            headline = "Branche l'iPhone maintenant."
            advice = "Déverrouillé, dans l'autre port USB."
            accent = "#34D399"
        } else if (state === "iphone_found") {
            headline = "iPhone détecté."
            advice = "Recherche d'une interface libre. Ne touche à rien."
            accent = "#60A5FA"
        } else if (state === "replug_iphone") {
            headline = "Débranche puis rebranche l'iPhone."
            advice = "Maintenant, une seule fois. La clé reste branchée."
            accent = "#FBBF24"
        } else if (state === "attached") {
            headline = "Interface USB obtenue."
            advice = "Lecture de l'iPhone en cours. Ne touche à rien."
            accent = "#60A5FA"
        } else if (state === "request_sent") {
            headline = "Requête CarPlay envoyée."
            advice = "L'iPhone peut se déconnecter et se reconnecter. Ne touche à rien."
            accent = "#60A5FA"
        } else if (state === "finished") {
            if (detail.indexOf("carplay_configuration_listed") >= 0) {
                headline = "Terminé : mode CarPlay détecté !"
                accent = "#34D399"
            } else if (detail.indexOf("completed") >= 0 || detail.indexOf("passed") >= 0) {
                headline = "Terminé."
                accent = "#34D399"
            } else {
                headline = "Test arrêté."
                accent = "#F87171"
            }
            advice = "Retire la clé, puis débranche et rebranche l'iPhone. Résultat : " +
                     (detail !== "" ? detail : "voir le rapport sur la clé")
        } else {
            headline = "État inconnu : " + state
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
            if (!baselineTaken) {
                // Whatever is there when the app opens belongs to an earlier run.
                baselineTaken = true
                lastContent = text
                return
            }
            if (text !== "" && text !== lastContent) {
                lastContent = text
                fresh = true
                show(text)
            }
        }
        try {
            request.open("GET", statusPath, true)
            request.send()
        } catch (error) {
            baselineTaken = true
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
                        "Lecture de fichiers : OK" : "Lecture de fichiers : ÉCHEC (le moniteur ne pourra rien afficher)"
                }
                reader.open("GET", checkPath, true)
                reader.send()
            }
            writer.send(token)
        } catch (error) {
            fileCheck = "Lecture de fichiers : ÉCHEC (" + error + ")"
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
        text: "SyncPlay - Moniteur de test"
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

    Text {
        anchors.bottom: parent.bottom
        anchors.bottomMargin: 72
        anchors.horizontalCenter: parent.horizontalCenter
        text: screen.fileCheck + (screen.fresh ? "   ·   mis à jour il y a " +
              screen.secondsSinceChange + " s" : "")
        color: "#9CA3AF"
        font.pixelSize: 16
    }
}
