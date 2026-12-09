# Generated media fixtures

The fixtures are synthetic and contain no phone recordings or personal data. `test-pattern.mp4` contains three seconds of H.264 with an AAC test tone. `test-video.mp4` contains the same H.264 stream without an audio track. `test-tone.wav` contains one second of a quiet 440 Hz PCM tone for standalone playback checks.

Regenerate with `node scripts/make-media-fixtures.mjs /path/to/ffmpeg` and an FFmpeg build providing `libx264` and AAC. Verify each file with `ffprobe -v error -show_streams FILE`. The exact serialized output can change with the encoder version.
