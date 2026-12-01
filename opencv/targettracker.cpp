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
        m_config.predictionScoreWeight = 0.30;
        m_config.motionScoreWeight = 0.30;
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
    m_anchorTemplate.release();
    m_currentTemplate.release();
    m_previousGray.release();
    m_selectedBox = cv::Rect2f();
    m_targetSize = cv::Size2f();
    m_templateOffsetFromCenter = cv::Point2f();
    m_previousSearchRect = cv::Rect();
    m_motionMask.release();
    m_motionUnionRect = cv::Rect();
    m_hasMotionMask = false;
    m_lastAcceptedCenter = cv::Point2f();
    m_hasLastAcceptedCenter = false;
    m_lastAcceptedAppearance = 0.0f;
    m_lastAcceptedMotionSupport = 0.5f;
    m_pendingRecoveryDirection = cv::Point2f();
    m_pendingRecoveryCenter = cv::Point2f();
    m_pendingRecoveryTimestampNs = 0;
    m_pendingRecoveryFrames = 0;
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
    m_templateOffsetFromCenter = cv::Point2f(
                templateRect.x + templateRect.width * 0.5f - targetCenter.x,
                templateRect.y + templateRect.height * 0.5f - targetCenter.y);

    m_previousGray = gray.clone();
    m_lastTimestampNs = timestampNs;
    m_lastDt = kDefaultDtSec;
    resetKalman(targetCenter);
    m_lastAcceptedCenter = targetCenter;
    m_hasLastAcceptedCenter = true;
    m_lastAcceptedAppearance = 1.0f;
    m_lastAcceptedMotionSupport = 0.5f;
    m_status = TrackStatus::Tracking;
    return true;
}

TrackResult TargetTracker::process(const cv::Mat &gray, qint64 timestampNs)
{
    TrackResult result;
    result.status = m_status;
    result.frameTimestampNs = timestampNs;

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
    int searchRadius = clampInt(
                cvRound(2.0f * predictedSpeed * dt + baseMargin),
                m_config.minSearchMarginPx,
                m_config.maxSearchMarginPx);
    if (m_coastFrames > 0) {
        searchRadius = clampInt(cvRound(searchRadius * 1.5f),
                                m_config.minSearchMarginPx,
                                m_config.maxSearchMarginPx);
    }

    const bool wasCoasting = m_coastFrames > 0;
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

    cv::Rect searchRect = dynamicSearchRect(predictedCenter, dt);
    MatchCandidate best = chooseBestCandidate(
                gray, searchRect, predictedCenter,
                static_cast<float>(searchRadius),
                wasCoasting || m_status == TrackStatus::Coasting,
                false, motionProbeRect);

    const auto isAccepted = [this](const MatchCandidate &candidate) {
        return candidate.valid
                && candidate.confidence >= m_config.acceptConfidence
                && candidate.appearance >= m_config.minAppearance
                && candidate.anchorConfirmation
                   >= m_config.minAnchorConfirmation
                && (candidate.peakToSecondPeakRatio
                    <= static_cast<float>(
                        m_config.maxPeakToSecondPeakRatio)
                    || (candidate.motionEvidenceAvailable
                        && candidate.motionSupport
                           >= static_cast<float>(
                               m_config.ambiguousPeakMinMotionSupport)));
    };

    bool normalMatchJumpRejected = false;
    const auto exceedsNormalMatchGate =
            [this](const MatchCandidate &candidate) {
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
        return candidate.predictionScore < 0.30f;
    };
    if (isAccepted(best) && exceedsNormalMatchGate(best)) {
        // 普通搜索不是大位移豁免通道。超过绝对步长限制后清空候选，
        // 由下方恢复搜索执行方向、运动证据和连续帧确认。
        best = MatchCandidate();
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
            && (nearStationary || runPeriodicMotionAssist)) {
        const int periodicProbeSize = std::max(
                    25, cvRound(1.5f * std::max(m_targetSize.width,
                                                m_targetSize.height)) + 1);
        const MotionEvidence motion = motionEvidenceNear(
                    m_lastAcceptedCenter, m_targetSize,
                    nearStationary
                    ? nearStationaryProbeSize()
                    : periodicProbeSize);
        if (motion.valid) {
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

    // 快速摇镜时目标可能在单帧内跳出常规搜索窗。仅在正常搜索未通过
    // 验收时扩大搜索，并同时尝试“Kalman 预测中心”和“上次确认中心”，
    // 防止预测速度过大导致搜索窗越跑越偏。
    bool usedRecoverySearch = false;
    bool recoveryDirectionRejected = false;
    bool recoveryJumpRejected = false;
    bool recoveryStepLimited = false;
    bool recoveryMotionConfirmed = false;
    if (!isAccepted(best) && !motionOnlyAccepted) {
        const MatchCandidate normalBest = best;
        const int recoveryRadius = clampInt(
                    std::max(searchRadius * 2,
                             m_config.recoverySearchMarginPx),
                    m_config.minSearchMarginPx,
                    m_config.recoverySearchMarginPx);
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
                bool directionConsistent = false;
                if (m_pendingRecoveryFrames > 0) {
                    const cv::Point2f observedMotion =
                            fullRecenterCenter - m_pendingRecoveryCenter;
                    const float observedStep = cv::norm(observedMotion);
                    const qint64 pendingDtNs =
                            timestampNs - m_pendingRecoveryTimestampNs;
                    directionConsistent =
                            pendingDtNs > 0
                            && pendingDtNs <= 250000000LL
                            && observedStep >= 2.0f
                            && observedMotion.dot(
                                m_pendingRecoveryDirection)
                               / (observedStep + kEpsilon)
                               >= directionCosineThreshold;
                }

                if (directionConsistent
                        && recoveryDirection.dot(
                            m_pendingRecoveryDirection)
                           >= directionCosineThreshold) {
                    ++m_pendingRecoveryFrames;
                    recoveryMotionConfirmed = true;
                } else {
                    m_pendingRecoveryDirection = recoveryDirection;
                    m_pendingRecoveryFrames = 1;
                    m_pendingRecoveryCenter = fullRecenterCenter;
                    m_pendingRecoveryTimestampNs = timestampNs;
                }

                if (m_pendingRecoveryFrames < 2) {
                    // 第一帧只确认方向，不允许采用完整远距候选位置。
                    best = MatchCandidate();
                    searchRect = predictedRecoveryRect;
                    recoveryJumpRejected = true;
                } else {
                    // 连续两帧确认候选自身沿同方向继续移动后，采用完整
                    // 位置。固定按 24 px 分步追赶会永久落后于每帧位移
                    // 更大的目标；单帧孤立跳变仍在第一帧被拒绝。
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
        if (!rapidCameraJump && !motionRecentered
                && m_hasLastAcceptedCenter && dt > 0.0f) {
            const cv::Point2f measuredVelocity(
                        (measurementCenter.x - m_lastAcceptedCenter.x) / dt,
                        (measurementCenter.y - m_lastAcceptedCenter.y) / dt);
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
        if (rapidCameraJump || motionRecentered) {
            // 快速摇镜属于镜头运动，不是目标获得了巨大瞬时速度。
            // 静止重捕获则直接消除旧速度和位置滞后，让框立即对齐。
            filteredCenter = measurementCenter;
            m_kalman.statePost.at<float>(0) = measurementCenter.x;
            m_kalman.statePost.at<float>(1) = measurementCenter.y;
            m_kalman.statePost.at<float>(2) = 0.0f;
            m_kalman.statePost.at<float>(3) = 0.0f;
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
        m_lastAcceptedAppearance = best.appearance;
        m_lastAcceptedMotionSupport = best.motionSupport;

        const float positionBlend = rapidCameraJump || motionRecentered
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

        if (!wasCoasting
                && !usedRecoverySearch
                && !usedMotionAssist
                && !rapidCameraJump
                && m_templateUpdateFreezeFrames == 0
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
                && best.patchRect.height > 0) {
            updateCurrentTemplate(gray(best.patchRect));
            result.templateUpdated = true;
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
        result.motionJumpRejected = motionJumpRejected;
        result.normalMatchJumpRejected = normalMatchJumpRejected;
        result.recoveryDirectionRejected = recoveryDirectionRejected;
        result.recoveryJumpRejected = recoveryJumpRejected;
        result.recoveryStepLimited = recoveryStepLimited;
        m_consecutiveStableFrames = 0;
        m_nearStationaryFrames = 0;
    }

    m_previousGray = gray.clone();
    m_previousSearchRect = searchRect;
    m_lastTimestampNs = timestampNs;
    m_lastDt = dt;
    result.status = m_status;
    result.processTimeUs = static_cast<qint64>(timer.getTimeMicro());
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
        radius = clampInt(cvRound(radius * 1.5f),
                          m_config.minSearchMarginPx,
                          m_config.maxSearchMarginPx);
    }
    if (radiusOverride >= 0) {
        radius = clampInt(radiusOverride,
                          m_config.minSearchMarginPx,
                          m_config.recoverySearchMarginPx);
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

    cv::Mat difference;
    cv::absdiff(m_previousGray(unionRect), gray(unionRect), difference);
    cv::GaussianBlur(difference, difference, cv::Size(3, 3), 0.0);

    double maximumDifference = 0.0;
    cv::minMaxLoc(difference, nullptr, &maximumDifference);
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

    if (cv::countNonZero(m_motionMask) < 4) {
        // 目标静止时局部帧差可以为空；此时运动项保持中性，
        // 不能把“没有运动”误判成“目标不存在”。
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

    MatchCandidate best;
    for (MatchCandidate &candidate : candidates) {
        if (!candidate.valid
                || candidate.anchorConfirmation
                   < m_config.minAnchorConfirmation) {
            continue;
        }

        candidate.motionSupport = motionSupportAt(
                    cv::Point2f(candidate.targetBox.x
                                + candidate.targetBox.width * 0.5f,
                                candidate.targetBox.y
                                + candidate.targetBox.height * 0.5f),
                    cv::Size2f(candidate.targetBox.width,
                               candidate.targetBox.height));
        candidate.motionEvidenceAvailable = m_hasMotionMask;
        candidate.usedRecovery = usedRecovery;

        const double appearanceEvidence =
                0.80 * candidate.appearance
                + 0.20 * candidate.anchorConfirmation;
        const double cost =
                m_config.appearanceScoreWeight
                    * (1.0 - appearanceEvidence)
                + m_config.predictionScoreWeight
                    * (1.0 - candidate.predictionScore)
                + m_config.motionScoreWeight
                    * (1.0 - candidate.motionSupport);
        candidate.confidence = clamp01(static_cast<float>(1.0 - cost));

        if (!best.valid
                || candidate.confidence > best.confidence
                || (std::fabs(candidate.confidence - best.confidence) < 1.0e-5f
                    && candidate.appearance > best.appearance)) {
            best = candidate;
        }
    }
    return best;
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
