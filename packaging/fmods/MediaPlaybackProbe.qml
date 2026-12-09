import QtQuick 2.0
import QtMultimedia 5.0

Item {
    id: playback

    property string mode
    property alias player: player
    property bool finished: player.status === MediaPlayer.EndOfMedia ||
                            player.status === MediaPlayer.InvalidMedia ||
                            player.error !== MediaPlayer.NoError ||
                            videoSurface.status === Loader.Error
    property string statusText: {
        var label = mode === "video" ? "H.264 video" : "PCM tone"
        if (videoSurface.status === Loader.Error)
            return "Video output could not load."
        if (player.error !== MediaPlayer.NoError || player.status === MediaPlayer.InvalidMedia)
            return label + " error: " + (player.errorString || player.error)
        if (player.status === MediaPlayer.EndOfMedia)
            return label + " finished."
        if (player.playbackState === MediaPlayer.PlayingState)
            return label + " playing at " + player.position + " ms."
        return "Opening " + label + "..."
    }

    function start() {
        if (mode === "video") {
            videoSurface.setSource(Qt.resolvedUrl("MediaVideoOutput.qml"), { "source": player })
        } else {
            player.play()
        }
    }

    function stop() {
        player.stop()
    }

    MediaPlayer {
        id: player
        autoLoad: false
        muted: playback.mode === "video"
        source: playback.mode === "video" ? "test-video.mp4" : "test-tone.wav"
    }

    Loader {
        id: videoSurface
        anchors.fill: parent
        onLoaded: player.play()
    }
}
