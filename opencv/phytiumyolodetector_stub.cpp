#include "phytiumyolodetector.h"

bool PhytiumYoloDetector::loadModel(const std::string &, const std::string &)
{
    m_loaded = false;
    m_lastError = "This build has no Phytium NPU backend. Build on AArch64 Linux with KYLIN_USE_PHYTIUM_NPU=ON.";
    return false;
}
bool PhytiumYoloDetector::detect(const cv::Mat &, std::vector<PhytiumDetection> &out)
{
    out.clear();
    return false;
}
void PhytiumYoloDetector::setClassNames(const std::vector<std::string> &names) { m_classNames = names; }
void PhytiumYoloDetector::setConfThreshold(float value) { m_confThreshold = value; }
void PhytiumYoloDetector::setNmsThreshold(float value) { m_nmsThreshold = value; }
void PhytiumYoloDetector::setInputSize(int, int) {}
