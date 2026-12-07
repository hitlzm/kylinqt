#ifndef STREAMPROCESSOR_H
#define STREAMPROCESSOR_H
#include <QObject>
#include <QImage>
#include <QElapsedTimer>
#include <QThread>
#include <QTimer>
#include "phytiumyolodetector.h"
#include "targettracker.h" // Legacy controller signal type; template tracking is disconnected.
class VlcVideoItem;

// State belongs to the video thread; DetectionWorker alone owns the NPU engine.
class StreamProcessor : public QObject
{
    Q_OBJECT
public:
    explicit StreamProcessor(QObject *parent = nullptr);
    ~StreamProcessor() override;
    void setVideoSource(VlcVideoItem *source);
    void setModelFiles(const QString &modelPath, const QString &namesPath);
    void setTargetFps(int fps);
public slots:
    void start();
    void stop();
    void processFrame();
    void loadYoloModel(const QString &modelPath, const QString &namesPath);
    void setInferenceEnabled(bool enabled);
    void setStreamActive(bool active);
    void setRotation(double degrees);
    // Compatibility only: ROI requests no longer start template matching.
    void startTemplateTracking(int, int, int, int) {}
    void stopTemplateTracking() {}
    void setTemplateVideoSource(QObject *) {}
signals:
    void frameReady(const QImage &frame);
    void targetCenterChanged(int centerX, int centerY);
    void templateTracked(const TrackResult &result);
    void modelStatusChanged(bool loaded, const QString &message);
    void inferenceStats(double milliseconds, double fps, int count, double ageMs);
    void errorOccurred(const QString &message);
    void finished();
private:
    class DetectionWorker;
    void resetDetections();
    void startPendingDetection();
    void finishDetection(quint64 generation, std::vector<PhytiumDetection> detections,
                         const QString &error, double ms, qint64 capturedAt,
                         cv::Size sourceSize, double rotation);
    cv::Mat makeDisplayOrientedFrame(const cv::Mat &sourceFrame, double rotationDegrees) const;
    cv::Point2f displayPointToSource(const cv::Size &sourceSize, double rotationDegrees,
                                   const cv::Point2f &displayPoint) const;
    void drawDetections(cv::Mat &frame, const std::vector<PhytiumDetection> &detections);
    VlcVideoItem *m_videoSource = nullptr;
    QThread m_detectionThread;
    DetectionWorker *m_worker = nullptr;
    QTimer *m_timer = nullptr;
    QString m_modelPath, m_namesPath;
    bool m_running = false, m_enabled = true, m_active = false;
    bool m_loaded = false, m_busy = false;
    quint64 m_generation = 0, m_modelGeneration = 0, m_lastSerial = 0;
    int m_targetFps = 30;
    double m_rotation = 0;
    cv::Size m_sourceSize;
    cv::Mat m_pendingFrame;
    qint64 m_pendingAt = 0, m_latestAt = 0, m_lastCaptureAt = 0;
    std::vector<PhytiumDetection> m_latest;
    QElapsedTimer m_clock, m_statsClock;
    int m_completed = 0;
    double m_totalMs = 0;
    static constexpr int kMaxResultAgeMs = 500;
};
#endif
