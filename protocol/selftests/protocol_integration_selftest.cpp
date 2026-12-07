#include "serialport/serialport_image.h"
#include "serialport/serialport_laser.h"
#include <QCoreApplication>
#include <QUrl>
#include <cmath>
#include <cstdio>

#define CHECK(condition) do { if (!(condition)) { \
    std::fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #condition); return 1; } } while (false)

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    ImageData image;
    LaserData laser;
    CanonicalSeekerFrame frame;
    frame.profileId = QStringLiteral("custom");
    frame.canonicalFields.insert("measurement.frameAzimuthDeg", 120.12345);
    frame.canonicalFields.insert("measurement.frameElevationDeg", -100.65432);
    frame.canonicalFields.insert("measurement.losAzimuthDeg", 500.12345);
    frame.canonicalFields.insert("measurement.laserPeriodMs", 200.12345);
    frame.canonicalFields.insert("status.detectorSelfTest", "fault");
    frame.canonicalFields.insert("status.detectorSelfTestRaw", 17);
    frame.canonicalFields.insert("status.detectorSignal", "normal");
    frame.canonicalFields.insert("status.detectorSignalRaw", 42);
    frame.canonicalFields.insert("status.faultState", "fault");
    frame.canonicalFields.insert("status.faultStateRaw", 99);
    frame.canonicalFields.insert("status.faultCode", 7);
    int imageFrames = 0, laserFrames = 0;
    QObject::connect(&image, &ImageData::frameParsed, [&]() { ++imageFrames; });
    QObject::connect(&laser, &LaserData::frameParsed, [&]() { ++laserFrames; });
    image.updateFromCanonicalFrame(frame);
    laser.updateFromCanonicalFrame(frame);
    CHECK(imageFrames == 1 && laserFrames == 1);
    CHECK(std::abs(image.yawFrameAngle() - 120.12345) < 0.00002);
    CHECK(std::abs(image.pitchFrameAngle() + 100.65432) < 0.00002);
    CHECK(std::abs(laser.opticalAzimuth() - 500.12345) < 0.00003);
    CHECK(std::abs(laser.laserPeriod() - 200.12345) < 0.00002);
    CHECK(laser.detectorSelfTestState() == 3);
    CHECK(laser.detectorSignalState() == 0);
    CHECK(laser.faultStatusState() == 2);

    laser_recv_frame legacy = {};
    legacy.dyt_status = 8;
    legacy.detector_status = 0x18;
    legacy.fault_info = 0x40;
    laser.updateFromFrame(legacy);
    CHECK(laserFrames == 2);
    CHECK(laser.trackingStatusName() == QStringLiteral("tracking"));
    CHECK(laser.detectorPeriodConfigured());
    CHECK(laser.detectorSelfTestState() == 2);
    CHECK(laser.faultStatusState() == 1);

    // Missing external defaults must still leave usable embedded defaults.
    qputenv("KYLIN_IMAGE_PROTOCOL_PROFILE", "missing-image.json");
    qputenv("KYLIN_LASER_PROTOCOL_PROFILE", "missing-laser.json");
    SerialPortImage imagePort;
    SerialPortLaser laserPort;
    QObject::connect(&imagePort, &SerialPortImage::protocolProfileLoadFinished,
                     &image, &ImageData::applyProtocolProfileResult);
    QObject::connect(&laserPort, &SerialPortLaser::protocolProfileLoadFinished,
                     &laser, &LaserData::applyProtocolProfileResult);
    bool imageOk = false, laserOk = false;
    QObject::connect(&imagePort, &SerialPortImage::protocolProfileLoadFinished,
                     [&](bool ok, const QString &, const QString &) { imageOk = ok; });
    QObject::connect(&laserPort, &SerialPortLaser::protocolProfileLoadFinished,
                     [&](bool ok, const QString &, const QString &) { laserOk = ok; });
    imagePort.onLoadProtocolProfile(QUrl::fromLocalFile(QStringLiteral(KYLINQT_IMAGE_PROTOCOL_PROFILE_PATH)).toString());
    laserPort.onLoadProtocolProfile(QStringLiteral(KYLINQT_PROTOCOL_PROFILE_PATH));
    CHECK(imageOk && laserOk);
    CHECK(image.protocolProfileId() == QStringLiteral("legacy-image-v1"));
    CHECK(laser.protocolProfileId() == QStringLiteral("legacy-laser-v1"));
    imagePort.onLoadProtocolProfile(QStringLiteral(KYLINQT_PROTOCOL_PROFILE_PATH));
    laserPort.onLoadProtocolProfile(QStringLiteral(KYLINQT_IMAGE_PROTOCOL_PROFILE_PATH));
    CHECK(!imageOk && !laserOk);
    CHECK(image.protocolProfileId() == QStringLiteral("legacy-image-v1"));
    CHECK(laser.protocolProfileId() == QStringLiteral("legacy-laser-v1"));
    imagePort.onLoadProtocolProfile(QStringLiteral("missing.json"));
    CHECK(!imageOk && image.protocolProfileId() == QStringLiteral("legacy-image-v1"));
    imagePort.onRestoreDefaultProtocolProfile();
    laserPort.onRestoreDefaultProtocolProfile();
    CHECK(imageOk && laserOk);
    CHECK(image.protocolProfileId().isEmpty() && laser.protocolProfileId().isEmpty());
    delete imagePort.imageData();
    delete imagePort.imageSendData();
    delete laserPort.laserData();
    delete laserPort.laserSendData();
    std::puts("protocol_integration_selftest: PASS");
    return 0;
}
