#include "kcftracker.h"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

float clampFloat(float value, float minimum, float maximum)
{
    return std::max(minimum, std::min(maximum, value));
}

template <typename T>
T clampValue(T value, T minimum, T maximum)
{
    return std::max(minimum, std::min(maximum, value));
}

} // namespace

KcfTracker::KcfTracker() = default;

void KcfTracker::reset()
{
    m_config = KcfConfig();
    m_targetSize = cv::Size2f();
    m_filterSize = cv::Size();
    m_featureSize = cv::Size();
    m_extractSize = cv::Size();
    m_filterScaleX = 1.0;
    m_filterScaleY = 1.0;
    m_hann.release();
    m_labelF.release();
    m_responsePrior.release();
    m_current = Model();
    m_anchor = Model();
}

float KcfTracker::psrToConfidence(float psr, double midpoint, double slope)
{
    if (!std::isfinite(psr)) {
        return 0.0f;
    }
    const double safeSlope = std::max(1.0e-3, slope);
    const double value =
            1.0 / (1.0 + std::exp(-(static_cast<double>(psr) - midpoint)
                                   / safeSlope));
    return clampFloat(static_cast<float>(value), 0.0f, 1.0f);
}

bool KcfTracker::initialize(const cv::Mat &gray,
                            const cv::Rect2f &targetBox,
                            const KcfConfig &config)
{
    reset();

    if (gray.empty() || gray.type() != CV_8UC1) {
        return false;
    }

    m_config = config;
    m_config.windowRatio = std::max(1.2, m_config.windowRatio);
    m_config.lambda = std::max(1.0e-8, m_config.lambda);
    m_config.gaussianSigma = std::max(0.05, m_config.gaussianSigma);
    m_config.learningRate = clampFloat(
                static_cast<float>(m_config.learningRate), 0.0f, 1.0f);
    m_config.anchorLearningRate = clampFloat(
                static_cast<float>(m_config.anchorLearningRate), 0.0f, 1.0f);
    m_config.outputSigmaFactor = std::max(
                1.0e-3, m_config.outputSigmaFactor);
    m_config.psrConfidenceSlope = std::max(
                1.0e-3, m_config.psrConfidenceSlope);
    m_config.predictionPriorSigmaRatio = std::max(
                0.0, m_config.predictionPriorSigmaRatio);
    m_config.cellSize = clampValue(m_config.cellSize, 2, 8);
    m_config.maxWindowSidePx = std::max(
                4 * m_config.cellSize, m_config.maxWindowSidePx);

    cv::Rect selected(
                cvRound(targetBox.x), cvRound(targetBox.y),
                cvRound(targetBox.width), cvRound(targetBox.height));
    selected &= cv::Rect(0, 0, gray.cols, gray.rows);
    if (selected.width < 6 || selected.height < 6) {
        return false;
    }

    m_targetSize = cv::Size2f(static_cast<float>(selected.width),
                              static_cast<float>(selected.height));

    // 论文使用 2.5 倍目标尺寸的窗口，其中包含背景上下文和密集负样本。
    const double windowWidth = m_targetSize.width * m_config.windowRatio;
    const double windowHeight = m_targetSize.height * m_config.windowRatio;
    const double longestWindow = std::max(windowWidth, windowHeight);
    double scale = 1.0;
    if (longestWindow > m_config.maxWindowSidePx) {
        scale = static_cast<double>(m_config.maxWindowSidePx)
                / longestWindow;
    }

    const int cell = m_config.cellSize;
    const int filterWidth = std::max(
                4 * cell,
                cvRound(windowWidth * scale / cell) * cell);
    const int filterHeight = std::max(
                4 * cell,
                cvRound(windowHeight * scale / cell) * cell);
    m_extractSize = cv::Size(
                std::max(8, cvRound(windowWidth)),
                std::max(8, cvRound(windowHeight)));
    m_filterSize = cv::Size(filterWidth, filterHeight);
    m_featureSize = cv::Size(filterWidth / cell, filterHeight / cell);
    if (m_filterSize.width < 3 * cell || m_filterSize.height < 3 * cell) {
        reset();
        return false;
    }
    m_filterScaleX = static_cast<double>(filterWidth)
            / m_extractSize.width;
    m_filterScaleY = static_cast<double>(filterHeight)
            / m_extractSize.height;
    if (m_filterScaleX <= 1.0e-6 || m_filterScaleY <= 1.0e-6) {
        reset();
        return false;
    }

    buildWindowAndLabel();

    const cv::Point2f center(
                m_targetSize.width * 0.5f
                + static_cast<float>(selected.x),
                m_targetSize.height * 0.5f
                + static_cast<float>(selected.y));

    std::vector<cv::Mat> xf;
    float energy = 0.0f;
    if (!computeSpectrum(gray, center, xf, &energy)) {
        reset();
        return false;
    }
    // 均匀无纹理区域没有可学习的判别信息，交给灰度模板通道处理。
    if (energy <= 1.0e-9f) {
        reset();
        return false;
    }
    if (!trainModel(xf, energy, &m_current)) {
        reset();
        return false;
    }
    m_anchor = cloneModel(m_current);
    return true;
}

void KcfTracker::buildWindowAndLabel()
{
    const int width = m_featureSize.width;
    const int height = m_featureSize.height;

    // 周期性余弦（Hann）窗，抑制循环移位假设在图像边界造成的伪影。
    const auto hann1D = [](int length) {
        cv::Mat window(std::max(1, length), 1, CV_32F);
        if (length <= 1) {
            window.setTo(1.0f);
            return window;
        }
        for (int index = 0; index < length; ++index) {
            window.at<float>(index, 0) = static_cast<float>(
                        0.5 - 0.5 * std::cos(
                            2.0 * CV_PI * index
                            / static_cast<double>(length - 1)));
        }
        return window;
    };
    const cv::Mat hannX = hann1D(width).t();
    const cv::Mat hannY = hann1D(height);
    m_hann = hannY * hannX;

    // 高斯回归标签的峰值位于左上角并按周期回绕（论文附录 A.1），
    // 这样响应图索引直接就是相对模型中心的位移，无需 fftshift。
    const double sigma = std::max(
                0.5,
                std::sqrt(static_cast<double>(width) * height)
                * m_config.outputSigmaFactor);
    cv::Mat label(height, width, CV_32F);
    for (int row = 0; row < height; ++row) {
        const int dr = std::min(row, height - row);
        for (int col = 0; col < width; ++col) {
            const int dc = std::min(col, width - col);
            const double distance =
                    static_cast<double>(dr * dr + dc * dc);
            label.at<float>(row, col) = static_cast<float>(
                        std::exp(-0.5 * distance / (sigma * sigma)));
        }
    }
    cv::dft(label, m_labelF, cv::DFT_COMPLEX_OUTPUT);

    // 响应图位置先验：以 Kalman 预测位置（检测窗口中心）为中心的
    // 高斯权重。它不等同于论文中的余弦窗——余弦窗作用于特征，
    // 这里直接压低远离预测的响应峰，背景干扰在预测附近之外会被
    // 快速衰减，避免滤波器跳到静止背景或相似物体上。
    m_responsePrior.release();
    const double priorRatio = m_config.predictionPriorSigmaRatio;
    if (priorRatio > 0.0) {
        const double sigmaPx = priorRatio * std::max(
                    static_cast<double>(m_targetSize.width),
                    static_cast<double>(m_targetSize.height));
        if (sigmaPx > 1.0) {
            m_responsePrior = cv::Mat(height, width, CV_32F);
            const double cell = m_config.cellSize;
            const double inverseSigma2 = 1.0 / (sigmaPx * sigmaPx);
            for (int row = 0; row < height; ++row) {
                const int dyCells = std::min(row, height - row);
                const double dyPx = dyCells * cell / m_filterScaleY;
                for (int col = 0; col < width; ++col) {
                    const int dxCells = std::min(col, width - col);
                    const double dxPx = dxCells * cell / m_filterScaleX;
                    const double distance =
                            dxPx * dxPx + dyPx * dyPx;
                    m_responsePrior.at<float>(row, col) =
                            static_cast<float>(
                                std::exp(-0.5 * distance * inverseSigma2));
                }
            }
        }
    }
}

bool KcfTracker::extractFeatures(const cv::Mat &gray,
                                 const cv::Point2f &center,
                                 std::vector<cv::Mat> &channels) const
{
    if (gray.empty() || gray.type() != CV_8UC1
            || m_hann.empty() || m_extractSize.width < 8
            || m_extractSize.height < 8) {
        return false;
    }

    cv::Mat patch;
    cv::getRectSubPix(gray, m_extractSize, center, patch);
    if (patch.empty()) {
        return false;
    }
    if (patch.size() != m_filterSize) {
        const bool shrinking = m_filterScaleX < 1.0 || m_filterScaleY < 1.0;
        cv::resize(patch, patch, m_filterSize, 0.0, 0.0,
                   shrinking ? cv::INTER_AREA : cv::INTER_LINEAR);
    }

    cv::Mat patchFloat;
    patch.convertTo(patchFloat, CV_32F);

    if (m_config.enableHog) {
        if (!hogFeatures(patchFloat, channels)) {
            return false;
        }
    } else {
        patchFloat.convertTo(patchFloat, CV_32F, 1.0 / 255.0);
        channels.assign(1, patchFloat);
    }

    for (cv::Mat &channel : channels) {
        cv::multiply(channel, m_hann, channel);
    }
    return true;
}

bool KcfTracker::hogFeatures(const cv::Mat &patch,
                             std::vector<cv::Mat> &channels) const
{
    const int cell = m_config.cellSize;
    const int cellsX = m_featureSize.width;
    const int cellsY = m_featureSize.height;
    constexpr int binCount = 9;
    if (patch.cols != m_filterSize.width
            || patch.rows != m_filterSize.height
            || cellsX < 2 || cellsY < 2) {
        return false;
    }

    cv::Mat gradientX;
    cv::Mat gradientY;
    cv::Sobel(patch, gradientX, CV_32F, 1, 0, 1);
    cv::Sobel(patch, gradientY, CV_32F, 0, 1, 1);

    std::vector<float> histogram(
                static_cast<size_t>(cellsX) * cellsY * binCount, 0.0f);
    for (int y = 0; y < patch.rows; ++y) {
        const float *rowX = gradientX.ptr<float>(y);
        const float *rowY = gradientY.ptr<float>(y);
        for (int x = 0; x < patch.cols; ++x) {
            const float dx = rowX[x];
            const float dy = rowY[x];
            const float magnitude = std::sqrt(dx * dx + dy * dy);
            if (magnitude < 1.0e-6f) {
                continue;
            }

            // 0°～180° 无符号方向，梯度方向在相邻两 bin 间线性分配。
            float angle = std::atan2(dy, dx) * static_cast<float>(180.0 / CV_PI);
            if (angle < 0.0f) {
                angle += 180.0f;
            } else if (angle >= 180.0f) {
                angle -= 180.0f;
            }
            const float binPosition = angle * (binCount / 180.0f);
            int bin0 = static_cast<int>(std::floor(binPosition));
            bin0 = std::min(binCount - 1, std::max(0, bin0));
            const int bin1 = (bin0 + 1) % binCount;
            const float binFraction = binPosition - std::floor(binPosition);

            // 像素在单元中心坐标系下的双线性位置，使亚单元位移对
            // 特征的影响保持平滑。
            const float cellX = (x + 0.5f) / cell - 0.5f;
            const float cellY = (y + 0.5f) / cell - 0.5f;
            const int baseX = static_cast<int>(std::floor(cellX));
            const int baseY = static_cast<int>(std::floor(cellY));
            const float fx = cellX - baseX;
            const float fy = cellY - baseY;

            const auto accumulate =
                    [&](int cx, int cy, float weight) {
                if (weight <= 0.0f) {
                    return;
                }
                cx = clampValue(cx, 0, cellsX - 1);
                cy = clampValue(cy, 0, cellsY - 1);
                float *cellHist = &histogram[
                        (static_cast<size_t>(cy) * cellsX + cx) * binCount];
                cellHist[bin0] += magnitude * weight * (1.0f - binFraction);
                cellHist[bin1] += magnitude * weight * binFraction;
            };
            accumulate(baseX, baseY, (1.0f - fx) * (1.0f - fy));
            accumulate(baseX + 1, baseY, fx * (1.0f - fy));
            accumulate(baseX, baseY + 1, (1.0f - fx) * fy);
            accumulate(baseX + 1, baseY + 1, fx * fy);
        }
    }

    // 3×3 单元邻域 L2 归一化并截断，降低光照和对比度变化的影响。
    channels.resize(binCount);
    for (int bin = 0; bin < binCount; ++bin) {
        channels[bin] = cv::Mat(cellsY, cellsX, CV_32F, cv::Scalar(0));
    }
    for (int cy = 0; cy < cellsY; ++cy) {
        for (int cx = 0; cx < cellsX; ++cx) {
            float energy = 0.0f;
            for (int ny = -1; ny <= 1; ++ny) {
                const int neighborY = clampValue(cy + ny, 0, cellsY - 1);
                for (int nx = -1; nx <= 1; ++nx) {
                    const int neighborX =
                            clampValue(cx + nx, 0, cellsX - 1);
                    const float *neighbor = &histogram[
                            (static_cast<size_t>(neighborY) * cellsX
                             + neighborX) * binCount];
                    for (int bin = 0; bin < binCount; ++bin) {
                        energy += neighbor[bin] * neighbor[bin];
                    }
                }
            }
            const float normalizer = std::sqrt(energy) + 1.0e-6f;
            const float *cellHist = &histogram[
                    (static_cast<size_t>(cy) * cellsX + cx) * binCount];
            for (int bin = 0; bin < binCount; ++bin) {
                channels[bin].at<float>(cy, cx) = std::min(
                            cellHist[bin] / normalizer, 0.2f);
            }
        }
    }
    return true;
}

bool KcfTracker::computeSpectrum(const cv::Mat &gray,
                                 const cv::Point2f &center,
                                 std::vector<cv::Mat> &xf,
                                 float *energy) const
{
    std::vector<cv::Mat> channels;
    if (!extractFeatures(gray, center, channels)) {
        return false;
    }
    if (channels.empty()) {
        return false;
    }

    xf.resize(channels.size());
    double spatialEnergy = 0.0;
    for (size_t index = 0; index < channels.size(); ++index) {
        if (channels[index].size() != m_featureSize) {
            return false;
        }
        cv::dft(channels[index], xf[index], cv::DFT_COMPLEX_OUTPUT);
        spatialEnergy += cv::norm(channels[index], cv::NORM_L2SQR);
    }
    if (energy) {
        *energy = static_cast<float>(spatialEnergy);
    }
    return true;
}

cv::Mat KcfTracker::gaussianCorrelation(const std::vector<cv::Mat> &xf,
                                        float xEnergy,
                                        const std::vector<cv::Mat> &zf,
                                        float zEnergy) const
{
    const int total = m_featureSize.area();
    if (xf.empty() || xf.size() != zf.size() || total <= 0) {
        return cv::Mat();
    }

    cv::Mat crossSpectrum = cv::Mat::zeros(m_featureSize, CV_32FC2);
    cv::Mat perChannel;
    for (size_t index = 0; index < xf.size(); ++index) {
        if (xf[index].size() != m_featureSize
                || zf[index].size() != m_featureSize) {
            return cv::Mat();
        }
        // z * conj(x) 的逆变换峰值位于 z 相对 x 的正向位移处。
        cv::mulSpectrums(zf[index], xf[index], perChannel, 0, true);
        cv::add(crossSpectrum, perChannel, crossSpectrum);
    }

    cv::Mat correlation;
    cv::idft(crossSpectrum, correlation,
             cv::DFT_SCALE | cv::DFT_REAL_OUTPUT);
    if (correlation.empty()) {
        return cv::Mat();
    }

    const double normalizer = 1.0
            / (m_config.gaussianSigma * m_config.gaussianSigma
               * static_cast<double>(total));
    cv::Mat kernel(m_featureSize, CV_32F);
    const float *correlationRow = correlation.ptr<float>();
    float *kernelRow = kernel.ptr<float>();
    for (int index = 0; index < total; ++index) {
        double distance = static_cast<double>(xEnergy)
                + static_cast<double>(zEnergy)
                - 2.0 * static_cast<double>(correlationRow[index]);
        if (!(distance > 0.0)) {
            distance = 0.0;
        }
        const double value = std::exp(-distance * normalizer);
        kernelRow[index] = static_cast<float>(value);
    }
    return kernel;
}

bool KcfTracker::trainModel(const std::vector<cv::Mat> &xf,
                            float energy,
                            Model *model) const
{
    if (!model || xf.empty() || !std::isfinite(energy)) {
        return false;
    }

    cv::Mat kernel = gaussianCorrelation(xf, energy, xf, energy);
    if (kernel.empty()) {
        return false;
    }
    cv::Mat kernelSpectrum;
    cv::dft(kernel, kernelSpectrum, cv::DFT_COMPLEX_OUTPUT);

    const int total = m_featureSize.area();
    cv::Mat denominator = kernelSpectrum.clone();
    cv::Vec2f *denominatorData = denominator.ptr<cv::Vec2f>();
    for (int index = 0; index < total; ++index) {
        denominatorData[index][0] += static_cast<float>(m_config.lambda);
    }

    cv::Mat alphaf(m_featureSize, CV_32FC2);
    const cv::Vec2f *labelData = m_labelF.ptr<cv::Vec2f>();
    const cv::Vec2f *denominatorRow = denominator.ptr<cv::Vec2f>();
    cv::Vec2f *alphaRow = alphaf.ptr<cv::Vec2f>();
    for (int index = 0; index < total; ++index) {
        const float realDenominator = denominatorRow[index][0];
        const float imagDenominator = denominatorRow[index][1];
        const float square = realDenominator * realDenominator
                + imagDenominator * imagDenominator + 1.0e-12f;
        const float realLabel = labelData[index][0];
        const float imagLabel = labelData[index][1];
        alphaRow[index][0] =
                (realLabel * realDenominator
                 + imagLabel * imagDenominator) / square;
        alphaRow[index][1] =
                (imagLabel * realDenominator
                 - realLabel * imagDenominator) / square;
    }

    model->xf.resize(xf.size());
    for (size_t index = 0; index < xf.size(); ++index) {
        model->xf[index] = xf[index].clone();
    }
    model->alphaf = alphaf;
    model->energy = energy;
    return true;
}

KcfTracker::Model KcfTracker::cloneModel(const Model &source)
{
    Model clone;
    clone.xf.resize(source.xf.size());
    for (size_t index = 0; index < source.xf.size(); ++index) {
        clone.xf[index] = source.xf[index].clone();
    }
    if (!source.alphaf.empty()) {
        clone.alphaf = source.alphaf.clone();
    }
    clone.energy = source.energy;
    return clone;
}

void KcfTracker::blendModel(Model *model,
                            const Model &fresh,
                            double rate)
{
    if (!model || fresh.xf.size() != model->xf.size()
            || model->alphaf.empty() || fresh.alphaf.empty()) {
        return;
    }
    const double safeRate = std::max(0.0, std::min(1.0, rate));
    if (safeRate <= 0.0) {
        return;
    }

    for (size_t index = 0; index < model->xf.size(); ++index) {
        if (model->xf[index].empty() || fresh.xf[index].empty()
                || model->xf[index].size() != fresh.xf[index].size()) {
            continue;
        }
        cv::Mat blended;
        cv::addWeighted(model->xf[index], 1.0 - safeRate,
                        fresh.xf[index], safeRate, 0.0, blended);
        model->xf[index] = blended;
    }
    cv::Mat alpha;
    cv::addWeighted(model->alphaf, 1.0 - safeRate,
                    fresh.alphaf, safeRate, 0.0, alpha);
    model->alphaf = alpha;
    model->energy = static_cast<float>(
                (1.0 - safeRate) * model->energy
                + safeRate * fresh.energy);
}

float KcfTracker::subpixelOffset(const cv::Mat &response,
                                 const cv::Point &location,
                                 int axis)
{
    const int width = response.cols;
    const int height = response.rows;
    if (width < 3 || height < 3) {
        return 0.0f;
    }

    float center = 0.0f;
    float left = 0.0f;
    float right = 0.0f;
    if (axis == 0) {
        const int x = location.x;
        const int y = location.y;
        center = response.at<float>(y, x);
        left = response.at<float>(y, (x - 1 + width) % width);
        right = response.at<float>(y, (x + 1) % width);
    } else {
        const int x = location.x;
        const int y = location.y;
        center = response.at<float>(y, x);
        left = response.at<float>((y - 1 + height) % height, x);
        right = response.at<float>((y + 1) % height, x);
    }

    const float denominator = 2.0f * center - left - right;
    if (!std::isfinite(denominator)
            || std::fabs(denominator) < 1.0e-6f) {
        return 0.0f;
    }
    const float offset = 0.5f * (left - right) / denominator;
    return clampFloat(offset, -0.5f, 0.5f);
}

float KcfTracker::psrAt(const cv::Mat &response,
                        const cv::Point &location)
{
    if (response.empty() || response.type() != CV_32F
            || location.x < 0 || location.x >= response.cols
            || location.y < 0 || location.y >= response.rows) {
        return 0.0f;
    }

    const float peak = response.at<float>(location.y, location.x);
    if (!std::isfinite(peak)) {
        return 0.0f;
    }

    int radius = std::max(
                1, std::min(5, std::min(response.cols, response.rows) / 4));
    cv::Mat mask;
    for (;;) {
        mask = cv::Mat(response.size(), CV_8U, cv::Scalar(255));
        cv::circle(mask, location, radius, cv::Scalar(0), cv::FILLED);
        if (cv::countNonZero(mask) >= 8 || radius <= 1) {
            break;
        }
        --radius;
    }
    cv::Scalar mean;
    cv::Scalar standardDeviation;
    cv::meanStdDev(response, mean, standardDeviation, mask);
    return static_cast<float>(
                (peak - mean[0]) / (standardDeviation[0] + 1.0e-6));
}

KcfResult KcfTracker::detect(const cv::Mat &gray,
                             const cv::Point2f &searchCenter) const
{
    KcfResult result;
    if (!isInitialized() || gray.empty() || gray.type() != CV_8UC1
            || !std::isfinite(searchCenter.x)
            || !std::isfinite(searchCenter.y)) {
        return result;
    }

    std::vector<cv::Mat> zf;
    float zEnergy = 0.0f;
    if (!computeSpectrum(gray, searchCenter, zf, &zEnergy)
            || zEnergy <= 1.0e-9f) {
        return result;
    }

    cv::Mat kernel = gaussianCorrelation(
                m_current.xf, m_current.energy, zf, zEnergy);
    if (kernel.empty()) {
        return result;
    }
    cv::Mat kernelSpectrum;
    cv::dft(kernel, kernelSpectrum, cv::DFT_COMPLEX_OUTPUT);
    cv::Mat product;
    cv::mulSpectrums(m_current.alphaf, kernelSpectrum, product, 0, false);
    cv::Mat response;
    cv::idft(product, response, cv::DFT_SCALE | cv::DFT_REAL_OUTPUT);
    if (response.empty()) {
        return result;
    }
    // 位置先验不直接乘到响应值上，而是在原始响应图的局部极大值中
    // 选择“预测先验 × 响应值”最大的一个。这样既能把背景干扰峰排除，
    // 又不会让先验把峰的位置和 PSR 拉偏。
    const bool priorUsable = !m_responsePrior.empty()
            && m_responsePrior.size() == response.size();
    cv::Point peakLocation(-1, -1);
    double maximum = 0.0;
    if (priorUsable) {
        double bestScore = -std::numeric_limits<double>::infinity();
        for (int y = 0; y < response.rows; ++y) {
            for (int x = 0; x < response.cols; ++x) {
                const float value = response.at<float>(y, x);
                if (!(value > 0.0f)) {
                    continue;
                }
                bool isLocalMaximum = true;
                for (int dy = -1; dy <= 1 && isLocalMaximum; ++dy) {
                    for (int dx = -1; dx <= 1; ++dx) {
                        if (dx == 0 && dy == 0) {
                            continue;
                        }
                        const int nx = (x + dx + response.cols)
                                % response.cols;
                        const int ny = (y + dy + response.rows)
                                % response.rows;
                        if (response.at<float>(ny, nx) > value) {
                            isLocalMaximum = false;
                            break;
                        }
                    }
                }
                if (!isLocalMaximum) {
                    continue;
                }
                const double score = static_cast<double>(value)
                        * m_responsePrior.at<float>(y, x);
                if (score > bestScore) {
                    bestScore = score;
                    peakLocation = cv::Point(x, y);
                    maximum = value;
                }
            }
        }
    }
    if (peakLocation.x < 0 || !std::isfinite(maximum)) {
        double minimum = 0.0;
        cv::minMaxLoc(response, &minimum, &maximum, nullptr, &peakLocation);
    }
    if (!std::isfinite(maximum)) {
        return result;
    }

    const float offsetX = subpixelOffset(response, peakLocation, 0);
    const float offsetY = subpixelOffset(response, peakLocation, 1);
    double cellX = static_cast<double>(peakLocation.x) + offsetX;
    double cellY = static_cast<double>(peakLocation.y) + offsetY;
    if (cellX > m_featureSize.width * 0.5) {
        cellX -= m_featureSize.width;
    }
    if (cellY > m_featureSize.height * 0.5) {
        cellY -= m_featureSize.height;
    }

    const double cell = m_config.cellSize;
    result.displacement = cv::Point2f(
                static_cast<float>(cellX * cell / m_filterScaleX),
                static_cast<float>(cellY * cell / m_filterScaleY));
    result.center = searchCenter + result.displacement;
    result.psr = psrAt(response, peakLocation);
    result.confidence = psrToConfidence(
                result.psr, m_config.psrConfidenceMid,
                m_config.psrConfidenceSlope);
    result.peakValue = static_cast<float>(maximum);
    result.filterScale = static_cast<float>(
                std::min(m_filterScaleX, m_filterScaleY));
    // 导出原始响应图，调用方可在任意候选位置采样 KCF 支持度，
    // 把 KCF 得分与模板匹配得分放进同一个总分。
    result.responseMap = response;
    result.responseCenter = searchCenter;
    result.responsePeak = static_cast<float>(maximum);
    result.cellSize = m_config.cellSize;
    result.responseScaleX = m_filterScaleX;
    result.responseScaleY = m_filterScaleY;

    // 长期模型只在检测峰处评估，用于确认同一位置仍有初始外观。
    if (result.psr >= static_cast<float>(m_config.minPsr)) {
        cv::Mat anchorKernel = gaussianCorrelation(
                    m_anchor.xf, m_anchor.energy, zf, zEnergy);
        if (!anchorKernel.empty()) {
            cv::Mat anchorSpectrum;
            cv::dft(anchorKernel, anchorSpectrum, cv::DFT_COMPLEX_OUTPUT);
            cv::Mat anchorProduct;
            cv::mulSpectrums(m_anchor.alphaf, anchorSpectrum,
                             anchorProduct, 0, false);
            cv::Mat anchorResponse;
            cv::idft(anchorProduct, anchorResponse,
                     cv::DFT_SCALE | cv::DFT_REAL_OUTPUT);
            if (!anchorResponse.empty()) {
                result.anchorPsr = psrAt(anchorResponse, peakLocation);
                result.anchorConfidence = psrToConfidence(
                            result.anchorPsr, m_config.psrConfidenceMid,
                            m_config.psrConfidenceSlope);
            }
        }
    }

    result.box = cv::Rect2f(
                result.center.x - m_targetSize.width * 0.5f,
                result.center.y - m_targetSize.height * 0.5f,
                m_targetSize.width, m_targetSize.height);
    result.valid = std::isfinite(result.center.x)
            && std::isfinite(result.center.y)
            && result.psr >= static_cast<float>(m_config.minPsr);
    return result;
}

bool KcfTracker::updateModel(const cv::Mat &gray,
                             const cv::Point2f &targetCenter)
{
    if (!isInitialized() || gray.empty()
            || !std::isfinite(targetCenter.x)
            || !std::isfinite(targetCenter.y)) {
        return false;
    }

    std::vector<cv::Mat> xf;
    float energy = 0.0f;
    if (!computeSpectrum(gray, targetCenter, xf, &energy)
            || energy <= 1.0e-9f) {
        return false;
    }

    Model fresh;
    if (!trainModel(xf, energy, &fresh)) {
        return false;
    }

    blendModel(&m_current, fresh, m_config.learningRate);
    blendModel(&m_anchor, fresh, m_config.anchorLearningRate);
    return true;
}
