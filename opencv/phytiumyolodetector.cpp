#include "phytiumyolodetector.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <sstream>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>

#include <opencv2/dnn.hpp>
#include <opencv2/imgproc.hpp>

namespace {

constexpr int kLetterboxFill = 114;

std::string stripModelSuffix(std::string path)
{
    for (const char *suffix : {".json", ".so", ".params", ".tar"}) {
        const std::string ext(suffix);
        if (path.size() >= ext.size()
            && path.compare(path.size() - ext.size(), ext.size(), ext) == 0) {
            path.resize(path.size() - ext.size());
            return path;
        }
    }
    return path;
}

bool fileExists(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    return file.good();
}

float asProbability(float value)
{
    if (value >= 0.0f && value <= 1.0f) {
        return value;
    }
    return 1.0f / (1.0f + std::exp(-value));
}

cv::Rect mapBoxToImage(float cx, float cy, float width, float height,
                       float scale, int padX, int padY,
                       int imageWidth, int imageHeight)
{
    float left = (cx - 0.5f * width - static_cast<float>(padX)) / scale;
    float top = (cy - 0.5f * height - static_cast<float>(padY)) / scale;
    float right = (cx + 0.5f * width - static_cast<float>(padX)) / scale;
    float bottom = (cy + 0.5f * height - static_cast<float>(padY)) / scale;

    left = std::max(0.0f, std::min(left, static_cast<float>(imageWidth)));
    top = std::max(0.0f, std::min(top, static_cast<float>(imageHeight)));
    right = std::max(0.0f, std::min(right, static_cast<float>(imageWidth)));
    bottom = std::max(0.0f, std::min(bottom, static_cast<float>(imageHeight)));

    const int x = static_cast<int>(std::round(left));
    const int y = static_cast<int>(std::round(top));
    const int w = static_cast<int>(std::round(right - left));
    const int h = static_cast<int>(std::round(bottom - top));
    return cv::Rect(x, y, std::max(0, w), std::max(0, h));
}

} // namespace

bool PhytiumYoloDetector::loadModel(const std::string &modelBasePath,
                                    const std::string &namesPath)
{
    m_loaded = false;
    m_lastError.clear();
    m_modelBasePath = stripModelSuffix(modelBasePath);

    const std::string requiredFiles[] = {
        m_modelBasePath + ".json",
        m_modelBasePath + ".so",
        m_modelBasePath + ".params",
        m_modelBasePath + ".tar",
    };
    for (const std::string &path : requiredFiles) {
        if (!fileExists(path)) {
            m_lastError = "Required Phytium model file is missing: " + path;
            std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
            return false;
        }
    }

    if (!loadClassNames(namesPath)) {
        return false;
    }

    // This backend has a fixed preprocessing contract. Reject incompatible
    // compiled graphs before passing a wrongly sized tensor to the vendor API.
    QFile graphFile(QString::fromStdString(m_modelBasePath + ".json"));
    graphFile.open(QIODevice::ReadOnly);
    const auto graph = QJsonDocument::fromJson(graphFile.readAll()).object();
    const auto shapes = graph.value("attrs").toObject().value("shape").toArray().at(1).toArray();
    const auto input = shapes.at(0).toArray();
    if (input != QJsonArray({1, 3, m_inputHeight, m_inputWidth})) {
        m_lastError = "Compiled graph must have float32 NCHW input [1,3,416,416]";
        return false;
    }
    const auto types = graph.value("attrs").toObject().value("dltype").toArray().at(1).toArray();
    if (types.at(0).toString() != QStringLiteral("float32")) {
        m_lastError = "Compiled graph input must be float32";
        return false;
    }

    std::string mutablePath = m_modelBasePath;
    const int result = m_engine.init_graph(mutablePath);
    if (result != 0) {
        std::ostringstream message;
        message << "phyAIEngine::init_graph failed with code " << result
                << " for model " << m_modelBasePath;
        m_lastError = message.str();
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }

    m_loaded = true;
    std::cout << "[PhytiumYolo] Model loaded: " << m_modelBasePath
              << ", classes: " << m_classNames.size()
              << ", input: " << m_inputWidth << "x" << m_inputHeight
              << std::endl;
    return true;
}

bool PhytiumYoloDetector::loadClassNames(const std::string &namesPath)
{
    std::ifstream file(namesPath);
    if (!file.is_open()) {
        m_lastError = "Cannot open class names file: " + namesPath;
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }

    m_classNames.clear();
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (!line.empty()) {
            m_classNames.push_back(line);
        }
    }

    if (m_classNames.empty()) {
        m_lastError = "Class names file is empty: " + namesPath;
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }
    return true;
}

void PhytiumYoloDetector::setClassNames(const std::vector<std::string> &names)
{
    m_classNames = names;
}

void PhytiumYoloDetector::setConfThreshold(float threshold)
{
    m_confThreshold = std::max(0.0f, std::min(threshold, 1.0f));
}

void PhytiumYoloDetector::setNmsThreshold(float threshold)
{
    m_nmsThreshold = std::max(0.0f, std::min(threshold, 1.0f));
}

void PhytiumYoloDetector::setInputSize(int width, int height)
{
    if (width != m_inputWidth || height != m_inputHeight) {
        std::cerr << "[PhytiumYolo] Warning: this compiled model expects "
                  << m_inputWidth << "x" << m_inputHeight
                  << "; requested " << width << "x" << height
                  << " will not change the NPU graph." << std::endl;
    }
}

bool PhytiumYoloDetector::buildInput(const cv::Mat &frame,
                                     cv::Mat &blob) const
{
    if (frame.empty() || frame.type() != CV_8UC3) {
        return false;
    }

    const float scale = std::min(
        static_cast<float>(m_inputWidth) / static_cast<float>(frame.cols),
        static_cast<float>(m_inputHeight) / static_cast<float>(frame.rows));
    const int resizedWidth =
        static_cast<int>(std::round(static_cast<float>(frame.cols) * scale));
    const int resizedHeight =
        static_cast<int>(std::round(static_cast<float>(frame.rows) * scale));
    const int padX = (m_inputWidth - resizedWidth) / 2;
    const int padY = (m_inputHeight - resizedHeight) / 2;

    cv::Mat resized;
    cv::resize(frame, resized, cv::Size(resizedWidth, resizedHeight),
               0, 0, cv::INTER_LINEAR);

    cv::Mat canvas(m_inputHeight, m_inputWidth, CV_8UC3,
                   cv::Scalar(kLetterboxFill, kLetterboxFill, kLetterboxFill));
    resized.copyTo(canvas(cv::Rect(padX, padY, resizedWidth, resizedHeight)));

    cv::Mat rgb;
    cv::cvtColor(canvas, rgb, cv::COLOR_BGR2RGB);
    cv::Mat rgbFloat;
    rgb.convertTo(rgbFloat, CV_32FC3, 1.0 / 255.0);

    std::vector<cv::Mat> channels;
    cv::split(rgbFloat, channels);

    const int sizes[] = {1, 3, m_inputHeight, m_inputWidth};
    blob.create(4, sizes, CV_32F);
    const size_t planeBytes =
        static_cast<size_t>(m_inputWidth) * static_cast<size_t>(m_inputHeight)
        * sizeof(float);
    for (int channel = 0; channel < 3; ++channel) {
        std::memcpy(blob.ptr<float>(0, channel), channels[channel].data,
                    planeBytes);
    }
    return true;
}

bool PhytiumYoloDetector::detect(
    const cv::Mat &frame, std::vector<PhytiumDetection> &detections)
{
    detections.clear();
    m_lastError.clear();

    if (!m_loaded) {
        m_lastError = "Detector is not loaded";
        return false;
    }

    cv::Mat blob;
    if (!buildInput(frame, blob)) {
        m_lastError = "Input image must be a non-empty CV_8UC3 BGR image";
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }

    std::vector<cv::Mat> inputs{blob};
    std::vector<cv::Mat> outputs;
    const int result = m_engine.execute_graph(inputs, outputs);
    if (result != 0 || outputs.empty()) {
        std::ostringstream message;
        message << "phyAIEngine::execute_graph failed with code " << result
                << ", outputs: " << outputs.size();
        m_lastError = message.str();
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }

    return decodeOutput(frame, outputs, detections);
}

bool PhytiumYoloDetector::decodeOutput(
    const cv::Mat &frame,
    const std::vector<cv::Mat> &outputs,
    std::vector<PhytiumDetection> &detections)
{
    if (outputs.empty()) {
        m_lastError = "Missing decoded YOLO output";
        return false;
    }
    // best_x100 exports a decoded first output plus two auxiliary raw heads.
    // Only the decoded [1,2535,6] first tensor belongs in this postprocessor.
    cv::Mat candidates = outputs.front();
    if (candidates.empty() || candidates.type() != CV_32F
        || (candidates.dims != 2 && candidates.dims != 3)
        || (candidates.dims == 3 && candidates.size[0] != 1)) {
        m_lastError = "Expected float32 YOLO output [1,N,5+C] or [N,5+C]";
        return false;
    }
    if (!candidates.isContinuous()) {
        candidates = candidates.clone();
    }
    if (candidates.dims < 2) {
        m_lastError = "Unexpected detector output layout";
        return false;
    }

    const int fields = candidates.size[candidates.dims - 1];
    if (fields != 5 + static_cast<int>(m_classNames.size())) {
        m_lastError = "YOLO output fields do not match label count (expected 5+C); check export layout and labels";
        std::cerr << "[PhytiumYolo] " << m_lastError << std::endl;
        return false;
    }
    const int rows = static_cast<int>(candidates.total() / fields);
    const int classCount = fields - 5;

    const float scale = std::min(
        static_cast<float>(m_inputWidth) / static_cast<float>(frame.cols),
        static_cast<float>(m_inputHeight) / static_cast<float>(frame.rows));
    const int resizedWidth =
        static_cast<int>(std::round(static_cast<float>(frame.cols) * scale));
    const int resizedHeight =
        static_cast<int>(std::round(static_cast<float>(frame.rows) * scale));
    const int padX = (m_inputWidth - resizedWidth) / 2;
    const int padY = (m_inputHeight - resizedHeight) / 2;

    const float *data = candidates.ptr<float>();
    std::vector<int> classIds;
    std::vector<float> scores;
    std::vector<cv::Rect> boxes;
    classIds.reserve(rows);
    scores.reserve(rows);
    boxes.reserve(rows);

    for (int row = 0; row < rows; ++row) {
        const float *item = data + static_cast<size_t>(row) * fields;
        if (!std::all_of(item, item + fields, [](float value) { return std::isfinite(value); })
            || item[2] <= 0 || item[3] <= 0) {
            continue;
        }
        const float objectness = asProbability(item[4]);

        int bestClass = 0;
        float bestClassScore = asProbability(item[5]);
        for (int cls = 1; cls < classCount; ++cls) {
            const float classScore = asProbability(item[5 + cls]);
            if (classScore > bestClassScore) {
                bestClassScore = classScore;
                bestClass = cls;
            }
        }

        const float confidence = objectness * bestClassScore;
        if (confidence < m_confThreshold) {
            continue;
        }

        const cv::Rect box = mapBoxToImage(
            item[0], item[1], item[2], item[3],
            scale, padX, padY, frame.cols, frame.rows);
        if (box.width <= 1 || box.height <= 1) {
            continue;
        }

        classIds.push_back(bestClass);
        scores.push_back(confidence);
        boxes.push_back(box);
    }

    for (int cls = 0; cls < classCount; ++cls) {
        std::vector<int> sourceIndices;
        std::vector<cv::Rect> classBoxes;
        std::vector<float> classScores;
        for (size_t index = 0; index < classIds.size(); ++index) {
            if (classIds[index] == cls) {
                sourceIndices.push_back(static_cast<int>(index));
                classBoxes.push_back(boxes[index]);
                classScores.push_back(scores[index]);
            }
        }
        if (classBoxes.empty()) {
            continue;
        }

        std::vector<int> nmsIndices;
        cv::dnn::NMSBoxes(classBoxes, classScores,
                          m_confThreshold, m_nmsThreshold, nmsIndices);
        for (int nmsIndex : nmsIndices) {
            const int sourceIndex = sourceIndices[nmsIndex];
            PhytiumDetection detection;
            detection.classId = classIds[sourceIndex];
            detection.confidence = scores[sourceIndex];
            detection.bbox = boxes[sourceIndex];
            if (detection.classId >= 0
                && detection.classId < static_cast<int>(m_classNames.size())) {
                detection.className = m_classNames[detection.classId];
            } else {
                detection.className =
                    "class_" + std::to_string(detection.classId);
            }
            detections.push_back(detection);
        }
    }

    std::sort(detections.begin(), detections.end(),
              [](const PhytiumDetection &left,
                 const PhytiumDetection &right) {
                  return left.confidence > right.confidence;
              });
    return true;
}
