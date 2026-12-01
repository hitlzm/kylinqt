// streamprocessor.cpp — 从 VlcVideoItem 取帧 → ONNX 检测 → 回传显示
//
// ══════════════════════════════════════════════════════════════════════════════
//  数据流
// ══════════════════════════════════════════════════════════════════════════════
//
//  本文件运行在【工作线程】中。
//  不拉流、不解码——帧来源和最终显示均由 VlcVideoItem 负责。
//
// ┌──────────────────────────────────────────────────────────────────────────┐
// │ 步骤① 取帧                             （工作线程 / QTimer）             │
// │   m_videoSource->grabFrame()                                             │
// │   → libvlc 最新解码帧的深拷贝（RGBA QImage，线程安全）                    │
// │                                                                          │
// │ 步骤② QImage → cv::Mat 转换            （工作线程）                       │
// │   cv::Mat rgbaMat → cv::cvtColor(RGBA2BGR) → cv::Mat frame (BGR)        │
// │                                                                          │
// │ 步骤③ 基础图像处理【可选】             （工作线程）                       │
// │   applyImageProcessing(frame)                                            │
// │                                                                          │
// │ 步骤④ ONNX YOLOv3-tiny 推理            （工作线程）                       │
// │   m_detector.detect(frame, detections)                                    │
// │                                                                          │
// │ 步骤⑤ 绘制检测框                       （工作线程）                       │
// │   drawDetections(frame, detections)                                       │
// │                                                                          │
// │ 步骤⑥ 回传 + 广播                      （工作线程 → 主线程）              │
// │   cv::Mat → QImage(RGB) 转换                                             │
// │   m_videoSource->submitProcessedFrame(img)  — 回传 VlcVideoItem 显示      │
// │   emit frameReady(img)                     — 同时对外广播                 │
// └──────────────────────────────────────────────────────────────────────────┘
//
// ══════════════════════════════════════════════════════════════════════════════

#include "streamprocessor.h"
#include "cvconvert.h"
#include "vlcvideo/VlcVideoItem.h"
#include <QDebug>
#include <QElapsedTimer>
#include <QThread>
#include <opencv2/imgproc.hpp>

// ══════════════════════════════════════════════════════════════════════════════
// 构造 / 析构
// ══════════════════════════════════════════════════════════════════════════════

StreamProcessor::StreamProcessor(QObject *parent)
    : QObject(parent)
    , m_running(false)
{
}

StreamProcessor::~StreamProcessor() {
    stop();
}

// ══════════════════════════════════════════════════════════════════════════════
// 视频源
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::setVideoSource(VlcVideoItem *source) {
    m_videoSource = source;
}

// ══════════════════════════════════════════════════════════════════════════════
// 参数设置
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::setTargetFps(int fps) {
    if (fps > 0 && fps <= 60)
        m_targetFps = fps;
}

void StreamProcessor::setConfThreshold(float t) { m_detector.setConfThreshold(t); }
void StreamProcessor::setNmsThreshold(float t)  { m_detector.setNmsThreshold(t); }

void StreamProcessor::setInputSize(int width, int height) {
    m_detector.setInputSize(width, height);
}

// ══════════════════════════════════════════════════════════════════════════════
// 模型加载
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::setModelFiles(const QString &onnxPath,
                                    const QString &namesPath) {
    m_modelPath = onnxPath;
    m_modelNamesPath = namesPath;
    m_modelLoadAttempted = false;
}

bool StreamProcessor::loadYoloModel(const QString &onnxPath,
                                    const QString &namesPath) {
    if (!m_detector.loadModel(onnxPath.toStdString())) {
        emit errorOccurred(QString("Failed to load ONNX model: %1").arg(onnxPath));
        return false;
    }

    if (!namesPath.isEmpty()) {
        if (!m_detector.loadClassNames(namesPath.toStdString())) {
            qWarning() << "[StreamProcessor] Class names file not loaded:"
                       << namesPath << "(will show class index instead)";
        }
    }

    qDebug() << "[StreamProcessor] YOLO ONNX model ready,"
             << "classes:" << m_detector.classCount()
             << "input:" << 416 << "x" << 416;
    return true;
}

// ══════════════════════════════════════════════════════════════════════════════
// 基础图像处理
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::applyImageProcessing(cv::Mat &frame) {
    if (frame.empty()) return;

    if (m_denoise) {
        cv::GaussianBlur(frame, frame, cv::Size(3, 3), 0.5);
    }

    if (m_autoEnhance) {
        cv::Mat lab;
        cv::cvtColor(frame, lab, cv::COLOR_BGR2Lab);
        std::vector<cv::Mat> labChannels(3);
        cv::split(lab, labChannels);
        cv::Ptr<cv::CLAHE> clahe = cv::createCLAHE(2.0, cv::Size(8, 8));
        clahe->apply(labChannels[0], labChannels[0]);
        cv::merge(labChannels, lab);
        cv::cvtColor(lab, frame, cv::COLOR_Lab2BGR);
    }

    if (m_histEq) {
        cv::Mat yuv;
        cv::cvtColor(frame, yuv, cv::COLOR_BGR2YUV);
        std::vector<cv::Mat> yuvChannels(3);
        cv::split(yuv, yuvChannels);
        cv::equalizeHist(yuvChannels[0], yuvChannels[0]);
        cv::merge(yuvChannels, yuv);
        cv::cvtColor(yuv, frame, cv::COLOR_YUV2BGR);
    }
}

// ══════════════════════════════════════════════════════════════════════════════
// 绘制检测框
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::drawDetections(
    cv::Mat &frame,
    const std::vector<OnnxDetection> &detections)
{
    // 找置信度最高的检测框，记录其中心坐标
    const OnnxDetection *bestDet = nullptr;
    float bestConf = 0.0f;

    for (const auto &det : detections) {
        cv::rectangle(frame, det.bbox, m_boxColor, 2);

        std::string label = det.className
                            + " " + std::to_string(static_cast<int>(det.confidence * 100)) + "%";

        int baseline = 0;
        double fontScale = 0.5;
        int thickness = 1;
        cv::Size labelSize = cv::getTextSize(
            label, cv::FONT_HERSHEY_SIMPLEX,
            fontScale, thickness, &baseline);

        int labelY = det.bbox.y - labelSize.height - 5;
        if (labelY < 0)
            labelY = det.bbox.y + det.bbox.height + 5;

        cv::Rect labelRect(det.bbox.x, labelY,
                          labelSize.width, labelSize.height + 5);
        if (labelRect.x + labelRect.width > frame.cols)
            labelRect.x = frame.cols - labelRect.width - 2;
        if (labelRect.x < 0)
            labelRect.x = 2;

        cv::rectangle(frame, labelRect, m_boxColor, cv::FILLED);
        cv::putText(frame, label,
                    cv::Point(labelRect.x, labelRect.y + labelSize.height),
                    cv::FONT_HERSHEY_SIMPLEX, fontScale,
                    cv::Scalar(0, 0, 0), thickness, cv::LINE_AA);

        // 追踪最高置信度目标
        if (det.confidence > bestConf) {
            bestConf = det.confidence;
            bestDet = &det;
        }
    }

    // 存储最高置信度检测框的中心像素坐标
    if (bestDet) {
        m_centerX = bestDet->bbox.x + bestDet->bbox.width / 2;
        m_centerY = bestDet->bbox.y + bestDet->bbox.height / 2;
    } else {
        m_centerX = -1;
        m_centerY = -1;
    }
}

// ══════════════════════════════════════════════════════════════════════════════
// 运行时控制
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::start() {
    // 模型加载可能耗时数百毫秒，必须在工作线程里执行。若在主线程加载，
    // 登录成功后的主界面会停在尚未绘制首帧的状态。
    if (!m_modelLoadAttempted && !m_modelPath.isEmpty()) {
        m_modelLoadAttempted = true;
        loadYoloModel(m_modelPath, m_modelNamesPath);
    }

    m_running = true;

    if (!m_timer) {
        m_timer = new QTimer(this);
        m_timer->setSingleShot(true);
        QObject::connect(m_timer, &QTimer::timeout,
                         this, &StreamProcessor::processFrame);
    }

    qDebug() << "[StreamProcessor] Started, thread:" << QThread::currentThread();
    processFrame();
}

void StreamProcessor::stop() {
    if (!m_running.exchange(false))
        return;
    if (m_timer)
        m_timer->stop();
    // 由 stop() 统一发出 finished，避免与 processFrame 尾部重复触发
    emit finished();
}

void StreamProcessor::setInferenceEnabled(bool enabled) {
    const bool wasEnabled = m_inferenceEnabled.exchange(enabled);
    if (wasEnabled == enabled)
        return;

    if (!enabled) {
        // 退出 CCD 外引导后不保留旧航迹，避免下次进入时把新目标
        // 与上一次的预测位置做门限关联。
        m_tracker.reset();
        m_kalmanFirstFrame = true;
        m_gateRejectStreak = 0;
        if (!m_templateTrackingActive && !m_templateTrackRequestPending) {
            m_centerX = -1;
            m_centerY = -1;
            emit targetCenterChanged(-1, -1);
        }
    }

    qDebug() << "[StreamProcessor] inference"
             << (enabled ? "enabled" : "disabled");
}

void StreamProcessor::startTemplateTracking(int centerX,
                                            int centerY,
                                            int boxWidth,
                                            int boxHeight)
{
    m_templateTracker.reset();
    m_templateDisplayFilter.reset();
    m_templateRequestCenterX = centerX;
    m_templateRequestCenterY = centerY;
    m_templateRequestWidth = std::max(1, boxWidth);
    m_templateRequestHeight = std::max(1, boxHeight);
    m_templateTrackRequestPending = true;
    m_templateTrackingActive = true;
    m_templatePassthroughAfterLost = false;
    m_templateTimestamp.invalidate();
    m_centerX = -1;
    m_centerY = -1;

    TrackResult initializing;
    initializing.status = TrackStatus::Initializing;
    initializing.center = cv::Point2f(static_cast<float>(centerX),
                                       static_cast<float>(centerY));
    initializing.box = cv::Rect2f(
                static_cast<float>(centerX - boxWidth / 2),
                static_cast<float>(centerY - boxHeight / 2),
                static_cast<float>(boxWidth),
                static_cast<float>(boxHeight));
    emit templateTracked(initializing);

    qDebug() << "[StreamProcessor] template tracking request:"
             << "center" << centerX << centerY
             << "size" << boxWidth << "x" << boxHeight;
}

void StreamProcessor::stopTemplateTracking()
{
    m_templateTrackRequestPending = false;
    m_templateTrackingActive = false;
    m_templatePassthroughAfterLost = false;
    m_templateTracker.reset();
    m_templateDisplayFilter.reset();
    m_templateTimestamp.invalidate();
    m_centerX = -1;
    m_centerY = -1;
    emit targetCenterChanged(-1, -1);

    TrackResult idle;
    idle.status = TrackStatus::Idle;
    emit templateTracked(idle);
    qDebug() << "[StreamProcessor] template tracking stopped";
}

void StreamProcessor::setTemplateVideoSource(QObject *source)
{
    m_templateVideoSource = qobject_cast<VlcVideoItem *>(source);
    qDebug() << "[StreamProcessor] template video source:"
             << (m_templateVideoSource
                 ? m_templateVideoSource->objectName()
                 : QStringLiteral("<fallback to CCD source>"));
}

void StreamProcessor::drawTemplateTrack(cv::Mat &frame,
                                        const TrackResult &result)
{
    if (frame.empty() || result.box.width <= 0.0f
            || result.box.height <= 0.0f) {
        return;
    }

    cv::Scalar color;
    const char *state = "TRACK";
    switch (result.status) {
    case TrackStatus::Tracking:
        color = cv::Scalar(0, 220, 0);
        state = "TRACK";
        break;
    case TrackStatus::Coasting:
        color = cv::Scalar(0, 180, 255);
        state = "COAST";
        break;
    case TrackStatus::Lost:
        color = cv::Scalar(0, 0, 255);
        state = "LOST";
        break;
    default:
        color = cv::Scalar(200, 200, 200);
        state = "INIT";
        break;
    }

    if (result.status != TrackStatus::Lost) {
        cv::Rect box(cvRound(result.box.x), cvRound(result.box.y),
                     std::max(1, cvRound(result.box.width)),
                     std::max(1, cvRound(result.box.height)));
        box &= cv::Rect(0, 0, frame.cols, frame.rows);
        if (!box.empty()) {
            cv::rectangle(frame, box, color, 2, cv::LINE_AA);
            cv::drawMarker(frame, cv::Point(cvRound(result.center.x),
                                            cvRound(result.center.y)),
                           color, cv::MARKER_CROSS, 8, 1, cv::LINE_AA);
        }
    }

    QString labelText = QStringLiteral("%1 %2%")
            .arg(QString::fromLatin1(state))
            .arg(cvRound(result.confidence * 100.0f));
    const std::string label = labelText.toStdString();
    cv::putText(frame, label, cv::Point(8, 22),
                cv::FONT_HERSHEY_SIMPLEX, 0.55,
                color, 1, cv::LINE_AA);
}

void StreamProcessor::publishTemplateTrack(const TrackResult &result)
{
    emit templateTracked(result);

    if (result.status == TrackStatus::Tracking
            || result.status == TrackStatus::Coasting) {
        m_centerX = cvRound(result.center.x);
        m_centerY = cvRound(result.center.y);
    } else {
        m_centerX = -1;
        m_centerY = -1;
    }
    emit targetCenterChanged(m_centerX, m_centerY);
}

// ══════════════════════════════════════════════════════════════════════════════
// 核心帧处理循环
//
// QTimer 驱动，工作线程中执行。
// 从 VlcVideoItem 取最新解码帧 → OpenCV 处理 → 回传 VlcVideoItem 显示。
// ══════════════════════════════════════════════════════════════════════════════

void StreamProcessor::processFrame() {
    if (!m_running) {
        qDebug() << "[StreamProcessor] Stopped";
        return;
    }

    static const bool templateTrackLogEnabled = [] {
        const QByteArray value =
                qgetenv("KYLIN_TRACK_LOG").trimmed().toLower();
        return value == "1" || value == "true"
                || value == "on" || value == "yes";
    }();

    const int targetInterval = std::max(5, 1000 / m_targetFps);
    const bool templateProcessingActive =
            m_templateTrackingActive || m_templateTrackRequestPending;
    const bool templateFrameActive =
            templateProcessingActive || m_templatePassthroughAfterLost;
    VlcVideoItem *activeSource =
            templateFrameActive && m_templateVideoSource
            ? m_templateVideoSource : m_videoSource;
    if ((!m_inferenceEnabled.load() && !templateFrameActive)
            || (activeSource && !activeSource->cpuFrameConsumer())) {
        m_timer->start(targetInterval);
        return;
    }

    QElapsedTimer frameTimer;
    frameTimer.start();

    cv::Mat frame;
    if (activeSource) {
        QImage rawFrame = activeSource->grabFrame();
        if (!rawFrame.isNull()) {
            cv::Mat rgbaMat(rawFrame.height(), rawFrame.width(),
                            CV_8UC4, const_cast<uchar*>(rawFrame.bits()),
                            static_cast<size_t>(rawFrame.bytesPerLine()));
            cv::cvtColor(rgbaMat, frame, cv::COLOR_RGBA2BGR);
            cv::flip(frame, frame, 0);
        }
    }
    if (frame.empty()) {
        m_timer->start(5);
        return;
    }

    applyImageProcessing(frame);
    std::vector<OnnxDetection> detections;

    if (templateProcessingActive) {
        cv::Mat gray;
        cv::cvtColor(frame, gray, cv::COLOR_BGR2GRAY);

        if (!m_templateTimestamp.isValid()) {
            m_templateTimestamp.start();
        }
        const qint64 timestampNs = m_templateTimestamp.nsecsElapsed();

        TrackResult result;
        bool initializedThisFrame = false;
        if (m_templateTrackRequestPending) {
            m_templateTrackRequestPending = false;
            const cv::Point2f center(
                        static_cast<float>(m_templateRequestCenterX),
                        static_cast<float>(m_templateRequestCenterY));
            const cv::Rect2f selectedBox(
                        center.x - m_templateRequestWidth * 0.5f,
                        center.y - m_templateRequestHeight * 0.5f,
                        static_cast<float>(m_templateRequestWidth),
                        static_cast<float>(m_templateRequestHeight));
            if (!m_templateTracker.initialize(gray, selectedBox, timestampNs)) {
                m_templateTrackingActive = false;
                result.status = TrackStatus::Lost;
                result.confidence = 0.0f;
                result.frameTimestampNs = timestampNs;
                emit errorOccurred(
                            QStringLiteral("模板跟踪初始化失败：框选区域无效或小于最小目标尺寸"));
            } else {
                initializedThisFrame = true;
                result = m_templateTracker.process(gray, timestampNs);
            }
        } else {
            result = m_templateTracker.process(gray, timestampNs);
        }

        if (result.status == TrackStatus::Lost) {
            // Lost 后不自动全画面重检测，但仍继续回传实时原始帧。
            // 否则 VlcVideoItem 会一直重绘最后一张带跟踪框的 processedFrame，
            // 表现为视频画面冻结。
            m_templateTrackingActive = false;
            m_templatePassthroughAfterLost = true;
            m_templateDisplayFilter.reset();
        }

        if (m_templateTracker.isInitialized()) {
            TrackResult displayResult;
            if (m_templateDisplayFilter.update(result, &displayResult)) {
                drawTemplateTrack(frame, displayResult);

                if (templateTrackLogEnabled) {
                    const QString line = QStringLiteral(
                                "[TemplateTrack] raw=(%1,%2) "
                                "display=(%3,%4) confidence=%5 "
                                "appearance=%6 anchor=%7 peakUniqueness=%8 "
                                "motionAssist=%9 normalJumpReject=%10 "
                                "motionJumpRejected=%11 recoveryReject=%12 "
                                "recoveryJumpReject=%13 "
                                "recoveryStepLimited=%14")
                            .arg(cvRound(result.center.x))
                            .arg(cvRound(result.center.y))
                            .arg(cvRound(displayResult.center.x))
                            .arg(cvRound(displayResult.center.y))
                            .arg(static_cast<double>(result.confidence), 0, 'f', 3)
                            .arg(static_cast<double>(result.appearance), 0, 'f', 3)
                            .arg(static_cast<double>(result.anchorScore), 0, 'f', 3)
                            .arg(static_cast<double>(result.peakUniqueness), 0, 'f', 3)
                            .arg(result.motionAssisted ? 1 : 0)
                            .arg(result.normalMatchJumpRejected ? 1 : 0)
                            .arg(result.motionJumpRejected ? 1 : 0)
                            .arg(result.recoveryDirectionRejected ? 1 : 0)
                            .arg(result.recoveryJumpRejected ? 1 : 0)
                            .arg(result.recoveryStepLimited ? 1 : 0);
                    qDebug().noquote() << line;
                }
            }
        }
        publishTemplateTrack(result);

        if (initializedThisFrame && result.status == TrackStatus::Tracking) {
            qDebug() << "[StreamProcessor] template tracking initialized at"
                     << cvRound(result.center.x) << cvRound(result.center.y)
                     << "size" << cvRound(result.box.width)
                     << "x" << cvRound(result.box.height);
        }
    } else if (m_templatePassthroughAfterLost) {
        const std::string lostLabel = "TARGET LOST - SELECT TARGET AGAIN";
        cv::putText(frame, lostLabel, cv::Point(8, 22),
                    cv::FONT_HERSHEY_SIMPLEX, 0.50,
                    cv::Scalar(0, 0, 255), 1, cv::LINE_AA);
    } else {
        // 保留原有 YOLO 外引导检测路径；存在手动模板跟踪时，
        // 模板路径优先运行，避免两种检测同时争用 D2000 计算资源。
        if (isModelLoaded()) {
            m_detector.detect(frame, detections);
        }

        float trackerDt = 0.0f;
        if (m_kalmanFirstFrame) {
            m_kalmanTimer.start();
            m_kalmanFirstFrame = false;
        } else {
            trackerDt = static_cast<float>(m_kalmanTimer.restart()) / 1000.0f;
        }

        float rawCenterX = -1.0f;
        float rawCenterY = -1.0f;
        const OnnxDetection *bestDet = nullptr;
        if (!detections.empty()) {
            const bool gateOn = m_tracker.isValid();
            int rejected = 0;
            float bestConf = 0.0f;
            for (const auto &det : detections) {
                const float cx = static_cast<float>(
                            det.bbox.x + det.bbox.width / 2);
                const float cy = static_cast<float>(
                            det.bbox.y + det.bbox.height / 2);
                if (gateOn && !m_tracker.gateMeasurement(cx, cy, trackerDt)) {
                    ++rejected;
                    continue;
                }
                if (det.confidence > bestConf) {
                    bestConf = det.confidence;
                    bestDet = &det;
                }
            }
            if (bestDet) {
                rawCenterX = static_cast<float>(
                            bestDet->bbox.x + bestDet->bbox.width / 2);
                rawCenterY = static_cast<float>(
                            bestDet->bbox.y + bestDet->bbox.height / 2);
                m_gateRejectStreak = 0;
            } else if (rejected > 0) {
                ++m_gateRejectStreak;
                if (m_gateRejectStreak == 1
                        || m_gateRejectStreak % 30 == 0) {
                    qWarning() << "[StreamProcessor] 本帧检测全部落在卡尔曼测量门限外，按丢失处理，连续"
                               << m_gateRejectStreak << "帧，被拒候选"
                               << rejected << "个";
                }
            }
        }

        if (m_drawBoxes && !detections.empty()) {
            if (m_trackSingleTarget && bestDet) {
                drawDetections(frame, {*bestDet});
            } else {
                drawDetections(frame, detections);
            }
        }

        m_tracker.feed(rawCenterX, rawCenterY, trackerDt);
        m_centerX = static_cast<int>(m_tracker.filteredX());
        m_centerY = static_cast<int>(m_tracker.filteredY());
        emit targetCenterChanged(m_centerX, m_centerY);
    }

    if (m_displayWidth > 0 && m_displayHeight > 0) {
        cv::resize(frame, frame, cv::Size(m_displayWidth, m_displayHeight),
                   0, 0, cv::INTER_LINEAR);
    }

    // 模板和 YOLO 都在 top-down 图像中计算，显示前恢复 VlcVideoItem
    // 的 bottom-up 纹理坐标约定。
    cv::flip(frame, frame, 0);
    QImage img = cvMatToQImage(frame);
    if (!img.isNull()) {
        if (activeSource) {
            activeSource->submitProcessedFrame(img);
        }
        emit frameReady(img);
    }

    if (!templateFrameActive) {
        emit detectionsReady(detections);
    }

    if (!m_running) {
        return;
    }

    const int elapsed = static_cast<int>(frameTimer.elapsed());
    const int remaining = targetInterval - elapsed;
    m_timer->start(remaining > 0 ? remaining : 0);
}
