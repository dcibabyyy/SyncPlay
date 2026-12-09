# Local graphics probe

For desktop Qt 5 installations with Qt Quick and Qt Quick Window, run `qmlscene ui/LauncherPreview.qml` from the project root. The application shows a generated 16:9 test card, a moving marker, and normalized coordinates over the image. Resize the window to exercise aspect-fit and drag over the test card to exercise input. Exit with **Exit probe**. The update count measures timer callbacks. Measuring frames actually presented requires instrumentation in an approved compositor context.

`GraphicsProbe.qml` is embeddable. `LauncherPreview.qml` creates a desktop window. The probe renders generated graphics and handles pointer input. The owner verified rendering, animation, touch responses and exit to Custom Apps on the 2016 G-Series APIM with Loader 2.4. [Vehicle evidence](../docs/STATUS.md#vehicle-evidence)

An eventual native launcher must route exit through the authorized OEM application lifecycle and yield display priority to the OEM UI. Verify camera, parking notices, and foreground restoration before testing any video on the vehicle.

An optional desktop playback probe uses Qt 5 Multimedia. Run `qmlscene ui/MediaPreview.qml` with the [generated fixtures](../fixtures/README.md). The MP4 playback and PCM playback each stop the previous stream. The window releases both on exit. The separate APIM Media Test confirmed local H.264 playback and audible PCM. The decoder backend and live audio routing remain open.

The [vehicle Media Test package](../packaging/fmods/README.md#media-test) uses a video-only H.264 sample and a separate PCM tone. The QML interface can open even if its optional playback component fails to load.

## Desktop tests

With Qt 5 Quick Test, Qt Multimedia, and local decoder plugins, run `qmltestrunner -input tests/qml` from the project root. The tests exercise pointer positioning, a drag after resizing, inputs in the margin, closing, and the H.264/AAC-to-PCM playback controls.

The Linux GStreamer control test can use a discard sink without audio hardware:

```sh
QT_QPA_PLATFORM=offscreen QT_QUICK_BACKEND=software \
  QT_GSTREAMER_PLAYBIN_AUDIOSINK=fakesink qmltestrunner -input tests/qml
```

Video frame presentation was verified separately in a muted desktop Qt run with OpenGL. The discard sink verifies desktop playback completion and cleanup. The owner confirmed physical output from the PCM test. OEM priority and session-specific routing require separate tests.
