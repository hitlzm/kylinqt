#ifndef TRACKINGBOXDISPLAYFILTER_H
#define TRACKINGBOXDISPLAYFILTER_H

#include "targettracker.h"

#include <algorithm>
#include <cmath>

struct TrackingBoxDisplayConfig
{
    float updateThresholdPx = 5.0f;
    int maxHoldFrames = 12;
    float minFastMotionConfidence = 0.55f;
};

/**
 * @brief 跟踪框显示提交器
 *
 * 只控制界面框的提交时刻，不修改 TrackResult 中的原始跟踪结果。小幅变化
 * 立即显示；大幅变化先保持旧框，到期后还需置信度不降低或新位置连续稳定。
 */
class TrackingBoxDisplayFilter
{
public:
    explicit TrackingBoxDisplayFilter(
            const TrackingBoxDisplayConfig &config = TrackingBoxDisplayConfig())
    {
        setConfig(config);
    }

    void setConfig(const TrackingBoxDisplayConfig &config)
    {
        m_config.updateThresholdPx =
                std::isfinite(config.updateThresholdPx)
                ? std::max(0.0f, config.updateThresholdPx) : 5.0f;
        m_config.maxHoldFrames = std::max(1, config.maxHoldFrames);
        m_config.minFastMotionConfidence =
                std::isfinite(config.minFastMotionConfidence)
                ? std::max(0.0f, std::min(
                      1.0f, config.minFastMotionConfidence))
                : 0.55f;
    }

    const TrackingBoxDisplayConfig &config() const { return m_config; }

    void reset()
    {
        m_committed = TrackResult();
        m_hasCommitted = false;
        m_holding = false;
        m_heldFrames = 0;
        m_candidateStableFrames = 0;
        m_candidateMotionFrames = 0;
        m_hasCandidateMotion = false;
        m_hasCandidatePosition = false;
    }

    bool update(const TrackResult &source, TrackResult *displayResult)
    {
        if (!displayResult) {
            return false;
        }

        const bool drawable = source.status == TrackStatus::Tracking
                || source.status == TrackStatus::Coasting;
        if (!drawable || source.box.width <= 0.0f
                || source.box.height <= 0.0f) {
            reset();
            return false;
        }

        *displayResult = source;
        if (!m_hasCommitted) {
            commit(source);
            return true;
        }

        const float change = boxChange(source.box, m_committed.box);
        if (change <= m_config.updateThresholdPx) {
            commit(source);
            return true;
        }

        if (!m_holding) {
            m_holding = true;
            m_heldFrames = 1;
            m_candidateStableFrames = 1;
            const cv::Point2f committedCenter =
                    boxCenter(m_committed.box);
            const cv::Point2f currentCenter = boxCenter(source.box);
            m_lastCandidateMotion = currentCenter - committedCenter;
            m_hasCandidateMotion =
                    cv::norm(m_lastCandidateMotion)
                    >= std::max(1.0f, m_config.updateThresholdPx)
                    && source.status == TrackStatus::Tracking
                    && std::isfinite(source.confidence)
                    && source.confidence
                       >= m_config.minFastMotionConfidence;
            m_candidateMotionFrames = m_hasCandidateMotion ? 1 : 0;
            m_lastCandidateBox = source.box;
            m_hasCandidatePosition = true;
        } else {
            ++m_heldFrames;
            if (m_hasCandidatePosition
                    && boxChange(source.box, m_lastCandidateBox)
                       <= m_config.updateThresholdPx) {
                ++m_candidateStableFrames;
            } else {
                m_candidateStableFrames = 1;
            }

            // 持续同方向快速运动时，要求“两帧位置都接近”会把显示框永久
            // 冻住。这里识别连续运动轨迹：位置虽然每帧变化很大，但运动
            // 方向和步长稳定时允许快速提交。单帧大跳变仍会被挡在保持状态。
            if (m_hasCandidatePosition) {
                const cv::Point2f previousCenter =
                        boxCenter(m_lastCandidateBox);
                const cv::Point2f currentCenter = boxCenter(source.box);
                const cv::Point2f candidateMotion =
                        currentCenter - previousCenter;
                const float candidateMotionPx = cv::norm(candidateMotion);
                const float minimumMotionPx =
                        std::max(1.0f, m_config.updateThresholdPx);
                const bool moving =
                        candidateMotionPx >= minimumMotionPx
                        && source.status == TrackStatus::Tracking
                        && std::isfinite(source.confidence)
                        && source.confidence
                           >= m_config.minFastMotionConfidence;
                if (moving && m_hasCandidateMotion) {
                    const float previousMotionPx =
                            cv::norm(m_lastCandidateMotion);
                    const float denominator =
                            candidateMotionPx * previousMotionPx
                            + 1.0e-6f;
                    const float directionCosine =
                            candidateMotion.dot(m_lastCandidateMotion)
                            / denominator;
                    const float speedRatio =
                            candidateMotionPx
                            / std::max(previousMotionPx, 1.0e-6f);
                    if (directionCosine >= 0.90f
                            && speedRatio >= 0.50f
                            && speedRatio <= 2.0f) {
                        ++m_candidateMotionFrames;
                    } else {
                        m_candidateMotionFrames = 1;
                    }
                } else if (moving) {
                    m_candidateMotionFrames = 1;
                } else {
                    m_candidateMotionFrames = 0;
                }
                m_lastCandidateMotion = candidateMotion;
                m_hasCandidateMotion = moving;
            }
            m_lastCandidateBox = source.box;
            m_hasCandidatePosition = true;
        }

        if (m_candidateMotionFrames >= 2) {
            commit(source);
            return true;
        }

        const float sourceConfidence =
                std::isfinite(source.confidence) ? source.confidence : 0.0f;
        const float displayedConfidence =
                std::isfinite(m_committed.confidence)
                ? m_committed.confidence : 0.0f;
        const bool confidenceNotLower =
                sourceConfidence >= displayedConfidence;
        const bool newPositionConfirmed =
                m_candidateStableFrames >= 2;
        if (m_heldFrames >= m_config.maxHoldFrames
                && (confidenceNotLower || newPositionConfirmed)) {
            commit(source);
            return true;
        }

        displayResult->box = m_committed.box;
        displayResult->center = m_committed.center;
        return true;
    }

private:
    static cv::Point2f boxCenter(const cv::Rect2f &box)
    {
        return cv::Point2f(box.x + box.width * 0.5f,
                           box.y + box.height * 0.5f);
    }

    static float boxChange(const cv::Rect2f &lhs, const cv::Rect2f &rhs)
    {
        const cv::Point2f lhsCenter = boxCenter(lhs);
        const cv::Point2f rhsCenter = boxCenter(rhs);
        const float centerDistance = cv::norm(lhsCenter - rhsCenter);
        const float widthChange = std::fabs(lhs.width - rhs.width);
        const float heightChange = std::fabs(lhs.height - rhs.height);
        return std::max(centerDistance,
                        std::max(widthChange, heightChange));
    }

    void commit(const TrackResult &source)
    {
        m_committed = source;
        m_hasCommitted = true;
        m_holding = false;
        m_heldFrames = 0;
        m_candidateStableFrames = 0;
        m_candidateMotionFrames = 0;
        m_hasCandidateMotion = false;
        m_hasCandidatePosition = false;
    }

    TrackingBoxDisplayConfig m_config;
    TrackResult m_committed;
    bool m_hasCommitted = false;
    bool m_holding = false;
    int m_heldFrames = 0;
    int m_candidateStableFrames = 0;
    int m_candidateMotionFrames = 0;
    bool m_hasCandidateMotion = false;
    bool m_hasCandidatePosition = false;
    cv::Rect2f m_lastCandidateBox;
    cv::Point2f m_lastCandidateMotion;
};

#endif // TRACKINGBOXDISPLAYFILTER_H
