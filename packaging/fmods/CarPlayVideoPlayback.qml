import QtQuick 2.0
import QtMultimedia 5.0

// Plays the CarPlay screen the USB probe recorded into RAM (revision 28).
// Kept apart from SyncPlayVideo.qml so a missing Qt Multimedia only fails
// this Loader, as in the media test that passed on the APIM.
Item {
    id: playback

    property string source
    property bool finished: player.status === MediaPlayer.EndOfMedia ||
                            player.status === MediaPlayer.InvalidMedia ||
                            player.error !== MediaPlayer.NoError ||
                            videoSurface.status === Loader.Error
    property string statusText: {
        if (videoSurface.status === Loader.Error)
            return "The video output could not be loaded."
        if (player.error !== MediaPlayer.NoError || player.status === MediaPlayer.InvalidMedia)
            return "Player error: " + (player.errorString || player.error)
        if (player.status === MediaPlayer.EndOfMedia)
            return "End of the video (" + player.duration + " ms)."
        if (player.playbackState === MediaPlayer.PlayingState)
            return "Playing: " + player.position + " / " + player.duration + " ms"
        return "Opening the video…"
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

    Loader {
        id: videoSurface
        anchors.fill: parent
        onLoaded: player.play()
    }
}
