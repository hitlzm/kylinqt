#ifndef YOLOCONTROLLER_H
#define YOLOCONTROLLER_H
#include <QObject>
#include <QPointer>
#include <QUrl>
class StreamProcessor;
// UI-thread facade: QML never calls an inference engine directly.
class YoloController : public QObject
{
    Q_OBJECT
    Q_PROPERTY(bool enabled READ enabled WRITE setEnabled NOTIFY changed)
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    Q_PROPERTY(QString status READ status NOTIFY changed)
    Q_PROPERTY(double inferenceMs READ inferenceMs NOTIFY changed)
    Q_PROPERTY(double fps READ fps NOTIFY changed)
    Q_PROPERTY(int count READ count NOTIFY changed)
public:
    explicit YoloController(QObject *parent = nullptr) : QObject(parent) {}
    void setProcessor(StreamProcessor *processor);
    bool enabled() const { return m_enabled; }
    bool ready() const { return m_ready; }
    QString status() const { return m_status; }
    double inferenceMs() const { return m_ms; }
    double fps() const { return m_fps; }
    int count() const { return m_count; }
    void setEnabled(bool enabled);
    Q_INVOKABLE void setStreamActive(bool active);
    Q_INVOKABLE void importModel(const QUrl &model, const QUrl &labels);
signals:
    void changed();
private:
    QPointer<StreamProcessor> m_processor;
    bool m_enabled = true, m_ready = false, m_active = false;
    QString m_status = QStringLiteral("等待加载 X100 YOLO 模型");
    double m_ms = 0, m_fps = 0;
    int m_count = 0;
};
#endif
