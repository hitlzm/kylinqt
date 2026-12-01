#ifndef TARGETTRACKER_H
#define TARGETTRACKER_H

#include <QMetaType>
#include <QtGlobal>

#include <opencv2/core.hpp>
#include <opencv2/video/tracking.hpp>

// 单目标局部模板跟踪配置。默认值对应
// 《飞腾 D2000 单目标运动跟踪 Qt C++ 工程实现方案》的起始参数。
struct TrackConfig
{
    int minTargetSizePx = 8;
    int templateContextPx = 2;
    int fineSearchRadiusPx = 10;
    int minSearchMarginPx = 6;
    int maxSearchMarginPx = 40;
    int recoverySearchMarginPx = 96;
    double maxPeakToSecondPeakRatio = 0.85;
    int peakSuppressionRadiusPx = 3;
    double ambiguousPeakMinMotionSupport = 0.30;
    double recoveryReverseCosineThreshold = -0.5;
    double recoveryEvidenceGainThreshold = 0.08;
    double recoveryDirectionMinSpeedPxPerSec = 10.0;
    double recoveryLargeJumpPx = 24.0;
    double recoveryLargeJumpMinMotionSupport = 0.20;
    double recoveryDirectionConsistencyCosine = 0.80;
    double acceptConfidence = 0.55;
    double updateConfidence = 0.78;
    double minAppearance = 0.35;
    double minAnchorConfirmation = 0.30;
    double updateAnchorConfirmation = 0.50;
    double appearanceScoreWeight = 0.40;
    double predictionScoreWeight = 0.30;
    double motionScoreWeight = 0.30;
    double maxUpdateDisplacementRatio = 0.85;
    double maxVelocityPxPerSec = 1500.0;
    double templateAlpha = 0.10;
    double multiScaleTriggerMargin = 0.10;
    int templateUpdateStableFrames = 3;
    int maxCoastFrames = 60;
    int lostFrames = 15;
    bool enableMotionGate = true;
    int motionAssistIntervalFrames = 6;
    double motionAssistWeight = 0.3;
    int nearStationaryTriggerFrames = 6;
    double nearStationaryMaxDisplacementPx = 0.8;
    double nearStationaryMaxVelocityPxPerSec = 10.0;
    int nearStationaryMaxRecenterPx = 12;
    int nearStationaryLargeJumpConfirmFrames = 2;
    int nearStationaryMotionHoldFrames = 12;
    bool enableGmmInitCheck = false;
};

enum class TrackStatus
{
    Idle,
    Initializing,
    Tracking,
    Coasting,
    Lost
};

struct TrackResult
{
    TrackStatus status = TrackStatus::Idle;
    cv::Rect2f box;
    cv::Point2f center{-1.0f, -1.0f};
    cv::Point2f velocity{0.0f, 0.0f};
    float confidence = 0.0f;
    float motionSupport = 0.0f;
    float appearance = 0.0f;
    float anchorScore = 0.0f;
    float currentScore = 0.0f;
    float peakUniqueness = 0.0f;
    qint64 frameTimestampNs = 0;
    qint64 processTimeUs = 0;
    bool templateUpdated = false;
    bool motionAssisted = false;
    bool motionJumpRejected = false;
    bool normalMatchJumpRejected = false;
    bool recoveryDirectionRejected = false;
    bool recoveryJumpRejected = false;
    bool recoveryStepLimited = false;
};

Q_DECLARE_METATYPE(TrackResult)

/**
 * @brief 单目标灰度模板跟踪器
 *
 * 每帧流程：
 *   1. 常速度 Kalman 预测目标中心；
 *   2. 围绕预测中心建立自适应局部搜索窗；
 *   3. 对基准模板和当前模板执行粗到细 SSD 匹配；
 *   4. 低置信度时追加 0.9/1.1 尺度候选；
 *   5. 融合外观、预测位置和局部帧差软评分；
 *   6. 跟踪中心近静止时在 N×N 邻域查找运动区域；单帧超限跳变先拒绝，
 *      连续确认后按最大步长分段重定中心；
 *   7. 高置信度时修正 Kalman 并按门控更新当前模板。
 *
 * initialize() 和 process() 都在调用方的工作线程中执行，本类不创建线程。
 * 输入图像必须为 CV_8UC1；非灰度输入会在 initialize() 中拒绝。
 */
class TargetTracker
{
public:
    TargetTracker();

    bool initialize(const cv::Mat &gray,
                    const cv::Rect2f &selectedBox,
                    qint64 timestampNs);
    TrackResult process(const cv::Mat &gray, qint64 timestampNs);
    void reset();

    bool isInitialized() const
    {
        return m_status != TrackStatus::Idle
                && m_status != TrackStatus::Lost;
    }

    TrackStatus status() const { return m_status; }
    const TrackConfig &config() const { return m_config; }
    void setConfig(const TrackConfig &config);

    static const char *statusName(TrackStatus status);

private:
    struct MatchCandidate
    {
        bool valid = false;
        cv::Rect patchRect;
        cv::Rect2f targetBox;
        float scale = 1.0f;
        float appearance = 0.0f;
        float predictionScore = 0.0f;
        float motionSupport = 0.5f;
        float confidence = 0.0f;
        float anchorConfirmation = 0.0f;
        float peakToSecondPeakRatio = 1.0f;
        bool usedAnchor = false;
        bool usedRecovery = false;
        bool motionEvidenceAvailable = false;
    };

    struct MotionEvidence
    {
        bool valid = false;
        cv::Point2f center;
        int changedPixels = 0;
        float confidence = 0.0f;
    };

    static float normalizeDt(qint64 timestampNs, qint64 previousNs,
                             float previousDt);
    static cv::Rect clampRectToImage(const cv::Rect &rect,
                                     const cv::Size &imageSize);
    static cv::Rect2f targetBoxAt(const cv::Point2f &center,
                                  const cv::Size2f &size);
    static float templateSimilarity(const cv::Mat &lhs,
                                    const cv::Mat &rhs);

    void resetKalman(const cv::Point2f &center);
    void configureKalman(float dt);
    cv::Rect dynamicSearchRect(const cv::Point2f &predictedCenter,
                               float dt,
                               int radiusOverride = -1) const;
    int nearStationaryProbeSize() const;
    MatchCandidate matchAtScale(const cv::Mat &gray,
                                const cv::Rect &searchRect,
                                const cv::Mat &baseTemplate,
                                float scale,
                                const cv::Point2f &predictionReference,
                                float searchRadius,
                                bool usedAnchor) const;
    void prepareMotionMask(const cv::Mat &gray,
                           const cv::Rect &currentSearchRect,
                           const cv::Rect &motionProbeRect);
    float motionSupportAt(const cv::Point2f &candidateCenter,
                          const cv::Size2f &targetSize) const;
    MotionEvidence motionEvidenceNear(const cv::Point2f &referenceCenter,
                                      const cv::Size2f &targetSize,
                                      int probeSizeOverride = -1) const;
    MatchCandidate chooseBestCandidate(const cv::Mat &gray,
                                       const cv::Rect &searchRect,
                                       const cv::Point2f &predictionReference,
                                       float searchRadius,
                                       bool allowMultiScale,
                                       bool usedRecovery,
                                       const cv::Rect &motionProbeRect);
    void updateCurrentTemplate(const cv::Mat &matchedPatch);

    TrackConfig m_config;
    TrackStatus m_status = TrackStatus::Idle;
    cv::KalmanFilter m_kalman;
    bool m_kalmanReady = false;

    cv::Mat m_anchorTemplate;
    cv::Mat m_currentTemplate;
    cv::Mat m_previousGray;

    cv::Rect2f m_selectedBox;
    cv::Size2f m_targetSize;
    cv::Point2f m_templateOffsetFromCenter;
    cv::Rect m_previousSearchRect;
    cv::Mat m_motionMask;
    cv::Rect m_motionUnionRect;
    bool m_hasMotionMask = false;
    cv::Point2f m_lastAcceptedCenter;
    bool m_hasLastAcceptedCenter = false;
    float m_lastAcceptedAppearance = 0.0f;
    float m_lastAcceptedMotionSupport = 0.5f;
    cv::Point2f m_pendingRecoveryDirection;
    cv::Point2f m_pendingRecoveryCenter;
    qint64 m_pendingRecoveryTimestampNs = 0;
    int m_pendingRecoveryFrames = 0;

    qint64 m_lastTimestampNs = 0;
    float m_lastDt = 1.0f / 30.0f;
    int m_coastFrames = 0;
    int m_consecutiveStableFrames = 0;
    int m_nearStationaryFrames = 0;
    int m_nearStationaryLargeJumpFrames = 0;
    int m_nearStationaryMotionHoldFrames = 0;
    qint64 m_frameCounter = 0;
    int m_templateUpdateFreezeFrames = 0;
};

#endif // TARGETTRACKER_H
