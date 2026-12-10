#ifndef VLCVIDEOITEM_H
#define VLCVIDEOITEM_H

#include <QtQuick/QQuickFramebufferObject>
#include <QImage>
#include <QMutex>
#include <QColor>
#include <QPointF>
#include <QPointer>
#include <QSize>
#include <QVariantMap>
#include <atomic>

struct mpv_handle;
struct mpv_render_context;

class VlcVideoRenderer;
class VideoLatencyProbe;
class CcdLatencyProbe;

class VlcVideoItem : public QQuickFramebufferObject
{
    Q_OBJECT
    Q_PROPERTY(QString source READ source WRITE setSource NOTIFY sourceChanged)
    Q_PROPERTY(bool playing READ isPlaying NOTIFY playingChanged)
    Q_PROPERTY(int volume READ volume WRITE setVolume NOTIFY volumeChanged)
    Q_PROPERTY(float position READ position WRITE setPosition NOTIFY positionChanged)
    Q_PROPERTY(qint64 length READ length NOTIFY lengthChanged)
    Q_PROPERTY(bool seekable READ isSeekable NOTIFY seekableChanged)
    Q_PROPERTY(qreal frameWidth READ frameWidth NOTIFY frameSizeChanged)
    Q_PROPERTY(qreal frameHeight READ frameHeight NOTIFY frameSizeChanged)
    Q_PROPERTY(bool cpuFrameConsumer READ cpuFrameConsumer WRITE setCpuFrameConsumer NOTIFY cpuFrameConsumerChanged)
    Q_PROPERTY(bool ccdSource READ ccdSource WRITE setCcdSource NOTIFY ccdSourceChanged)
    Q_PROPERTY(bool ccdDisplayRotationEnabled
               READ ccdDisplayRotationEnabled
               WRITE setCcdDisplayRotationEnabled
               NOTIFY ccdDisplayRotationEnabledChanged)
    Q_PROPERTY(qreal displayRotationDegrees
               READ displayRotationDegrees
               NOTIFY displayRotationChanged)
    Q_PROPERTY(bool targetSelectionMode
               READ targetSelectionMode
               WRITE setTargetSelectionMode
               NOTIFY targetSelectionModeChanged)
    Q_PROPERTY(bool targetSelectionSupported
               READ targetSelectionSupported
               NOTIFY targetSelectionSupportedChanged)
    Q_PROPERTY(bool recording READ recording NOTIFY recordingChanged)

public:
    explicit VlcVideoItem(QQuickItem *parent = nullptr);
    ~VlcVideoItem() override;

    // QML 组件完成布局后调用
    void componentComplete() override;

    // 诊断：确认 Qt 场景图是否调度了这个 item
    QSGNode *updatePaintNode(QSGNode *node, UpdatePaintNodeData *data) override;

    QString source() const;
    void setSource(const QString &url);

    bool isPlaying() const;
    int volume() const;
    Q_INVOKABLE void setVolume(int vol);
    float position() const;
    void setPosition(float pos);
    qint64 length() const;
    bool isSeekable() const;

    Q_INVOKABLE void play();
    Q_INVOKABLE void pause();
    Q_INVOKABLE void stop();

    // ── 原始码流录制（mpv record-file，零转码）──
    // filePath 例如 video143025.ts；停止时内部把 record-file 置空以收尾文件
    Q_INVOKABLE void startRecord(const QString &filePath);
    Q_INVOKABLE void stopRecord();
    bool recording() const { return m_recording; }

    // ── 像素读取接口 ──────────────────────────────────────
    /// QML 调用，传入控件坐标，映射为视频帧坐标并发射 reqDeviationToImg 信号
    Q_INVOKABLE void requestPixelAt(int x, int y);

protected:
    /// 直接处理鼠标点击，绕过 QML MouseArea 在 FBO 上的事件传递问题
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseUngrabEvent() override;

public:
    // ── StreamProcessor 接口 ──────────────────────────────
    /// 获取最新解码帧的深拷贝（线程安全，供外部消费者如 StreamProcessor 调用）
    /// frameSerial 可选，返回与图像在同一把锁下取得的 CPU 帧序号。
    QImage grabFrame(quint64 *frameSerial = nullptr) const;
#if 0 // 暂停框选冻结帧接口
    // Snapshot of the frame displayed at the beginning of the last selection.
    QImage selectionFrame(bool *displayOriented = nullptr) const;
#endif

    /// 提交处理后的帧用于渲染显示（线程安全，供 StreamProcessor 回传）。
    /// displayOriented=true 表示处理帧已经完成旋转和裁剪，渲染器不得重复应用
    /// CCD 显示旋转。
    void submitProcessedFrame(const QImage &frame,
                              bool displayOriented = false);

    /// 返回当前显示的 GL 纹理 ID（放大镜直接绑定，省 GPU→CPU→GPU 拷贝）
    unsigned int displayTextureId() const
    {
        return m_displayTexId.load(std::memory_order_relaxed);
    }
    /// 当前共享纹理对应的尺寸和仍需应用的显示旋转。StreamProcessor 回传
    /// 的处理帧已完成旋转裁剪时，这里返回 0 度，供放大镜避免二次旋转。
    QSize displayTextureSize() const;
    qreal displayTextureRotationDegrees() const;

    qreal frameWidth() const { return m_width; }
    qreal frameHeight() const { return m_height; }

    /// 已实际渲染的视频帧序号（单调递增）。QML 用它判断直播流是否还在出帧。
    Q_INVOKABLE quint64 renderedFrameSerial() const;

    // ── CPU 帧消费开关 ────────────────────────────────────
    /// 是否有 CPU 侧消费者（如 StreamProcessor 检测）需要读回像素。
    /// false（导引头纯显示）时渲染线程跳过 glReadPixels，
    /// 显示/放大镜直接绑离屏 FBO 纹理，点击走纯几何映射。
    bool cpuFrameConsumer() const { return m_cpuConsumerActive.load(); }
    Q_INVOKABLE void setCpuFrameConsumer(bool on);

    /// 当前连接是否来自 CCD。CCD 直显延迟探针据此区分 CCD 与其他 RTSP 源。
    bool ccdSource() const { return m_ccdSource.load(); }
    Q_INVOKABLE void setCcdSource(bool on);

    // CCD 画面显示旋钮。环境变量只决定启动默认值；该属性可运行时切换。
    bool ccdDisplayRotationEnabled() const
    {
        return m_ccdDisplayRotationEnabled;
    }
    Q_INVOKABLE void setCcdDisplayRotationEnabled(bool on);
    qreal displayRotationDegrees() const
    {
        return m_displayRotationDegrees;
    }

    // CCD 模板跟踪手动框选模式。开启后左键拖动形成目标框，
    // 不再把左键作为图像导引头的像素偏差点击。
    bool targetSelectionMode() const { return m_targetSelectionMode; }
    void setTargetSelectionMode(bool on);
    bool targetSelectionSupported() const;

    // 小窗与共享全帧的放大窗使用同一框选会话；坐标属于发起拖动的视图。
    Q_INVOKABLE bool beginTargetSelection(QQuickItem *view, qreal x, qreal y);
    Q_INVOKABLE void updateTargetSelection(QQuickItem *view, qreal x, qreal y);
    Q_INVOKABLE void completeTargetSelection(QQuickItem *view, qreal x, qreal y);
    Q_INVOKABLE void cancelTargetSelection();

    // ── 视频接收侧延迟探针（测试用，默认关闭）──────────────
    /// 等价于环境变量 KYLIN_LATPROBE=1；打开后无需重启即可持续测量
    Q_INVOKABLE void setLatencyProbeEnabled(bool on);
    Q_INVOKABLE bool latencyProbeEnabled() const;
    /// 当前统计：samples/avgMs/p50Ms/p95Ms/p99Ms/minMs/maxMs/misses/anchorReady
    Q_INVOKABLE QVariantMap latencyProbeStats() const;
    /// CCD 直显延迟：mpv 解码帧就绪 -> Qt 完成本帧绘制。
    Q_INVOKABLE QVariantMap ccdLatencyProbeStats() const;

    /// 视频固有显示尺寸（mpv video-params 的 dw/dh）。
    /// 供放大镜等"一帧多显"场景裁剪 mpv 离屏渲染时在帧内留下的黑边。
    /// 内部在 m_frameMutex 下取值，可从渲染线程或主线程调用。
    QSize videoNativeSize() const;

    // ---- QQuickFramebufferObject 接口 ----
    Renderer *createRenderer() const override;

signals:
    void sourceChanged();
    void playingChanged();
    void volumeChanged();
    void positionChanged();
    void lengthChanged();
    void seekableChanged();
    void frameSizeChanged();
    void cpuFrameConsumerChanged();
    void ccdSourceChanged();
    void ccdDisplayRotationEnabledChanged();
    void displayRotationChanged();
    void targetSelectionModeChanged();
    void targetSelectionSupportedChanged();
    void recordingChanged();
    void stopped();
    void ended();
    void error(const QString &errorMsg);
    /// 媒体流/文件加载成功（mpv MPV_EVENT_FILE_LOADED）
    void fileLoaded();
    /// mpv 解析到真实视频参数（video-params）时发出，表示连接成功
    void videoReady();
    /// 渲染线程实际完成一帧显示后发出，供放大镜等低频消费者按帧刷新。
    void frameRendered(quint64 serial);

    // ── 像素读取结果信号 ──────────────────────────────────
    /// 点击到视频画面内时发出，携带帧坐标，请求图像导引头发送偏差像素
    void reqDeviationToImg(int frameX, int frameY);
    /// 框选过程中发出控件坐标，供 QML 显示拖拽矩形。
    void targetSelectionChanged(qreal x, qreal y, qreal width, qreal height,
                                QQuickItem *view);
    void targetSelectionCanceled();
    /// 框选完成，携带图像处理坐标系中的整数目标框。
    void targetSelectionCompleted(int x, int y, int width, int height);
    void errorReadingPixel(QString message);

private slots:
    // 在主线程处理 mpv 事件（invokeMethod 需要 slot 才能找到）
    void processMpvEvents();

    // 渲染上下文就绪后的回调（由 VlcVideoRenderer 通过 invokeMethod 触发）
    void onRenderContextReady();
    // 保证 frameRendered 从主线程发出，避免 QML 连接跨线程直接执行。
    void notifyFrameRendered(quint64 serial);

private:
    friend class VlcVideoRenderer;

    void setupPlayer();
    void doSetupPlayer();
    void releasePlayer();
    void ensureMpvCreated();
    void refreshDisplayRotation();
    static bool readCcdRotationEnvironmentDefault();
    bool mapItemPointToFrame(QQuickItem *view, qreal itemX, qreal itemY,
                             int *frameX, int *frameY) const;
    void emitTargetSelectionRect();

    // 视频接收侧延迟探针打点（仅导引头直显、且探针打开时生效）
    void reportLatencySample(bool newFrameRendered);
    void reportCcdLatencySample(bool newFrameRendered);

    // ── mpv 回调 ─────────────────────────────────────────
    static void onMpvWakeup(void *ctx);

    QString m_source;

    // mpv 核心句柄：创建/命令/属性访问（线程安全）
    mpv_handle *m_mpv = nullptr;

    // 视频接收侧延迟探针（默认关闭；KYLIN_LATPROBE=1 或 setEnabled(true) 打开）
    VideoLatencyProbe *m_latencyProbe = nullptr;
    CcdLatencyProbe *m_ccdLatencyProbe = nullptr;

    // mpv 渲染上下文：由 VlcVideoRenderer 在渲染线程创建和使用
    mpv_render_context *m_mpvCtx = nullptr;

    // 渲染上下文是否已创建（loadfile 必须等它为 true）
    bool m_renderCtxReady = false;
    int  m_setupRetryCount = 0;
    bool m_setupInProgress = false;

    // 双缓冲：渲染线程写 m_frameBuf[m_writeIdx]，消费者读 m_frameBuf[m_readyIdx]
    QImage m_frameBuf[2];
    int    m_writeIdx = 0;
    int    m_readyIdx = -1;             // -1 = 尚无就绪帧
    quint64 m_cpuFrameSerial = 0; // guarded by m_frameMutex，跨重连单调递增
    mutable QMutex m_frameMutex;
    unsigned m_width = 0;
    unsigned m_height = 0;
    volatile bool m_frameUpdated = false;
    std::atomic<quint64> m_renderedFrameSerial{0};

    // 视频固有显示尺寸（mpv video-params 的 dw/dh）。
    // 用于判断点击是否落在帧内真实视频画面上（剔除 mpv 渲染时留下的黑边）。
    // dw/dh 是一对值，必须同时更新、同时读取，否则会算出错误的宽高比：
    //   写：主线程 processMpvEvents()（video-params 事件）与 releasePlayer()
    //   读：渲染线程 renderMpvFrame() 与 VlcFrameItem 的渲染器
    // 因此与帧缓冲一起归 m_frameMutex 保护；对外只经 videoNativeSize() 读取。
    int m_videoDw = 0;   // guarded by m_frameMutex
    int m_videoDh = 0;   // guarded by m_frameMutex
    bool m_videoReady = false;   // 本次连接是否已判定成功（每次 releasePlayer 复位）

    // StreamProcessor 处理后回传的帧
#if 0 // 暂停框选冻结帧缓存
    QImage m_lastDisplayedFrame; // guarded by m_frameMutex
    bool m_lastDisplayedFrameOriented = false;
    QImage m_selectionFrame; // retained after release for the tracking worker
    bool m_selectionFrameOriented = false;
    bool m_displayFrozen = false;
#endif
    QImage m_processedFrame;
    bool   m_hasProcessedFrame = false;
    bool   m_processedFrameDisplayOriented = false;

    std::atomic<unsigned int> m_displayTexId{0};

    // 是否有 CPU 侧消费者需要读回像素（渲染线程读 / GUI 线程写，须 atomic）
    std::atomic<bool> m_cpuConsumerActive{true};
    std::atomic<bool> m_ccdSource{false};
    bool m_ccdDisplayRotationEnabled = true;
    qreal m_displayRotationDegrees = 0.0;
    bool m_targetSelectionMode = false;
    bool m_targetSelecting = false;
    QPointer<QQuickItem> m_selectionView;
    QPointF m_selectionPressItem;
    QPointF m_selectionCurrentItem;

    bool m_playing = false;
    bool m_playClicked = false;
    bool m_recording = false;
    bool m_needClearDisplay = false;
    QTimer *m_playTimer = nullptr;
    int m_volume = 100;
    bool m_seekable = false;
};

#endif
