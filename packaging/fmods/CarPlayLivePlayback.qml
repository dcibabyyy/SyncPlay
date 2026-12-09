import QtQuick 2.0
import QtMultimedia 5.0

// Plays one live route of the CarPlay screen (revision 29) and says what
// the player does: its status, buffer, position, errors and how long the
// route has been open, so the owner can report it. Kept apart from
// SyncPlayLive.qml so a missing Qt Multimedia only fails this Loader.
Item {
    id: playback

    property string source
    property string label
    property int openSeconds: 0
    property string statusText: {
        if (videoSurface.status === Loader.Error)
            return label + " : la sortie vidéo n'a pas pu se charger."
        var text = label + " : " + statusName(player.status)
        if (player.error !== MediaPlayer.NoError)
            text += ", erreur « " + (player.errorString || player.error) + " »"
        if (player.status === MediaPlayer.Buffering || player.status === MediaPlayer.Stalled)
            text += ", tampon " + Math.round(player.bufferProgress * 100) + " %"
        text += ", position " + (player.position / 1000).toFixed(1) + " s"
        text += ", ouvert depuis " + openSeconds + " s"
        if (player.playbackState === MediaPlayer.PlayingState && !player.hasVideo)
            text += ", pas d'image"
        return text + "."
    }

    function statusName(status) {
        switch (status) {
        case MediaPlayer.NoMedia: return "pas de média"
        case MediaPlayer.Loading: return "ouverture"
        case MediaPlayer.Loaded: return "ouvert"
        case MediaPlayer.Buffering: return "mise en tampon"
        case MediaPlayer.Stalled: return "bloqué"
        case MediaPlayer.Buffered: return "lecture"
        case MediaPlayer.EndOfMedia: return "fin du flux"
        case MediaPlayer.InvalidMedia: return "média refusé"
        }
        return "état inconnu"
    }

    function start() {
        videoSurface.setSource(Qt.resolvedUrl("MediaVideoOutput.qml"), { "source": player })
    }

    function stop() {
        player.stop()
    }

    MediaPlayer {
        id: player
        autoLoad: false
        muted: true
        source: playback.source
    }

    Timer {
        interval: 1000
        running: true
        repeat: true
        onTriggered: playback.openSeconds++
    }

    Loader {
        id: videoSurface
        anchors.fill: parent
        onLoaded: player.play()
    }
}
