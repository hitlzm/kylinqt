// Tests the production preprocessing/decoder against a fake engine, not NPU speed.
#include "phytiumyolodetector.h"
#include <QCoreApplication>
#include <QTemporaryDir>
#include <QFile>
#include <iostream>
#include <cstring>
#include <limits>
#include <stdexcept>

static cv::Mat capturedInput;
static std::vector<cv::Mat> fakeOutputs;
static int fakeError = 0;
phyAIEngine::phyAIEngine() {}
phyAIEngine::~phyAIEngine() {}
int phyAIEngine::init_graph(std::string &, int) { return 0; }
int phyAIEngine::execute_graph(const std::vector<cv::Mat> &input,
                               std::vector<cv::Mat> &output, int)
{
    capturedInput = input.at(0).clone();
    output = fakeOutputs;
    return fakeError;
}
static void check(bool ok, const char *message)
{
    if (!ok) throw std::runtime_error(message);
}
static void write(const QString &path, const QByteArray &data)
{
    QFile file(path); check(file.open(QIODevice::WriteOnly), "fixture open failed");
    check(file.write(data) == data.size(), "fixture write failed");
}
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir dir; check(dir.isValid(), "temp directory failed");
        const QString base = dir.path() + "/model";
        const QString names = dir.path() + "/test.names";
        write(base + ".json", R"({"attrs":{"shape":["list_shape",[[1,3,416,416]]],"dltype":["list_str",["float32"]]}})");
        for (const auto &suffix : {".so", ".params", ".tar"}) write(base + suffix, "test");
        write(names, "first\r\nsecond\r\n");
        PhytiumYoloDetector detector;
        check(detector.loadModel((base + ".json").toStdString(), names.toStdString()), "model load");
        const int shape[] = {1, 4, 7};
        cv::Mat output(3, shape, CV_32F, cv::Scalar(0));
        const float rows[][7] = {
            {208,208,208,104,0.9f,0.9f,0.1f},
            {208,208,208,104,0.8f,0.9f,0.1f}, // same class suppressed
            {208,208,208,104,0.9f,0.1f,0.9f}, // other class retained
            {208,208,208,104,0.9f,0.9f,0.1f}
        };
        std::memcpy(output.data, rows, sizeof(rows));
        output.ptr<float>()[21] = std::numeric_limits<float>::quiet_NaN();
        // The supplied graph has two auxiliary raw heads: ignore these.
        fakeOutputs = {output, cv::Mat::zeros(2,2,CV_32F), cv::Mat::zeros(2,2,CV_32F)};
        cv::Mat frame(100,200,CV_8UC3,cv::Scalar(0,0,255));
        std::vector<PhytiumDetection> detections;
        check(detector.detect(frame, detections), "detect failed");
        check(capturedInput.dims == 4 && capturedInput.size[1] == 3
              && capturedInput.size[2] == 416 && capturedInput.size[3] == 416, "NCHW shape");
        check(std::abs(capturedInput.ptr<float>(0,0)[208*416+208]-1.0f)<1e-6f, "RGB red channel");
        check(std::abs(capturedInput.ptr<float>(0,2)[208*416+208])<1e-6f, "RGB blue channel");
        check(std::abs(capturedInput.ptr<float>()[0]-114.0f/255)<1e-6f, "letterbox pad");
        check(detections.size()==2, "class-aware NMS / finite-value filter");
        check(detections[0].bbox == cv::Rect(50,25,100,50), "letterbox inverse coordinates");
        fakeOutputs = {cv::Mat::zeros(10,8,CV_32F)};
        check(!detector.detect(frame,detections) && detections.empty(), "label mismatch must fail");
        fakeOutputs = {cv::Mat::zeros(10,7,CV_8U)};
        check(!detector.detect(frame,detections), "integer output must fail");
        fakeError = -7;
        check(!detector.detect(frame,detections), "engine failure must propagate");
        check(!detector.loadModel("missing", names.toStdString()) && !detector.isLoaded(), "reload failure clears loaded state");
        write(base + ".json", "{}");
        check(!detector.loadModel(base.toStdString(),names.toStdString()), "invalid graph must fail before engine init");
        std::cout << "Phytium preprocessing/decoder tests passed (mock engine).\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n'; return 1;
    }
}
