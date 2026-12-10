import QtQuick 2.12
import VlcVideo 1.0

// 放大镜固定在主窗口的场景图中，避免第二个 QQuickWindow 创建独立的
// OpenGL context 和渲染表面。窗口显示/隐藏只切换 visible，不销毁资源。
Item {
    id: overlay

    property var frameSource: null
    property string titleText: "放大"
    property bool overlayActive: false
    property real sizeScale: 1.0
    readonly property bool selectionMode: frameSource !== null
                                         && frameSource.targetSelectionMode
    property rect selectionRect: Qt.rect(0, 0, 0, 0)

    width: parent ? Math.max(320, parent.width * 0.40 * sizeScale) : 800
    height: parent ? Math.max(240, parent.height * 0.40 * sizeScale) : 500
    x: parent ? (parent.width - width) / 2 : 0
    y: parent ? (parent.height - height) / 2 : 0
    visible: false
    z: overlayActive ? 1100 : 1000
    clip: true

    signal activated()

    function activate() {
        if (!overlayActive) {
            overlayActive = true
            activated()
        }
    }

    function deactivate() {
        overlayActive = false
    }

    function ensureWithinBounds() {
        if (!parent)
            return
        x = Math.max(0, Math.min(x, parent.width - width))
        y = Math.max(0, Math.min(y, parent.height - height))
    }

    function cancelSelectionGesture() {
        if (interactionArea) {
            if (interactionArea.selectionGesture && frameSource)
                frameSource.cancelTargetSelection()
            interactionArea.selectionGesture = false
        }
        selectionRect = Qt.rect(0, 0, 0, 0)
    }

    onVisibleChanged: {
        if (visible) {
            activate()
            ensureWithinBounds()
            videoFrame.update()
        } else {
            cancelSelectionGesture()
        }
    }

    onWidthChanged: {
        cancelSelectionGesture()
        ensureWithinBounds()
    }
    onHeightChanged: {
        cancelSelectionGesture()
        ensureWithinBounds()
    }
    onSelectionModeChanged: {
        if (!selectionMode)
            selectionRect = Qt.rect(0, 0, 0, 0)
    }

    Rectangle {
        anchors.fill: parent
        color: "#000000"
        border.color: "#707070"
        border.width: 2
        radius: 6
    }

    VlcFrame {
        id: videoFrame
        anchors.fill: parent
        source: overlay.frameSource
        zoomFactor: 1.0
    }

    Rectangle {
        x: overlay.selectionRect.x
        y: overlay.selectionRect.y
        width: overlay.selectionRect.width
        height: overlay.selectionRect.height
        visible: overlay.selectionMode && width > 0 && height > 0
        color: "transparent"
        border.color: "#00E676"
        border.width: 2
        antialiasing: true
    }

    // 框选时左键交给视频源，平时左键移动放大窗；右键统一取消框选/跟踪。
    MouseArea {
        id: interactionArea
        property bool selectionGesture: false
        property bool moveGesture: false
        anchors.fill: parent
        cursorShape: overlay.selectionMode ? Qt.CrossCursor : Qt.SizeAllCursor
        acceptedButtons: Qt.LeftButton | Qt.RightButton
        drag.target: moveGesture && !overlay.selectionMode ? overlay : null
        drag.axis: Drag.XAndYAxis
        drag.minimumX: 0
        drag.maximumX: Math.max(0, overlay.parent.width - overlay.width)
        drag.minimumY: 0
        drag.maximumY: Math.max(0, overlay.parent.height - overlay.height)
        onPressed: {
            overlay.activate()
            moveGesture = mouse.button === Qt.LeftButton && !overlay.selectionMode
            if (mouse.button === Qt.RightButton) {
                if (overlay.frameSource && overlay.frameSource.targetSelectionSupported)
                    overlay.frameSource.cancelTargetSelection()
                return
            }
            selectionGesture = overlay.selectionMode
            if (selectionGesture)
                overlay.frameSource.beginTargetSelection(videoFrame, mouse.x, mouse.y)
        }
        onPositionChanged: {
            if (selectionGesture && overlay.frameSource)
                overlay.frameSource.updateTargetSelection(videoFrame, mouse.x, mouse.y)
        }
        onReleased: {
            if (mouse.button === Qt.LeftButton) {
                if (selectionGesture && overlay.frameSource)
                    overlay.frameSource.completeTargetSelection(videoFrame, mouse.x, mouse.y)
                selectionGesture = false
                moveGesture = false
            }
        }
        onCanceled: {
            overlay.cancelSelectionGesture()
            moveGesture = false
        }
        onWheel: {
            if (overlay.selectionMode || selectionGesture) {
                wheel.accepted = true
                return
            }
            if (!overlay.parent || wheel.angleDelta.y === 0)
                return

            const oldCenterX = overlay.x + overlay.width / 2
            const oldCenterY = overlay.y + overlay.height / 2
            const step = wheel.angleDelta.y > 0 ? 1.10 : 0.90
            overlay.sizeScale = Math.max(0.50, Math.min(2.00,
                                                        overlay.sizeScale * step))
            // 围绕当前放大窗中心缩放，避免每次滚轮都向同一角扩大。
            overlay.x = oldCenterX - overlay.width / 2
            overlay.y = oldCenterY - overlay.height / 2
            overlay.ensureWithinBounds()
            wheel.accepted = true
        }
    }

    Rectangle {
        anchors.left: parent.left
        anchors.top: parent.top
        anchors.leftMargin: 8
        anchors.topMargin: 8
        width: titleLabel.implicitWidth + 16
        height: 28
        radius: 5
        color: "#CC333333"
        z: 10

        Text {
            id: titleLabel
            anchors.centerIn: parent
            text: overlay.titleText
            color: "#FFFFFF"
            font.pixelSize: 14
            font.bold: true
        }
    }

    Rectangle {
        width: 32
        height: 32
        radius: 16
        anchors.right: parent.right
        anchors.top: parent.top
        anchors.rightMargin: 8
        anchors.topMargin: 8
        color: closeArea.pressed ? "#CC666666" : "#CC333333"
        z: 10

        Text {
            anchors.centerIn: parent
            text: "✕"
            color: "#FFFFFF"
            font.pixelSize: 20
            font.bold: true
        }

        MouseArea {
            id: closeArea
            anchors.fill: parent
            cursorShape: Qt.PointingHandCursor
            onClicked: {
                overlay.visible = false
                overlay.activate()
            }
        }
    }

    TrackingStatusOverlay {
        videoSource: overlay.frameSource
        fontPixelSize: 14
        anchors.margins: 8
        z: 10
    }

    // 只在视频真正渲染出新帧时重绘，不再以固定 60 Hz 空跑。
    Connections {
        target: overlay.frameSource
        onFrameRendered: {
            if (overlay.visible)
                videoFrame.update()
        }
        onStopped: overlay.visible = false
        onTargetSelectionChanged: {
            if (view === videoFrame)
                overlay.selectionRect = Qt.rect(x, y, width, height)
        }
    }

    Connections {
        target: overlay.parent
        onWidthChanged: overlay.ensureWithinBounds()
        onHeightChanged: overlay.ensureWithinBounds()
    }
}
