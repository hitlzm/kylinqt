#ifndef TARGETTRACKER_H
#define TARGETTRACKER_H

#include <QMetaType>
#include <QtGlobal>

#include <opencv2/core.hpp>
#include <opencv2/video/tracking.hpp>

#include "kcftracker.h"

// 单目标局部模板跟踪配置。默认值对应
// 《飞腾 D2000 单目标运动跟踪 Qt C++ 工程实现方案》的起始参数。
struct TrackConfig
{
    int minTargetSizePx = 8;          // 初始选框的宽和高各自所需的最小像素数。
    int templateContextPx = 2;        // 提取模板时，在选框四边各保留的背景宽度（像素）。
    int fineSearchRadiusPx = 10;      // 在粗匹配位置周围精细搜索的半径（像素）。
    int minSearchMarginPx = 6;        // 常规搜索窗的最小外扩边距（像素）。
    int maxSearchMarginPx = 40;       // 常规搜索窗的最大外扩边距（像素）。
    int recoverySearchMarginPx = 96;  // 恢复搜索窗的最小外扩边距（像素）。

    double maxPeakToSecondPeakRatio = 0.85;         // 区分相近匹配结果时使用的最优与次优匹配代价比上限。
    int peakSuppressionRadiusPx = 3;                // 查找次优匹配时，在最优位置周围排除的半径（像素）。
    double ambiguousPeakMinMotionSupport = 0.30;    // 多处匹配结果接近时所需的最低运动支持分。
    double recoveryReverseCosineThreshold = -0.5;   // 恢复阶段判别反向位移的方向夹角余弦阈值。
    double recoveryEvidenceGainThreshold = 0.08;    // 恢复候选的外观或运动支持分相对参考值的增量阈值。
    double recoveryDirectionMinSpeedPxPerSec = 10.0;  // 方向判定采用的最低图像速度（像素/秒）。
    double recoveryLargeJumpPx = 24.0;                // 恢复候选的大幅位置跳变阈值（像素）。
    double recoveryLargeJumpMinMotionSupport = 0.20;  // 大幅跳变的恢复候选所需的最低运动支持分。
    double recoveryDirectionConsistencyCosine = 0.80; // 连续恢复候选的位移方向一致性阈值，以夹角余弦表示。

    double acceptConfidence = 0.55;          // 接受候选时使用的综合置信度阈值。
    double updateConfidence = 0.78;          // 更新当前模板所需的最低综合置信度。
    double minAppearance = 0.35;             // 接受候选时使用的最低外观分。
    double minAnchorConfirmation = 0.30;     // 接受候选时使用的最低基准模板相似度。
    double updateAnchorConfirmation = 0.50;  // 更新当前模板所需的最低基准模板相似度。
    double appearanceScoreWeight = 0.40;     // KCF 不可用时，模板匹配得分的权重。
    double predictionScoreWeight = 0.35;     // KCF 不可用时，预测位置得分的权重。
    double motionScoreWeight = 0.25;         // KCF 不可用时，局部运动得分的权重。
    // KCF 可用且未被局部运动否定时，四路得分共同决定框位置。
    double kcfActiveTemplateWeight = 0.30;   // 模板匹配得分权重。
    double kcfActiveKcfWeight = 0.30;        // KCF 响应得分权重。
    double kcfActivePredictionWeight = 0.25; // Kalman 预测位置权重。
    double kcfActiveMotionWeight = 0.15;     // 局部运动权重。
    double maxUpdateDisplacementRatio = 0.85; // 模板更新时，用于按目标框长边折算允许位移的比例。
    double maxVelocityPxPerSec = 1500.0;     // 图像平面速度大小的上限（像素/秒）。
    double templateAlpha = 0.10;             // 更新当前模板时，新图像块所占的权重。
    double multiScaleTriggerMargin = 0.10;   // 多尺度搜索判定相对于接受置信度阈值的分数余量。
    int templateUpdateStableFrames = 3;      // 更新当前模板所需的连续稳定帧数。
    int maxCoastFrames = 180;                // 未接受观测时，允许连续输出预测位置的帧数；30 fps 约 6 秒。
    int lostFrames = 15;                     // 预留的丢失帧数参数，当前丢失判定使用 maxCoastFrames。
    double coastSearchMarginRatio = 3.0;     // 丢帧时搜索半径按目标框长边放大的倍率。
    int coastSearchMarginMaxPx = 300;        // 丢帧搜索半径上限（像素），防止退化到全图匹配。
    double kcfMotionConsistencySupport = 0.15; // KCF 峰处运动支持低于该值时判定为被静止背景吸住，
                                               // 本帧不采用 KCF 位置，KCF 得分对模板候选取中性。

    bool enableBackgroundMotionCompensation = true; // 关闭时使用原始帧差，供基线比较。
    bool enableMotionGate = true;                     // 是否使用局部帧差提供运动证据。
    int motionAssistIntervalFrames = 6;               // 周期性运动辅助检查的间隔（帧），0 关闭周期检查。
    double motionAssistWeight = 0.3;                  // 融合中心位置时，运动区域中心所占的权重。
    int nearStationaryTriggerFrames = 6;              // 判为近静止所需的连续帧数。
    double nearStationaryMaxDisplacementPx = 0.8;     // 近静止判定的单帧中心位移上限（像素）。
    double nearStationaryMaxVelocityPxPerSec = 10.0;  // 近静止判定的速度上限（像素/秒）。
    int nearStationaryMaxRecenterPx = 12;             // 近静止时，单帧重新定位中心的最大步长（像素）。
    int nearStationaryLargeJumpConfirmFrames = 2;     // 近静止时，确认大幅位置跳变所需的连续帧数。
    int nearStationaryMotionHoldFrames = 12;          // 重新定位后继续检查局部运动的帧数。
    bool enableGmmInitCheck = false;                  // 预留的高斯混合模型初始化检查开关，当前实现未读取。

    // KCF 备用外观模型。灰度 SSD 模板每帧用“当前模板 + 初始模板”
    // 各自匹配，与 KCF 响应得分、Kalman 预测分和运动分相加后取最大。
    bool enableKcf = true;                            // 是否启用 KCF 外观候选。
    KcfConfig kcf;                                    // KCF 特征、核和更新参数。
};

enum class TrackStatus
{
    Idle,         // 尚未初始化或已重置。
    Initializing, // 正在用选框建立初始跟踪状态。
    Tracking,     // 初始化成功或本帧已有接受的观测。
    Coasting,     // 本帧没有接受的观测，输出预测位置。
    Lost          // 当前跟踪已结束，需要重新初始化。
};

// process() 对一帧图像的输出。位置均相对于传入的灰度图，原点在左上角，x 向右、y 向下。
struct TrackResult
{
    TrackStatus status = TrackStatus::Idle; // 处理本帧后的状态。Coasting 和刚转为 Lost 的帧仍可带有预测位置。
    cv::Rect2f box;                         // 输出目标框的左上角坐标、宽和高（像素）。
    cv::Point2f center{-1.0f, -1.0f};       // 输出中心（像素），尚无位置时为 (-1, -1)。
    cv::Point2f velocity{0.0f, 0.0f};       // 估计速度的 x、y 分量（像素/秒）。
    float confidence = 0.0f;                // 本帧候选的综合置信度（0～1），候选未被接受时也可能有值。
    float motionSupport = 0.0f;             // 候选位置的局部运动支持分，范围 0～1。
    float appearance = 0.0f;                // 候选外观分，仅凭运动证据重新定位时可取运动置信度。
    float anchorScore = 0.0f;               // 匹配图像块与初始化时保留的基准模板的相似度。
    float currentScore = 0.0f;              // 与更新前的当前模板的相似度，计算时若无匹配图像块则用模板自身作比较。
    float peakUniqueness = 0.0f;            // 匹配峰的唯一性，范围 0～1，越大表示最优匹配越突出。
    qint64 frameTimestampNs = 0;            // 调用方传入的本帧时间戳（纳秒）。
    qint64 processTimeUs = 0;               // 本次 process() 调用的耗时（微秒）。
    bool colorFrameAvailable = false;        // 本帧提供了与灰度图同尺寸的 CV_8UC3 图像。

    bool backgroundMotionReliable = false; // 本帧帧差具备可靠配准；启用运动门控且关闭补偿时为 true。
    bool templateUpdated = false;           // 本帧是否更新了当前模板。
    bool motionAssisted = false;            // 本帧输出的位置是否采用了运动辅助。
    bool motionJumpRejected = false;        // 本帧是否拒绝了运动辅助给出的位置跳变。
    bool normalMatchJumpRejected = false;   // 本帧是否拒绝了常规模板匹配给出的位置跳变。
    bool recoveryDirectionRejected = false; // 本帧是否因位移方向拒绝了恢复候选。
    bool recoveryJumpRejected = false;      // 本帧是否拒绝了恢复候选的大幅位置跳变。
    bool recoveryStepLimited = false;       // 恢复时限制中心移动步长的标记，当前实现始终返回 false。
    bool appearanceFromKcf = false;         // 本帧采用的观测是否来自 KCF 响应峰。
    bool kcfModelUpdated = false;           // 本帧是否更新了 KCF 外观模型。
    float kcfPsr = 0.0f;                    // KCF 当前模型的峰值旁瓣比。
    float kcfAnchorPsr = 0.0f;              // KCF 长期记忆模型的峰值旁瓣比。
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
 * 灰度图必须为 CV_8UC1；可选 BGR 图必须为同帧、同方向、同尺寸的 CV_8UC3。
 * BGR 不符合条件时回退到灰度跟踪；当前阶段不将颜色用于跟踪评分。
 */
class TargetTracker
{
public:
    TargetTracker();

    bool initialize(const cv::Mat &gray,
                    const cv::Rect2f &selectedBox,
                    qint64 timestampNs);
    bool initialize(const cv::Mat &gray,
                    const cv::Rect2f &selectedBox,
                    qint64 timestampNs,
                    const cv::Mat &bgr);
#if 0 // 暂停使用框选冻结帧重定位
    // Relocate the selected appearance in the latest frame before tracking.
    bool initializeFromSelection(const cv::Mat &selectionGray,
                                 const cv::Mat &currentGray,
                                 const cv::Rect2f &selectedBox,
                                 qint64 timestampNs);
#endif
    TrackResult process(const cv::Mat &gray, qint64 timestampNs);
    TrackResult process(const cv::Mat &gray, qint64 timestampNs,
                        const cv::Mat &bgr);
    void reset();

    bool hasColorAnchor() const { return !m_anchorBgr.empty(); }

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
    // 单个待评估的匹配结果。图像块可包含选框外围的背景，目标框只描述目标区域。
    struct MatchCandidate
    {
        bool valid = false;                   // 是否生成了可供评估的候选。
        cv::Rect patchRect;                   // 从输入灰度图截取匹配图像块的整数像素矩形。
        cv::Rect2f targetBox;                 // 候选目标框在输入灰度图中的位置和大小（像素）。
        float scale = 1.0f;                   // 相对于初始模板的尺寸倍率，1 表示原尺寸。
        float appearance = 0.0f;              // 候选的外观分，对应输出中的 appearance。
        float predictionScore = 0.0f;         // 候选中心与参考预测位置的接近程度，越接近分数越高。
        float motionSupport = 0.5f;           // 候选位置的局部运动支持分，缺少运动掩膜时取中性值 0.5。
        float confidence = 0.0f;              // 候选综合置信度，范围 0～1。
        float anchorConfirmation = 0.0f;      // 候选图像块与初始基准模板的相似度。
        float kcfScore = 0.5f;                // KCF 响应在该候选位置的归一化支持度。
        float kcfAnchorConfidence = 0.0f;     // KCF 长期模型在检测峰处的确认（仅 KCF 候选）。
        float peakToSecondPeakRatio = 1.0f;   // 最优与次优匹配的代价比，越接近 1 表示两处越难区分。
        bool usedAnchor = false;              // 是否由基准模板匹配产生。
        bool usedRecovery = false;            // 是否来自恢复搜索。
        bool motionEvidenceAvailable = false; // 评估此候选时是否有可用的帧差掩膜。
    };

    // 由相邻帧的局部变化像素得到的观测，valid 为真时其余字段才表示有效观测。
    struct MotionEvidence
    {
        bool valid = false;       // 是否有可用的局部运动观测。
        cv::Point2f center;       // 变化像素外接矩形的中心，坐标相对于输入灰度图（像素）。
        int changedPixels = 0;    // 检查区域内帧差掩膜的非零像素数。
        float confidence = 0.0f;  // 本次运动观测的置信度，范围 0～1。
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
    MatchCandidate makeKcfCandidate(const cv::Mat &gray,
                                    const KcfResult &kcfResult,
                                    const cv::Point2f &predictionReference,
                                    float searchRadius) const;
    float fusedCandidateConfidence(const MatchCandidate &candidate) const;
    static float kcfResponseAt(const KcfResult &kcf,
                               const cv::Point2f &center);
    bool templateScoresAt(const cv::Mat &gray,
                          const cv::Point2f &center,
                          float *currentScore,
                          float *anchorScore) const;
    void updateCurrentTemplate(const cv::Mat &matchedPatch);

    TrackConfig m_config;
    TrackStatus m_status = TrackStatus::Idle;
    cv::KalmanFilter m_kalman;
    bool m_kalmanReady = false;

    KcfTracker m_kcf;
    bool m_kcfInitialized = false;
    int m_kcfReinitCooldownFrames = 0;
    KcfResult m_lastKcfResult;
    bool m_kcfContradictedThisFrame = false;

    cv::Mat m_anchorTemplate;
    cv::Mat m_currentTemplate;
    cv::Mat m_anchorBgr; // 初始化时目标选框的独立副本，供后续颜色特征使用。
    cv::Mat m_previousGray;

    cv::Rect2f m_selectedBox;
    cv::Size2f m_targetSize;
    cv::Point2f m_templateOffsetFromCenter;
    cv::Rect m_previousSearchRect;
    cv::Mat m_motionMask;
    cv::Rect m_motionUnionRect;
    bool m_hasMotionMask = false;
    bool m_backgroundMotionReliable = false;
    cv::Point2f m_lastAcceptedCenter;
    bool m_hasLastAcceptedCenter = false;
    qint64 m_lastAcceptedTimestampNs = 0;
    float m_lastAcceptedAppearance = 0.0f;
    float m_lastAcceptedMotionSupport = 0.5f;
    cv::Point2f m_pendingRecoveryDirection;
    cv::Point2f m_pendingRecoveryCenter;      // 首个候选，用于累计位移和方向确认。
    cv::Point2f m_pendingRecoveryLastCenter;  // 上一帧候选，用于空间连续性检查。
    qint64 m_pendingRecoveryTimestampNs = 0;
    int m_pendingRecoveryFrames = 0;
    int m_pendingStrongRecoveryFrames = 0;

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
