#ifndef TARGETTRACKINGCONTROLLER_H
#define TARGETTRACKINGCONTROLLER_H

#include <QObject>
#include <QPointer>

#include "targettracker.h"

class StreamProcessor;

/**
 * @brief QML 与视频处理线程之间的模板跟踪桥
 *
 * 框选请求通过队列投递到 StreamProcessor。所有 OpenCV 计算仍在视频
 * 工作线程执行，QML 只读取状态和绘制最新的目标框。
 */
class TargetTrackingController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool tracking READ tracking NOTIFY trackingChanged)
    Q_PROPERTY(QObject *trackedSource READ trackedSource NOTIFY trackingChanged)
    Q_PROPERTY(bool matchValid READ matchValid NOTIFY matchChanged)
    Q_PROPERTY(int status READ status NOTIFY matchChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY matchChanged)
    Q_PROPERTY(int centerX READ centerX NOTIFY matchChanged)
    Q_PROPERTY(int centerY READ centerY NOTIFY matchChanged)
    Q_PROPERTY(int boxWidth READ boxWidth NOTIFY matchChanged)
    Q_PROPERTY(int boxHeight READ boxHeight NOTIFY matchChanged)
    Q_PROPERTY(qreal confidence READ confidence NOTIFY matchChanged)
    Q_PROPERTY(qreal motionSupport READ motionSupport NOTIFY matchChanged)
    Q_PROPERTY(qreal processTimeMs READ processTimeMs NOTIFY matchChanged)

public:
    explicit TargetTrackingController(QObject *parent = nullptr);

    void setProcessor(StreamProcessor *processor);

    bool tracking() const { return m_tracking; }
    QObject *trackedSource() const { return m_trackedSource.data(); }
    bool matchValid() const { return m_matchValid; }
    int status() const { return static_cast<int>(m_status); }
    QString statusText() const;
    int centerX() const { return m_centerX; }
    int centerY() const { return m_centerY; }
    int boxWidth() const { return m_boxWidth; }
    int boxHeight() const { return m_boxHeight; }
    qreal confidence() const { return m_confidence; }
    qreal motionSupport() const { return m_motionSupport; }
    qreal processTimeMs() const { return m_processTimeMs; }

    Q_INVOKABLE void startTracking(int centerX,
                                   int centerY,
                                   int boxWidth,
                                   int boxHeight);
    Q_INVOKABLE void startTracking(QObject *videoSource,
                                   int centerX,
                                   int centerY,
                                   int boxWidth,
                                   int boxHeight);
    Q_INVOKABLE void stopTracking();

signals:
    void trackingChanged();
    void matchChanged();

private slots:
    void onTemplateTracked(const TrackResult &result);

private:
    void dispatchStart();

    QPointer<StreamProcessor> m_processor;
    QPointer<QObject> m_trackedSource;
    bool m_tracking = false;
    bool m_matchValid = false;
    TrackStatus m_status = TrackStatus::Idle;
    int m_requestedCenterX = -1;
    int m_requestedCenterY = -1;
    int m_boxWidth = 30;
    int m_boxHeight = 30;
    int m_centerX = -1;
    int m_centerY = -1;
    qreal m_confidence = 0.0;
    qreal m_motionSupport = 0.0;
    qreal m_processTimeMs = 0.0;
};

#endif // TARGETTRACKINGCONTROLLER_H
