#include <QGuiApplication>
#include <QApplication>
#include <QQuickStyle>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QThread>
#include <QFont>
#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include "serialport/serialport_laser.h"
#include "serialport/serialport_image.h"
#include "serialport/serialport_turntable_HEX.h"
#include "serialport/serialport_BD.h"
#include "serialport/serialport_CCD.h"
// ── 倾角仪串口已停用：不再读取倾角仪数据，改为人工观看数显屏。
//    相关文件（serialport/serialport_tiltmeter.h/.cpp）保留，仅注释掉全部使用处。
// #include "serialport/serialport_tiltmeter.h"
#include "network/SixDofMotionClient.h"
#include "vlcvideo/VlcVideoItem.h"
#include "vlcvideo/VlcFrameItem.h"
#include "opencv/streamprocessor.h"
#include "opencv/targettrackingcontroller.h"
#include "handle/myhandle.h"
#include "ModeControl/ModeController.h"
#include "log/LogManager.h"
// ── 模板装订已停用：不再上传，也不创建数据对象（文件保留，仅注释掉使用处）
// #include "network/TemplateBindingClient.h"
#include "record/DataRecorder.h"
#include "utils/sendlatencyprobe.h"
#include "auth/AuthManager.h"

//使用GPU来做图像绘制
#ifdef _WIN32
extern "C"
{
    __declspec(dllexport) unsigned long NvOptimusEnablement = 0x00000001;
}
#endif

int main(int argc, char *argv[])
{
    // ── DPI 缩放：Windows 依赖系统缩放比例，Linux 可通过环境变量 QT_SCALE_FACTOR 覆盖 ──
    QCoreApplication::setAttribute(Qt::AA_EnableHighDpiScaling);
    QCoreApplication::setOrganizationName("KylinQt");
    QCoreApplication::setOrganizationDomain("kylinqt.local");
    QCoreApplication::setApplicationName("kylin-qt");
#if QT_VERSION >= QT_VERSION_CHECK(5, 14, 0)
    // Qt 5.14+ 提供更精确的高 DPI 处理策略
    QGuiApplication::setHighDpiScaleFactorRoundingPolicy(
        Qt::HighDpiScaleFactorRoundingPolicy::PassThrough);
#endif
    // QGuiApplication app(argc, argv);
    
    QApplication app(argc, argv);

    // 固定 QQC2 样式为 Basic，避免在 Linux/麒麟上因 QApplication 自动切到 Fusion
    // 导致 TabBar 黑白选中效果丢失、整体长度缩小（Windows 下默认即 Basic）
    QQuickStyle::setStyle("Basic");

    // ── 跨平台默认字体：Linux 上不存在微软雅黑，设置可用回退字体 ──
    QFont defaultFont = app.font();
#ifdef _WIN32
    defaultFont.setFamily("Microsoft YaHei");
#else
    // 银河麒麟 V10 常见中文字体
    defaultFont.setFamily("Noto Sans CJK SC");
    defaultFont.setPixelSize(defaultFont.pixelSize());
#endif
    app.setFont(defaultFont);

    // 注册自定义结构体到 Qt 元对象系统（QueuedConnection 跨线程传递必需）
    qRegisterMetaType<laser_send_frame>("laser_send_frame");
    qRegisterMetaType<laser_recv_frame>("laser_recv_frame");
    qRegisterMetaType<image_send_frame>("image_send_frame");
    qRegisterMetaType<image_recv_frame>("image_recv_frame");
    qRegisterMetaType<programSend_frameHex>("programSend_frameHex");
    qRegisterMetaType<ProgramAxisCommandHex>("ProgramAxisCommandHex");
    qRegisterMetaType<StatusFeedbackHex>("StatusFeedbackHex");
    qRegisterMetaType<TrackingCorrectionCmdHex>("TrackingCorrectionCmdHex");
    qRegisterMetaType<TrackResult>("TrackResult");
    qRegisterMetaType<ProgramTrackingPoint>("ProgramTrackingPoint");
    qRegisterMetaType<QVector<ProgramTrackingPoint>>(
                "QVector<ProgramTrackingPoint>");
    qRegisterMetaType<RMCData>("RMCData");
    qRegisterMetaType<sendExGuideData>("sendExGuideData");
    qRegisterMetaType<exGuideMeasurement>("exGuideMeasurement");
    qRegisterMetaType<CanonicalSeekerFrame>("CanonicalSeekerFrame");
    qRegisterMetaType<ProtocolCommandRequest>("ProtocolCommandRequest");
    // qRegisterMetaType<TiltFrame>("TiltFrame");   // 倾角仪串口停用

    // ═══ 主线程对象：QML 直接访问 ═══
    LaserData *laserData = new LaserData(&app);
    LaserSendData *laserSendData = new LaserSendData(&app);
    ImageData *imageData = new ImageData(&app);
    ImageSendData *imageSendData = new ImageSendData(&app);
    TurntableDataHex * turntableData = new TurntableDataHex(&app);
    TurntableSendDataHex *turntableSendData = new TurntableSendDataHex(&app);
    BDData *bdData = new BDData(&app);
    CCDData *ccdData = new CCDData(&app);
    // TiltData *tiltData = new TiltData(&app);        // 倾角仪串口停用
    // 六自由度转台 UDP 倾角控制（主线程对象，QML 直接调用；接口见 SixDofMotionClient.h）
    SixDofMotionClient *sixDofMotion = new SixDofMotionClient(&app);
    // CCD 串口对象固定运行在主线程（指令量小、无阻塞等待，不需要独立线程）
    SerialPortCCD *ccdPort = new SerialPortCCD(&app);
    // dowork() 会创建 QSerialPort 与定时器（即真正打开串口），已推迟到登录校验通过后
    // 执行，见文件末尾 startupRequested 的处理。
    // 模板装订数据对象停用（模板装订不再由本软件上传，QML 侧也已无生效引用）
    // TemplateBindingData *templateBindingData = new TemplateBindingData(&app);

    // 全局单例日志管理器
    LogManager *logManager = LogManager::instance();
    logManager->setParent(&app);

    // 数据保存控制器（方案 C：图像/激光串口原始数据 txt + 转台周期状态帧 csv
    //                  + 视频 record-file 录 TS → ffmpeg 转 MP4）
    DataRecorder *dataRecorder = new DataRecorder(&app);
    TargetTrackingController *targetTracker =
            new TargetTrackingController(&app);

    // ═══ 工作线程对象：只处理串口 I/O ═══
    SerialPortLaser *laserPort = new SerialPortLaser;       // 无父对象
    SerialPortImage *imagePort = new SerialPortImage;
    SerialPortTurntableHex *turntablePort = new SerialPortTurntableHex;
    SerialPortBD *bdPort = new SerialPortBD;
    // SerialPortTiltmeter *tiltPort = new SerialPortTiltmeter;   // 倾角仪串口停用
    // 模板装订上传 Worker 停用：模板装订不再由本软件上传，相关对象/线程不创建
    // （TemplateBindingClient.h/.cpp 文件保留，仅注释掉使用处）
    // TemplateBindingWorker *networkWorker = new TemplateBindingWorker;

    // 把 Data 对象注入给 Worker 存引用（parseData 需要 laserData->updateFromFrame）
    laserPort->setLaserData(laserData);
    laserPort->setLaserSendData(laserSendData);
    imagePort->setImageData(imageData);
    imagePort->setImageSendData(imageSendData);
    turntablePort->setTurntableDataHex(turntableData);
    turntablePort->setTurntableSendDataHex(turntableSendData);
    ccdPort->setCcdData(ccdData);
    // tiltPort->setTiltData(tiltData);   // 倾角仪串口停用
    //创建手柄对象
    Myhandle *_myhandle = new Myhandle(nullptr);   // 无父对象，将移到子线程
    //创建模式管理对象
    ModeController m_modeController(&app);  //释放的信号分别连接到手柄线程和导引头串口线程
    GamepadBridge *m_gamepadBridge = new GamepadBridge(&app);

    // 启动登录校验：口令只以 HMAC 摘要形式存在（见 auth/AuthManager.h）
    AuthManager auth(&app);


    // ═══ 1) 先加载 QML，建立绑定 ═══
    QQmlApplicationEngine engine;
    engine.addImportPath(TaoQuickImportPath);
    engine.addImportPath(app.applicationDirPath());
    engine.rootContext()->setContextProperty("taoQuickImportPath", TaoQuickImportPath);
    engine.rootContext()->setContextProperty("auth", &auth);
    engine.rootContext()->setContextProperty("laserData", laserData);
    engine.rootContext()->setContextProperty("laserSendData", laserSendData);
    engine.rootContext()->setContextProperty("imageData", imageData);
    engine.rootContext()->setContextProperty("imageSendData", imageSendData);
    engine.rootContext()->setContextProperty("turntableData", turntableData);
    engine.rootContext()->setContextProperty("turntableSendData", turntableSendData);
    engine.rootContext()->setContextProperty("bdData", bdData);
    engine.rootContext()->setContextProperty("ccdData", ccdData);
    // engine.rootContext()->setContextProperty("tiltData", tiltData);   // 倾角仪串口停用
    // 六自由度转台倾角控制（预留接口：连接/连接判断、X/Y 倾角下发、执行时间、回中位/回底部）
    engine.rootContext()->setContextProperty("sixDofMotion", sixDofMotion);
    // engine.rootContext()->setContextProperty("handle", _myhandle);
    engine.rootContext()->setContextProperty("modeController", &m_modeController);
    engine.rootContext()->setContextProperty("gamepadBridge", m_gamepadBridge);
    // engine.rootContext()->setContextProperty("templateBindingData", templateBindingData);   // 模板装订停用
    engine.rootContext()->setContextProperty("logManager", logManager);
    engine.rootContext()->setContextProperty("dataRecorder", dataRecorder);
    engine.rootContext()->setContextProperty("targetTracker", targetTracker);
    qmlRegisterType<VlcVideoItem>("VlcVideo", 1, 0, "VlcVideo");
    qmlRegisterType<VlcFrameItem>("VlcVideo", 1, 0, "VlcFrame");

    const QUrl url(QStringLiteral("qrc:/main.qml"));
    QObject::connect(&engine, &QQmlApplicationEngine::objectCreated,
                     &app, [url](QObject *obj, const QUrl &objUrl) {
        if (!obj && url == objUrl) {
            qCritical() << "Failed to load QML file";
            QCoreApplication::exit(-1);
        }
    }, Qt::DirectConnection);
    engine.load(url);

    // ── 视频流目标检测：VlcVideoItem → StreamProcessor（工作线程）→ 回传显示 / CCD 目标中心 ──
    // 创建、模型加载与线程启动全部推迟到登录校验通过之后（见文件末尾 startupRequested
    // 的处理）：视频播放器位于登录门禁之后的 Loader 里，必须等主界面实例化才能找到它。
    // 在这里先声明指针，是因为关停段还要引用它们（登录未通过时始终为 nullptr）。
    StreamProcessor *streamProc = nullptr;
    QThread *streamThread = nullptr;

    // ═══ 2) 连线：Data（主线程）↔ Worker（工作线程），全部 QueuedConnection ═══

    // ── Laser: 主线程 Data → 工作线程 Worker ──
    QObject::connect(laserData, &LaserData::requestOpenPort,  laserPort, &SerialPortLaser::onOpenPort,  Qt::QueuedConnection);
    QObject::connect(laserData, &LaserData::requestClosePort, laserPort, &SerialPortLaser::onClosePort, Qt::QueuedConnection);
    QObject::connect(laserData, &LaserData::requestScanPorts, laserPort, &SerialPortLaser::onScanPorts, Qt::QueuedConnection);
    QObject::connect(laserData, &LaserData::requestLoadProtocolProfile,
                     laserPort, &SerialPortLaser::onLoadProtocolProfile,
                     Qt::QueuedConnection);
    QObject::connect(laserData, &LaserData::requestRestoreDefaultProtocolProfile,
                     laserPort, &SerialPortLaser::onRestoreDefaultProtocolProfile,
                     Qt::QueuedConnection);
    QObject::connect(laserSendData, &LaserSendData::requestSendCommand,
                     laserPort, &SerialPortLaser::onSendCommand,
                     Qt::QueuedConnection);

    // ── Laser: 工作线程 Worker → 主线程 Data ──
    QObject::connect(laserPort, &SerialPortLaser::portOpened,   laserData, &LaserData::setPortOpen, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::portClosed,   laserData, [laserData]{ laserData->setPortOpen(false); }, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::portError,    laserData, &LaserData::setError,    Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::portsChanged, laserData, &LaserData::setPortList, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::laserFrameReceived, laserData, &LaserData::updateFromFrame, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::canonicalFrameReceived,
                     laserData, &LaserData::updateFromCanonicalFrame,
                     Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::protocolProfileLoadFinished,
                     laserData, &LaserData::applyProtocolProfileResult,
                     Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::protocolDiagnostic,
                     logManager, [logManager](const QString &message) {
        logManager->addLog(QStringLiteral("协议"), message);
    }, Qt::QueuedConnection);
    
    // ── Image: 主线程 Data → 工作线程 Worker ──
    QObject::connect(imageData, &ImageData::requestOpenPort,  imagePort, &SerialPortImage::onOpenPort,  Qt::QueuedConnection);
    QObject::connect(imageData, &ImageData::requestClosePort, imagePort, &SerialPortImage::onClosePort, Qt::QueuedConnection);
    QObject::connect(imageData, &ImageData::requestScanPorts, imagePort, &SerialPortImage::onScanPorts, Qt::QueuedConnection);
    QObject::connect(imageData, &ImageData::requestLoadProtocolProfile,
                     imagePort, &SerialPortImage::onLoadProtocolProfile,
                     Qt::QueuedConnection);
    QObject::connect(imageData, &ImageData::requestRestoreDefaultProtocolProfile,
                     imagePort, &SerialPortImage::onRestoreDefaultProtocolProfile,
                     Qt::QueuedConnection);
    QObject::connect(imageSendData, &ImageSendData::requestSendCommand,
                     imagePort, &SerialPortImage::onSendCommand,
                     Qt::QueuedConnection);


    // ── Image: 工作线程 Worker → 主线程 Data ──
    QObject::connect(imagePort, &SerialPortImage::portOpened,   imageData, &ImageData::setPortOpen, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::portClosed,   imageData, [imageData]{ imageData->setPortOpen(false); }, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::portError,    imageData, &ImageData::setError,    Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::portsChanged, imageData, &ImageData::setPortList, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::imageFrameReceived, imageData, &ImageData::updateFromFrame, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::canonicalFrameReceived,
                     imageData, &ImageData::updateFromCanonicalFrame,
                     Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::protocolProfileLoadFinished,
                     imageData, &ImageData::applyProtocolProfileResult,
                     Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::protocolDiagnostic,
                     logManager, [logManager](const QString &message) {
        logManager->addLog(QStringLiteral("协议"), message);
    }, Qt::QueuedConnection);
    // ── 图像 B 帧 / 激光接收帧：取各自 Data 对象解析后的工程量存 csv（不再是原始 hex）──
    // DirectConnection：两者同在主线程，且必须在本帧字段刚更新完时立即取值，
    // 否则排队执行时 Data 对象可能已经读到下一帧，导致同一帧数据写两遍/漏写。
    dataRecorder->setImageData(imageData);
    QObject::connect(imageData, &ImageData::frameParsed,
                     dataRecorder, &DataRecorder::onImageFrame, Qt::DirectConnection);
    dataRecorder->setLaserData(laserData);
    QObject::connect(laserData, &LaserData::frameParsed,
                     dataRecorder, &DataRecorder::onLaserFrame, Qt::DirectConnection);
    // ── 视频录制中途被换源/重连打断 → 写日志面板，避免无声丢数据 ──
    QObject::connect(dataRecorder, &DataRecorder::videoRecordInterrupted,
                     logManager, [logManager](const QString &msg) { logManager->addLog("保存", msg); });

    // ── 偏差像素链：QML点击 → VlcVideoItem → imageSendData(桥) → imagePort → imageSendData ──
    QObject::connect(imageSendData, &ImageSendData::deviationPixelRelayed, imagePort, &SerialPortImage::recvDeviationPixel, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::reqSendDeviationPixel, imageSendData, &ImageSendData::buildDeviation, Qt::QueuedConnection);

    // ── Turntable: 主线程 Data → 工作线程 Worker ──
    QObject::connect(turntableData, &TurntableDataHex::requestOpenPort,  turntablePort, &SerialPortTurntableHex::onOpenPort,  Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::requestClosePort, turntablePort, &SerialPortTurntableHex::onClosePort, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::requestScanPorts, turntablePort, &SerialPortTurntableHex::onScanPorts, Qt::QueuedConnection);

    // ── Turntable: 工作线程 Worker → 主线程 Data ──
    QObject::connect(turntablePort, &SerialPortTurntableHex::portOpened,   turntableData, &TurntableDataHex::setPortOpen, Qt::QueuedConnection);
    QObject::connect(turntablePort, &SerialPortTurntableHex::portClosed,   turntableData, [turntableData]{ turntableData->setPortOpen(false); }, Qt::QueuedConnection);
    QObject::connect(turntablePort, &SerialPortTurntableHex::portError,    turntableData, &TurntableDataHex::setError,    Qt::QueuedConnection);
    QObject::connect(turntablePort, &SerialPortTurntableHex::portsChanged, turntableData, &TurntableDataHex::setPortList, Qt::QueuedConnection);

    //Turntable 信号与槽连接
    QObject::connect(turntableSendData, &TurntableSendDataHex::requestSendProgramMode,   turntablePort, &SerialPortTurntableHex::sendProgramMode, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::requestProgramAxisCommand,
                     turntablePort, &SerialPortTurntableHex::sendProgramAxisCommand,
                     Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqopenTurntable,   turntablePort, &SerialPortTurntableHex::openTurntable, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqreleaseTurntable,   turntablePort, &SerialPortTurntableHex::releaseTurntable, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqzeroTurntable,   turntablePort, &SerialPortTurntableHex::zeroTurntable, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqresetTurntable,   turntablePort, &SerialPortTurntableHex::resetTurntable, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqcloseTurntable,   turntablePort, &SerialPortTurntableHex::closeTurntable, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqAxisEnable,
                     turntablePort, &SerialPortTurntableHex::enableAxis, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqAxisStop,
                     turntablePort, &SerialPortTurntableHex::stopAxis, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqAxisZero,
                     turntablePort, &SerialPortTurntableHex::zeroAxis, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::sinMove,  turntablePort, &SerialPortTurntableHex::sendSwingMode, Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqTrackingCorrection,
                     turntablePort, &SerialPortTurntableHex::sendTrackingCorrection,
                     Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqInnerAngleZeroCorrection,
                     turntablePort, &SerialPortTurntableHex::zeroInnerAngleOffset,
                     Qt::QueuedConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqLaserInnerAngleZeroCorrection,
                     turntablePort, &SerialPortTurntableHex::setLaserInnerAngleOffset,
                     Qt::QueuedConnection);
    QObject::connect(turntableSendData,
                     &TurntableSendDataHex::requestStartProgramTracking,
                     turntablePort,
                     &SerialPortTurntableHex::startProgramTracking,
                     Qt::QueuedConnection);
    QObject::connect(turntableSendData,
                     &TurntableSendDataHex::requestStopProgramTracking,
                     turntablePort,
                     &SerialPortTurntableHex::stopProgramTracking,
                     Qt::QueuedConnection);
    QObject::connect(turntablePort,
                     &SerialPortTurntableHex::programTrackingRunningChanged,
                     turntableSendData,
                     &TurntableSendDataHex::setProgramTrackingRunning,
                     Qt::QueuedConnection);
    QObject::connect(turntablePort,
                     &SerialPortTurntableHex::programTrackingFailed,
                     turntableSendData,
                     &TurntableSendDataHex::reportProgramTrackingError,
                     Qt::QueuedConnection);
    // 零位修正请求发出后立即记录会话状态，作为进入外引导模式的统一门禁。
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqInnerAngleZeroCorrection,
                     &m_modeController, &ModeController::markInnerAngleZeroCorrected,
                     Qt::DirectConnection);
    QObject::connect(turntableSendData, &TurntableSendDataHex::reqLaserInnerAngleZeroCorrection,
                     &m_modeController, &ModeController::markInnerAngleZeroCorrected,
                     Qt::DirectConnection);

    // ── 转台：人工发送延迟探针打点（T1）──────────────────────────────
    // 只测程控"发送数据"这一个入口（TurntableSendDataHex::buildFrame → 本信号）。
    // 以 turntableSendData 作 context，lambda 在主线程随信号发射同步执行，
    // 取到的就是点击时刻。
    // 探针关闭时这个连接只做一次原子读后返回，不影响原有功能。
    QObject::connect(turntableSendData, &TurntableSendDataHex::requestSendProgramMode,
                     turntableSendData, [](const programSend_frameHex &) {
                         SendLat::markClick(SendLat::Turntable);
                     });

    QObject::connect(turntablePort, &SerialPortTurntableHex::requpdateframe,   turntableData, &TurntableDataHex::updateframe, Qt::QueuedConnection);
    // ── 转台周期状态帧 → 数据保存（与界面同一份反馈帧，一帧一行 csv）──
    QObject::connect(turntablePort, &SerialPortTurntableHex::requpdateframe,
                     dataRecorder, &DataRecorder::onTurntableFrame, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::myinner_angleChanged,  turntableSendData, &TurntableSendDataHex::recvinner_angle, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::mymiddle_angleChanged,  turntableSendData, &TurntableSendDataHex::recvmiddle_angle, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::myoutter_angleChanged,  turntableSendData, &TurntableSendDataHex::recvoutter_angle, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::stepAngleChanged,  turntablePort, &SerialPortTurntableHex::setStepAngle, Qt::QueuedConnection);
    QObject::connect(turntableData, &TurntableDataHex::speedMultiplierChanged,  turntablePort, &SerialPortTurntableHex::setSpeedMultiplier, Qt::QueuedConnection);

    // ── BD: 主线程 Data → 工作线程 Worker ──
    QObject::connect(bdData, &BDData::requestOpenPort,  bdPort, &SerialPortBD::onOpenPort,  Qt::QueuedConnection);
    QObject::connect(bdData, &BDData::requestClosePort, bdPort, &SerialPortBD::onClosePort, Qt::QueuedConnection);
    QObject::connect(bdData, &BDData::requestScanPorts, bdPort, &SerialPortBD::onScanPorts, Qt::QueuedConnection);

    // ── BD: 工作线程 Worker → 主线程 Data ──
    QObject::connect(bdPort, &SerialPortBD::portOpened,   bdData, &BDData::setPortOpen, Qt::QueuedConnection);
    QObject::connect(bdPort, &SerialPortBD::portClosed,   bdData, [bdData]{ bdData->setPortOpen(false); }, Qt::QueuedConnection);
    QObject::connect(bdPort, &SerialPortBD::portError,    bdData, &BDData::setError,    Qt::QueuedConnection);
    QObject::connect(bdPort, &SerialPortBD::portsChanged, bdData, &BDData::setPortList, Qt::QueuedConnection);
    QObject::connect(bdPort, &SerialPortBD::bdFrameReceived, bdData, &BDData::updateFromFrame, Qt::QueuedConnection);

    // ── Tiltmeter: 倾角仪串口停用，改为人工观看数显屏（以下连接全部注释保留）──
    // QObject::connect(tiltData, &TiltData::requestOpenPort,       tiltPort, &SerialPortTiltmeter::onOpenPort,       Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestClosePort,      tiltPort, &SerialPortTiltmeter::onClosePort,      Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestScanPorts,      tiltPort, &SerialPortTiltmeter::onScanPorts,      Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestSetPollInterval, tiltPort, &SerialPortTiltmeter::onSetPollInterval, Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestSetSlaveAddress, tiltPort, &SerialPortTiltmeter::onSetSlaveAddress, Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestSendToPlatform, tiltPort, &SerialPortTiltmeter::onSendToPlatform, Qt::QueuedConnection);
    // QObject::connect(tiltData, &TiltData::requestSetTarget,      tiltPort, &SerialPortTiltmeter::onSetTarget,      Qt::QueuedConnection);

    // ── Tiltmeter: 工作线程 Worker → 主线程 Data ──
    // QObject::connect(tiltPort, &SerialPortTiltmeter::portOpened,    tiltData, &TiltData::setPortOpen, Qt::QueuedConnection);
    // QObject::connect(tiltPort, &SerialPortTiltmeter::portClosed,    tiltData, [tiltData]{ tiltData->setPortOpen(false); }, Qt::QueuedConnection);
    // QObject::connect(tiltPort, &SerialPortTiltmeter::portError,     tiltData, &TiltData::setError,    Qt::QueuedConnection);
    // QObject::connect(tiltPort, &SerialPortTiltmeter::portsChanged,  tiltData, &TiltData::setPortList, Qt::QueuedConnection);
    // QObject::connect(tiltPort, &SerialPortTiltmeter::tiltFrameReceived, tiltData, &TiltData::updateFromFrame, Qt::QueuedConnection);

    // ── CCD: Data → CCD 串口（主线程，QueuedConnection 保持原异步语义）──
    QObject::connect(ccdData, &CCDData::requestOpenPort,  ccdPort, &SerialPortCCD::onOpenPort,  Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::requestClosePort, ccdPort, &SerialPortCCD::onClosePort, Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::requestScanPorts, ccdPort, &SerialPortCCD::onScanPorts, Qt::QueuedConnection);
    // CCD 指令信号
    QObject::connect(ccdData, &CCDData::req30XFocus,        ccdPort, &SerialPortCCD::send30XFocus,        Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::req1XFocus,         ccdPort, &SerialPortCCD::send1XFocus,         Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqdigZoomopen,     ccdPort, &SerialPortCCD::senddigZoomopen,     Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqdigZoomclose,    ccdPort, &SerialPortCCD::senddigZoomclose,    Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqBacklightopen,   ccdPort, &SerialPortCCD::sendBacklightopen,   Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqBacklightclose,  ccdPort, &SerialPortCCD::sendBacklightclose,  Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqResolutionchange, ccdPort, &SerialPortCCD::sendResolutionchange, Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqZoomMove,        ccdPort, &SerialPortCCD::sendZoomMove,        Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqZoomStop,        ccdPort, &SerialPortCCD::sendZoomStop,        Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqFocusMode,       ccdPort, &SerialPortCCD::sendFocusMode,       Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqFocusMove,       ccdPort, &SerialPortCCD::sendFocusMove,       Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqFocusStop,       ccdPort, &SerialPortCCD::sendFocusStop,       Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqDefogSetting,    ccdPort, &SerialPortCCD::sendDefogSetting,    Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqHeatHazeLevel,   ccdPort, &SerialPortCCD::sendHeatHazeLevel,   Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqNoiseReductionSetting, ccdPort, &SerialPortCCD::sendNoiseReductionSetting, Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqStabilizationSetting,  ccdPort, &SerialPortCCD::sendStabilizationSetting,  Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqWhiteBalanceMode, ccdPort, &SerialPortCCD::sendWhiteBalanceMode, Qt::QueuedConnection);
    QObject::connect(ccdData, &CCDData::reqWhiteBalanceGain, ccdPort, &SerialPortCCD::sendWhiteBalanceGain, Qt::QueuedConnection);

    // ── CCD: CCD 串口 → Data（主线程）──
    QObject::connect(ccdPort, &SerialPortCCD::portOpened,   ccdData, &CCDData::setPortOpen, Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::portClosed,   ccdData, [ccdData]{ ccdData->setPortOpen(false); }, Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::portError,    ccdData, &CCDData::setError,    Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::portsChanged, ccdData, &CCDData::setPortList, Qt::QueuedConnection);
    // CCD 视频流接入状态由 Myvideo5.qml 写入；断开时停止并取消 CCD 外引导源
    QObject::connect(ccdData, &CCDData::videoStreamConnectedChanged,
                     ccdPort, &SerialPortCCD::onVideoStreamConnectedChanged,
                     Qt::QueuedConnection);


    // ── TemplateBinding: 模板装订上传已停用（不再由本软件上传），以下连接全部注释保留 ──
    // ── TemplateBinding: 主线程 Data → 网络线程 Worker ──
    // QObject::connect(templateBindingData, &TemplateBindingData::requestConnect,    networkWorker, &TemplateBindingWorker::onConnect,    Qt::QueuedConnection);
    // QObject::connect(templateBindingData, &TemplateBindingData::requestDisconnect, networkWorker, &TemplateBindingWorker::onDisconnect, Qt::QueuedConnection);
    // QObject::connect(templateBindingData, &TemplateBindingData::requestSendImages, networkWorker, &TemplateBindingWorker::onSendImages,  Qt::QueuedConnection);
    // QObject::connect(templateBindingData, &TemplateBindingData::requestSendTxt,    networkWorker, &TemplateBindingWorker::onSendTxt,     Qt::QueuedConnection);

    // Network worker -> GUI-thread data object: all status updates are queued,
    // so the worker never calls TemplateBindingData methods from its own thread.
    // QObject::connect(networkWorker, &TemplateBindingWorker::connectedStatusChanged,
    //                  templateBindingData, &TemplateBindingData::setConnected, Qt::QueuedConnection);
    // QObject::connect(networkWorker, &TemplateBindingWorker::statusMessageChanged,
    //                  templateBindingData, &TemplateBindingData::setStatusMessage, Qt::QueuedConnection);
    // QObject::connect(networkWorker, &TemplateBindingWorker::sendProgressChanged,
    //                  templateBindingData, &TemplateBindingData::setSendProgress, Qt::QueuedConnection);
    // QObject::connect(networkWorker, &TemplateBindingWorker::imageSentStatusChanged,
    //                  templateBindingData, &TemplateBindingData::setImageSent, Qt::QueuedConnection);
    // QObject::connect(networkWorker, &TemplateBindingWorker::txtSentStatusChanged,
    //                  templateBindingData, &TemplateBindingData::setTxtSent, Qt::QueuedConnection);

    // TXT JSON snapshot handshake: worker requests -> GUI thread builds JSON -> replies
    // QObject::connect(networkWorker, &TemplateBindingWorker::requestTxtSnapshot,
    //                  templateBindingData, &TemplateBindingData::provideTxtSnapshot, Qt::QueuedConnection);
    // QObject::connect(templateBindingData, &TemplateBindingData::txtSnapshotReady,
    //                  networkWorker, &TemplateBindingWorker::onTxtSnapshotReady, Qt::QueuedConnection);

    // 图片快照握手：worker 请求 -> 主线程提供当前图片 -> 发送图片报文
    // QObject::connect(networkWorker, &TemplateBindingWorker::requestImageSnapshot,
    //                  templateBindingData, &TemplateBindingData::provideImageSnapshot, Qt::QueuedConnection);
    // QObject::connect(templateBindingData, &TemplateBindingData::imageSnapshotReady,
    //                  networkWorker, &TemplateBindingWorker::onImageSnapshotReady, Qt::QueuedConnection);

    //模式控制器的信号连接
    // 模式控制器 → 各串口线程（运行模式 / 外引导源 / 跟踪周期 变更通知）
    QObject::connect(&m_modeController, &ModeController::modeChanged, _myhandle, &Myhandle::modechanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::modeChanged, laserPort, &SerialPortLaser::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::modeChanged, imagePort, &SerialPortImage::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::modeChanged, turntablePort, &SerialPortTurntableHex::ProgramModeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::modeChanged, ccdPort, &SerialPortCCD::ExmodeChanged, Qt::QueuedConnection);

    QObject::connect(&m_modeController, &ModeController::exguideSrcChanged, laserPort, &SerialPortLaser::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSrcChanged, imagePort, &SerialPortImage::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSrcChanged, ccdPort, &SerialPortCCD::ExmodeChanged, Qt::QueuedConnection);

    QObject::connect(&m_modeController, &ModeController::exguideSettingChanged, laserPort, &SerialPortLaser::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSettingChanged, imagePort, &SerialPortImage::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSettingChanged, ccdPort, &SerialPortCCD::ExmodeChanged, Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSettingChanged,
                     turntablePort, &SerialPortTurntableHex::ExGuidePeriodChanged,
                     Qt::QueuedConnection);
    QObject::connect(&m_modeController, &ModeController::exguideSrcChanged,
                     turntablePort, &SerialPortTurntableHex::ExGuideSourceChanged,
                     Qt::QueuedConnection);

    // 外引导源不可用（串口未打开/CCD视频未接入）时，弹窗提示
    QObject::connect(laserPort, &SerialPortLaser::exguideSerialNotOpen, laserData, &LaserData::popupMessage, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::exguideSerialNotOpen, imageData, &ImageData::popupMessage, Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::exguideSerialNotOpen, ccdData, &CCDData::popupMessage, Qt::QueuedConnection);

    // 激光串口或 CCD 视频流不可用时：保留外引导模式，只取消对应外引导源
    QObject::connect(laserPort, &SerialPortLaser::exguideSourceUnavailable,
                     &m_modeController, &ModeController::onExguideLaserSourceLost,
                     Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::exguideSourceUnavailable,
                     &m_modeController, &ModeController::onExguideCcdSourceLost,
                     Qt::QueuedConnection);

    // 图像头串口打开期间：每500ms检查帧编号，连续2s未变化时弹窗提示通信故障
    QObject::connect(imagePort, &SerialPortImage::imageCommunicationFault,
                     imageData, &ImageData::popupMessage, Qt::QueuedConnection);

    // 外引导过程中图像导引头帧编号不再更新（通信中断）：弹窗提示，
    // 保留外引导模式，只通知界面取消图像导引头外引导源选择
    QObject::connect(imagePort, &SerialPortImage::exguideLinkLost, imageData, &ImageData::popupMessage, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::exguideLinkLost,
                     &m_modeController, &ModeController::onExguideLinkLost, Qt::QueuedConnection);
    // 图像头外引导链路中断并停止本路定时器后，转台三轴立即停车。
    QObject::connect(imagePort, &SerialPortImage::reqStopExGuideAxes,
                     turntablePort, &SerialPortTurntableHex::closeTurntable,
                     Qt::QueuedConnection);

    //手柄信号连接
    QObject::connect(_myhandle, &Myhandle::handleModeSignal, turntablePort, &SerialPortTurntableHex::sendHandleMode, Qt::QueuedConnection);

    //QML gamepad与手柄信号连接
    QObject::connect(m_gamepadBridge, &GamepadBridge::axisLeftXChange, _myhandle, &Myhandle::axisLeftXChanged, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::axisLeftYChange, _myhandle, &Myhandle::axisLeftYChanged, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::axisRightXChange, _myhandle, &Myhandle::axisRightXChanged, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::buttonL2Change, _myhandle, &Myhandle::buttonL2Changed, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::buttonR2Change, _myhandle, &Myhandle::buttonR2Changed, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::buttonAChange, _myhandle, &Myhandle::buttonAChanged, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::buttonBChange, _myhandle, &Myhandle::buttonBChanged, Qt::QueuedConnection);
    QObject::connect(m_gamepadBridge, &GamepadBridge::updateGamepad, _myhandle, &Myhandle::update, Qt::QueuedConnection);

    //为实现外引导模式进行的信号连接
    QObject::connect(imagePort, &SerialPortImage::reqTimesync, turntablePort, &SerialPortTurntableHex::sendTimesync, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::reqTimesync, turntablePort, &SerialPortTurntableHex::sendTimesync, Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::reqTimesync, turntablePort, &SerialPortTurntableHex::sendTimesync, Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::exGuideMeasurementReady,
                     turntablePort, &SerialPortTurntableHex::recvExGuideMeasurement,
                     Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::exGuideMeasurementReady,
                     turntablePort, &SerialPortTurntableHex::recvExGuideMeasurement,
                     Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::exGuideMeasurementReady,
                     turntablePort, &SerialPortTurntableHex::recvExGuideMeasurement,
                     Qt::QueuedConnection);
    QObject::connect(imagePort, &SerialPortImage::exGuide1sTick,
                     turntablePort, &SerialPortTurntableHex::sendAbsoluteTrackMode_1s,
                     Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::exGuide1sTick,
                     turntablePort, &SerialPortTurntableHex::sendAbsoluteTrackMode_1s,
                     Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::exGuide1sTick,
                     turntablePort, &SerialPortTurntableHex::sendAbsoluteTrackMode_1s,
                     Qt::QueuedConnection);

    QObject::connect(imagePort, &SerialPortImage::reqExsend_20ms, turntablePort, &SerialPortTurntableHex::sendTrackMode_20ms, Qt::QueuedConnection);
    QObject::connect(laserPort, &SerialPortLaser::reqExsend_20ms, turntablePort, &SerialPortTurntableHex::sendTrackMode_20ms, Qt::QueuedConnection);
    QObject::connect(ccdPort, &SerialPortCCD::reqExsend_20ms, turntablePort, &SerialPortTurntableHex::sendTrackMode_20ms, Qt::QueuedConnection);

    // ═══ 3) 创建线程并迁移 Worker ═══
    QThread *Laserthread = new QThread;
    QThread *Imagethread = new QThread;
    QThread *Turntablethread = new QThread;
    QThread *Handlethread = new QThread;
    QThread *BDthread = new QThread;
    // QThread *Tiltthread = new QThread;   // 倾角仪串口停用
    // QThread *NetworkThread = new QThread;   // 模板装订上传停用
    laserPort->moveToThread(Laserthread);
    imagePort->moveToThread(Imagethread);
    turntablePort->moveToThread(Turntablethread);
    bdPort->moveToThread(BDthread);
    // tiltPort->moveToThread(Tiltthread);   // 倾角仪串口停用
    _myhandle->moveToThread(Handlethread);
    // networkWorker->moveToThread(NetworkThread);   // 模板装订上传停用

    QObject::connect(Laserthread, &QThread::started, laserPort, &SerialPortLaser::dowork);
    QObject::connect(Imagethread, &QThread::started, imagePort, &SerialPortImage::dowork);
    QObject::connect(Turntablethread, &QThread::started, turntablePort, &SerialPortTurntableHex::dowork);
    QObject::connect(BDthread, &QThread::started, bdPort, &SerialPortBD::dowork);
    // QObject::connect(Tiltthread, &QThread::started, tiltPort, &SerialPortTiltmeter::dowork);   // 倾角仪串口停用

    // 线程退出 → 先删 worker（已无事件循环在使用） → 再删线程自身
    QObject::connect(Laserthread, &QThread::finished, laserPort,    &QObject::deleteLater);
    QObject::connect(Laserthread, &QThread::finished, Laserthread,  &QObject::deleteLater);
    QObject::connect(Imagethread, &QThread::finished, imagePort,    &QObject::deleteLater);
    QObject::connect(Imagethread, &QThread::finished, Imagethread,  &QObject::deleteLater);
    QObject::connect(Turntablethread, &QThread::finished, turntablePort,    &QObject::deleteLater);
    QObject::connect(Turntablethread, &QThread::finished, Turntablethread,  &QObject::deleteLater);
    QObject::connect(Handlethread,    &QThread::finished, _myhandle,        &QObject::deleteLater);
    QObject::connect(Handlethread,    &QThread::finished, Handlethread,     &QObject::deleteLater);
    QObject::connect(BDthread,       &QThread::finished, bdPort,           &QObject::deleteLater);
    QObject::connect(BDthread,       &QThread::finished, BDthread,         &QObject::deleteLater);
    // QObject::connect(Tiltthread,     &QThread::finished, tiltPort,         &QObject::deleteLater);   // 倾角仪串口停用
    // QObject::connect(Tiltthread,     &QThread::finished, Tiltthread,       &QObject::deleteLater);   // 倾角仪串口停用
    // QObject::connect(NetworkThread,  &QThread::finished, networkWorker,    &QObject::deleteLater);   // 模板装订上传停用
    // QObject::connect(NetworkThread,  &QThread::finished, NetworkThread,    &QObject::deleteLater);   // 模板装订上传停用


    // ═══ 4) 登录校验通过后才启动硬件相关部分 ═══
    // 串口线程的 started 信号连着各 worker 的 dowork()（打开串口），视频线程会拉起
    // 取流与模板匹配，CCD 串口的 dowork() 也在这里才执行 —— 校验没通过就一行都不跑。
    // QML 侧顺序固定：先实例化主界面（Loader 激活），再调用 beginStartup()。
    QObject::connect(&auth, &AuthManager::startupRequested, &app, [&]() {
        ccdPort->dowork();   // 在主线程创建 QSerialPort 与定时器

        // ── 视频流目标检测：VlcVideoItem → StreamProcessor（工作线程）→ 回传显示 / CCD 目标中心 ──
        streamProc = new StreamProcessor;   // 无父对象，随后移入视频处理线程
        streamThread = new QThread;
        targetTracker->setProcessor(streamProc);

        // 双路视频：按 objectName 明确区分导引头和 CCD，不能再取“第一个”
        // VlcVideoItem。视觉推理固定消费 CCD，录像暂时沿用导引头画面。
        if (QObject *rootObj = engine.rootObjects().value(0)) {
            VlcVideoItem *guideVlcItem =
                    rootObj->findChild<VlcVideoItem*>(QStringLiteral("guideVideoPlayer"));
            VlcVideoItem *ccdVlcItem =
                    rootObj->findChild<VlcVideoItem*>(QStringLiteral("ccdVideoPlayer"));

            if (ccdVlcItem) {
                streamProc->setVideoSource(ccdVlcItem);
            } else {
                qWarning() << "[main] ccdVideoPlayer not found; StreamProcessor will run without video source";
            }

            if (guideVlcItem) {
                dataRecorder->setVideoItem(guideVlcItem);
            } else if (ccdVlcItem) {
                qWarning() << "[main] guideVideoPlayer not found; video recording will use CCD";
                dataRecorder->setVideoItem(ccdVlcItem);
            } else {
                qWarning() << "[main] No VlcVideoItem found; video recording is unavailable";
            }
        } else {
            qWarning() << "[main] QML root object missing; StreamProcessor will run without video source";
        }

        // YOLO 检测已停用。CCD 外引导目标中心只由手动框选后的模板匹配提供。
        // 原有模型加载代码保留在下面，后续需要恢复 YOLO 时再打开。
#if 0
        // 加载 YOLO 模型：优先可执行文件目录下的 models/，其次可执行文件目录、工作目录
        const QString appDir = QCoreApplication::applicationDirPath();
        QDir parentDir(appDir);
        parentDir.cdUp();  // 回到父目录
        QStringList modelCandidates;
        modelCandidates << appDir + "/models/best.onnx"
                        << appDir + "/best.onnx"
                        << parentDir.filePath("models/best.onnx")
                        << parentDir.filePath("best.onnx")
                        << QStringLiteral("E:/QTproject/yolov3model2/best.onnx")
                        << QStringLiteral("E:/QTproject/ONNXRUNTIME2/model/best.onnx");
        QString modelPath;
        for (const QString &candidate : modelCandidates) {
            if (QFileInfo::exists(candidate)) {
                modelPath = candidate;
                break;
            }
        }
        // 推理参数与参考工程一致（best.onnx 为单类 armored_vehicle 模型）
        streamProc->setConfThreshold(0.4f);
        streamProc->setNmsThreshold(0.5f);
        streamProc->setInputSize(416, 416);
        if (!modelPath.isEmpty()) {
            QString namesPath;
            QStringList namesCandidates;
            namesCandidates << QFileInfo(modelPath).dir().filePath("test.names")
                            << QFileInfo(modelPath).dir().filePath("best.names")
                            << appDir + "/test.names"
                            << QStringLiteral("E:/QTproject/yolov4model/test.names");
            for (const QString &candidate : namesCandidates) {
                if (QFileInfo::exists(candidate)) {
                    namesPath = candidate;
                    break;
                }
            }
            // 路径只传给工作对象；实际加载在 StreamProcessor::start() 中执行，
            // 避免 ONNX 初始化阻塞登录后的 QML 首帧。
            streamProc->setModelFiles(modelPath, namesPath);
        } else {
            qWarning() << "[main] 未找到 YOLO 模型文件（已禁用检测，仅透传视频帧）:"
                       << modelCandidates.join(" / ");
        }
#endif
        streamProc->setTargetFps(30);

        // 模板匹配目标中心 → CCD 串口（主线程）。
        QObject::connect(streamProc, &StreamProcessor::targetCenterChanged,
                         ccdPort,    &SerialPortCCD::recvTargetCenter,
                         Qt::QueuedConnection);
        QObject::connect(streamProc, &StreamProcessor::errorOccurred, [](const QString &msg) {
            qWarning() << "[StreamProcessor]" << msg;
        });
        // YOLO 推理门控已停用。模板跟踪由框选和
        // TargetTrackingController 独立启动，不再依赖 YOLO 推理请求。
#if 0
        QObject::connect(&m_modeController, &ModeController::ccdInferenceRequestChanged,
                         streamProc, &StreamProcessor::setInferenceEnabled,
                         Qt::QueuedConnection);
        streamProc->setInferenceEnabled(m_modeController.ccdInferenceRequested());
#endif

        // 线程启动 → 开始处理；finished → 退出线程并回收
        QObject::connect(streamThread, &QThread::started, streamProc, &StreamProcessor::start);
        QObject::connect(streamProc, &StreamProcessor::finished, streamThread, &QThread::quit);
        QObject::connect(streamThread, &QThread::finished, streamProc, &QObject::deleteLater);
        QObject::connect(streamThread, &QThread::finished, streamThread, &QObject::deleteLater);
        streamProc->moveToThread(streamThread);
        streamThread->start();
        Laserthread->start();
        Imagethread->start();
        Turntablethread->start();
        Handlethread->start();
        BDthread->start();
        // Tiltthread->start();   // 倾角仪串口停用
        // NetworkThread->start();   // 模板装订上传停用
    });
    
    const int ret = app.exec();

    // ------------------------------------------------------------------
    // Graceful shutdown: stop every worker thread BEFORE the QApplication,
    // QML engine and data objects are destroyed. Otherwise worker threads
    // keep running and touch already-freed objects (LogManager, Data, QML
    // items), which is a common source of crashes when closing the app.
    // ------------------------------------------------------------------

    // 1) Video processing thread: ask StreamProcessor to stop inside its own
    //    thread (BlockingQueuedConnection), then quit and wait.
    if (streamProc && streamThread && streamThread->isRunning()) {
        QMetaObject::invokeMethod(streamProc, "stop", Qt::BlockingQueuedConnection);
        streamThread->quit();
        streamThread->wait();
    }

    // 2) Serial / handle / network worker threads.
    auto stopWorkerThread = [](QThread *thread) {
        if (thread && thread->isRunning()) {
            thread->quit();
            thread->wait();
        }
    };
    stopWorkerThread(Laserthread);
    stopWorkerThread(Imagethread);
    stopWorkerThread(Turntablethread);
    stopWorkerThread(Handlethread);
    stopWorkerThread(BDthread);
    // stopWorkerThread(Tiltthread);   // 倾角仪串口停用
    // stopWorkerThread(NetworkThread);   // 模板装订上传停用

    // 2.5) 退出前收尾数据保存：三路各自冲刷并关闭文件，最后一路停止时停止视频录制并转封装
    dataRecorder->stopAll();
    // 转封装由异步 QProcess 执行，必须等它完成后再销毁应用对象；否则窗口关闭会把
    // ffmpeg 进程一起终止，最终只留下未清理的 TS 文件。
    dataRecorder->waitForVideoConversion();

    // 3) The thread objects were allocated without a parent; collect them now.
    //    Any pending deleteLater events are dropped when the receiver is
    //    destroyed, so this does not double-delete.
    delete streamThread;
    delete Laserthread;
    delete Imagethread;
    delete Turntablethread;
    delete Handlethread;
    delete BDthread;
    // delete Tiltthread;   // 倾角仪串口停用
    // delete NetworkThread;   // 模板装订上传停用

    return ret;
}
