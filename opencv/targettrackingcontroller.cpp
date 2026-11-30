#include "targettrackingcontroller.h"

#include "streamprocessor.h"
#include "vlcvideo/VlcVideoItem.h"

#include <QMetaObject>

#include <algorithm>
#include <cmath>

TargetTrackingController::TargetTrackingController(QObject *parent)
    : QObject(parent)
{
}

void TargetTrackingController::setProcessor(StreamProcessor *processor)
{
    if (m_processor == processor) {
        return;
    }

    if (m_processor) {
        disconnect(m_processor, nullptr, this, nullptr);
    }

    m_processor = processor;
    if (m_processor) {
        connect(m_processor, &StreamProcessor::templateTracked,
                this, &TargetTrackingController::onTemplateTracked,
                Qt::QueuedConnection);
        if (m_tracking) {
            dispatchStart();
        }
    }
}

QString TargetTrackingController::statusText() const
{
    switch (m_status) {
    case TrackStatus::Idle: return QStringLiteral("未跟踪");
    case TrackStatus::Initializing: return QStringLiteral("初始化");
    case TrackStatus::Tracking: return QStringLiteral("正常跟踪");
    case TrackStatus::Coasting: return QStringLiteral("惯性跟踪");
    case TrackStatus::Lost: return QStringLiteral("目标丢失");
    }
    return QStringLiteral("未知");
}

void TargetTrackingController::startTracking(int centerX,
                                             int centerY,
                                             int boxWidth,
                                             int boxHeight)
{
    startTracking(nullptr, centerX, centerY, boxWidth, boxHeight);
}

void TargetTrackingController::startTracking(QObject *videoSource,
                                             int centerX,
                                             int centerY,
                                             int boxWidth,
                                             int boxHeight)
{
    QObject *previousSource = m_trackedSource.data();
    m_trackedSource = qobject_cast<VlcVideoItem *>(videoSource);
    m_requestedCenterX = centerX;
    m_requestedCenterY = centerY;
    m_boxWidth = std::max(1, boxWidth);
    m_boxHeight = std::max(1, boxHeight);
    m_centerX = centerX;
    m_centerY = centerY;
    m_matchValid = false;
    m_status = TrackStatus::Initializing;

    if (!m_tracking || previousSource != m_trackedSource.data()) {
        m_tracking = true;
        emit trackingChanged();
    }
    emit matchChanged();
    dispatchStart();
}

void TargetTrackingController::stopTracking()
{
    const bool wasTracking = m_tracking;
    m_tracking = false;
    m_trackedSource.clear();
    m_matchValid = false;
    m_status = TrackStatus::Idle;
    m_centerX = -1;
    m_centerY = -1;
    m_confidence = 0.0;
    m_motionSupport = 0.0;
    m_processTimeMs = 0.0;

    if (wasTracking) {
        emit trackingChanged();
    }
    emit matchChanged();

    if (m_processor) {
        QMetaObject::invokeMethod(m_processor,
                                  "stopTemplateTracking",
                                  Qt::QueuedConnection);
    }
}

void TargetTrackingController::dispatchStart()
{
    if (!m_processor || !m_tracking) {
        return;
    }

    QMetaObject::invokeMethod(m_processor,
                              "setTemplateVideoSource",
                              Qt::QueuedConnection,
                              Q_ARG(QObject *, m_trackedSource.data()));
    QMetaObject::invokeMethod(m_processor,
                              "startTemplateTracking",
                              Qt::QueuedConnection,
                              Q_ARG(int, m_requestedCenterX),
                              Q_ARG(int, m_requestedCenterY),
                              Q_ARG(int, m_boxWidth),
                              Q_ARG(int, m_boxHeight));
}

void TargetTrackingController::onTemplateTracked(const TrackResult &result)
{
    if (!m_tracking) {
        return;
    }

    m_status = result.status;
    m_matchValid = result.status == TrackStatus::Tracking
            || result.status == TrackStatus::Coasting;
    m_confidence = std::isfinite(result.confidence)
            ? result.confidence : 0.0;
    m_motionSupport = std::isfinite(result.motionSupport)
            ? result.motionSupport : 0.0;
    m_processTimeMs = result.processTimeUs / 1000.0;

    if (m_matchValid) {
        m_centerX = std::max(0, cvRound(result.center.x));
        m_centerY = std::max(0, cvRound(result.center.y));
        m_boxWidth = std::max(1, cvRound(result.box.width));
        m_boxHeight = std::max(1, cvRound(result.box.height));
    }

    emit matchChanged();
}
