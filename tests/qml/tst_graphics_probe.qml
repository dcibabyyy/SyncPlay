import QtQuick 2.0
import QtTest 1.2
import "../../ui" as SyncPlay

Item {
    width: 800
    height: 480

    SyncPlay.GraphicsProbe {
        id: probe
        width: 800
        height: 480
    }

    SignalSpy {
        id: exitSpy
        target: probe
        signalName: "exitRequested"
    }

    TestCase {
        name: "GraphicsProbe"
        when: windowShown

        function test_pointer_resizing_and_exit() {
            mouseClick(probe, 400, 240)
            fuzzyCompare(probe.touchX, 0.5, 0.005)
            fuzzyCompare(probe.touchY, 0.5, 0.005)

            mouseClick(probe, 20, 240)
            fuzzyCompare(probe.touchX, 0.5, 0.005)
            fuzzyCompare(probe.touchY, 0.5, 0.005)

            probe.width = 640
            mousePress(probe, 480, 330)
            fuzzyCompare(probe.touchX, 0.75, 0.005)
            fuzzyCompare(probe.touchY, 0.75, 0.005)
            mouseMove(probe, 320, 240, 5, Qt.LeftButton)
            mouseRelease(probe, 320, 240)
            fuzzyCompare(probe.touchX, 0.5, 0.005)
            fuzzyCompare(probe.touchY, 0.5, 0.005)

            mouseClick(probe, 565, 450)
            tryCompare(exitSpy, "count", 1)
        }
    }
}
