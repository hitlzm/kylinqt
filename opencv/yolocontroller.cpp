#include "yolocontroller.h"
#include "streamprocessor.h"
#include <QMetaObject>
void YoloController::setProcessor(StreamProcessor *processor)
{
    m_processor = processor;
    connect(processor, &StreamProcessor::modelStatusChanged, this,
            [this](bool ready, const QString &message) {
        m_ready = ready; m_status = message; emit changed();
    });
    connect(processor, &StreamProcessor::inferenceStats, this,
            [this](double ms, double fps, int count, double) {
        m_ms = ms; m_fps = fps; m_count = count; emit changed();
    });
    QMetaObject::invokeMethod(processor, "setInferenceEnabled", Qt::QueuedConnection,
                              Q_ARG(bool, m_enabled));
    setStreamActive(m_active);
}
void YoloController::setEnabled(bool enabled)
{
    m_enabled = enabled;
    if (!enabled) { m_count = 0; m_fps = 0; }
    emit changed();
    if (m_processor)
        QMetaObject::invokeMethod(m_processor, "setInferenceEnabled", Qt::QueuedConnection,
                                  Q_ARG(bool, enabled));
}
void YoloController::setStreamActive(bool active)
{
    m_active = active;
    if (m_processor)
        QMetaObject::invokeMethod(m_processor, "setStreamActive", Qt::QueuedConnection,
                                  Q_ARG(bool, active));
}
void YoloController::importModel(const QUrl &model, const QUrl &labels)
{
    if (!m_processor || !model.isLocalFile() || !labels.isLocalFile()) return;
    QMetaObject::invokeMethod(m_processor, "loadYoloModel", Qt::QueuedConnection,
                              Q_ARG(QString, model.toLocalFile()),
                              Q_ARG(QString, labels.toLocalFile()));
}
