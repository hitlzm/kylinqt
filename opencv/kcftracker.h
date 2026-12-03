#ifndef KCFTRACKER_H
#define KCFTRACKER_H

#include <opencv2/core.hpp>

#include <vector>

// 核相关滤波（KCF）参数。默认值取自
// Henriques 等《High-Speed Tracking with Kernelized Correlation Filters》
// （TPAMI 2015）表 2：HOG 特征、高斯核带宽 0.5、正则 1e-4、学习率 0.02，
// 训练/检测窗口取目标尺寸的 2.5 倍。
struct KcfConfig
{
    bool enableHog = true;             // true 使用 HOG；false 回退到归一化灰度。
    double windowRatio = 2.5;          // 训练/检测窗口边长相对目标边长的倍率。
    double lambda = 1.0e-4;            // 岭回归正则项。
    double gaussianSigma = 0.5;        // 高斯核带宽；论文 HOG 取 0.5，原始像素取 0.2。
    double learningRate = 0.02;        // 当前外观模型的线性插值更新率。
    double anchorLearningRate = 0.005; // 长期记忆模型的更新率，低于当前模型。
    double outputSigmaFactor = 1.0 / 16.0; // 高斯回归标签带宽系数。
    double psrConfidenceMid = 4.0;     // 峰值旁瓣比到置信度映射的中点。
    double psrConfidenceSlope = 1.3;   // 峰值旁瓣比到置信度映射的斜率。
    double minPsr = 5.0;               // 判定为有效观测的最低峰值旁瓣比。
    double updateMinPsr = 6.0;         // 允许更新模型的最低峰值旁瓣比。
    double anchorMinPsr = 3.0;         // 长期记忆模型参与确认的最低旁瓣比。
    double predictionPriorSigmaRatio = 0.75; // 响应图位置先验带宽，按目标长边折算；
                                             // 0 关闭。用于抑制远离 Kalman 预测的背景峰。
    int cellSize = 2;                  // HOG 单元边长（特征像素）。小目标用 2 像素
                                       // 提高亚像素定位精度；大窗口可改回 4 降开销。
    int maxWindowSidePx = 96;          // 滤波窗口边长上限，控制小目标机上的 FFT 开销。
};

// 单帧 KCF 检测输出。位置均为输入灰度图坐标（像素，原点左上）。
struct KcfResult
{
    bool valid = false;                // 峰值旁瓣比达到 minPsr 且结果有限。
    cv::Rect2f box;                    // 目标框，尺寸保持初始化时的目标尺寸。
    cv::Point2f center;                // 亚像素目标中心。
    cv::Point2f displacement;          // center 相对检测窗口中心的位移。
    float psr = 0.0f;                  // 当前模型的峰值旁瓣比。
    float anchorPsr = 0.0f;            // 长期记忆模型在检测峰处的峰值旁瓣比。
    float confidence = 0.0f;           // 由 psr 映射的置信度，范围 0～1。
    float anchorConfidence = 0.0f;     // 由 anchorPsr 映射的置信度，范围 0～1。
    float peakValue = 0.0f;            // 响应图最大值。
    float filterScale = 1.0f;          // 滤波窗口相对原图窗口的缩放倍率。

    // 原始响应图（未施加位置先验），用于在任意候选位置采样 KCF 支持度。
    cv::Mat responseMap;               // CV_32F，循环响应图。
    cv::Point2f responseCenter;        // 响应图对应的检测窗口中心。
    float responsePeak = 0.0f;         // 选中峰处的原始响应值。
    int cellSize = 1;                  // 每个响应单元的像素边长（滤波坐标）。
    double responseScaleX = 1.0;       // 滤波坐标 → 原图坐标的 x 倍率。
    double responseScaleY = 1.0;       // 滤波坐标 → 原图坐标的 y 倍率。
};

/**
 * @brief KCF 单目标外观跟踪引擎
 *
 * 按论文实现多通道核相关滤波：
 *   1. 训练窗口取目标外扩后的区域，提供背景上下文与密集负样本；
 *   2. 循环移位样本在傅里叶域批量处理，高斯核相关与岭回归均为逐元素运算；
 *   3. HOG 方向梯度特征抑制背景纹理和光照变化；
 *   4. 余弦窗抑制循环边界伪影，高斯回归标签峰值放在左上角并周期回绕；
 *   5. 每帧在预测位置附近的窗口上计算响应图，亚像素插值取峰；
 *   6. 当前模型按 0.02 学习率平滑更新，另保留一个低学习率的长期模型
 *      作为外观确认，避免单帧错误观测把模型带偏。
 *
 * detect() 不修改模型，updateModel() 才执行论文中的线性插值学习。
 * 输入图像必须为 CV_8UC1。本类不创建线程。
 */
class KcfTracker
{
public:
    KcfTracker();

    bool initialize(const cv::Mat &gray,
                    const cv::Rect2f &targetBox,
                    const KcfConfig &config);
    KcfResult detect(const cv::Mat &gray,
                     const cv::Point2f &searchCenter) const;
    bool updateModel(const cv::Mat &gray, const cv::Point2f &targetCenter);
    void reset();

    bool isInitialized() const { return !m_current.xf.empty(); }
    cv::Size2f targetSize() const { return m_targetSize; }
    cv::Size filterSize() const { return m_filterSize; }
    const KcfConfig &config() const { return m_config; }

    static float psrToConfidence(float psr,
                                 double midpoint,
                                 double slope);

private:
    struct Model
    {
        std::vector<cv::Mat> xf; // 每个特征通道一个 CV_32FC2 频谱。
        cv::Mat alphaf;          // CV_32FC2 回归系数频谱，单通道。
        float energy = 0.0f;     // 特征平方和，供高斯核能量项使用。
    };

    bool extractFeatures(const cv::Mat &gray,
                         const cv::Point2f &center,
                         std::vector<cv::Mat> &channels) const;
    bool computeSpectrum(const cv::Mat &gray,
                         const cv::Point2f &center,
                         std::vector<cv::Mat> &xf,
                         float *energy) const;
    bool hogFeatures(const cv::Mat &patch,
                     std::vector<cv::Mat> &channels) const;
    void buildWindowAndLabel();
    cv::Mat gaussianCorrelation(const std::vector<cv::Mat> &xf,
                                float xEnergy,
                                const std::vector<cv::Mat> &zf,
                                float zEnergy) const;
    bool trainModel(const std::vector<cv::Mat> &xf,
                    float energy,
                    Model *model) const;
    static Model cloneModel(const Model &source);
    static void blendModel(Model *model,
                           const Model &fresh,
                           double rate);
    static float psrAt(const cv::Mat &response,
                       const cv::Point &location);
    static float subpixelOffset(const cv::Mat &response,
                                const cv::Point &location,
                                int axis);

    KcfConfig m_config;
    cv::Size2f m_targetSize;
    cv::Size m_filterSize;   // 重采样后的图像窗口尺寸（像素），为 cellSize 的整数倍。
    cv::Size m_featureSize;  // 特征图尺寸（HOG 单元数）。
    cv::Size m_extractSize;  // 从原图截取的窗口尺寸（像素）。
    double m_filterScaleX = 1.0;
    double m_filterScaleY = 1.0;

    cv::Mat m_hann;    // CV_32F，余弦窗。
    cv::Mat m_labelF;  // CV_32FC2，高斯标签频谱。
    cv::Mat m_responsePrior; // CV_32F，以预测位置为中心的空间先验。

    Model m_current;
    Model m_anchor;
};

#endif // KCFTRACKER_H
