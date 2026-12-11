#include "targettracker.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr float kMinDtSec = 1.0f / 120.0f;
constexpr float kMaxDtSec = 1.0f / 4.0f;
constexpr float kDefaultDtSec = 1.0f / 30.0f;
constexpr float kEpsilon = 1.0e-6f;
constexpr float kMotionNeutral = 0.5f;
constexpr int kMotionAssistUpdateFreezeFrames = 4;

float clamp01(float value)
{
    return std::max(0.0f, std::min(1.0f, value));
}

int clampInt(int value, int minimum, int maximum)
{
    return std::max(minimum, std::min(value, maximum));
}

bool isFinitePositive(float value)
{
    return std::isfinite(value) && value > 0.0f;
}

bool validColorFrame(const cv::Mat &gray, const cv::Mat &bgr)
{
    return !gray.empty() && gray.type() == CV_8UC1
            && !bgr.empty() && bgr.type() == CV_8UC3
            && bgr.size() == gray.size();
}

double minimumOutsideSquare(const cv::Mat &values,
                            const cv::Point &center,
                            int suppressionRadius)
{
    if (values.empty()) {
        return std::numeric_limits<double>::infinity();
    }

    cv::Mat suppressed = values.clone();
    const int radius = std::max(0, suppressionRadius);
    cv::Rect suppressedRect(center.x - radius,
                            center.y - radius,
                            radius * 2 + 1,
                            radius * 2 + 1);
    suppressedRect &= cv::Rect(0, 0, suppressed.cols, suppressed.rows);
    if (!suppressedRect.empty()) {
        suppressed(suppressedRect).setTo(
                    std::numeric_limits<float>::max());
    }

    double minimum = std::numeric_limits<double>::infinity();
    cv::minMaxLoc(suppressed, &minimum, nullptr, nullptr, nullptr);
    return minimum;
}

float peakToSecondPeakRatio(double bestValue, double secondValue)
{
    if (!std::isfinite(bestValue) || bestValue < 0.0) {
        bestValue = 0.0;
    }
    if (!std::isfinite(secondValue)) {
        return 0.0f;
    }
    secondValue = std::max(0.0, secondValue);

    constexpr double epsilon = 1.0e-9;
    if (secondValue <= epsilon) {
        // 两个零误差峰等价，不能把任意一个当作唯一解。
        return bestValue <= epsilon ? 1.0f : 0.0f;
    }
    return clamp01(static_cast<float>(bestValue / secondValue));
}


// Estimate the common background displacement using forward/backward LK tracks.
// Refuse a motion mask when the background cannot establish a consensus: raw
// frame differences during camera motion would otherwise look like target motion.
bool estimateBackgroundTranslation(const cv::Mat &previous, const cv::Mat &current,
                                   const cv::Rect2f &target, cv::Point2f *shift)
{
    const double scale = std::min(1.0, 640.0 / std::max(previous.cols, previous.rows));
    cv::Mat prevSmall, currSmall;
    if (scale < 1.0) {
        cv::resize(previous, prevSmall, cv::Size(), scale, scale, cv::INTER_AREA);
        cv::resize(current, currSmall, prevSmall.size(), 0, 0, cv::INTER_AREA);
    } else {
        prevSmall = previous;
        currSmall = current;
    }
    if (prevSmall.cols < 32 || prevSmall.rows < 32) return false;
    cv::Mat featureMask(prevSmall.size(), CV_8UC1, cv::Scalar(255));
    const float padding = std::max(8.0f, std::max(target.width, target.height) * 0.5f);
    cv::Rect excluded(cvFloor((target.x - padding) * scale),
                      cvFloor((target.y - padding) * scale),
                      cvCeil((target.width + 2 * padding) * scale),
                      cvCeil((target.height + 2 * padding) * scale));
    excluded &= cv::Rect(0, 0, prevSmall.cols, prevSmall.rows);
    if (!excluded.empty()) featureMask(excluded).setTo(0);
    std::vector<cv::Point2f> points, forward, backward;
    cv::goodFeaturesToTrack(prevSmall, points, 160, 0.01, 7.0, featureMask);
    if (points.size() < 8) return false;
    std::vector<uchar> statusForward, statusBackward;
    std::vector<float> errorForward, errorBackward;
    cv::calcOpticalFlowPyrLK(prevSmall, currSmall, points, forward,
                             statusForward, errorForward);
    cv::calcOpticalFlowPyrLK(currSmall, prevSmall, forward, backward,
                             statusBackward, errorBackward);
    std::vector<float> dx, dy;
    std::vector<cv::Point2f> positions;
    for (size_t i = 0; i < points.size(); ++i) {
        if (!statusForward[i] || !statusBackward[i]
                || cv::norm(points[i] - backward[i]) > 1.0
                || !std::isfinite(forward[i].x) || !std::isfinite(forward[i].y)
                || forward[i].x < 0 || forward[i].y < 0
                || forward[i].x >= currSmall.cols || forward[i].y >= currSmall.rows
                || excluded.contains(cv::Point(cvRound(forward[i].x), cvRound(forward[i].y)))) continue;
        dx.push_back(forward[i].x - points[i].x);
        dy.push_back(forward[i].y - points[i].y);
        positions.push_back(points[i]);
    }
    if (dx.size() < 8) return false;
    auto median = [](std::vector<float> values) {
        const size_t middle = values.size() / 2;
        std::nth_element(values.begin(), values.begin() + middle, values.end());
        return values[middle];
    };
    const float mx = median(dx), my = median(dy);
    if (std::hypot(mx, my) > 0.20 * std::min(prevSmall.cols, prevSmall.rows)) return false;
    std::vector<float> inlierX, inlierY;
    bool quadrants[4] = {false, false, false, false};
    std::vector<float> quadrantX[4], quadrantY[4];
    for (size_t i = 0; i < dx.size(); ++i) {
        if (std::hypot(dx[i] - mx, dy[i] - my) > 1.5) continue;
        inlierX.push_back(dx[i]);
        inlierY.push_back(dy[i]);
        const int q = (positions[i].x >= prevSmall.cols * 0.5f ? 1 : 0)
                    + (positions[i].y >= prevSmall.rows * 0.5f ? 2 : 0);
        quadrants[q] = true;
        quadrantX[q].push_back(dx[i]);
        quadrantY[q].push_back(dy[i]);
    }
    const int occupied = static_cast<int>(quadrants[0]) + static_cast<int>(quadrants[1])
            + static_cast<int>(quadrants[2]) + static_cast<int>(quadrants[3]);
    if (inlierX.size() < 8 || inlierX.size() < dx.size() * 0.65 || occupied < 3) return false;
    // A spatially varying flow field indicates rotation, zoom or parallax;
    // a single translation is then unsuitable even if its median is stable.
    for (int q = 0; q < 4; ++q) {
        if (quadrantX[q].size() >= 2
                && std::hypot(median(quadrantX[q]) - mx,
                              median(quadrantY[q]) - my) > 0.65) return false;
    }
    *shift = cv::Point2f(static_cast<float>(median(inlierX) / scale),
                         static_cast<float>(median(inlierY) / scale));
    return true;
}

} // namespace

TargetTracker::TargetTracker()
{
    reset();
}

void TargetTracker::setConfig(const TrackConfig &config)
{
    m_config = config;
    m_config.minTargetSizePx = std::max(2, m_config.minTargetSizePx);
    m_config.templateContextPx = std::max(0, m_config.templateContextPx);
    m_config.fineSearchRadiusPx =
            std::max(0, m_config.fineSearchRadiusPx);
    m_config.minSearchMarginPx = std::max(0, m_config.minSearchMarginPx);
    m_config.maxSearchMarginPx = std::max(m_config.minSearchMarginPx,
                                          m_config.maxSearchMarginPx);
    m_config.recoverySearchMarginPx = std::max(
                m_config.maxSearchMarginPx,
                m_config.recoverySearchMarginPx);
    m_config.maxPeakToSecondPeakRatio = clamp01(
                static_cast<float>(
                    m_config.maxPeakToSecondPeakRatio));
    m_config.peakSuppressionRadiusPx =
            std::max(0, m_config.peakSuppressionRadiusPx);
    m_config.ambiguousPeakMinMotionSupport = clamp01(
                static_cast<float>(
                    m_config.ambiguousPeakMinMotionSupport));
    m_config.recoveryReverseCosineThreshold = std::max(
                -1.0, std::min(1.0,
                               m_config.recoveryReverseCosineThreshold));
    m_config.recoveryEvidenceGainThreshold = clamp01(
                static_cast<float>(
                    m_config.recoveryEvidenceGainThreshold));
    m_config.recoveryDirectionMinSpeedPxPerSec = std::max(
                0.0, m_config.recoveryDirectionMinSpeedPxPerSec);
    m_config.recoveryLargeJumpPx = std::max(
                0.0, m_config.recoveryLargeJumpPx);
    m_config.recoveryLargeJumpMinMotionSupport = clamp01(
                static_cast<float>(
                    m_config.recoveryLargeJumpMinMotionSupport));
    m_config.recoveryDirectionConsistencyCosine = std::max(
                -1.0, std::min(1.0,
                               m_config.recoveryDirectionConsistencyCosine));
    m_config.acceptConfidence = clamp01(
                static_cast<float>(m_config.acceptConfidence));
    m_config.updateConfidence = clamp01(
                static_cast<float>(m_config.updateConfidence));
    m_config.minAppearance = clamp01(
                static_cast<float>(m_config.minAppearance));
    m_config.minAnchorConfirmation = clamp01(
                static_cast<float>(m_config.minAnchorConfirmation));
    m_config.updateAnchorConfirmation = clamp01(
                static_cast<float>(m_config.updateAnchorConfirmation));
    m_config.appearanceScoreWeight = clamp01(
                static_cast<float>(m_config.appearanceScoreWeight));
    m_config.predictionScoreWeight = clamp01(
                static_cast<float>(m_config.predictionScoreWeight));
    m_config.motionScoreWeight = clamp01(
                static_cast<float>(m_config.motionScoreWeight));
    const double scoreWeightSum = m_config.appearanceScoreWeight
            + m_config.predictionScoreWeight
            + m_config.motionScoreWeight;
    if (scoreWeightSum > 1.0e-9) {
        m_config.appearanceScoreWeight /= scoreWeightSum;
        m_config.predictionScoreWeight /= scoreWeightSum;
        m_config.motionScoreWeight /= scoreWeightSum;
    } else {
        m_config.appearanceScoreWeight = 0.40;
        m_config.predictionScoreWeight = 0.35;
        m_config.motionScoreWeight = 0.25;
    }
    m_config.kcfActiveTemplateWeight = clamp01(
                static_cast<float>(m_config.kcfActiveTemplateWeight));
    m_config.kcfActiveKcfWeight = clamp01(
                static_cast<float>(m_config.kcfActiveKcfWeight));
    m_config.kcfActivePredictionWeight = clamp01(
                static_cast<float>(m_config.kcfActivePredictionWeight));
    m_config.kcfActiveMotionWeight = clamp01(
                static_cast<float>(m_config.kcfActiveMotionWeight));
    const double kcfWeightSum = m_config.kcfActiveTemplateWeight
            + m_config.kcfActiveKcfWeight
            + m_config.kcfActivePredictionWeight
            + m_config.kcfActiveMotionWeight;
    if (kcfWeightSum > 1.0e-9) {
        m_config.kcfActiveTemplateWeight /= kcfWeightSum;
        m_config.kcfActiveKcfWeight /= kcfWeightSum;
        m_config.kcfActivePredictionWeight /= kcfWeightSum;
        m_config.kcfActiveMotionWeight /= kcfWeightSum;
    } else {
        m_config.kcfActiveTemplateWeight = 0.30;
        m_config.kcfActiveKcfWeight = 0.30;
        m_config.kcfActivePredictionWeight = 0.25;
        m_config.kcfActiveMotionWeight = 0.15;
    }
    m_config.maxUpdateDisplacementRatio = std::max(
                0.0, m_config.maxUpdateDisplacementRatio);
    m_config.maxVelocityPxPerSec = std::max(
                1.0, m_config.maxVelocityPxPerSec);
    m_config.templateAlpha = clamp01(
                static_cast<float>(m_config.templateAlpha));
    m_config.multiScaleTriggerMargin = std::max(
                0.0, m_config.multiScaleTriggerMargin);
    m_config.templateUpdateStableFrames = std::max(
                1, m_config.templateUpdateStableFrames);
    m_config.motionAssistIntervalFrames = std::max(
                0, m_config.motionAssistIntervalFrames);
    m_config.motionAssistWeight = clamp01(
                static_cast<float>(m_config.motionAssistWeight));
    m_config.nearStationaryTriggerFrames = std::max(
                1, m_config.nearStationaryTriggerFrames);
    m_config.nearStationaryMaxDisplacementPx = std::max(
                0.0, m_config.nearStationaryMaxDisplacementPx);
    m_config.nearStationaryMaxVelocityPxPerSec = std::max(
                0.0, m_config.nearStationaryMaxVelocityPxPerSec);
    m_config.nearStationaryMaxRecenterPx = std::max(
                1, m_config.nearStationaryMaxRecenterPx);
    m_config.nearStationaryLargeJumpConfirmFrames = std::max(
                1, m_config.nearStationaryLargeJumpConfirmFrames);
    m_config.nearStationaryMotionHoldFrames = std::max(
                0, m_config.nearStationaryMotionHoldFrames);
    m_config.maxCoastFrames = std::max(1, m_config.maxCoastFrames);
    m_config.lostFrames = std::max(m_config.maxCoastFrames,
                                   m_config.lostFrames);
    m_config.coastSearchMarginRatio = std::max(
                0.0, m_config.coastSearchMarginRatio);
    m_config.coastSearchMarginMaxPx = std::max(
                m_config.maxSearchMarginPx, m_config.coastSearchMarginMaxPx);
    m_config.kcfMotionConsistencySupport = clamp01(
                static_cast<float>(m_config.kcfMotionConsistencySupport));
}

const char *TargetTracker::statusName(TrackStatus status)
{
    switch (status) {
    case TrackStatus::Idle: return "Idle";
    case TrackStatus::Initializing: return "Initializing";
    case TrackStatus::Tracking: return "Tracking";
    case TrackStatus::Coasting: return "Coasting";
    case TrackStatus::Lost: return "Lost";
    }
    return "Unknown";
}

void TargetTracker::reset()
{
    m_status = TrackStatus::Idle;
    m_kalmanReady = false;
    m_kcf.reset();
    m_kcfInitialized = false;
    m_kcfReinitCooldownFrames = 0;
    m_lastKcfResult = KcfResult();
    m_kcfContradictedThisFrame = false;
    m_anchorTemplate.release();
    m_currentTemplate.release();
    m_anchorBgr.release();
    m_previousGray.release();
    m_selectedBox = cv::Rect2f();
    m_targetSize = cv::Size2f();
    m_templateOffsetFromCenter = cv::Point2f();
    m_previousSearchRect = cv::Rect();
    m_motionMask.release();
    m_motionUnionRect = cv::Rect();
    m_hasMotionMask = false;
    m_backgroundMotionReliable = false;
    m_lastAcceptedCenter = cv::Point2f();
    m_hasLastAcceptedCenter = false;
    m_lastAcceptedTimestampNs = 0;
    m_lastAcceptedAppearance = 0.0f;
    m_lastAcceptedMotionSupport = 0.5f;
    m_pendingRecoveryDirection = cv::Point2f();
    m_pendingRecoveryCenter = cv::Point2f();
    m_pendingRecoveryLastCenter = cv::Point2f();
    m_pendingRecoveryTimestampNs = 0;
    m_pendingRecoveryFrames = 0;
    m_pendingStrongRecoveryFrames = 0;
    m_lastTimestampNs = 0;
    m_lastDt = kDefaultDtSec;
    m_coastFrames = 0;
    m_consecutiveStableFrames = 0;
    m_nearStationaryFrames = 0;
    m_nearStationaryLargeJumpFrames = 0;
    m_nearStationaryMotionHoldFrames = 0;
    m_frameCounter = 0;
    m_templateUpdateFreezeFrames = 0;
}

bool TargetTracker::initialize(const cv::Mat &gray,
                               const cv::Rect2f &selectedBox,
                               qint64 timestampNs)
{
    return initialize(gray, selectedBox, timestampNs, cv::Mat());
}

bool TargetTracker::initialize(const cv::Mat &gray,
                               const cv::Rect2f &selectedBox,
                               qint64 timestampNs,
                               const cv::Mat &bgr)
{
    reset();

    if (gray.empty() || gray.type() != CV_8UC1) {
        return false;
    }

    cv::Rect selected(
                cvRound(selectedBox.x),
                cvRound(selectedBox.y),
                cvRound(selectedBox.width),
                cvRound(selectedBox.height));
    selected = clampRectToImage(selected, gray.size());
    if (selected.width < m_config.minTargetSizePx
            || selected.height < m_config.minTargetSizePx) {
        return false;
    }

    m_status = TrackStatus::Initializing;
    m_selectedBox = cv::Rect2f(selected);
    m_targetSize = cv::Size2f(static_cast<float>(selected.width),
                              static_cast<float>(selected.height));

    const cv::Point2f targetCenter(
                m_selectedBox.x + m_selectedBox.width * 0.5f,
                m_selectedBox.y + m_selectedBox.height * 0.5f);

    // 小目标保留少量背景上下文，避免只有几个像素时模板过于退化。
    const int context = m_config.templateContextPx;
    cv::Rect templateRect(selected.x - context,
                          selected.y - context,
                          selected.width + context * 2,
                          selected.height + context * 2);
    if (templateRect.width < 8 || templateRect.height < 8) {
        const int addW = std::max(0, 8 - templateRect.width);
        const int addH = std::max(0, 8 - templateRect.height);
        templateRect.x -= (addW + 1) / 2;
        templateRect.y -= (addH + 1) / 2;
        templateRect.width += addW;
        templateRect.height += addH;
    }
    templateRect = clampRectToImage(templateRect, gray.size());
    if (templateRect.width < 4 || templateRect.height < 4) {
        reset();
        return false;
    }

    m_anchorTemplate = gray(templateRect).clone();
    m_currentTemplate = m_anchorTemplate.clone();
    if (validColorFrame(gray, bgr)) {
        m_anchorBgr = bgr(selected).clone();
    }
    m_templateOffsetFromCenter = cv::Point2f(
                templateRect.x + templateRect.width * 0.5f - targetCenter.x,
                templateRect.y + templateRect.height * 0.5f - targetCenter.y);

    m_previousGray = gray.clone();
    m_lastTimestampNs = timestampNs;
    m_lastDt = kDefaultDtSec;
    resetKalman(targetCenter);
    m_lastAcceptedCenter = targetCenter;
    m_hasLastAcceptedCenter = true;
    m_lastAcceptedTimestampNs = timestampNs;
    m_lastAcceptedAppearance = 1.0f;
    m_lastAcceptedMotionSupport = 0.5f;
    // KCF 初始化失败（例如选框内几乎没有纹理）不影响灰度模板通道。
    if (m_config.enableKcf) {
        m_kcfInitialized = m_kcf.initialize(
                    gray, m_selectedBox, m_config.kcf);
    }
    m_status = TrackStatus::Tracking;
    return true;
}

#if 0 // 暂停使用框选冻结帧重定位
bool TargetTracker::initializeFromSelection(const cv::Mat &selectionGray,
                                            const cv::Mat &currentGray,
                                            const cv::Rect2f &selectedBox,
                                            qint64 timestampNs)
{
    reset();
    if (selectionGray.empty() || currentGray.empty()
            || selectionGray.type() != CV_8UC1 || currentGray.type() != CV_8UC1
            || selectionGray.size() != currentGray.size()
            || !std::isfinite(selectedBox.x) || !std::isfinite(selectedBox.y)
            || !std::isfinite(selectedBox.width) || !std::isfinite(selectedBox.height)) {
        return false;
    }
    cv::Rect selected(cvRound(selectedBox.x), cvRound(selectedBox.y),
                      cvRound(selectedBox.width), cvRound(selectedBox.height));
    if (selected.width < m_config.minTargetSizePx
            || selected.height < m_config.minTargetSizePx
            || (selected & cv::Rect(0, 0, selectionGray.cols, selectionGray.rows)) != selected) {
        return false;
    }
    const cv::Point2f center(selected.x + selected.width * 0.5f,
                             selected.y + selected.height * 0.5f);
    cv::Rect search(cvFloor(center.x - selected.width * 2.5f),
                    cvFloor(center.y - selected.height * 2.5f),
                    selected.width * 5, selected.height * 5);
    search &= cv::Rect(0, 0, currentGray.cols, currentGray.rows);
    if (search.width < selected.width || search.height < selected.height) {
        return false;
    }
    const cv::Mat target = selectionGray(selected);
    cv::Scalar mean, deviation;
    cv::meanStdDev(target, mean, deviation);
    // A flat template has no reliable spatial identity.
    if (deviation[0] < 1.0) {
        return false;
    }
    cv::Mat scores;
    cv::matchTemplate(currentGray(search), target, scores, cv::TM_SQDIFF_NORMED);
    double minimum = 1.0;
    cv::Point best;
    cv::minMaxLoc(scores, &minimum, nullptr, &best, nullptr);
    if (!std::isfinite(minimum) || minimum > 0.20) {
        return false;
    }
    // Reject competing, equally plausible matches outside the same peak.
    const int suppressionRadius = std::max(3, std::min(selected.width, selected.height) / 4);
    const double second = minimumOutsideSquare(scores, best, suppressionRadius);
    if (std::isfinite(second) && (minimum + 0.01) / (second + 0.01) > 0.90) {
        return false;
    }
    const cv::Rect found(search.x + best.x, search.y + best.y,
                         selected.width, selected.height);
    return initialize(currentGray, cv::Rect2f(found), timestampNs);
}

#endif

TrackResult TargetTracker::process(const cv::Mat &gray, qint64 timestampNs)
{
    return process(gray, timestampNs, cv::Mat());
}

TrackResult TargetTracker::process(const cv::Mat &gray, qint64 timestampNs,
                                   const cv::Mat &bgr)
{
    TrackResult result;
    result.status = m_status;
    result.frameTimestampNs = timestampNs;
    // 仅在本次调用中访问输入帧；不保存调用方的 cv::Mat 引用。
    result.colorFrameAvailable = validColorFrame(gray, bgr);

    cv::TickMeter timer;
    timer.start();

    if (gray.empty() || gray.type() != CV_8UC1
            || !m_kalmanReady || m_anchorTemplate.empty()) {
        m_status = m_anchorTemplate.empty()
                ? TrackStatus::Idle
                : TrackStatus::Lost;
        result.status = m_status;
        result.processTimeUs = static_cast<qint64>(timer.getTimeMicro());
        return result;
    }

    if (m_status == TrackStatus::Lost) {
        result.status = m_status;
        result.processTimeUs = static_cast<qint64>(timer.getTimeMicro());
        return result;
    }

    ++m_frameCounter;
    if (m_templateUpdateFreezeFrames > 0) {
        --m_templateUpdateFreezeFrames;
    }

    const float dt = normalizeDt(timestampNs, m_lastTimestampNs, m_lastDt);
    configureKalman(dt);
    cv::Mat predicted = m_kalman.predict();
    const cv::Point2f predictedCenter(predicted.at<float>(0),
                                      predicted.at<float>(1));
    const cv::Point2f predictedVelocity(predicted.at<float>(2),
                                        predicted.at<float>(3));

    const float predictedSpeed = std::max(
                std::fabs(m_kalman.statePost.at<float>(2)),
                std::fabs(m_kalman.statePost.at<float>(3)));
    const int baseMargin = clampInt(
                cvRound(0.25f * std::max(m_targetSize.width,
                                         m_targetSize.height)), 4, 16);
    const bool wasCoasting = m_coastFrames > 0;
    int searchRadius = clampInt(
                cvRound(2.0f * predictedSpeed * dt + baseMargin),
                m_config.minSearchMarginPx,
                m_config.maxSearchMarginPx);
    if (wasCoasting) {
        // 丢帧后不确定目标是否仍在原搜索范围内。按选框长边的倍数
        // 扩大搜索，让重新出现的弱目标有机会进入候选评分。
        const int targetExtent = cvRound(
                    std::max(m_targetSize.width, m_targetSize.height));
        const int coastRadius = cvRound(
                    m_config.coastSearchMarginRatio * targetExtent);
        searchRadius = clampInt(
                    std::max(searchRadius, coastRadius),
                    m_config.minSearchMarginPx,
                    m_config.coastSearchMarginMaxPx);
    }
    if (m_kcfReinitCooldownFrames > 0) {
        --m_kcfReinitCooldownFrames;
    }

    // KCF 在当前 Kalman 预测位置计算响应图。检测只读模型，
    // 模型更新在观测通过门控后统一执行。
    KcfResult kcfResult;
    if (m_config.enableKcf && m_kcfInitialized) {
        kcfResult = m_kcf.detect(gray, predictedCenter);
    }
    m_lastKcfResult = kcfResult;

    const bool motionHoldActive =
            m_nearStationaryMotionHoldFrames > 0;
    if (m_nearStationaryMotionHoldFrames > 0) {
        --m_nearStationaryMotionHoldFrames;
    }
    const bool nearStationary = m_config.enableMotionGate
            && m_hasLastAcceptedCenter
            && (m_nearStationaryFrames
                >= m_config.nearStationaryTriggerFrames
                || motionHoldActive);
    if (!nearStationary) {
        m_nearStationaryLargeJumpFrames = 0;
    }
    cv::Rect motionProbeRect;
    if (nearStationary) {
        const int probeSize = nearStationaryProbeSize();
        motionProbeRect = clampRectToImage(
                    cv::Rect(cvRound(m_lastAcceptedCenter.x - probeSize * 0.5f),
                             cvRound(m_lastAcceptedCenter.y - probeSize * 0.5f),
                             probeSize, probeSize),
                    gray.size());
    }

    cv::Rect searchRect = dynamicSearchRect(
                predictedCenter, dt, searchRadius);
    MatchCandidate best = chooseBestCandidate(
                gray, searchRect, predictedCenter,
                static_cast<float>(searchRadius),
                wasCoasting || m_status == TrackStatus::Coasting,
                false, motionProbeRect);

    // 统一评分：模板匹配（当前模板 + 初始模板）、KCF 响应、Kalman
    // 预测位置和局部运动四项加权求和，总分最高的候选就是下一帧框。
    const auto isAccepted = [this](const MatchCandidate &candidate) {
        const double templateEvidence =
                0.80 * candidate.appearance
                + 0.20 * candidate.anchorConfirmation;
        const bool kcfEffective = m_lastKcfResult.valid
                && !m_kcfContradictedThisFrame;
        // KCF 有效时，模板分或 KCF 分任一足够强就认为外观成立；
        // KCF 无效/被运动否定时保持原有模板外观门限。
        const double appearanceEvidence = kcfEffective
                ? std::max(templateEvidence,
                           static_cast<double>(candidate.kcfScore))
                : templateEvidence;
        return candidate.valid
                && candidate.confidence >= m_config.acceptConfidence
                && appearanceEvidence >= m_config.minAppearance
                && std::max(candidate.anchorConfirmation,
                            candidate.kcfAnchorConfidence)
                   >= m_config.minAnchorConfirmation
                && (candidate.peakToSecondPeakRatio
                    <= static_cast<float>(
                        m_config.maxPeakToSecondPeakRatio)
                    || (candidate.motionEvidenceAvailable
                        && candidate.motionSupport
                           >= static_cast<float>(
                               m_config.ambiguousPeakMinMotionSupport)));
    };

    bool kcfObservationUsed = false;
    MatchCandidate kcfCandidate;
    const bool ssdBestAccepted = isAccepted(best);
    // 局部帧差指明目标在别处，而 KCF 峰落在静止背景上：本帧放弃
    // KCF 位置，并让 KCF 分对模板候选取中性，避免背景吸住跟踪框。
    const bool kcfMotionContradicted = m_config.enableMotionGate
            && m_hasMotionMask && kcfResult.valid
            && motionSupportAt(kcfResult.center, m_targetSize)
               < static_cast<float>(m_config.kcfMotionConsistencySupport);
    if (m_config.enableKcf && m_kcfInitialized && kcfResult.valid
            && !kcfMotionContradicted) {
        kcfCandidate = makeKcfCandidate(
                    gray, kcfResult, predictedCenter,
                    static_cast<float>(searchRadius));
        const bool kcfAccepted = isAccepted(kcfCandidate);
        // 两个通道都参与统一评分；总分更高者作为本帧观测。
        if (kcfAccepted
                && (!ssdBestAccepted
                    || kcfCandidate.confidence > best.confidence)) {
            best = kcfCandidate;
            kcfObservationUsed = true;
        }
    }

    bool normalMatchJumpRejected = false;
    const auto exceedsNormalMatchGate =
            [this, wasCoasting](const MatchCandidate &candidate) {
        if (!candidate.valid || !m_hasLastAcceptedCenter
                || candidate.targetBox.width <= 0.0f
                || candidate.targetBox.height <= 0.0f) {
            return false;
        }
        const cv::Point2f candidateCenter(
                    candidate.targetBox.x
                    + candidate.targetBox.width * 0.5f,
                    candidate.targetBox.y
                    + candidate.targetBox.height * 0.5f);
        const float displacement =
                cv::norm(candidateCenter - m_lastAcceptedCenter);
        if (displacement
                <= static_cast<float>(m_config.recoveryLargeJumpPx)) {
            return false;
        }

        // 与 Kalman 的一步预测一致的大位移属于正常的快速匀速目标，
        // 不是相机跳变。只有既超过绝对门限、又偏离预测的候选才转入
        // 保守恢复流程。
        return wasCoasting || m_pendingRecoveryFrames > 0
                || candidate.predictionScore < 0.30f;
    };
    if (isAccepted(best) && exceedsNormalMatchGate(best)) {
        // 普通搜索不是大位移豁免通道。超过绝对步长限制后清空候选，
        // 由下方恢复搜索执行方向、运动证据和连续帧确认。
        best = MatchCandidate();
        kcfObservationUsed = false;
        normalMatchJumpRejected = true;
    }

    bool usedMotionAssist = false;
    bool motionRecentered = false;
    bool motionOnlyAccepted = false;
    bool motionJumpRejected = false;
    const bool runPeriodicMotionAssist =
            m_config.motionAssistIntervalFrames > 0
            && m_frameCounter % m_config.motionAssistIntervalFrames == 0;
    if (m_config.enableMotionGate
            && m_hasLastAcceptedCenter
            && (!wasCoasting || nearStationary)
            && m_pendingRecoveryFrames == 0
            && (nearStationary || runPeriodicMotionAssist)) {
        const int periodicProbeSize = std::max(
                    25, cvRound(1.5f * std::max(m_targetSize.width,
                                                m_targetSize.height)) + 1);
        const MotionEvidence motion = motionEvidenceNear(
                    m_lastAcceptedCenter, m_targetSize,
                    nearStationary
                    ? nearStationaryProbeSize()
                    : periodicProbeSize);
        if (motion.valid
                && (!wasCoasting
                    || cv::norm(motion.center - m_lastAcceptedCenter)
                       <= static_cast<float>(m_config.recoveryLargeJumpPx))) {
            const bool regularBestAccepted = isAccepted(best);

            // 锁定框停止后，模板可能仍停在相似的静态背景纹理上。
            // 单帧超限跳变先不作为重定位依据；连续出现则按最大步长
            // 分段追上运动中心，避免冻结在同色背景处。
            if (nearStationary) {
                const float recenterDistance = cv::norm(
                            motion.center - m_lastAcceptedCenter);
                const float maxRecenterDistance = static_cast<float>(
                            m_config.nearStationaryMaxRecenterPx);
                bool shouldRecenter = false;
                cv::Point2f recenterCenter = motion.center;
                if (recenterDistance <= maxRecenterDistance) {
                    shouldRecenter = true;
                    m_nearStationaryLargeJumpFrames = 0;
                } else {
                    ++m_nearStationaryLargeJumpFrames;
                    if (m_nearStationaryLargeJumpFrames
                            >= m_config.nearStationaryLargeJumpConfirmFrames) {
                        // 运动连续性已经确认，但单帧只向运动中心移动最大
                        // 允许距离，余下位移留给后续帧继续跟进。
                        recenterCenter = m_lastAcceptedCenter
                                + (motion.center - m_lastAcceptedCenter)
                                  * (maxRecenterDistance
                                     / std::max(recenterDistance, kEpsilon));
                        shouldRecenter = true;
                        m_nearStationaryLargeJumpFrames = 0;
                    } else {
                        motionJumpRejected = true;
                    }
                }

                if (shouldRecenter) {
                    MatchCandidate recentered = regularBestAccepted
                            ? best : MatchCandidate();
                    recentered.valid = true;
                    recentered.scale = regularBestAccepted
                            ? best.scale : 1.0f;
                    recentered.targetBox = targetBoxAt(
                                recenterCenter,
                                cv::Size2f(m_targetSize.width
                                           * recentered.scale,
                                           m_targetSize.height
                                           * recentered.scale));
                    recentered.motionSupport = motionSupportAt(
                                recenterCenter,
                                cv::Size2f(recentered.targetBox.width,
                                           recentered.targetBox.height));
                    if (!regularBestAccepted) {
                        recentered.appearance = motion.confidence;
                        recentered.anchorConfirmation = 0.0f;
                        recentered.confidence = motion.confidence;
                        motionOnlyAccepted = true;
                    }

                    best = recentered;
                    kcfObservationUsed = false;
                    const int assistRadius = clampInt(
                                cvRound(std::max(m_targetSize.width,
                                                 m_targetSize.height) * 0.35f),
                                m_config.minSearchMarginPx, 16);
                    searchRect = dynamicSearchRect(
                                recenterCenter, dt, assistRadius);
                    usedMotionAssist = true;
                    motionRecentered = true;
                    m_nearStationaryMotionHoldFrames =
                            m_config.nearStationaryMotionHoldFrames;
                    m_templateUpdateFreezeFrames =
                            kMotionAssistUpdateFreezeFrames;
                }
            } else {
                const cv::Point2f motionCenter = motion.center;
                const cv::Point2f fusedCenter(
                        static_cast<float>(
                            (1.0 - m_config.motionAssistWeight)
                            * m_lastAcceptedCenter.x
                            + m_config.motionAssistWeight * motionCenter.x),
                        static_cast<float>(
                            (1.0 - m_config.motionAssistWeight)
                            * m_lastAcceptedCenter.y
                            + m_config.motionAssistWeight * motionCenter.y));
                if (cv::norm(fusedCenter - m_lastAcceptedCenter) > 0.75f) {
                    const int assistRadius = clampInt(
                            cvRound(std::max(m_targetSize.width,
                                             m_targetSize.height) * 0.35f),
                            m_config.minSearchMarginPx, 16);
                    const cv::Rect assistSearchRect =
                            dynamicSearchRect(fusedCenter, dt, assistRadius);
                    MatchCandidate assisted = chooseBestCandidate(
                            gray, assistSearchRect, fusedCenter,
                            static_cast<float>(assistRadius),
                            false, false, motionProbeRect);
                    usedMotionAssist = assisted.valid;
                    if (isAccepted(assisted)
                            && (!isAccepted(best)
                                || assisted.confidence + 0.05f
                                   >= best.confidence
                                || assisted.anchorConfirmation
                                   > best.anchorConfirmation + 0.03f)) {
                        best = assisted;
                        kcfObservationUsed = false;
                        searchRect = assistSearchRect;
                    }
                    if (usedMotionAssist) {
                        m_templateUpdateFreezeFrames =
                                kMotionAssistUpdateFreezeFrames;
                    }
                }
            }
        } else {
            m_nearStationaryLargeJumpFrames = 0;
        }
    }

    // 辅助搜索也可能产生大位移候选，不能绕过恢复确认。
    if (isAccepted(best) && exceedsNormalMatchGate(best)) {
        best = MatchCandidate();
        kcfObservationUsed = false;
        motionOnlyAccepted = false;
        motionRecentered = false;
        normalMatchJumpRejected = true;
    }

    // 快速摇镜时目标可能在单帧内跳出常规搜索窗。仅在正常搜索未通过
    // 验收时扩大搜索，并同时尝试“Kalman 预测中心”和“上次确认中心”，
    // 防止预测速度过大导致搜索窗越跑越偏。
    bool usedRecoverySearch = false;
    bool recoveryDirectionRejected = false;
    bool recoveryJumpRejected = false;
    bool recoveryStepLimited = false;
    bool recoveryMotionConfirmed = false;
    bool slowRecoveryConfirmed = false;
    cv::Point2f recoveredVelocity;
    if (!isAccepted(best) && !motionOnlyAccepted) {
        const MatchCandidate normalBest = best;
        const int recoveryLimit = std::max(
                    m_config.recoverySearchMarginPx,
                    m_config.coastSearchMarginMaxPx);
        const int recoveryRadius = clampInt(
                    std::max(searchRadius * 2,
                             m_config.recoverySearchMarginPx),
                    m_config.minSearchMarginPx,
                    recoveryLimit);
        const cv::Rect predictedRecoveryRect =
                dynamicSearchRect(predictedCenter, dt, recoveryRadius);
        MatchCandidate predictedRecovery = chooseBestCandidate(
                    gray, predictedRecoveryRect, predictedCenter,
                    static_cast<float>(recoveryRadius), true, true,
                    motionProbeRect);

        const auto largeJumpHasEvidence =
                [this](const MatchCandidate &candidate) {
            const bool motionEvidence =
                    candidate.motionEvidenceAvailable
                    && candidate.motionSupport
                       >= static_cast<float>(
                           m_config.recoveryLargeJumpMinMotionSupport);
            // 高速小目标的前后帧差包围盒可能明显大于目标本身，运动掩膜
            // 容易失效。此时允许强外观候选进入连续帧确认，只有第一帧
            // 仍不会直接采用。
            const bool appearanceEvidence =
                    candidate.appearance >= 0.55f
                    && candidate.anchorConfirmation >= 0.45f;
            return motionEvidence || appearanceEvidence;
        };

        const auto recoveryRejectionReason =
                [&](const MatchCandidate &candidate) {
            if (!candidate.valid || !m_hasLastAcceptedCenter
                    || candidate.targetBox.width <= 0.0f
                    || candidate.targetBox.height <= 0.0f) {
                return 0;
            }

            const cv::Point2f candidateCenter(
                        candidate.targetBox.x
                        + candidate.targetBox.width * 0.5f,
                        candidate.targetBox.y
                        + candidate.targetBox.height * 0.5f);
            const cv::Point2f displacement =
                    candidateCenter - m_lastAcceptedCenter;
            const float displacementNorm = cv::norm(displacement);
            const float motionSpeed = cv::norm(predictedVelocity);
            if (displacementNorm < 2.0f
                    || motionSpeed
                       < static_cast<float>(
                           m_config.recoveryDirectionMinSpeedPxPerSec)) {
                if (displacementNorm
                        > static_cast<float>(m_config.recoveryLargeJumpPx)
                        && !largeJumpHasEvidence(candidate)) {
                    return 2;
                }
                return 0;
            }

            const float directionCosine =
                    displacement.dot(predictedVelocity)
                    / (displacementNorm * motionSpeed + kEpsilon);
            if (directionCosine
                    >= static_cast<float>(
                        m_config.recoveryReverseCosineThreshold)) {
                if (displacementNorm
                        > static_cast<float>(m_config.recoveryLargeJumpPx)
                        && !largeJumpHasEvidence(candidate)) {
                    return 2;
                }
                return 0;
            }

            const float baselineAppearance = normalBest.valid
                    ? normalBest.appearance : m_lastAcceptedAppearance;
            const float baselineMotion = normalBest.valid
                    ? normalBest.motionSupport : m_lastAcceptedMotionSupport;
            const float evidenceGain = static_cast<float>(
                        m_config.recoveryEvidenceGainThreshold);
            const bool evidenceImproved =
                    candidate.appearance >= baselineAppearance + evidenceGain
                    || candidate.motionSupport >= baselineMotion + evidenceGain;
            if (!evidenceImproved) {
                return 1;
            }
            if (displacementNorm
                    > static_cast<float>(m_config.recoveryLargeJumpPx)
                    && !largeJumpHasEvidence(candidate)) {
                return 2;
            }
            return 0;
        };

        const int predictedRecoveryRejection =
                recoveryRejectionReason(predictedRecovery);
        if (predictedRecoveryRejection != 0) {
            predictedRecovery = MatchCandidate();
        }

        MatchCandidate lastCenterRecovery;
        cv::Rect lastCenterRecoveryRect;
        if (m_hasLastAcceptedCenter) {
            const float dx = m_lastAcceptedCenter.x - predictedCenter.x;
            const float dy = m_lastAcceptedCenter.y - predictedCenter.y;
            if (std::sqrt(dx * dx + dy * dy) > 4.0f) {
                lastCenterRecoveryRect = dynamicSearchRect(
                            m_lastAcceptedCenter, dt, recoveryRadius);
                lastCenterRecovery = chooseBestCandidate(
                            gray, lastCenterRecoveryRect,
                            m_lastAcceptedCenter,
                            static_cast<float>(recoveryRadius), true, true,
                            motionProbeRect);
                const int lastRecoveryRejection =
                        recoveryRejectionReason(lastCenterRecovery);
                if (lastRecoveryRejection != 0) {
                    if (lastRecoveryRejection == 1) {
                        recoveryDirectionRejected = true;
                    } else {
                        recoveryJumpRejected = true;
                    }
                    lastCenterRecovery = MatchCandidate();
                }
            }
        }

        if (predictedRecoveryRejection == 1) {
            recoveryDirectionRejected = true;
        } else if (predictedRecoveryRejection == 2) {
            recoveryJumpRejected = true;
        }
        if (lastCenterRecovery.valid
                && (!predictedRecovery.valid
                    || lastCenterRecovery.confidence
                       > predictedRecovery.confidence)) {
            best = lastCenterRecovery;
            searchRect = lastCenterRecoveryRect;
        } else {
            best = predictedRecovery;
            searchRect = predictedRecoveryRect;
        }

        bool largeRecoveryCandidateEvaluated = false;
        if (isAccepted(best) && m_hasLastAcceptedCenter) {
            const cv::Point2f fullRecenterCenter(
                        best.targetBox.x + best.targetBox.width * 0.5f,
                        best.targetBox.y + best.targetBox.height * 0.5f);
            const cv::Point2f recoveryDisplacement =
                    fullRecenterCenter - m_lastAcceptedCenter;
            const float recoveryDistance = cv::norm(recoveryDisplacement);
            const float maxRecoveryStep = static_cast<float>(
                        m_config.recoveryLargeJumpPx);
            if (recoveryDistance > maxRecoveryStep) {
                largeRecoveryCandidateEvaluated = true;
                const cv::Point2f recoveryDirection =
                        recoveryDisplacement
                        / std::max(recoveryDistance, kEpsilon);
                const float directionCosineThreshold =
                        static_cast<float>(
                            m_config.recoveryDirectionConsistencyCosine);
                // 运动不能替代目标身份：每帧都需要初始模板支持。
                // 低速/静止目标还需更强外观与唯一匹配，避免仅靠
                // 空间稳定把相似背景当作重新出现的目标。
                const bool identityStrong = best.appearance >= 0.55f
                        && best.anchorConfirmation >= 0.50f;
                const bool stationaryIdentityStrong = best.appearance >= 0.65f
                        && best.anchorConfirmation >= 0.60f
                        && best.peakToSecondPeakRatio
                           <= static_cast<float>(m_config.maxPeakToSecondPeakRatio);
                bool confirmed = false;
                if (!identityStrong) {
                    m_pendingRecoveryFrames = 0;
                } else {
                    const qint64 pendingDtNs =
                            timestampNs - m_pendingRecoveryTimestampNs;
                    const bool timely = m_pendingRecoveryFrames > 0
                            && pendingDtNs > 0 && pendingDtNs <= 250000000LL;
                    const bool sameRegion = timely
                            && recoveryDirection.dot(m_pendingRecoveryDirection)
                               >= directionCosineThreshold;
                    const cv::Point2f accumulated =
                            fullRecenterCenter - m_pendingRecoveryCenter;
                    const float accumulatedDistance = cv::norm(accumulated);
                    const cv::Point2f observedMotion =
                            fullRecenterCenter - m_pendingRecoveryLastCenter;
                    const float step = cv::norm(observedMotion);
                    const bool fastDirection = sameRegion
                            && step >= 2.0f && accumulatedDistance >= 2.0f
                            && observedMotion.dot(m_pendingRecoveryDirection)
                               / (step + kEpsilon)
                               >= directionCosineThreshold;
                    const float slowTolerance = std::max(
                                3.0f, 0.25f * std::max(m_targetSize.width,
                                                       m_targetSize.height));
                    const bool slowConsistent = sameRegion
                            && step <= slowTolerance
                            && accumulatedDistance <= 2.0f * slowTolerance
                            && stationaryIdentityStrong;
                    if (fastDirection || slowConsistent) {
                        if (fastDirection) {
                            recoveredVelocity = (fullRecenterCenter
                                                 - m_pendingRecoveryLastCenter)
                                    * (1.0e9f / static_cast<float>(pendingDtNs));
                        }
                        ++m_pendingRecoveryFrames;
                        m_pendingStrongRecoveryFrames = stationaryIdentityStrong
                                ? m_pendingStrongRecoveryFrames + 1 : 0;
                        m_pendingRecoveryLastCenter = fullRecenterCenter;
                        m_pendingRecoveryTimestampNs = timestampNs;
                        // 快速候选保持原有两帧方向确认；慢速/静止
                        // 候选需要四帧连续强外观和位置一致。
                        confirmed = fastDirection || m_pendingStrongRecoveryFrames >= 4;
                        recoveryMotionConfirmed = confirmed && fastDirection;
                        slowRecoveryConfirmed = confirmed && !fastDirection;
                        if (confirmed) {
                            m_templateUpdateFreezeFrames =
                                    kMotionAssistUpdateFreezeFrames;
                        }
                    } else {
                        m_pendingRecoveryDirection = recoveryDirection;
                        m_pendingRecoveryFrames = 1;
                        m_pendingStrongRecoveryFrames = stationaryIdentityStrong ? 1 : 0;
                        m_pendingRecoveryCenter = fullRecenterCenter;
                        m_pendingRecoveryLastCenter = fullRecenterCenter;
                        m_pendingRecoveryTimestampNs = timestampNs;
                    }
                }

                if (!confirmed) {
                    // 待确认期间只输出预测，禁止更新外观模型。
                    best = MatchCandidate();
                    searchRect = predictedRecoveryRect;
                    recoveryJumpRejected = true;
                } else {
                    m_pendingRecoveryFrames = 0;
                }
            }
        }
        if (!largeRecoveryCandidateEvaluated) {
            m_pendingRecoveryFrames = 0;
        }
        usedRecoverySearch = true;
    } else {
        m_pendingRecoveryFrames = 0;
    }

    if (isAccepted(best) || motionOnlyAccepted) {
        cv::Mat measurement = (cv::Mat_<float>(2, 1)
                               << best.targetBox.x + best.targetBox.width * 0.5f,
                                  best.targetBox.y + best.targetBox.height * 0.5f);
        cv::Mat corrected = m_kalman.correct(measurement);

        m_status = TrackStatus::Tracking;
        ++m_consecutiveStableFrames;
        m_coastFrames = 0;

        cv::Point2f filteredCenter(corrected.at<float>(0),
                                   corrected.at<float>(1));
        const cv::Point2f measurementCenter(
                    best.targetBox.x + best.targetBox.width * 0.5f,
                    best.targetBox.y + best.targetBox.height * 0.5f);
        const float updateDisplacement = m_hasLastAcceptedCenter
                ? cv::norm(measurementCenter - m_lastAcceptedCenter)
                : std::numeric_limits<float>::max();
        const float maxUpdateDisplacement = std::max(
                    8.0f,
                    static_cast<float>(m_config.maxUpdateDisplacementRatio
                                       * std::max(m_targetSize.width,
                                                  m_targetSize.height)));
        // KCF 模型更新比灰度模板更保守：只接受与目标尺寸相比很小、
        // 且与 Kalman 预测基本一致的位置，避免背景峰进入训练样本。
        const float kcfUpdateDisplacementLimit = std::max(
                    6.0f,
                    0.50f * std::max(m_targetSize.width,
                                     m_targetSize.height));
        const float predictionResidual =
                cv::norm(measurementCenter - predictedCenter);
        const float predictionTolerance = std::max(
                    12.0f,
                    0.50f * std::max(m_targetSize.width,
                                     m_targetSize.height));
        const bool measurementMatchesPrediction =
                predictionResidual <= predictionTolerance;
        // 使用恢复搜索本身不代表发生了镜头快速跳变。只有位移超过正常
        // 更新范围、并且同时偏离 Kalman 预测时才确认快速跳变，并重置
        // Kalman 位置和速度。正常快速目标会与预测同步前进，不能清零速度。
        const bool confirmedRapidCameraJump =
                !recoveryStepLimited
                && !recoveryMotionConfirmed
                && !measurementMatchesPrediction
                && updateDisplacement > maxUpdateDisplacement;
        const bool rapidCameraJump = confirmedRapidCameraJump;

        // 初始几帧没有可靠速度先验，只靠 Kalman 会在匀速目标启动时
        // 产生明显滞后。用相邻匹配中心估计速度，并短时增加测量权重；
        // Kalman 仍负责搜索预测、惯性外推和协方差更新。
        // 丢帧后两次确认中心之间跨越多帧，不能用当前单帧时间差
        // 计算整段位移的速度；时间戳无效时跳过该额外速度修正。
        const bool validMeasurementInterval = !wasCoasting
                || (m_lastAcceptedTimestampNs > 0
                    && timestampNs > m_lastAcceptedTimestampNs);
        const float measurementDt = wasCoasting && validMeasurementInterval
                ? static_cast<float>((timestampNs - m_lastAcceptedTimestampNs) / 1.0e9)
                : dt;
        if (!rapidCameraJump && !motionRecentered && !slowRecoveryConfirmed
                && m_hasLastAcceptedCenter && measurementDt > 0.0f
                && (recoveryMotionConfirmed || validMeasurementInterval)) {
            const cv::Point2f measuredVelocity = wasCoasting && recoveryMotionConfirmed
                    ? recoveredVelocity
                    : cv::Point2f((measurementCenter.x - m_lastAcceptedCenter.x) / measurementDt,
                                  (measurementCenter.y - m_lastAcceptedCenter.y) / measurementDt);
            const float velocityBlend = m_consecutiveStableFrames <= 6
                    ? 0.65f : 0.30f;
            cv::Point2f velocity(corrected.at<float>(2),
                                 corrected.at<float>(3));
            velocity.x = (1.0f - velocityBlend) * velocity.x
                    + velocityBlend * measuredVelocity.x;
            velocity.y = (1.0f - velocityBlend) * velocity.y
                    + velocityBlend * measuredVelocity.y;

            const float speed = std::sqrt(velocity.x * velocity.x
                                          + velocity.y * velocity.y);
            if (speed > static_cast<float>(m_config.maxVelocityPxPerSec)) {
                const float scale = static_cast<float>(
                            m_config.maxVelocityPxPerSec) / speed;
                velocity.x *= scale;
                velocity.y *= scale;
            }
            m_kalman.statePost.at<float>(2) = velocity.x;
            m_kalman.statePost.at<float>(3) = velocity.y;
        }
        if (rapidCameraJump || motionRecentered || slowRecoveryConfirmed
                || recoveryMotionConfirmed) {
            // 快速摇镜属于镜头运动，不是目标获得了巨大瞬时速度。
            // 静止重捕获则直接消除旧速度和位置滞后，让框立即对齐。
            filteredCenter = measurementCenter;
            m_kalman.statePost.at<float>(0) = measurementCenter.x;
            m_kalman.statePost.at<float>(1) = measurementCenter.y;
            if (!recoveryMotionConfirmed) {
                m_kalman.statePost.at<float>(2) = 0.0f;
                m_kalman.statePost.at<float>(3) = 0.0f;
            }
        }

        if (motionRecentered) {
            m_nearStationaryFrames = 0;
        } else {
            const float centerDelta = m_hasLastAcceptedCenter
                    ? cv::norm(measurementCenter - m_lastAcceptedCenter)
                    : std::numeric_limits<float>::max();
            const float filteredSpeed = std::sqrt(
                        m_kalman.statePost.at<float>(2)
                        * m_kalman.statePost.at<float>(2)
                        + m_kalman.statePost.at<float>(3)
                        * m_kalman.statePost.at<float>(3));
            if (centerDelta
                    <= static_cast<float>(
                        m_config.nearStationaryMaxDisplacementPx)
                    && filteredSpeed
                       <= static_cast<float>(
                           m_config.nearStationaryMaxVelocityPxPerSec)) {
                ++m_nearStationaryFrames;
            } else {
                m_nearStationaryFrames = 0;
            }
        }
        m_lastAcceptedCenter = measurementCenter;
        m_hasLastAcceptedCenter = true;
        m_lastAcceptedTimestampNs = timestampNs;
        m_lastAcceptedAppearance = best.appearance;
        m_lastAcceptedMotionSupport = best.motionSupport;

        const float positionBlend = rapidCameraJump || motionRecentered
                || slowRecoveryConfirmed || recoveryMotionConfirmed
                ? 1.0f
                : (m_consecutiveStableFrames <= 6 ? 0.70f : 0.45f);
        result.center.x = (1.0f - positionBlend) * filteredCenter.x
                + positionBlend * measurementCenter.x;
        result.center.y = (1.0f - positionBlend) * filteredCenter.y
                + positionBlend * measurementCenter.y;
        result.velocity = cv::Point2f(
                    m_kalman.statePost.at<float>(2),
                    m_kalman.statePost.at<float>(3));
        result.box = targetBoxAt(
                    result.center,
                    cv::Size2f(m_targetSize.width * best.scale,
                               m_targetSize.height * best.scale));
        result.confidence = best.confidence;
        result.motionSupport = best.motionSupport;
        result.appearance = best.appearance;
        result.anchorScore = best.anchorConfirmation;
        result.peakUniqueness = clamp01(
                    1.0f - best.peakToSecondPeakRatio);
        result.motionAssisted = usedMotionAssist;
        result.motionJumpRejected = motionJumpRejected;
        result.normalMatchJumpRejected = normalMatchJumpRejected;
        result.recoveryDirectionRejected = recoveryDirectionRejected;
        result.recoveryJumpRejected = recoveryJumpRejected;
        result.recoveryStepLimited = recoveryStepLimited;
        result.currentScore = templateSimilarity(
                    m_currentTemplate, best.patchRect.size().width
                    ? gray(best.patchRect) : m_currentTemplate);
        result.appearanceFromKcf = kcfObservationUsed;
        result.kcfPsr = kcfResult.psr;
        result.kcfAnchorPsr = kcfResult.anchorPsr;

        if (!wasCoasting
                && !usedRecoverySearch
                && !usedMotionAssist
                && !rapidCameraJump
                && m_templateUpdateFreezeFrames == 0
                && (!m_config.enableMotionGate || m_backgroundMotionReliable)
                && best.confidence >= m_config.updateConfidence
                && best.anchorConfirmation
                   >= m_config.updateAnchorConfirmation
                && best.predictionScore >= 0.20f
                && updateDisplacement <= maxUpdateDisplacement
                && m_consecutiveStableFrames
                   >= m_config.templateUpdateStableFrames
                && (!m_config.enableMotionGate
                    || best.motionSupport >= 0.15f)
                && best.patchRect.width > 0
                && best.patchRect.height > 0
                && best.patchRect.size() == m_anchorTemplate.size()) {
            updateCurrentTemplate(gray(best.patchRect));
            result.templateUpdated = true;
        }

        // KCF 模型只在观测与最终位置一致、置信度和长期确认都足够时
        // 学习，恢复帧和运动辅助帧都冻结，避免把背景变化学进目标模型。
        if (m_config.enableKcf && m_kcfInitialized && kcfResult.valid
                && !wasCoasting
                && !usedRecoverySearch
                && !usedMotionAssist
                && !rapidCameraJump
                && m_templateUpdateFreezeFrames == 0
                && (!m_config.enableMotionGate || m_backgroundMotionReliable)
                && kcfResult.psr
                   >= static_cast<float>(m_config.kcf.updateMinPsr)
                && kcfResult.anchorPsr
                   >= static_cast<float>(m_config.kcf.anchorMinPsr)
                && cv::norm(kcfResult.center - measurementCenter)
                   <= kcfUpdateDisplacementLimit
                && predictionResidual <= kcfUpdateDisplacementLimit
                && (!m_config.enableMotionGate
                    || kcfCandidate.motionSupport >= 0.15f)
                && updateDisplacement <= maxUpdateDisplacement) {
            result.kcfModelUpdated = m_kcf.updateModel(
                        gray, measurementCenter);
        }

        // 确认大跳变或近静止重定位后，旧模型中的背景上下文已经失效，
        // 在新位置重建 KCF。冷却帧避免重定位期间逐帧重建。
        const bool kcfNeedsRebase = rapidCameraJump
                || recoveryMotionConfirmed || motionRecentered;
        if (m_config.enableKcf && kcfNeedsRebase && !slowRecoveryConfirmed
                && (!m_config.enableMotionGate || m_backgroundMotionReliable)
                && m_kcfReinitCooldownFrames == 0) {
            m_kcfInitialized = m_kcf.initialize(
                        gray,
                        targetBoxAt(measurementCenter, m_targetSize),
                        m_config.kcf);
            m_kcfReinitCooldownFrames = 5;
        }
    } else {
        ++m_coastFrames;
        // cv::KalmanFilter::predict() 只写 statePre，没有测量修正时
        // statePost 不会自动前进。显式把本次预测提升为下一次惯性迭代的
        // 起点，否则所有 Coasting 帧都会得到同一个“一步预测”位置。
        const cv::Mat carriedState = predicted.clone();
        carriedState.copyTo(m_kalman.statePost);
        m_kalman.errorCovPost = m_kalman.errorCovPre.clone();
        if (m_coastFrames > m_config.maxCoastFrames) {
            m_status = TrackStatus::Lost;
            // 回到初始基准，避免本段错误更新污染下一次显式框选。
            m_currentTemplate = m_anchorTemplate.clone();
            result.status = m_status;
            result.center = predictedCenter;
            result.velocity = cv::Point2f(m_kalman.statePost.at<float>(2),
                                          m_kalman.statePost.at<float>(3));
            result.box = targetBoxAt(predictedCenter, m_targetSize);
            result.confidence = best.valid ? best.confidence : 0.0f;
            result.motionSupport = best.valid
                    ? best.motionSupport : kMotionNeutral;
            result.appearance = best.valid ? best.appearance : 0.0f;
            result.peakUniqueness = clamp01(
                        1.0f - best.peakToSecondPeakRatio);
            result.kcfPsr = kcfResult.psr;
            result.kcfAnchorPsr = kcfResult.anchorPsr;
            result.motionJumpRejected = motionJumpRejected;
            result.normalMatchJumpRejected = normalMatchJumpRejected;
            result.recoveryDirectionRejected = recoveryDirectionRejected;
            result.recoveryJumpRejected = recoveryJumpRejected;
            result.recoveryStepLimited = recoveryStepLimited;
            m_pendingRecoveryFrames = 0;
            result.processTimeUs = static_cast<qint64>(timer.getTimeMicro());
            m_previousGray = gray.clone();
            m_previousSearchRect = searchRect;
            m_lastTimestampNs = timestampNs;
            m_lastDt = dt;
            result.backgroundMotionReliable = m_backgroundMotionReliable;
            return result;
        }

        m_status = TrackStatus::Coasting;
        result.center = predictedCenter;
        result.velocity = cv::Point2f(m_kalman.statePost.at<float>(2),
                                      m_kalman.statePost.at<float>(3));
        result.box = targetBoxAt(predictedCenter, m_targetSize);
        result.confidence = best.valid ? best.confidence : 0.0f;
        result.motionSupport = best.valid
                ? best.motionSupport : kMotionNeutral;
        result.appearance = best.valid ? best.appearance : 0.0f;
        result.peakUniqueness = clamp01(
                    1.0f - best.peakToSecondPeakRatio);
        result.kcfPsr = kcfResult.psr;
        result.kcfAnchorPsr = kcfResult.anchorPsr;
        result.motionJumpRejected = motionJumpRejected;
        result.normalMatchJumpRejected = normalMatchJumpRejected;
        result.recoveryDirectionRejected = recoveryDirectionRejected;
        result.recoveryJumpRejected = recoveryJumpRejected;
        result.recoveryStepLimited = recoveryStepLimited;
        m_consecutiveStableFrames = 0;
        // 不在这里清零近静止计数：本帧即使只能输出预测位置，下一帧
        // 仍应允许局部运动探针尝试把目标重新拉回，而不是等满
        // Coasting 帧数后直接 Lost。
    }

    m_previousGray = gray.clone();
    m_previousSearchRect = searchRect;
    m_lastTimestampNs = timestampNs;
    m_lastDt = dt;
    result.status = m_status;
    result.processTimeUs = static_cast<qint64>(timer.getTimeMicro());
    result.backgroundMotionReliable = m_backgroundMotionReliable;
    return result;
}

float TargetTracker::normalizeDt(qint64 timestampNs,
                                 qint64 previousNs,
                                 float previousDt)
{
    if (timestampNs <= previousNs || previousNs <= 0) {
        return isFinitePositive(previousDt) ? previousDt : kDefaultDtSec;
    }

    const float dt = static_cast<float>(
                static_cast<double>(timestampNs - previousNs) / 1.0e9);
    if (!std::isfinite(dt)) {
        return isFinitePositive(previousDt) ? previousDt : kDefaultDtSec;
    }
    return std::max(kMinDtSec, std::min(kMaxDtSec, dt));
}

cv::Rect TargetTracker::clampRectToImage(const cv::Rect &rect,
                                         const cv::Size &imageSize)
{
    const int left = clampInt(rect.x, 0, std::max(0, imageSize.width - 1));
    const int top = clampInt(rect.y, 0, std::max(0, imageSize.height - 1));
    const int right = clampInt(rect.x + rect.width,
                               left + 1, imageSize.width);
    const int bottom = clampInt(rect.y + rect.height,
                                top + 1, imageSize.height);
    return cv::Rect(left, top, right - left, bottom - top);
}

cv::Rect2f TargetTracker::targetBoxAt(const cv::Point2f &center,
                                      const cv::Size2f &size)
{
    return cv::Rect2f(center.x - size.width * 0.5f,
                      center.y - size.height * 0.5f,
                      size.width, size.height);
}

float TargetTracker::templateSimilarity(const cv::Mat &lhs,
                                        const cv::Mat &rhs)
{
    if (lhs.empty() || rhs.empty() || lhs.size() != rhs.size()) {
        return 0.0f;
    }

    cv::Mat lhsFloat;
    cv::Mat rhsFloat;
    lhs.convertTo(lhsFloat, CV_32F);
    rhs.convertTo(rhsFloat, CV_32F);

    const double lhsEnergy = cv::norm(lhsFloat, cv::NORM_L2);
    const double rhsEnergy = cv::norm(rhsFloat, cv::NORM_L2);
    const double denominator = lhsEnergy * rhsEnergy;
    if (denominator <= 1.0e-9) {
        const double meanDifference = cv::norm(
                    lhsFloat, rhsFloat, cv::NORM_L1)
                / static_cast<double>(lhsFloat.total() * 255.0);
        return clamp01(static_cast<float>(1.0 - meanDifference));
    }

    const double squaredDifference =
            cv::norm(lhsFloat, rhsFloat, cv::NORM_L2SQR);
    const double normalizedSsd = squaredDifference / denominator;
    return clamp01(static_cast<float>(1.0 - normalizedSsd));
}

void TargetTracker::resetKalman(const cv::Point2f &center)
{
    m_kalman.init(4, 2, 0, CV_32F);
    cv::setIdentity(m_kalman.measurementMatrix);
    cv::setIdentity(m_kalman.measurementNoiseCov);
    m_kalman.measurementNoiseCov *= 12.0;

    m_kalman.statePost = (cv::Mat_<float>(4, 1)
                          << center.x, center.y, 0.0f, 0.0f);
    m_kalman.errorCovPost = (cv::Mat_<float>(4, 4)
                             << 25.0f, 0.0f, 0.0f, 0.0f,
                                0.0f, 25.0f, 0.0f, 0.0f,
                                0.0f, 0.0f, 100.0f, 0.0f,
                                0.0f, 0.0f, 0.0f, 100.0f);
    m_kalmanReady = true;
    configureKalman(kDefaultDtSec);
}

void TargetTracker::configureKalman(float dt)
{
    if (!m_kalmanReady) {
        return;
    }

    m_kalman.transitionMatrix = (cv::Mat_<float>(4, 4)
                                 << 1.0f, 0.0f, dt, 0.0f,
                                    0.0f, 1.0f, 0.0f, dt,
                                    0.0f, 0.0f, 1.0f, 0.0f,
                                    0.0f, 0.0f, 0.0f, 1.0f);

    const float dt2 = dt * dt;
    const float dt3 = dt2 * dt;
    const float dt4 = dt3 * dt;
    constexpr float accelerationNoise = 8.0f;
    m_kalman.processNoiseCov = (cv::Mat_<float>(4, 4)
                                << dt4 / 4.0f * accelerationNoise, 0.0f,
                                   dt3 / 2.0f * accelerationNoise, 0.0f,
                                   0.0f, dt4 / 4.0f * accelerationNoise,
                                   0.0f, dt3 / 2.0f * accelerationNoise,
                                   dt3 / 2.0f * accelerationNoise, 0.0f,
                                   dt2 * accelerationNoise, 0.0f,
                                   0.0f, dt3 / 2.0f * accelerationNoise,
                                   0.0f, dt2 * accelerationNoise);
}

cv::Rect TargetTracker::dynamicSearchRect(
        const cv::Point2f &predictedCenter,
        float dt,
        int radiusOverride) const
{
    const cv::Size imageSize = m_previousGray.size();
    const cv::Size templateSize = m_currentTemplate.size();
    const float speed = std::max(
                std::fabs(m_kalman.statePost.at<float>(2)),
                std::fabs(m_kalman.statePost.at<float>(3)));
    const int baseMargin = clampInt(
                cvRound(0.25f * std::max(templateSize.width,
                                         templateSize.height)), 4, 16);
    int radius = clampInt(
                cvRound(2.0f * speed * dt + baseMargin),
                m_config.minSearchMarginPx,
                m_config.maxSearchMarginPx);
    if (m_coastFrames > 0) {
        // 丢帧后不确定目标是否仍在原搜索范围内。按选框长边的倍数
        // 扩大搜索，让重新出现的弱目标有机会进入候选评分。
        const int targetExtent = cvRound(
                    std::max(m_targetSize.width, m_targetSize.height));
        const int coastRadius = cvRound(
                    m_config.coastSearchMarginRatio * targetExtent);
        radius = clampInt(
                    std::max(radius, coastRadius),
                    m_config.minSearchMarginPx,
                    m_config.coastSearchMarginMaxPx);
    }
    if (radiusOverride >= 0) {
        radius = clampInt(radiusOverride, m_config.minSearchMarginPx,
                          std::max(m_config.recoverySearchMarginPx,
                                   m_config.coastSearchMarginMaxPx));
    }

    const int desiredWidth = templateSize.width
            + 2 * radius + std::max(0, cvRound(templateSize.width * 0.1f));
    const int desiredHeight = templateSize.height
            + 2 * radius + std::max(0, cvRound(templateSize.height * 0.1f));
    const int width = std::min(imageSize.width, desiredWidth);
    const int height = std::min(imageSize.height, desiredHeight);
    int left = cvRound(predictedCenter.x - width * 0.5f);
    int top = cvRound(predictedCenter.y - height * 0.5f);
    left = clampInt(left, 0, std::max(0, imageSize.width - width));
    top = clampInt(top, 0, std::max(0, imageSize.height - height));
    return cv::Rect(left, top, width, height);
}

int TargetTracker::nearStationaryProbeSize() const
{
    const int targetExtent = cvRound(
                std::max(m_targetSize.width, m_targetSize.height));
    return std::max(16, targetExtent * 2);
}

TargetTracker::MatchCandidate TargetTracker::matchAtScale(
        const cv::Mat &gray,
        const cv::Rect &searchRect,
        const cv::Mat &baseTemplate,
        float scale,
        const cv::Point2f &predictionReference,
        float searchRadius,
        bool usedAnchor) const
{
    MatchCandidate candidate;
    if (scale <= 0.0f || searchRect.empty()) {
        return candidate;
    }

    const cv::Rect safeSearch = searchRect & cv::Rect(0, 0, gray.cols, gray.rows);
    if (safeSearch.width < 2 || safeSearch.height < 2) {
        return candidate;
    }

    cv::Mat scaledTemplate;
    const cv::Size scaledSize(
                std::max(1, cvRound(baseTemplate.cols * scale)),
                std::max(1, cvRound(baseTemplate.rows * scale)));
    if (scaledSize == baseTemplate.size()) {
        scaledTemplate = baseTemplate;
    } else {
        cv::resize(baseTemplate, scaledTemplate, scaledSize,
                   0.0, 0.0, cv::INTER_LINEAR);
    }
    if (scaledTemplate.cols > safeSearch.width
            || scaledTemplate.rows > safeSearch.height) {
        return candidate;
    }

    cv::Mat searchImage = gray(safeSearch);
    cv::Point coarseLocation(0, 0);
    bool usedCoarse = false;
    float coarsePeakRatio = 0.0f;

    // 对较大 ROI 先做半分辨率峰值搜索，再回到原分辨率细搜索。
    if (safeSearch.width >= 64 && safeSearch.height >= 64
            && scaledTemplate.cols >= 16 && scaledTemplate.rows >= 16) {
        cv::Mat coarseSearch;
        cv::Mat coarseTemplate;
        cv::resize(searchImage, coarseSearch, cv::Size(), 0.5, 0.5,
                   cv::INTER_AREA);
        cv::resize(scaledTemplate, coarseTemplate, cv::Size(), 0.5, 0.5,
                   cv::INTER_AREA);
        if (coarseTemplate.cols <= coarseSearch.cols
                && coarseTemplate.rows <= coarseSearch.rows) {
            cv::Mat coarseResult;
            cv::matchTemplate(coarseSearch, coarseTemplate, coarseResult,
                              cv::TM_SQDIFF_NORMED);
            double coarseMin = 0.0;
            cv::Point coarseMinLocation;
            cv::minMaxLoc(coarseResult, &coarseMin, nullptr,
                          &coarseMinLocation, nullptr);
            if (std::isfinite(coarseMin)) {
                coarseMin = std::max(0.0, std::min(1.0, coarseMin));
                const double coarseSecondMin = minimumOutsideSquare(
                            coarseResult, coarseMinLocation,
                            m_config.peakSuppressionRadiusPx);
                coarsePeakRatio = peakToSecondPeakRatio(
                            coarseMin, coarseSecondMin);
                coarseLocation = cv::Point(cvRound(coarseMinLocation.x * 2.0),
                                           cvRound(coarseMinLocation.y * 2.0));
                usedCoarse = true;
            }
        }
    }

    int searchLeft = safeSearch.x;
    int searchTop = safeSearch.y;
    int searchRight = safeSearch.x + safeSearch.width;
    int searchBottom = safeSearch.y + safeSearch.height;
    if (usedCoarse) {
        const int margin = m_config.fineSearchRadiusPx;
        searchLeft = safeSearch.x + coarseLocation.x - margin;
        searchTop = safeSearch.y + coarseLocation.y - margin;
        searchRight = safeSearch.x + coarseLocation.x
                + scaledTemplate.cols + margin;
        searchBottom = safeSearch.y + coarseLocation.y
                + scaledTemplate.rows + margin;
    }

    const int maxLeft = safeSearch.x + safeSearch.width - scaledTemplate.cols;
    const int maxTop = safeSearch.y + safeSearch.height - scaledTemplate.rows;
    searchLeft = clampInt(searchLeft, safeSearch.x, maxLeft);
    searchTop = clampInt(searchTop, safeSearch.y, maxTop);
    searchRight = clampInt(searchRight,
                           searchLeft + scaledTemplate.cols,
                           safeSearch.x + safeSearch.width);
    searchBottom = clampInt(searchBottom,
                            searchTop + scaledTemplate.rows,
                            safeSearch.y + safeSearch.height);

    const cv::Rect fineSearch(searchLeft, searchTop,
                              searchRight - searchLeft,
                              searchBottom - searchTop);
    cv::Mat result;
    cv::matchTemplate(gray(fineSearch), scaledTemplate, result,
                      cv::TM_SQDIFF_NORMED);
    if (result.empty()) {
        return candidate;
    }

    double minimum = 0.0;
    cv::Point minimumLocation;
    cv::minMaxLoc(result, &minimum, nullptr, &minimumLocation, nullptr);
    if (!std::isfinite(minimum)) {
        return candidate;
    }

    minimum = std::max(0.0, std::min(1.0, minimum));
    const double secondMinimum = minimumOutsideSquare(
                result, minimumLocation,
                m_config.peakSuppressionRadiusPx);
    const float finePeakRatio = peakToSecondPeakRatio(
                minimum, secondMinimum);
    candidate.peakToSecondPeakRatio = std::max(
                finePeakRatio, usedCoarse ? coarsePeakRatio : 0.0f);
    candidate.valid = true;
    candidate.patchRect = cv::Rect(fineSearch.x + minimumLocation.x,
                                   fineSearch.y + minimumLocation.y,
                                   scaledTemplate.cols,
                                   scaledTemplate.rows);
    candidate.scale = scale;
    candidate.appearance = clamp01(static_cast<float>(1.0 - minimum));
    candidate.usedAnchor = usedAnchor;

    cv::Mat matchedPatch = gray(candidate.patchRect);
    cv::Mat normalizedPatch;
    if (matchedPatch.size() == m_anchorTemplate.size()) {
        normalizedPatch = matchedPatch;
    } else {
        cv::resize(matchedPatch, normalizedPatch, m_anchorTemplate.size(),
                   0.0, 0.0, cv::INTER_LINEAR);
    }
    candidate.anchorConfirmation = templateSimilarity(
                m_anchorTemplate, normalizedPatch);

    const cv::Point2f patchCenter(
                candidate.patchRect.x + candidate.patchRect.width * 0.5f,
                candidate.patchRect.y + candidate.patchRect.height * 0.5f);
    const cv::Point2f candidateCenter(
                patchCenter.x - m_templateOffsetFromCenter.x * scale,
                patchCenter.y - m_templateOffsetFromCenter.y * scale);
    candidate.targetBox = targetBoxAt(
                candidateCenter,
                cv::Size2f(m_targetSize.width * scale,
                           m_targetSize.height * scale));

    const float dx = candidateCenter.x - predictionReference.x;
    const float dy = candidateCenter.y - predictionReference.y;
    const float normalizedError =
            std::sqrt(dx * dx + dy * dy) / (searchRadius + kEpsilon);
    candidate.predictionScore = clamp01(1.0f - normalizedError);
    return candidate;
}

void TargetTracker::prepareMotionMask(const cv::Mat &gray,
                                      const cv::Rect &currentSearchRect,
                                      const cv::Rect &motionProbeRect)
{
    m_motionMask.release();
    m_motionUnionRect = cv::Rect();
    m_hasMotionMask = false;
    m_backgroundMotionReliable = false;

    if (!m_config.enableMotionGate || m_previousGray.empty()
            || m_previousGray.size() != gray.size()) {
        return;
    }

    cv::Rect unionRect = currentSearchRect;
    if (!m_previousSearchRect.empty()) {
        unionRect |= m_previousSearchRect;
    }
    if (!motionProbeRect.empty()) {
        unionRect |= motionProbeRect;
    }
    unionRect &= cv::Rect(0, 0, gray.cols, gray.rows);
    if (unionRect.width < 2 || unionRect.height < 2) {
        return;
    }

    cv::Point2f backgroundShift;
    const cv::Rect2f previousTarget = targetBoxAt(m_lastAcceptedCenter, m_targetSize);
    if (m_config.enableBackgroundMotionCompensation
            && (!m_hasLastAcceptedCenter
                || !estimateBackgroundTranslation(m_previousGray, gray,
                                                   previousTarget, &backgroundShift))) {
        return; // No trustworthy camera-motion estimate: keep motion neutral.
    }
    // Map the previous image directly into the current ROI, leaving invalid
    // border samples masked out so they cannot create false motion evidence.
    const cv::Mat transform = (cv::Mat_<double>(2, 3)
            << 1, 0, backgroundShift.x - unionRect.x,
               0, 1, backgroundShift.y - unionRect.y);
    cv::Mat aligned, valid;
    cv::warpAffine(m_previousGray, aligned, transform, unionRect.size(),
                   cv::INTER_LINEAR, cv::BORDER_CONSTANT, cv::Scalar(0));
    cv::Mat sourceValid(m_previousGray.size(), CV_8UC1, cv::Scalar(255));
    cv::warpAffine(sourceValid, valid, transform, unionRect.size(),
                   cv::INTER_NEAREST, cv::BORDER_CONSTANT, cv::Scalar(0));
    // Exclude samples affected by interpolation, Gaussian blur, the 9x9
    // adaptive threshold window and dilation near an invalid image border.
    cv::erode(valid, valid, cv::getStructuringElement(
                  cv::MORPH_RECT, cv::Size(15, 15)));
    if (cv::countNonZero(valid) < unionRect.area() * 0.8) return;
    m_backgroundMotionReliable = true;
    cv::Mat difference;
    cv::absdiff(aligned, gray(unionRect), difference);
    cv::GaussianBlur(difference, difference, cv::Size(3, 3), 0.0);

    double maximumDifference = 0.0;
    cv::minMaxLoc(difference, nullptr, &maximumDifference, nullptr, nullptr, valid);
    if (maximumDifference < 6.0) {
        return;
    }

    cv::Mat adaptiveMask;
    cv::adaptiveThreshold(difference, adaptiveMask, 255,
                          cv::ADAPTIVE_THRESH_GAUSSIAN_C,
                          cv::THRESH_BINARY, 9, 0.0);
    cv::Mat noiseFloorMask;
    cv::threshold(difference, noiseFloorMask, 6, 255, cv::THRESH_BINARY);
    cv::bitwise_and(adaptiveMask, noiseFloorMask, m_motionMask);
    const cv::Mat kernel = cv::getStructuringElement(
                cv::MORPH_RECT, cv::Size(3, 3));
    cv::dilate(m_motionMask, m_motionMask, kernel);
    cv::bitwise_and(m_motionMask, valid, m_motionMask);

    if (cv::countNonZero(m_motionMask) < 4) {
        // 目标静止时局部帧差可以为空；此时运动项保持中性，
        // 不能把“没有运动”误判成“目标不存在”。
        m_motionMask.release();
        return;
    }
    if (cv::countNonZero(m_motionMask)
            > static_cast<int>(unionRect.area() * 0.45)) {
        // 大面积变化更像镜头摇动、全局背景运动或光照突变。此时帧差
        // 无法区分目标，运动项退回中性值，避免给所有候选无条件加分。
        m_motionMask.release();
        return;
    }

    m_motionUnionRect = unionRect;
    m_hasMotionMask = true;
}

float TargetTracker::motionSupportAt(const cv::Point2f &candidateCenter,
                                     const cv::Size2f &targetSize) const
{
    if (!m_hasMotionMask || m_motionUnionRect.empty()) {
        return kMotionNeutral;
    }

    cv::Rect targetRect(
                cvRound(candidateCenter.x - targetSize.width * 0.5f),
                cvRound(candidateCenter.y - targetSize.height * 0.5f),
                std::max(1, cvRound(targetSize.width)),
                std::max(1, cvRound(targetSize.height)));
    targetRect &= m_motionUnionRect;
    if (targetRect.empty()) {
        return 0.0f;
    }

    const cv::Rect localTarget(targetRect.x - m_motionUnionRect.x,
                               targetRect.y - m_motionUnionRect.y,
                               targetRect.width,
                               targetRect.height);
    const int intersection = cv::countNonZero(m_motionMask(localTarget));
    return clamp01(static_cast<float>(intersection)
                   / static_cast<float>(targetRect.area()));
}

TargetTracker::MotionEvidence TargetTracker::motionEvidenceNear(
        const cv::Point2f &referenceCenter,
        const cv::Size2f &targetSize,
        int probeSizeOverride) const
{
    MotionEvidence evidence;
    if (!m_hasMotionMask || m_motionMask.empty()
            || m_motionUnionRect.empty()) {
        return evidence;
    }

    const int movingPixels = cv::countNonZero(m_motionMask);
    if (movingPixels < 4
            || movingPixels
               > static_cast<int>(m_motionUnionRect.area() * 0.40)) {
        return evidence;
    }

    const int probeSize = std::max(
                16, probeSizeOverride > 0
                    ? probeSizeOverride
                    : nearStationaryProbeSize());
    const int referenceRadius = probeSize / 2;
    cv::Rect assistRect(
                cvRound(referenceCenter.x) - referenceRadius,
                cvRound(referenceCenter.y) - referenceRadius,
                probeSize, probeSize);
    assistRect &= m_motionUnionRect;
    if (assistRect.width < 3 || assistRect.height < 3) {
        return evidence;
    }

    const cv::Rect localAssistRect(
                assistRect.x - m_motionUnionRect.x,
                assistRect.y - m_motionUnionRect.y,
                assistRect.width,
                assistRect.height);
    const cv::Mat localMask = m_motionMask(localAssistRect);
    std::vector<cv::Point> points;
    cv::findNonZero(localMask, points);
    const float targetArea = std::max(
                1.0f, targetSize.width * targetSize.height);
    if (points.size() < static_cast<size_t>(
                std::max(4.0f, std::min(32.0f, targetArea * 0.03f)))) {
        return evidence;
    }
    if (points.size()
            > static_cast<size_t>(
                std::max(8.0f, assistRect.area() * 0.45f))) {
        // 大面积变化更像镜头运动或光照突变，不作为局部目标证据。
        return evidence;
    }

    const cv::Rect movingBounds = cv::boundingRect(points);
    if (movingBounds.width > targetSize.width * 2.4f
            || movingBounds.height > targetSize.height * 2.4f) {
        return evidence;
    }

    evidence.center = cv::Point2f(
                assistRect.x + movingBounds.x
                + movingBounds.width * 0.5f,
                assistRect.y + movingBounds.y
                + movingBounds.height * 0.5f);
    const float boundsCoverage = clamp01(
                static_cast<float>(movingBounds.area()) / targetArea);
    const float changedCoverage = clamp01(
                static_cast<float>(points.size())
                / std::max(1.0f, targetArea * 0.08f));
    evidence.changedPixels = static_cast<int>(points.size());
    evidence.confidence = clamp01(
                0.55f * boundsCoverage + 0.45f * changedCoverage);
    evidence.valid = evidence.confidence > 0.0f;
    return evidence;
}

TargetTracker::MatchCandidate TargetTracker::chooseBestCandidate(
        const cv::Mat &gray,
        const cv::Rect &searchRect,
        const cv::Point2f &predictionReference,
        float searchRadius,
        bool allowMultiScale,
        bool usedRecovery,
        const cv::Rect &motionProbeRect)
{
    std::vector<MatchCandidate> candidates;
    candidates.reserve(6);
    candidates.push_back(matchAtScale(
                             gray, searchRect, m_anchorTemplate, 1.0f,
                             predictionReference, searchRadius, true));
    candidates.push_back(matchAtScale(
                             gray, searchRect, m_currentTemplate, 1.0f,
                             predictionReference, searchRadius, false));

    MatchCandidate bestSingle;
    for (const MatchCandidate &candidate : candidates) {
        if (candidate.valid
                && candidate.peakToSecondPeakRatio
                   <= static_cast<float>(
                       m_config.maxPeakToSecondPeakRatio)
                && (!bestSingle.valid
                    || candidate.appearance > bestSingle.appearance)) {
            bestSingle = candidate;
        }
    }

    const bool shouldTryScales = allowMultiScale
            || (bestSingle.valid
                && bestSingle.appearance
                   < m_config.acceptConfidence
                     + m_config.multiScaleTriggerMargin);
    if (shouldTryScales) {
        const float scales[] = {0.9f, 1.1f};
        for (float scale : scales) {
            candidates.push_back(matchAtScale(
                                     gray, searchRect, m_anchorTemplate, scale,
                                     predictionReference, searchRadius, true));
            candidates.push_back(matchAtScale(
                                     gray, searchRect, m_currentTemplate, scale,
                                     predictionReference, searchRadius, false));
        }
    }

    prepareMotionMask(gray, searchRect, motionProbeRect);
    m_kcfContradictedThisFrame = m_config.enableMotionGate
            && m_hasMotionMask && m_lastKcfResult.valid
            && motionSupportAt(m_lastKcfResult.center, m_targetSize)
               < static_cast<float>(m_config.kcfMotionConsistencySupport);
    const bool kcfContradicted = m_kcfContradictedThisFrame;

    MatchCandidate best;
    for (MatchCandidate &candidate : candidates) {
        if (!candidate.valid
                || candidate.anchorConfirmation
                   < m_config.minAnchorConfirmation) {
            continue;
        }

        const cv::Point2f candidateCenter(
                    candidate.targetBox.x
                    + candidate.targetBox.width * 0.5f,
                    candidate.targetBox.y
                    + candidate.targetBox.height * 0.5f);
        candidate.motionSupport = motionSupportAt(
                    candidateCenter,
                    cv::Size2f(candidate.targetBox.width,
                               candidate.targetBox.height));
        candidate.motionEvidenceAvailable = m_hasMotionMask;
        candidate.usedRecovery = usedRecovery;
        // KCF 响应图在上一帧检测位置给出，对模板候选同样采样一次，
        // 使两个外观通道进入同一个总分。KCF 被局部运动证据否定时
        // 取中性 0.5，不拖累模板候选。
        candidate.kcfScore = kcfContradicted
                ? 0.5f
                : kcfResponseAt(m_lastKcfResult, candidateCenter);

        candidate.confidence = fusedCandidateConfidence(candidate);

        if (!best.valid
                || candidate.confidence > best.confidence
                || (std::fabs(candidate.confidence - best.confidence) < 1.0e-5f
                    && candidate.appearance > best.appearance)) {
            best = candidate;
        }
    }
    return best;
}

float TargetTracker::fusedCandidateConfidence(
        const MatchCandidate &candidate) const
{
    const double templateEvidence =
            0.80 * candidate.appearance
            + 0.20 * candidate.anchorConfirmation;
    const bool kcfEffective = m_lastKcfResult.valid
            && !m_kcfContradictedThisFrame;
    if (kcfEffective) {
        // KCF 可用：模板、KCF、预测、运动四路得分加权求和。
        // 模板证据很弱（背景变化或光照变化导致模板失效）而 KCF 仍然
        // 强时，把模板权重按缺口比例转移给 KCF，避免失效的模板权重
        // 把可用观测压到接受阈值以下。
        double templateWeight = m_config.kcfActiveTemplateWeight;
        double kcfWeight = m_config.kcfActiveKcfWeight;
        const double templateDeficit = clamp01(
                    static_cast<float>((0.30 - templateEvidence) / 0.30));
        if (templateDeficit > 0.0 && candidate.kcfScore > 0.60) {
            const double transfer = templateWeight * templateDeficit;
            templateWeight -= transfer;
            kcfWeight += transfer;
        }
        const double score =
                templateWeight * templateEvidence
                + kcfWeight * candidate.kcfScore
                + m_config.kcfActivePredictionWeight
                    * candidate.predictionScore
                + m_config.kcfActiveMotionWeight
                    * candidate.motionSupport;
        return clamp01(static_cast<float>(score));
    }
    // KCF 不可用或被局部运动否定：完全退回原有模板/预测/运动三路评分。
    const double score =
            m_config.appearanceScoreWeight * templateEvidence
            + m_config.predictionScoreWeight * candidate.predictionScore
            + m_config.motionScoreWeight * candidate.motionSupport;
    return clamp01(static_cast<float>(score));
}

float TargetTracker::kcfResponseAt(const KcfResult &kcf,
                                   const cv::Point2f &center)
{
    if (!kcf.valid || kcf.responseMap.empty()
            || kcf.responsePeak <= 1.0e-6f || kcf.cellSize <= 0
            || kcf.responseScaleX <= 1.0e-6
            || kcf.responseScaleY <= 1.0e-6) {
        // KCF 没有可靠观测时保持中性，不让缺失的通道压低所有候选。
        return 0.5f;
    }
    const int width = kcf.responseMap.cols;
    const int height = kcf.responseMap.rows;
    if (width <= 0 || height <= 0) {
        return 0.5f;
    }

    // 响应图索引以检测窗口中心为零位移，按循环方式回绕。
    const double cellX = (center.x - kcf.responseCenter.x)
            * kcf.responseScaleX / kcf.cellSize;
    const double cellY = (center.y - kcf.responseCenter.y)
            * kcf.responseScaleY / kcf.cellSize;
    if (std::fabs(cellX) > width * 0.5 + 0.5
            || std::fabs(cellY) > height * 0.5 + 0.5) {
        return 0.0f;
    }
    int indexX = cvRound(cellX) % width;
    if (indexX < 0) {
        indexX += width;
    }
    int indexY = cvRound(cellY) % height;
    if (indexY < 0) {
        indexY += height;
    }
    const float value = kcf.responseMap.at<float>(indexY, indexX);
    const float relative = clamp01(value / kcf.responsePeak);
    return clamp01(relative * kcf.confidence);
}

bool TargetTracker::templateScoresAt(const cv::Mat &gray,
                                     const cv::Point2f &center,
                                     float *currentScore,
                                     float *anchorScore) const
{
    if (gray.empty() || m_currentTemplate.empty()
            || m_anchorTemplate.empty()
            || m_currentTemplate.size() != m_anchorTemplate.size()
            || !currentScore || !anchorScore) {
        return false;
    }

    const cv::Point2f patchCenter = center + m_templateOffsetFromCenter;
    cv::Rect patchRect(
                cvRound(patchCenter.x - m_currentTemplate.cols * 0.5f),
                cvRound(patchCenter.y - m_currentTemplate.rows * 0.5f),
                m_currentTemplate.cols, m_currentTemplate.rows);
    patchRect = clampRectToImage(patchRect, gray.size());
    if (patchRect.size() != m_currentTemplate.size()) {
        return false; // 位置贴边导致模板截断，无法做等尺寸匹配。
    }

    const cv::Mat patch = gray(patchRect);
    cv::Mat result;
    cv::matchTemplate(patch, m_currentTemplate, result,
                      cv::TM_SQDIFF_NORMED);
    if (result.empty()) {
        return false;
    }
    *currentScore = clamp01(
                1.0f - static_cast<float>(result.at<float>(0, 0)));
    *anchorScore = templateSimilarity(m_anchorTemplate, patch);
    return true;
}

TargetTracker::MatchCandidate TargetTracker::makeKcfCandidate(
        const cv::Mat &gray,
        const KcfResult &kcfResult,
        const cv::Point2f &predictionReference,
        float searchRadius) const
{
    MatchCandidate candidate;
    if (!kcfResult.valid) {
        return candidate;
    }

    candidate.valid = true;
    candidate.scale = 1.0f;
    candidate.usedAnchor = true;
    candidate.targetBox = targetBoxAt(kcfResult.center, m_targetSize);
    candidate.kcfScore = kcfResult.confidence;
    candidate.kcfAnchorConfidence = kcfResult.anchorConfidence;
    candidate.peakToSecondPeakRatio = clamp01(
                1.0f - kcfResult.confidence);
    candidate.motionSupport = motionSupportAt(
                kcfResult.center, m_targetSize);
    candidate.motionEvidenceAvailable = m_hasMotionMask;

    // KCF 位置同样用“当前模板 + 初始模板”做一次模板匹配，
    // 与其他候选在同一套评分里比较。
    if (!templateScoresAt(gray, kcfResult.center,
                          &candidate.appearance,
                          &candidate.anchorConfirmation)) {
        candidate.appearance = kcfResult.confidence;
        candidate.anchorConfirmation = kcfResult.confidence;
    }

    if (!m_anchorTemplate.empty() && !m_previousGray.empty()) {
        const cv::Point2f patchCenter =
                kcfResult.center + m_templateOffsetFromCenter;
        const cv::Rect patchRect(
                    cvRound(patchCenter.x
                            - m_anchorTemplate.cols * 0.5f),
                    cvRound(patchCenter.y
                            - m_anchorTemplate.rows * 0.5f),
                    m_anchorTemplate.cols,
                    m_anchorTemplate.rows);
        candidate.patchRect = clampRectToImage(
                    patchRect, m_previousGray.size());
    }

    const cv::Point2f difference =
            kcfResult.center - predictionReference;
    const float normalizedError =
            cv::norm(difference) / (searchRadius + kEpsilon);
    candidate.predictionScore = clamp01(1.0f - normalizedError);
    candidate.confidence = fusedCandidateConfidence(candidate);
    return candidate;
}

void TargetTracker::updateCurrentTemplate(const cv::Mat &matchedPatch)
{
    if (matchedPatch.empty() || m_currentTemplate.empty()) {
        return;
    }

    cv::Mat normalizedPatch;
    if (matchedPatch.size() == m_currentTemplate.size()) {
        normalizedPatch = matchedPatch;
    } else {
        cv::resize(matchedPatch, normalizedPatch, m_currentTemplate.size(),
                   0.0, 0.0, cv::INTER_LINEAR);
    }

    cv::Mat blended;
    const double alpha = m_config.templateAlpha;
    cv::addWeighted(m_currentTemplate, 1.0 - alpha,
                    normalizedPatch, alpha, 0.0, blended);
    m_currentTemplate = blended;
}
