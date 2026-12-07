import QtQuick 2.12
import QtQuick.Layouts 1.12
import QtQuick.Dialogs 1.3
import VlcVideo 1.0
import taoQuick 1.0
import "./"

// 单路视频面板：连接状态、重连和断流检测全部按实例隔离。
// Myvideo5 中创建导引头和 CCD 两个实例，二者可以同时后台出帧；
// showHeader=false 时由外层统一显示视频源选择和连接状态。
Rectangle {
    id: root
    width: 338
    height: 372
    color: "#e9f0f9"

    property string paneTitle: "视频"
    property string defaultUrl: ""
    property bool isCcd: false
    property string playerObjectName: ""
    property bool magnifierVisible: false
    property bool showHeader: true
    property bool templateSelectionArmed: false
    readonly property bool targetSelectionSupported:
        videoPlayer.targetSelectionSupported
    readonly property bool trackingSourceMatches:
        targetTracker.trackedSource === videoPlayer
    readonly property bool templateTrackingActive:
        targetSelectionSupported && targetTracker.tracking
        && trackingSourceMatches
    property real _templateSelectionX: 0
    property real _templateSelectionY: 0
    property real _templateSelectionWidth: 0
    property real _templateSelectionHeight: 0
    property bool _templateTrackingStarted: false

    readonly property var videoPlayerItem: videoPlayer
    readonly property bool streamConnected: _connected && !_stopped
    readonly property bool streamPlaying: _isPlaying && streamConnected
    signal magnifierToggleRequested()
    // 只有导引头画面的点击才应转发偏差像素；CCD 由视觉处理链生成目标中心。
    signal deviationPixelRequested(int frameX, int frameY)

    property bool _connected: false
    property bool _stopped: false
    property bool _isPlaying: false
    property bool _retrying: false
    property int _retryCount: 0
    readonly property int _maxRetries: 1
    property bool _failureDialogShown: false
    property real _lastWatchdogFrameSerial: 0
    property real _lastVideoFrameAt: 0
    readonly property int _streamStallTimeoutMs: 3000

    // 拖框只用显示坐标，继续直接显示实时 GPU 纹理。松手后才为模板跟踪回读。
    readonly property bool cpuFrameConsumer: isCcd && ccdYolo.enabled
                                             && ccdYolo.ready && streamPlaying
    onStreamPlayingChanged: {
        if (isCcd) ccdYolo.setStreamActive(streamPlaying)
    }
    onCpuFrameConsumerChanged: videoPlayer.setCpuFrameConsumer(cpuFrameConsumer)
    onTemplateSelectionArmedChanged:
        videoPlayer.targetSelectionMode = templateSelectionArmed
    onStreamConnectedChanged: {
        if (isCcd) {
            ccdData.setVideoStreamConnected(streamConnected)
        }
        if (!streamConnected && ownsTemplateTracking())
            cancelTemplateTracking()
    }

    // ========== 标题和连接状态 ==========
    RowLayout {
        id: paneHeader
        visible: root.showHeader
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.top: parent.top
        height: 26
        spacing: 6

        Text {
            text: root.paneTitle
            font.pixelSize: 18
            font.bold: true
            color: "#000000"
            Layout.alignment: Qt.AlignVCenter
        }

        Item { Layout.fillWidth: true }

        Rectangle {
            width: 10
            height: 10
            radius: 5
            Layout.alignment: Qt.AlignVCenter
            color: root._stopped ? "#9E9E9E"
                                : (root._connected
                                   ? (root._isPlaying ? "#4CAF50" : "#FF9800")
                                   : "#F44336")
        }

        Text {
            Layout.alignment: Qt.AlignVCenter
            font.pixelSize: 12
            color: "#333333"
            text: root._stopped ? "已停止"
                                : (root._connected
                                   ? (root._isPlaying ? "播放中" : "已就绪")
                                   : "未连接")
        }
    }

    // ========== 视频区域 ==========
    Rectangle {
        id: videoBorder
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.top: root.showHeader ? paneHeader.bottom : parent.top
        anchors.topMargin: root.showHeader ? 4 : 0
        height: root.showHeader ? 260 : 300
        color: "#202020"
        border.color: "#505050"
        border.width: 2
        radius: 8
    }

    VlcVideo {
        id: videoPlayer
        objectName: root.playerObjectName
        anchors.left: videoBorder.left
        anchors.leftMargin: 2
        anchors.right: videoBorder.right
        anchors.rightMargin: 2
        anchors.top: videoBorder.top
        anchors.topMargin: 2
        anchors.bottom: videoBorder.bottom
        anchors.bottomMargin: 2
    }

    Rectangle {
        visible: root.isCcd && root.streamConnected
        anchors.left: videoPlayer.left
        anchors.right: videoPlayer.right
        anchors.bottom: videoPlayer.bottom
        height: yoloStatus.implicitHeight + 8
        color: "#AA000000"
        z: 2
        Text {
            id: yoloStatus
            anchors.left: parent.left
            anchors.right: parent.right
            anchors.margins: 4
            anchors.verticalCenter: parent.verticalCenter
            color: ccdYolo.ready ? "#69F0AE" : "#FFB74D"
            font.pixelSize: 11
            wrapMode: Text.Wrap
            text: !ccdYolo.enabled ? "YOLO 识别已关闭"
                : (!ccdYolo.ready ? ccdYolo.status
                : "X100 YOLO  " + ccdYolo.count + " 个目标  "
                  + ccdYolo.inferenceMs.toFixed(1) + " ms  "
                  + ccdYolo.fps.toFixed(1) + " 次/秒")
        }
    }

    FileDialog {
        id: yoloModelDialog
        title: "选择 X100 编译模型 JSON（同目录需有 so、params、tar）"
        nameFilters: ["X100 model (*.json)"]
        onAccepted: yoloLabelsDialog.open()
    }
    FileDialog {
        id: yoloLabelsDialog
        title: "选择模型类别文件（每行一个类别）"
        nameFilters: ["Labels (*.names *.txt)", "All files (*)"]
        onAccepted: ccdYolo.importModel(yoloModelDialog.fileUrl, fileUrl)
    }

    // 拖动过程中显示真实控件坐标下的框选矩形。框选完成后的跟踪框
    // 由 StreamProcessor 绘入处理帧，避免旋转/裁剪后与图像坐标不一致。
    Item {
        anchors.fill: videoPlayer
        clip: true
        visible: root.targetSelectionSupported
        z: 1

        Rectangle {
            visible: root.templateSelectionArmed
                     && root._templateSelectionWidth > 0
                     && root._templateSelectionHeight > 0
            x: root._templateSelectionX
            y: root._templateSelectionY
            width: root._templateSelectionWidth
            height: root._templateSelectionHeight
            color: "transparent"
            border.color: "#00E676"
            border.width: 2
            antialiasing: true
        }

        Rectangle {
            visible: root.templateTrackingActive
            anchors.left: parent.left
            anchors.bottom: parent.bottom
            anchors.margins: 6
            width: trackingStatusText.implicitWidth + 12
            height: trackingStatusText.implicitHeight + 6
            color: "#99000000"
            radius: 3

            Text {
                id: trackingStatusText
                anchors.centerIn: parent
                color: targetTracker.status === 3 ? "#FFB74D"
                     : (targetTracker.status === 4 ? "#EF5350" : "#69F0AE")
                font.pixelSize: 11
                text: "模板跟踪: " + targetTracker.statusText
                      + "  " + (targetTracker.confidence * 100).toFixed(0) + "%"
            }
        }
    }

    Rectangle {
        id: stopOverlay
        anchors.fill: videoBorder
        color: "#000000"
        visible: false
        z: 1
    }

    Text {
        anchors.centerIn: videoBorder
        text: root._connected ? "" : "请设置视频流并点击「连接」"
        font.pixelSize: 16
        color: "#888888"
        z: 2
    }

    Timer {
        id: retryTimer
        interval: 2000
        repeat: false
        onTriggered: {
            root._retrying = false
            if (urlInput.text.trim() === "") {
                root._isPlaying = false
                return
            }
            root.connectToUrl(urlInput.text.trim(), true)
        }
    }

    Timer {
        id: streamWatchdog
        interval: 500
        repeat: true
        onTriggered: root.checkStreamAlive()
    }

    MessagePopup {
        id: connFailMsg
        onClosed: root._failureDialogShown = false
    }

    // ========== 操作区 ==========
    RowLayout {
        id: controlRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.top: videoBorder.bottom
        anchors.topMargin: 8
        height: 36
        spacing: 12

        CusButton_Blue {
            text: "停止"
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            onClicked: root.stopStream()
        }

        CusButton_Blue {
            visible: root.targetSelectionSupported
            text: root.templateSelectionArmed
                  ? "拖动框选..."
                  : (root.trackingSourceMatches ? "重新框选" : "框选目标")
            enabled: root.streamConnected
                     && root.targetSelectionSupported
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            onClicked: root.beginTemplateSelection()
        }

        CusButton_Blue {
            visible: root.isCcd
            text: ccdYolo.enabled ? "关闭识别" : "开启识别"
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            onClicked: ccdYolo.enabled = !ccdYolo.enabled
        }

        CusButton_Blue {
            visible: root.isCcd
            text: "导入模型"
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            onClicked: yoloModelDialog.open()
        }

        CusButton_Blue {
            text: root.magnifierVisible ? "关闭放大" : "🔍 放大"
            Layout.fillWidth: true
            Layout.preferredHeight: 40
            onClicked: root.magnifierToggleRequested()
        }
    }

    RowLayout {
        id: urlRow
        anchors.left: parent.left
        anchors.right: parent.right
        anchors.leftMargin: 12
        anchors.rightMargin: 12
        anchors.top: controlRow.bottom
        anchors.topMargin: 8
        height: 32
        spacing: 10

        Text {
            text: "视频流:"
            font.pixelSize: 16
            color: "#333333"
            Layout.alignment: Qt.AlignVCenter
        }

        CusTextField {
            id: urlInput
            Layout.fillWidth: true
            Layout.preferredHeight: 35
            font.pixelSize: 14
            onAccepted: root.connectToUrl(text.trim())
        }

        CusButton_Blue {
            text: root._connected ? "重连" : "连接"
            Layout.preferredWidth: 70
            Layout.preferredHeight: 32
            onClicked: root.connectToUrl(urlInput.text.trim())
        }
    }

    function connectToUrl(newUrl, isRetry) {
        if (newUrl === "")
            return

        retryTimer.stop()
        streamWatchdog.stop()
        _retrying = false
        if (!isRetry) {
            _retryCount = 0
            if (_failureDialogShown) {
                connFailMsg.close()
                _failureDialogShown = false
            }
        }

        _connected = false
        _stopped = false
        _isPlaying = false
        if (ownsTemplateTracking())
            cancelTemplateTracking()
        videoPlayer.ccdSource = isCcd
        videoPlayer.stop()
        // 相同 URL 重连时先清空，确保 mpv 强制重新加载。
        if (videoPlayer.source === newUrl)
            videoPlayer.source = ""
        videoPlayer.source = newUrl
        stopOverlay.visible = false
    }

    function stopStream() {
        retryTimer.stop()
        streamWatchdog.stop()
        _retrying = false
        _retryCount = 0
        videoPlayer.stop()
        videoPlayer.source = ""
        _connected = false
        _stopped = true
        _isPlaying = false
        if (ownsTemplateTracking())
            cancelTemplateTracking()
        stopOverlay.visible = true
    }

    function handleConnectionFailure(msg, notifyImmediately) {
        streamWatchdog.stop()
        _connected = false
        _stopped = false
        _isPlaying = false
        if (ownsTemplateTracking())
            cancelTemplateTracking()
        stopOverlay.visible = true
        if (_retrying)
            return

        const retryScheduled = _retryCount < _maxRetries
        if (retryScheduled) {
            _retryCount++
            _retrying = true
            retryTimer.start()
        }
        if (notifyImmediately || !retryScheduled) {
            connFailMsg.message = paneTitle + "：" + msg
            if (!connFailMsg.opened)
                connFailMsg.open()
            _failureDialogShown = true
        }
    }

    function checkStreamAlive() {
        if (_stopped || !_connected || !_isPlaying) {
            streamWatchdog.stop()
            return
        }

        const serial = videoPlayer.renderedFrameSerial()
        if (serial !== _lastWatchdogFrameSerial) {
            _lastWatchdogFrameSerial = serial
            _lastVideoFrameAt = Date.now()
            return
        }

        if (Date.now() - _lastVideoFrameAt >= _streamStallTimeoutMs) {
            streamWatchdog.stop()
            handleConnectionFailure(
                "视频流已中断，正在尝试重连，请检查网线或网络连接", true)
        }
    }

    function startStreamWatchdog() {
        _lastWatchdogFrameSerial = videoPlayer.renderedFrameSerial()
        _lastVideoFrameAt = Date.now()
        streamWatchdog.restart()
    }

    function beginTemplateSelection() {
        if (!streamConnected || !targetSelectionSupported)
            return

        if (templateSelectionArmed) {
            templateSelectionArmed = false
            _templateSelectionX = 0
            _templateSelectionY = 0
            _templateSelectionWidth = 0
            _templateSelectionHeight = 0
            return
        }

        if (_templateTrackingStarted)
            targetTracker.stopTracking()
        _templateTrackingStarted = false
        _templateSelectionX = 0
        _templateSelectionY = 0
        _templateSelectionWidth = 0
        _templateSelectionHeight = 0
        templateSelectionArmed = true
    }

    function cancelTemplateTracking() {
        const shouldStop = ownsTemplateTracking()
        templateSelectionArmed = false
        _templateTrackingStarted = false
        _templateSelectionX = 0
        _templateSelectionY = 0
        _templateSelectionWidth = 0
        _templateSelectionHeight = 0
        videoPlayer.targetSelectionMode = false
        if (shouldStop)
            targetTracker.stopTracking()
    }

    function ownsTemplateTracking() {
        return templateSelectionArmed || _templateTrackingStarted
                || trackingSourceMatches
    }

    Component.onCompleted: {
        urlInput.text = defaultUrl
        videoPlayer.ccdSource = isCcd
        videoPlayer.setCpuFrameConsumer(cpuFrameConsumer)
        if (isCcd)
            ccdData.setVideoStreamConnected(false)
    }

    Connections {
        target: videoPlayer

        onPlayingChanged: {
            console.log(root.paneTitle + " VlcVideo playing:", videoPlayer.playing)
        }

        onVideoReady: {
            console.log(root.paneTitle + "：检测到真实视频流，连接成功")
            root._connected = true
            root._stopped = false
            root._retrying = false
            root._retryCount = 0
            retryTimer.stop()
            videoPlayer.play()
            root._isPlaying = true
            stopOverlay.visible = false
            root.startStreamWatchdog()
            if (root._failureDialogShown)
                connFailMsg.message = root.paneTitle + "：视频流已恢复"
        }

        onEnded: {
            console.log(root.paneTitle + " VlcVideo：播放结束")
            const wasConnected = root._connected && !root._stopped
            streamWatchdog.stop()
            root._connected = false
            root._isPlaying = false
            stopOverlay.visible = true
            if (wasConnected) {
                root.handleConnectionFailure(
                    "视频流已中断，正在尝试重连，请检查网线或网络连接", true)
            }
        }

        onError: {
            console.log(root.paneTitle + " VlcVideo error:", errorMsg)
            if (root._stopped)
                return
            const wasConnected = root._connected
            root.handleConnectionFailure(
                "视频流连接失败，请检查视频源地址或网络后重试", wasConnected)
        }

        onStopped: {
            console.log(root.paneTitle + " VlcVideo：已停止")
            streamWatchdog.stop()
            root._isPlaying = false
            stopOverlay.visible = true
        }

        onReqDeviationToImg: {
            console.log(root.paneTitle + " 偏差像素请求: (" + frameX + ", " + frameY + ")")
            if (!root.isCcd && !root.targetSelectionSupported)
                root.deviationPixelRequested(frameX, frameY)
        }

        onTargetSelectionChanged: {
            root._templateSelectionX = x
            root._templateSelectionY = y
            root._templateSelectionWidth = width
            root._templateSelectionHeight = height
        }

        onTargetSelectionCompleted: {
            root.templateSelectionArmed = false
            root._templateSelectionX = 0
            root._templateSelectionY = 0
            root._templateSelectionWidth = 0
            root._templateSelectionHeight = 0
            root._templateTrackingStarted = true
            // targetSelectionCompleted 给出的是左上角坐标，而控制器要求
            // 目标中心坐标。这里必须补上半个框宽/框高，否则跟踪框会
            // 系统性向左上偏移。
            targetTracker.startTracking(
                        videoPlayer,
                        x + width / 2,
                        y + height / 2,
                        width,
                        height)
        }

        onErrorReadingPixel: {
            console.warn(root.paneTitle + " 读取像素失败:", message)
            if (root.targetSelectionSupported && root.templateSelectionArmed) {
                root.templateSelectionArmed = false
                root._templateSelectionWidth = 0
                root._templateSelectionHeight = 0
            }
        }
    }

    Connections {
        target: targetTracker
        onTrackingChanged: {
            if (!targetTracker.tracking && root._templateTrackingStarted) {
                root._templateTrackingStarted = false
                root.templateSelectionArmed = false
            }
        }
    }

    Connections {
        target: videoPlayer
        onTargetSelectionSupportedChanged: {
            if (!root.targetSelectionSupported
                    && root.ownsTemplateTracking()) {
                root.cancelTemplateTracking()
            }
        }
    }
}
