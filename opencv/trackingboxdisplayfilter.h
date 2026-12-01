#ifndef TRACKINGBOXDISPLAYFILTER_H
#define TRACKINGBOXDISPLAYFILTER_H

#include "targettracker.h"

#include <algorithm>
#include <cmath>

struct TrackingBoxDisplayConfig
{
    float updateThresholdPx = 5.0f;
    int maxHoldFrames = 12;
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
                ? std::max(0.0f, config.updateThresholdPx) : 3.0f;
        m_config.maxHoldFrames = std::max(1, config.maxHoldFrames);
    }

    const TrackingBoxDisplayConfig &config() const { return m_config; }

    void reset()
    {
        m_committed = TrackResult();
        m_hasCommitted = false;
        m_holding = false;
        m_heldFrames = 0;
        m_candidateStableFrames = 0;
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
            m_lastCandidateBox = source.box;
            m_hasCandidatePosition = true;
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
    static float boxChange(const cv::Rect2f &lhs, const cv::Rect2f &rhs)
    {
        const cv::Point2f lhsCenter(
                    lhs.x + lhs.width * 0.5f,
                    lhs.y + lhs.height * 0.5f);
        const cv::Point2f rhsCenter(
                    rhs.x + rhs.width * 0.5f,
                    rhs.y + rhs.height * 0.5f);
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
        m_hasCandidatePosition = false;
    }

    TrackingBoxDisplayConfig m_config;
    TrackResult m_committed;
    bool m_hasCommitted = false;
    bool m_holding = false;
    int m_heldFrames = 0;
    int m_candidateStableFrames = 0;
    bool m_hasCandidatePosition = false;
    cv::Rect2f m_lastCandidateBox;
};

#endif // TRACKINGBOXDISPLAYFILTER_H
