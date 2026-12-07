#ifndef PHYTIUMYOLODETECTOR_H
#define PHYTIUMYOLODETECTOR_H

#include <string>
#include <vector>

#include <opencv2/core.hpp>

#ifdef KYLIN_WITH_PHYTIUM_NPU
#include "phyAIEngine.h"
#endif

struct PhytiumDetection
{
    int classId = -1;
    float confidence = 0.0f;
    std::string className;
    cv::Rect bbox;
};

/**
 * Small YOLO detector backed directly by the Phytium phyAIEngine.
 *
 * The compiled model in this project has:
 *   input:  images, float32, NCHW, [1, 3, 416, 416]
 *   output: [1, 2535, 6]
 *
 * Each output row is [cx, cy, w, h, objectness, class_score...].
 * Coordinates are in the 416x416 letterbox canvas.
 */
class PhytiumYoloDetector
{
public:
    PhytiumYoloDetector() = default;
    ~PhytiumYoloDetector() = default;

    /**
     * @param modelBasePath Model name without .json/.so/.params/.tar suffix.
     * @param namesPath Label file, one class name per line.
     */
    bool loadModel(const std::string &modelBasePath,
                   const std::string &namesPath);

    void setClassNames(const std::vector<std::string> &names);

    void setConfThreshold(float threshold);
    void setNmsThreshold(float threshold);
    void setInputSize(int width, int height);

    /**
     * Run inference on a BGR CV_8UC3 image.
     * Returns true when inference and decoding complete successfully.
     */
    bool detect(const cv::Mat &frame,
                std::vector<PhytiumDetection> &detections);

    bool isLoaded() const { return m_loaded; }
    int classCount() const { return static_cast<int>(m_classNames.size()); }
    const std::string &lastError() const { return m_lastError; }

private:
    bool loadClassNames(const std::string &namesPath);
    bool buildInput(const cv::Mat &frame, cv::Mat &blob) const;
    bool decodeOutput(const cv::Mat &frame,
                      const std::vector<cv::Mat> &outputs,
                      std::vector<PhytiumDetection> &detections);

#ifdef KYLIN_WITH_PHYTIUM_NPU
    phyAIEngine m_engine;
#endif
    std::vector<std::string> m_classNames;

    std::string m_modelBasePath;
    std::string m_lastError;
    bool m_loaded = false;

    float m_confThreshold = 0.25f;
    float m_nmsThreshold = 0.45f;
    int m_inputWidth = 416;
    int m_inputHeight = 416;
};

#endif // PHYTIUMYOLODETECTOR_H
