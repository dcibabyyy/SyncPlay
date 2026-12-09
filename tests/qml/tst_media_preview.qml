import QtQuick 2.0
import QtMultimedia 5.0
import QtTest 1.2
import "../../ui" as SyncPlay

Item {
    Component {
        id: preview
        SyncPlay.MediaPreview {}
    }

    TestCase {
        name: "MediaPreview"
        when: windowShown

        function test_play_switch_and_exit() {
            var window = createTemporaryObject(preview, null)
            verify(window !== null)
            var video = findChild(window.contentItem, "mediaVideo")
            var tone = findChild(window.contentItem, "mediaTone")
            var playVideo = findChild(window.contentItem, "mediaControl0")
            var playTone = findChild(window.contentItem, "mediaControl1")
            var exitProbe = findChild(window.contentItem, "mediaControl2")
            verify(video && tone && playVideo && playTone && exitProbe)

            mouseClick(playVideo)
            tryVerify(function() {
                return video.hasVideo && video.hasAudio && video.position > 0
            }, 5000, "The H.264/AAC fixture must advance through Qt Multimedia")
            mouseClick(playTone)
            tryCompare(video, "playbackState", MediaPlayer.StoppedState, 1500)
            tryCompare(tone, "status", MediaPlayer.EndOfMedia, 5000)
            verify(tone.hasAudio && tone.duration >= 900, "The PCM fixture must reach its end")

            mouseClick(playVideo)
            tryCompare(video, "playbackState", MediaPlayer.PlayingState, 3000)
            mouseClick(exitProbe)
            tryCompare(window, "visible", false, 2000)
            compare(video.playbackState, MediaPlayer.StoppedState)
            compare(tone.playbackState, MediaPlayer.StoppedState)
            compare(video.error, MediaPlayer.NoError)
            compare(tone.error, MediaPlayer.NoError)
        }
    }
}
