#include "streamprocessor.h"
#include "cvconvert.h"
#include "vlcvideo/VlcVideoItem.h"
#include "vlcvideo/videodisplaygeometry.h"
#include <QDebug>
#include <QMetaObject>
#include <opencv2/imgproc.hpp>
#include <algorithm>
#include <cmath>
#include <memory>

class StreamProcessor::DetectionWorker : public QObject
{
public:
    std::unique_ptr<PhytiumYoloDetector> detector;
};

StreamProcessor::StreamProcessor(QObject *parent) : QObject(parent) {}
StreamProcessor::~StreamProcessor()
{
    stop();
    m_detectionThread.quit();
    m_detectionThread.wait();
}
void StreamProcessor::setVideoSource(VlcVideoItem *source) { m_videoSource = source; }
void StreamProcessor::setModelFiles(const QString &model, const QString &names)
{
    m_modelPath = model; m_namesPath = names;
}
void StreamProcessor::setTargetFps(int fps) { m_targetFps = qBound(1, fps, 60); }

void StreamProcessor::start()
{
    if (m_running) return;
    m_running = true;
    m_clock.start();
    m_statsClock.start();
    m_worker = new DetectionWorker;
    m_worker->moveToThread(&m_detectionThread);
    connect(&m_detectionThread, &QThread::finished, m_worker, &QObject::deleteLater);
    m_detectionThread.start();
    m_timer = new QTimer(this);
    m_timer->setTimerType(Qt::PreciseTimer);
    connect(m_timer, &QTimer::timeout, this, &StreamProcessor::processFrame);
    m_timer->start(1000 / m_targetFps);
    loadYoloModel(m_modelPath, m_namesPath);
}
void StreamProcessor::stop()
{
    if (!m_running) return;
    m_running = false;
    if (m_timer) m_timer->stop();
    resetDetections();
    // Drain engine calls before the video source or processor can be destroyed.
    m_detectionThread.quit();
    m_detectionThread.wait();
    emit finished();
}
void StreamProcessor::resetDetections()
{
    ++m_generation;
    m_pendingFrame.release();
    m_latest.clear();
    m_latestAt = 0;
    if (m_videoSource) m_videoSource->clearProcessedFrame();
    m_completed = 0; m_totalMs = 0;
    if (m_statsClock.isValid()) m_statsClock.restart();
    emit targetCenterChanged(-1, -1);
    emit inferenceStats(0, 0, 0, 0);
}
void StreamProcessor::setInferenceEnabled(bool enabled)
{
    if (m_enabled == enabled) return;
    m_enabled = enabled;
    resetDetections();
}
void StreamProcessor::setStreamActive(bool active)
{
    m_active = active;
    m_lastSerial = 0;
    resetDetections();
}
void StreamProcessor::setRotation(double degrees)
{
    m_rotation = degrees;
    resetDetections();
}
void StreamProcessor::loadYoloModel(const QString &model, const QString &names)
{
    setModelFiles(model, names);
    if (!m_worker || !m_running) return;
    resetDetections();
    m_loaded = false;
    emit modelStatusChanged(false, QStringLiteral("正在加载 X100 YOLO 模型"));
    // Model reloads and inference are serialized on the engine's thread.
    // Use a separate token: stream toggles should not cancel model loading.
    const QString requestedModel = m_modelPath, requestedNames = m_namesPath;
    const quint64 modelGeneration = ++m_modelGeneration;
    QMetaObject::invokeMethod(m_worker, [this, requestedModel, requestedNames, modelGeneration] {
        bool loaded = false;
        QString error;
        try {
            m_worker->detector.reset(new PhytiumYoloDetector);
            loaded = m_worker->detector->loadModel(requestedModel.toStdString(), requestedNames.toStdString());
            error = QString::fromStdString(m_worker->detector->lastError());
        } catch (const std::exception &e) { error = QString::fromUtf8(e.what()); }
        QMetaObject::invokeMethod(this, [this, loaded, error, modelGeneration] {
            if (!m_running || modelGeneration != m_modelGeneration) return;
            m_loaded = loaded;
            emit modelStatusChanged(loaded, loaded ? QStringLiteral("X100 NPU · YOLO 已就绪") : error);
            if (!loaded) emit errorOccurred(error);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void StreamProcessor::startPendingDetection()
{
    if (m_busy || m_pendingFrame.empty() || !m_loaded || !m_enabled || !m_active) return;
    m_busy = true;
    const quint64 generation = m_generation;
    const qint64 capturedAt = m_pendingAt;
    const cv::Size sourceSize = m_sourceSize;
    const double rotation = m_rotation;
    QMetaObject::invokeMethod(m_worker,
        [this, generation, capturedAt, sourceSize, rotation, frame = std::move(m_pendingFrame)] {
        QElapsedTimer timer; timer.start();
        std::vector<PhytiumDetection> detections;
        QString error;
        try {
            if (!m_worker->detector->detect(frame, detections))
                error = QString::fromStdString(m_worker->detector->lastError());
        } catch (const std::exception &e) { error = QString::fromUtf8(e.what()); }
        const double ms = timer.nsecsElapsed() / 1e6;
        QMetaObject::invokeMethod(this,
            [this, generation, detections, error, ms, capturedAt, sourceSize, rotation]() mutable {
            finishDetection(generation, std::move(detections), error, ms, capturedAt, sourceSize, rotation);
        }, Qt::QueuedConnection);
    }, Qt::QueuedConnection);
}

void StreamProcessor::finishDetection(quint64 generation, std::vector<PhytiumDetection> detections,
    const QString &error, double ms, qint64 capturedAt, cv::Size sourceSize, double rotation)
{
    m_busy = false;
    if (!m_running) return;
    if (generation != m_generation) { startPendingDetection(); return; }
    if (!error.isEmpty()) {
        m_loaded = false;
        resetDetections();
        emit modelStatusChanged(false, error);
        emit errorOccurred(error);
        return;
    }
    const qint64 age = m_clock.elapsed() - capturedAt;
    ++m_completed; m_totalMs += ms;
    const double fps = 1000.0 * m_completed / std::max<qint64>(1, m_statsClock.elapsed());
    m_latest = age <= kMaxResultAgeMs ? std::move(detections) : std::vector<PhytiumDetection>();
    m_latestAt = capturedAt;
    emit inferenceStats(ms, fps, static_cast<int>(m_latest.size()), age);
    if (m_statsClock.elapsed() >= 5000) {
        qInfo() << "[X100 YOLO] inference FPS:" << fps << "mean preprocess+NPU+postprocess ms:"
                << m_totalMs / m_completed << "latest sample age ms:" << age
                << "detections:" << m_latest.size();
        m_statsClock.restart(); m_completed = 0; m_totalMs = 0;
    }
    if (m_latest.empty()) {
        emit targetCenterChanged(-1, -1);
    } else {
        const auto best = std::max_element(m_latest.begin(), m_latest.end(),
            [](const PhytiumDetection &a, const PhytiumDetection &b) { return a.confidence < b.confidence; });
        // Preserve the existing display-to-source coordinate convention.
        const cv::Point2f center(best->bbox.x + best->bbox.width * 0.5f,
                                 best->bbox.y + best->bbox.height * 0.5f);
        // Geometry only needs dimensions; no image allocation or pixel access.
        const auto sourceCenter = displayPointToSource(sourceSize, rotation, center);
        emit targetCenterChanged(cvRound(sourceCenter.x), cvRound(sourceCenter.y));
    }
    startPendingDetection();
}

void StreamProcessor::processFrame()
{
    if (!m_running || !m_active || !m_enabled || !m_loaded || !m_videoSource
        || !m_videoSource->cpuFrameConsumer()) return;
    const qint64 now = m_clock.elapsed();
    if (m_latestAt && now - m_latestAt > kMaxResultAgeMs) {
        m_latest.clear(); m_latestAt = 0;
        m_videoSource->clearProcessedFrame();
        emit targetCenterChanged(-1, -1);
        emit inferenceStats(0, 0, 0, 0);
    }
    const quint64 serial = m_videoSource->renderedFrameSerial();
    if (serial == m_lastSerial) {
        if (now - m_lastCaptureAt > kMaxResultAgeMs && !m_pendingFrame.empty()) resetDetections();
        return;
    }
    QImage raw = m_videoSource->grabFrame();
    if (raw.isNull()) return;
    m_lastSerial = serial; m_lastCaptureAt = now;
    cv::Mat rgba(raw.height(), raw.width(), CV_8UC4, raw.bits(), raw.bytesPerLine());
    cv::Mat source;
    cv::cvtColor(rgba, source, cv::COLOR_RGBA2BGR);
    cv::flip(source, source, 0); // mpv readback is bottom-up.
    if (source.size() != m_sourceSize) { resetDetections(); m_sourceSize = source.size(); }
    cv::Mat frame = makeDisplayOrientedFrame(source, m_rotation);
    // Replace the waiting sample, never enqueue an unbounded list of old frames.
    m_pendingFrame = frame.clone(); m_pendingAt = now;
    startPendingDetection();
    drawDetections(frame, m_latest);
    cv::flip(frame, frame, 0);
    QImage image = cvMatToQImage(frame);
    m_videoSource->submitProcessedFrame(image, true);
    emit frameReady(image);
}

void StreamProcessor::drawDetections(cv::Mat &frame, const std::vector<PhytiumDetection> &detections)
{
    for (const auto &d : detections) {
        cv::rectangle(frame, d.bbox, cv::Scalar(0, 255, 0), 2);
        const std::string label = d.className + " " + std::to_string(int(d.confidence * 100)) + "%";
        cv::putText(frame, label, cv::Point(d.bbox.x, std::max(16, d.bbox.y - 5)),
                    cv::FONT_HERSHEY_SIMPLEX, 0.5, cv::Scalar(0, 255, 0), 1, cv::LINE_AA);
    }
}

cv::Mat StreamProcessor::makeDisplayOrientedFrame(
        const cv::Mat &sourceFrame,
        double rotationDegrees) const
{
    if (sourceFrame.empty())
        return cv::Mat();

    const VideoDisplayGeometry::Geometry geometry =
            VideoDisplayGeometry::calculate(
                sourceFrame.cols, sourceFrame.rows, rotationDegrees);
    if (geometry.isEmpty())
        return sourceFrame;

    if (std::abs(rotationDegrees) < 1e-9)
        return sourceFrame;

    const int outputWidth = std::max(1, cvRound(geometry.cropWidth));
    const int outputHeight = std::max(1, cvRound(geometry.cropHeight));

    // M maps destination pixels back to source pixels. The source frame is
    // top-down, while GL display geometry uses bottom-up texture Y.
    const double c = geometry.rotationCos;
    const double s = geometry.rotationSin;
    cv::Mat map(2, 3, CV_64F);
    map.at<double>(0, 0) = c;
    map.at<double>(0, 1) = s;
    map.at<double>(0, 2) = geometry.centerX
            + 0.5 * c - 0.5 * c * geometry.cropWidth
            - 0.5 * s * geometry.cropHeight + 0.5 * s;
    map.at<double>(1, 0) = -s;
    map.at<double>(1, 1) = c;
    map.at<double>(1, 2) = sourceFrame.rows - geometry.centerY
            - 0.5 * s + 0.5 * s * geometry.cropWidth
            - 0.5 * c * geometry.cropHeight + 0.5 * c;

    cv::Mat displayFrame;
    cv::warpAffine(sourceFrame, displayFrame, map,
                   cv::Size(outputWidth, outputHeight),
                   cv::INTER_LINEAR | cv::WARP_INVERSE_MAP,
                   cv::BORDER_CONSTANT, cv::Scalar::all(0));
    return displayFrame;
}

cv::Point2f StreamProcessor::displayPointToSource(
        const cv::Size &sourceSize,
        double rotationDegrees,
        const cv::Point2f &displayPoint) const
{
    const VideoDisplayGeometry::Geometry geometry =
            VideoDisplayGeometry::calculate(
                sourceSize.width, sourceSize.height, rotationDegrees);
    double sourceX = displayPoint.x;
    double sourceY = displayPoint.y;
    // 模板处理帧的 Y 轴从底部向上，而显示几何反变换使用 top-down Y。
    const double displayTopDownY =
            geometry.cropHeight - 1.0 - displayPoint.y;
    if (!VideoDisplayGeometry::displayPointToSourceTopDown(
                geometry, displayPoint.x, displayTopDownY,
                &sourceX, &sourceY)) {
        return displayPoint;
    }

    sourceX = qBound(0.0, sourceX,
                     static_cast<double>(std::max(0, sourceSize.width - 1)));
    sourceY = qBound(0.0, sourceY,
                     static_cast<double>(std::max(0, sourceSize.height - 1)));
    return cv::Point2f(static_cast<float>(sourceX),
                       static_cast<float>(sourceY));
}
