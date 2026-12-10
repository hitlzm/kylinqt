#ifndef TRACKINGBOXDISPLAYFILTER_H
#define TRACKINGBOXDISPLAYFILTER_H

#include "targettracker.h"

#include <algorithm>
#include <cmath>

struct TrackingBoxDisplayConfig
{
    float maxCenterStepPx = 6.0f;          // 显示中心每个新视频帧的最大二维位移。
    float abnormalDeviationPx = 20.0f;    // 相对已接受运动轨迹预测位置的异常阈值。
    int confirmationFrames = 3;           // 异常候选所需的连续确认帧数。
    float candidateTolerancePx = 5.0f;     // 静止候选相对首个候选的稳定范围。
    float minConfirmationConfidence = 0.65f;
    float maxSizeStepPx = 2.0f;            // 框宽、高每帧各自的最大变化量。
};

/**
 * @brief 显示框异常确认和逐帧限速，不改变原始跟踪结果或外引导中心。
 *
 * 预测只使用本过滤器已经接受的原始中心/速度，不能使用滞后的显示中心，
 * 也不能在确认期间采用可疑结果更新的速度。确认成功后仍必须经过限速。
 * 调用方每个新视频帧只更新一次；重复/倒序时间戳不计数、不移动显示框。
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
        m_config.maxCenterStepPx = nonNegative(config.maxCenterStepPx, 6.0f);
        m_config.abnormalDeviationPx = nonNegative(config.abnormalDeviationPx, 20.0f);
        m_config.confirmationFrames = std::max(1, config.confirmationFrames);
        m_config.candidateTolerancePx = nonNegative(config.candidateTolerancePx, 5.0f);
        m_config.minConfirmationConfidence = std::min(
                    1.0f, nonNegative(config.minConfirmationConfidence, 0.65f));
        m_config.maxSizeStepPx = nonNegative(config.maxSizeStepPx, 2.0f);
        reset();
    }

    const TrackingBoxDisplayConfig &config() const { return m_config; }

    void reset()
    {
        m_hasDisplay = false;
        m_display = TrackResult();
        m_reference = TrackResult();
        m_lastTimestampNs = 0;
        m_pendingFrames = 0;
    }

    bool update(const TrackResult &source, TrackResult *displayResult)
    {
        if (!displayResult)
            return false;

        if ((source.status != TrackStatus::Tracking
             && source.status != TrackStatus::Coasting)
                || !finitePoint(source.center)
                || !std::isfinite(source.box.x) || !std::isfinite(source.box.y)
                || !std::isfinite(source.box.width) || !std::isfinite(source.box.height)
                || source.box.width <= 0.0f || source.box.height <= 0.0f) {
            reset();
            return false;
        }

        if (!m_hasDisplay) {
            m_hasDisplay = true;
            m_display = source;
            acceptReference(source);
            m_lastTimestampNs = source.frameTimestampNs;
            *displayResult = m_display;
            return true;
        }
        if (source.frameTimestampNs <= m_lastTimestampNs) {
            *displayResult = m_display;
            return true;
        }
        // 长时间断帧不能算作“连续”确认，也不能积攒显示位移额度。
        if (secondsBetween(source.frameTimestampNs, m_lastTimestampNs) > 0.25f)
            m_pendingFrames = 0;
        m_lastTimestampNs = source.frameTimestampNs;

        const float predictionDt = std::min(0.25f, secondsBetween(
                    source.frameTimestampNs, m_reference.frameTimestampNs));
        const cv::Point2f predictedCenter =
                m_reference.center + m_reference.velocity * predictionDt;
        const bool abnormal = cv::norm(source.center - predictedCenter)
                > m_config.abnormalDeviationPx;

        if (abnormal && !confirmCandidate(source)) {
            holdGeometry(source, displayResult);
            return true;
        }

        acceptReference(source);
        *displayResult = source;
        const cv::Point2f delta = source.center - m_display.center;
        const float distance = cv::norm(delta);
        const float scale = distance > 0.0f
                ? std::min(1.0f, m_config.maxCenterStepPx / distance) : 0.0f;
        displayResult->center = m_display.center + delta * scale;
        displayResult->box.width = limitedSize(m_display.box.width, source.box.width);
        displayResult->box.height = limitedSize(m_display.box.height, source.box.height);
        displayResult->box.x = displayResult->center.x - displayResult->box.width * 0.5f;
        displayResult->box.y = displayResult->center.y - displayResult->box.height * 0.5f;
        m_display = *displayResult;
        return true;
    }

private:
    static float nonNegative(float value, float fallback)
    {
        return std::isfinite(value) ? std::max(0.0f, value) : fallback;
    }

    static bool finitePoint(const cv::Point2f &point)
    {
        return std::isfinite(point.x) && std::isfinite(point.y);
    }

    static float secondsBetween(qint64 current, qint64 previous)
    {
        return static_cast<float>(std::max(
                    0.0, (static_cast<double>(current) - previous) / 1.0e9));
    }

    void acceptReference(const TrackResult &source)
    {
        m_reference = source;
        if (!finitePoint(m_reference.velocity))
            m_reference.velocity = cv::Point2f();
        m_pendingFrames = 0;
    }

    void startCandidate(const TrackResult &source)
    {
        m_pendingFrames = 1;
        m_candidateAnchor = source.center;
        m_candidateLastCenter = source.center;
        m_candidateLastTimestampNs = source.frameTimestampNs;
        m_candidateStable = true;
        m_candidateMoving = true;
        m_candidateVelocity = cv::Point2f();
    }

    bool confirmCandidate(const TrackResult &source)
    {
        // 惯性结果不构成真实观测，不能用于确认一次远距离跳变。
        if (source.status != TrackStatus::Tracking
                || !std::isfinite(source.confidence)
                || source.confidence < m_config.minConfirmationConfidence) {
            m_pendingFrames = 0;
            return false;
        }
        if (m_pendingFrames == 0) {
            startCandidate(source);
        } else {
            const float dt = secondsBetween(
                        source.frameTimestampNs, m_candidateLastTimestampNs);
            const cv::Point2f velocity =
                    (source.center - m_candidateLastCenter) / std::max(dt, 1.0e-6f);
            const float speed = cv::norm(velocity);
            m_candidateStable = m_candidateStable
                    && cv::norm(source.center - m_candidateAnchor)
                       <= m_config.candidateTolerancePx;
            bool consistentMotion = speed > 1.0e-3f;
            if (m_pendingFrames >= 2) {
                const float previousSpeed = cv::norm(m_candidateVelocity);
                const float directionCosine = velocity.dot(m_candidateVelocity)
                        / std::max(speed * previousSpeed, 1.0e-6f);
                const float speedRatio = speed / std::max(previousSpeed, 1.0e-6f);
                consistentMotion = consistentMotion && directionCosine >= 0.90f
                        && speedRatio >= 0.50f && speedRatio <= 2.0f;
            }
            m_candidateMoving = m_candidateMoving && consistentMotion;
            if (!m_candidateStable && !m_candidateMoving) {
                startCandidate(source);
            } else {
                ++m_pendingFrames;
                m_candidateLastCenter = source.center;
                m_candidateLastTimestampNs = source.frameTimestampNs;
                m_candidateVelocity = velocity;
            }
        }
        return m_pendingFrames >= m_config.confirmationFrames;
    }

    float limitedSize(float previous, float requested) const
    {
        return previous + std::max(-m_config.maxSizeStepPx,
                                   std::min(m_config.maxSizeStepPx, requested - previous));
    }

    void holdGeometry(const TrackResult &source, TrackResult *displayResult)
    {
        *displayResult = source;
        displayResult->center = m_display.center;
        displayResult->box = m_display.box;
        m_display = *displayResult;
    }

    TrackingBoxDisplayConfig m_config;
    bool m_hasDisplay = false;
    TrackResult m_display;
    TrackResult m_reference;
    qint64 m_lastTimestampNs = 0;
    int m_pendingFrames = 0;
    cv::Point2f m_candidateAnchor;
    cv::Point2f m_candidateLastCenter;
    cv::Point2f m_candidateVelocity;
    qint64 m_candidateLastTimestampNs = 0;
    bool m_candidateStable = false;
    bool m_candidateMoving = false;
};

#endif // TRACKINGBOXDISPLAYFILTER_H
