import QtQuick 2.12

// 状态文字单独绘制，不随视频纹理的垂直翻转、旋转或裁剪改变方向。
Rectangle {
    id: root

    property var videoSource: null
    property int fontPixelSize: 11

    visible: videoSource !== null && videoSource.targetSelectionSupported
             && targetTracker.tracking && targetTracker.trackedSource === videoSource
    anchors.left: parent.left
    anchors.bottom: parent.bottom
    anchors.margins: 6
    width: Math.min(statusLabel.implicitWidth + 12,
                    Math.max(0, parent.width - anchors.margins * 2))
    height: statusLabel.implicitHeight + 6
    color: "#99000000"
    radius: 3

    Text {
        id: statusLabel
        anchors.fill: parent
        anchors.leftMargin: 6
        anchors.rightMargin: 6
        verticalAlignment: Text.AlignVCenter
        elide: Text.ElideRight
        color: targetTracker.status === 3 ? "#FFB74D"
             : (targetTracker.status === 4 ? "#EF5350" : "#69F0AE")
        font.pixelSize: root.fontPixelSize
        text: targetTracker.status === 4
              ? "目标丢失，请重新框选"
              : "模板跟踪：" + targetTracker.statusText
                + "  " + (targetTracker.confidence * 100).toFixed(0) + "%"
    }
}
