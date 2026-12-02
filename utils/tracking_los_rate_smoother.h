#ifndef TRACKING_LOS_RATE_SMOOTHER_H
#define TRACKING_LOS_RATE_SMOOTHER_H

#include <algorithm>
#include <cmath>

// 基于视线角速度的单轴跟踪整形器。
//
// 与 tracking_target_smoother.h 的区别：
// 后者输入“转台反馈角 + 导引头框架偏差角”，零偏差表示目标已经对准，转台应
// 停在当前位置。本整形器面向没有框架方位角/俯仰角输出的图像头或激光头，只
// 输入视线角速度。视线角速度是“目标视线角速度 - 转台角速度”的残差：
//
//     rateCmd     += predictGain * filteredLosRate   每周期累计一次
//     positionCmd += rateCmd * dt                    积分成预测角度
//
// 残差为 0 只说明转台角速度已经与目标一致，并不表示转台应该停转；内部必须
// 保持当前角速度继续推进角度。若残差连续为正，说明内部角速度小于目标真实
// 角速度，应继续累加；残差为负则反过来减小内部角速度，直到导引头反馈的
// 视线角速度归零。
//
// 例：连续几帧视线角速度都是 0.002°/s，当前内部角速度为 0.004°/s，则下一
// 周期按 0.006°/s 更新角度。predictGain = 1 时，内部角速度每一步都加上完整
// 残差，这本身就是对目标真实角速度的预测；若伺服响应较慢，可先把 predictGain
// 降低到 0.5~0.8 以增加阻尼，避免残差反向时来回振荡。
//
// 与角度整形器相同的设计取舍：
// 1. 视线角速度先做低通，快速变化时切换到快速时间常数；大跳变或越过零点时
//    立即释放旧滤波状态，避免旧方向继续推动转台造成过冲。
// 2. 内部角速度受最大角速度和最大角加速度约束，不会因单帧坏数据跳变。
// 3. 预测位置按 maxLeadDeg 限制相对转台反馈的超前量，转台卡死、指令被拒或
//    反馈长时间不更新时，内部位置不会无限积分。
// 4. 非有限值或无效时间间隔只保持上一状态，不推进角度。
// 5. 跟踪良好时视线角速度会在零点附近来回抖动。小信号增益衰减按幅值平方
//    降低小残差的积分增益，零均值抖动不会被完整累加，持续小偏差仍会慢慢
//    积分掉；可选的同号确认再进一步抑制方向反复。
//
// 使用注意：
// 1. 输入必须是转台轴向的角速度。外框/中框的符号以及内框滚转坐标变换由调用
//    方完成，与 tracking_target_smoother.h 的分工一致。
// 2. 目标丢失时导引头可能仍回传 0°/s，本整形器会把“残差为 0”理解为“已跟
//    上”，继续以当前角速度积分。因此调用方必须用链路/跟踪状态看门狗，在丢
//    失时调用 reset() 或停止发送跟踪指令。
// 3. 实测（50 Hz 导引头数据、一阶位置伺服 40 ms、测量延迟 1 帧）：
//    maxRateAccelerationDegPerSec2 = 10 时大机动数据有 14%~28% 帧被加速度
//    限幅，俯仰残差几乎不下降；提高到 60 后残差 RMS 从 0.405/0.235 降到
//    0.174/0.130°/s（predictGain = 1.0 时）。总延迟增加到 2 帧时
//    predictGain = 1 会形成持续振荡，此时应把增益降到 0.7 以下，或优先
//    压缩测量/发送延迟。
// 4. 恒定目标 + 记录噪声的重放（目标 0.5°/s，噪声为实测零均值抖动）：
//    rateSmallSignalDegPerSec = 0.1 使内部角速度标准差从 0.0158/0.0300
//    降到 0.0023/0.0251°/s，动态机动残差只增加约 2%~3%。
class TrackingLosRateSmoother
{
public:
    struct Config {
        // 固定数据接收间隔，updateFixed() 使用；主接口 update() 直接收 dt。
        double intervalSec = 0.02;

        // 视线角速度低通。0 表示关闭滤波，直接使用原始测量。
        double rateFilterTimeConstantSec = 0.04;
        double rateFilterFastTimeConstantSec = 0.02;
        double rateFilterFastSlewThresholdDegPerSec = 0.05;
        double rateFilterFastResetDeltaDegPerSec = 0.5;
        double rateFilterSignResetMinDegPerSec = 0.006;
        bool rateFilterResetOnSignChange = true;

        // 视线角速度死区。残差进入死区时保持内部角速度，不再累加。
        // 0 表示不使用死区。应小于传感器的角速度分辨率，否则慢速目标
        // 的第一格测量会被当成零而永远不跟踪。
        double rateDeadbandDegPerSec = 0.0;
        double rateDeadbandReleaseDegPerSec = 0.0;

        // 每周期把 predictGain * 视线角速度累加到内部角速度。
        // 1.0 对应“0.002 -> 0.004 -> 0.006”的预测方式。
        double predictGain = 0.7;

        // 同号确认：视线角速度方向连续保持 rateConfirmFrames 帧后才修正内部
        // 角速度。跟踪良好时测量值会在 0 附近“几帧正、几帧负、几帧 0”地
        // 抖动，逐帧累加会让内部角速度随机游走。1 表示关闭；需要额外抑制
        // 方向反复时再设为 3~5。默认依靠下方的小信号增益衰减。
        int rateConfirmFrames = 1;
        // 幅值超过该门限的残差不等待确认，立即修正，保证大机动响应。
        // 0 表示不使用旁路。
        double rateConfirmBypassDegPerSec = 0.1;

        // 小信号增益衰减：|残差| 小于该值时，修正量按 (|r| / 门限)^2 衰减。
        // 用来抑制零点附近的零均值抖动。与死区不同，它没有完全不修正的
        // 盲区：持续的小偏差仍会以较低速度积分，不会永久保留收敛超调。
        // 建议取导引头角速度噪声/量化台阶的 2~3 倍；本批 50 Hz 图像数据
        // 取 0.1°/s 可将内部角速度抖动降低约 85%。0 表示关闭。
        double rateSmallSignalDegPerSec = 0.1;

        double maxRateDegPerSec = 14.0;
        // 内部角速度是目标角速度的估计值，需要足够带宽跟随目标机动。
        // 实测机动数据的视线角速度变化率可达 50°/s² 以上；10°/s² 会把
        // 估计值的变化压得过慢，导致残差降不下来。该上限约束的是估计值，
        // 不是转台机械加速度，最终下发角度仍受 maxRateDegPerSec 限制。
        double maxRateAccelerationDegPerSec2 = 60.0;

        // 预测位置相对当前转台反馈允许的最大超前量，0 表示不限制。
        double maxLeadDeg = 5.0;
    };

    struct StepResult {
        double positionDeg = 0.0;             // 本周期预测出的绝对目标角
        double rateDegPerSec = 0.0;           // 内部使用的角速度
        double filteredLosRateDegPerSec = 0.0; // 滤波后的视线角速度
        bool adapting = false;                // 本帧是否用非零残差修正了角速度
        bool rateHeld = false;                // 视线角速度在死区内，保持角速度
        bool confirming = false;              // 同号确认未通过，本帧保持角速度
    };

    TrackingLosRateSmoother()
    {
        setConfig(Config());
    }

    explicit TrackingLosRateSmoother(const Config &config)
    {
        setConfig(config);
    }

    void setConfig(const Config &config)
    {
        m_config = config;
        if (!std::isfinite(m_config.intervalSec) || m_config.intervalSec <= 0.0)
            m_config.intervalSec = 0.02;
        if (!std::isfinite(m_config.rateFilterTimeConstantSec)
                || m_config.rateFilterTimeConstantSec < 0.0) {
            m_config.rateFilterTimeConstantSec = 0.04;
        }
        if (!std::isfinite(m_config.rateFilterFastTimeConstantSec)
                || m_config.rateFilterFastTimeConstantSec < 0.0) {
            m_config.rateFilterFastTimeConstantSec = 0.02;
        }
        if (m_config.rateFilterTimeConstantSec > 0.0) {
            m_config.rateFilterFastTimeConstantSec = std::min(
                        m_config.rateFilterFastTimeConstantSec,
                        m_config.rateFilterTimeConstantSec);
        }
        if (!std::isfinite(m_config.rateFilterFastSlewThresholdDegPerSec)
                || m_config.rateFilterFastSlewThresholdDegPerSec < 0.0) {
            m_config.rateFilterFastSlewThresholdDegPerSec = 0.05;
        }
        if (!std::isfinite(m_config.rateFilterFastResetDeltaDegPerSec)
                || m_config.rateFilterFastResetDeltaDegPerSec < 0.0) {
            m_config.rateFilterFastResetDeltaDegPerSec = 0.5;
        }
        if (!std::isfinite(m_config.rateFilterSignResetMinDegPerSec)
                || m_config.rateFilterSignResetMinDegPerSec < 0.0) {
            m_config.rateFilterSignResetMinDegPerSec = 0.006;
        }
        if (!std::isfinite(m_config.rateDeadbandDegPerSec)
                || m_config.rateDeadbandDegPerSec < 0.0) {
            m_config.rateDeadbandDegPerSec = 0.0;
        }
        if (!std::isfinite(m_config.rateDeadbandReleaseDegPerSec)
                || m_config.rateDeadbandReleaseDegPerSec < 0.0) {
            m_config.rateDeadbandReleaseDegPerSec = 0.0;
        }
        m_config.rateDeadbandReleaseDegPerSec = std::max(
                    m_config.rateDeadbandDegPerSec,
                    m_config.rateDeadbandReleaseDegPerSec);
        if (!std::isfinite(m_config.predictGain) || m_config.predictGain <= 0.0)
            m_config.predictGain = 0.7;
        if (m_config.rateConfirmFrames < 1)
            m_config.rateConfirmFrames = 1;
        if (m_config.rateConfirmFrames > 50)
            m_config.rateConfirmFrames = 50;
        if (!std::isfinite(m_config.rateConfirmBypassDegPerSec)
                || m_config.rateConfirmBypassDegPerSec < 0.0) {
            m_config.rateConfirmBypassDegPerSec = 0.1;
        }
        if (!std::isfinite(m_config.rateSmallSignalDegPerSec)
                || m_config.rateSmallSignalDegPerSec < 0.0) {
            m_config.rateSmallSignalDegPerSec = 0.1;
        }
        if (!std::isfinite(m_config.maxRateDegPerSec)
                || m_config.maxRateDegPerSec <= 0.0) {
            m_config.maxRateDegPerSec = 14.0;
        }
        if (!std::isfinite(m_config.maxRateAccelerationDegPerSec2)
                || m_config.maxRateAccelerationDegPerSec2 <= 0.0) {
            m_config.maxRateAccelerationDegPerSec2 = 60.0;
        }
        if (!std::isfinite(m_config.maxLeadDeg) || m_config.maxLeadDeg < 0.0)
            m_config.maxLeadDeg = 5.0;
    }

    const Config &config() const
    {
        return m_config;
    }

    bool initialized() const
    {
        return m_initialized;
    }

    bool adapting() const
    {
        return m_adapting;
    }

    bool rateHeld() const
    {
        return m_rateHeld;
    }

    bool confirming() const
    {
        return m_confirming;
    }

    double positionDeg() const
    {
        return m_positionDeg;
    }

    double rateDegPerSec() const
    {
        return m_rateDegPerSec;
    }

    // 进入跟踪时必须以当前转台反馈角复位。initialRate 通常取 0；
    // 若调用方已知转台当前角速度，可以直接作为预测起点。
    void reset(double feedbackDeg, double initialRateDegPerSec = 0.0)
    {
        if (std::isfinite(feedbackDeg)) {
            m_positionDeg = feedbackDeg;
            m_initialized = true;
        } else {
            m_positionDeg = 0.0;
            m_initialized = false;
        }
        m_rateDegPerSec = std::isfinite(initialRateDegPerSec)
                ? initialRateDegPerSec : 0.0;
        m_rateDegPerSec = std::max(
                    -m_config.maxRateDegPerSec,
                    std::min(m_config.maxRateDegPerSec, m_rateDegPerSec));
        m_adapting = false;
        m_rateHeld = false;
        m_confirming = false;
        m_sameSignFrames = 0;
        m_lastRateSign = 0;
        m_filterInitialized = false;
        m_filteredLosRateDegPerSec = 0.0;
    }

    // 固定间隔版本：按配置的 intervalSec 推进。采样确实固定为 20 ms 时使用。
    StepResult updateFixed(double feedbackDeg, double losRateDegPerSec)
    {
        return update(feedbackDeg, losRateDegPerSec, m_config.intervalSec);
    }

    // feedbackDeg：转台当前反馈角，用于初始化并限制预测超前量。
    // losRateDegPerSec：本帧视线角速度（已完成符号与滚转坐标变换）。
    // dtSec：距上一次 update 的时间间隔。调用方应像现有 20 ms 链路一样，
    // 把实际间隔限制在 5~100 ms，避免串口线程卡顿后一次推进过大。
    StepResult update(double feedbackDeg,
                      double losRateDegPerSec,
                      double dtSec)
    {
        if (!std::isfinite(feedbackDeg))
            return currentResult();
        if (!m_initialized)
            reset(feedbackDeg);

        // 单帧异常数据不应破坏已经建立的角度和角速度状态。
        if (!std::isfinite(losRateDegPerSec)
                || !std::isfinite(dtSec) || dtSec <= 0.0) {
            return currentResult();
        }

        const double filteredRate = filterLosRate(losRateDegPerSec, dtSec);

        // 死区只暂停“角速度修正”，预测位置仍按当前角速度继续推进：
        // 目标与转台速度一致时，残差本来就应该接近 0。
        bool adapt = true;
        if (m_config.rateDeadbandDegPerSec > 0.0) {
            const double absRate = std::abs(filteredRate);
            if (m_rateHeld) {
                if (absRate < m_config.rateDeadbandReleaseDegPerSec) {
                    adapt = false;
                } else {
                    m_rateHeld = false;
                }
            } else if (absRate <= m_config.rateDeadbandDegPerSec) {
                m_rateHeld = true;
                adapt = false;
            }
        } else {
            m_rateHeld = false;
        }
        if (m_rateHeld) {
            m_sameSignFrames = 0;
            m_lastRateSign = 0;
        }

        // 同号确认：跟踪良好时测量值会在 0 附近几帧正、几帧负地抖动，
        // 逐帧累加会让内部角速度随机游走。方向连续保持若干帧才修正；
        // 幅值超过旁路门限的大残差不受确认限制。
        m_confirming = false;
        if (adapt && m_config.rateConfirmFrames > 1) {
            const int sign = filteredRate > 0.0 ? 1
                    : (filteredRate < 0.0 ? -1 : 0);
            if (sign == 0) {
                m_sameSignFrames = 0;
                m_lastRateSign = 0;
                adapt = false;
            } else {
                if (sign == m_lastRateSign)
                    ++m_sameSignFrames;
                else {
                    m_lastRateSign = sign;
                    m_sameSignFrames = 1;
                }
                const bool bypass =
                        m_config.rateConfirmBypassDegPerSec > 0.0
                        && std::abs(filteredRate)
                           >= m_config.rateConfirmBypassDegPerSec;
                if (!bypass
                        && m_sameSignFrames < m_config.rateConfirmFrames) {
                    adapt = false;
                    m_confirming = true;
                }
            }
        } else if (m_config.rateConfirmFrames <= 1) {
            m_sameSignFrames = 0;
            m_lastRateSign = 0;
        }

        m_adapting = adapt && filteredRate != 0.0;
        if (adapt) {
            // 小信号时降低积分增益：零点附近的零均值抖动不会被完整累加，
            // 但持续的小偏差仍会慢慢修正，不会形成硬死区盲区。
            double rateForAdaptation = filteredRate;
            if (m_config.rateSmallSignalDegPerSec > 0.0) {
                const double ratio = std::abs(filteredRate)
                        / m_config.rateSmallSignalDegPerSec;
                const double scale = std::min(1.0, ratio * ratio);
                rateForAdaptation *= scale;
            }
            // 残差为正说明内部角速度还不够，继续累加；残差为负说明已经超前，
            // 反向减小角速度。累加速度受加速度上限约束。
            const double rateChange =
                    m_config.predictGain * rateForAdaptation;
            const double maxRateStep =
                    m_config.maxRateAccelerationDegPerSec2 * dtSec;
            m_rateDegPerSec += std::max(
                        -maxRateStep,
                        std::min(maxRateStep, rateChange));
            m_rateDegPerSec = std::max(
                        -m_config.maxRateDegPerSec,
                        std::min(m_config.maxRateDegPerSec,
                                 m_rateDegPerSec));
        }

        // 角速度乘间隔得到本周期角度步进，累积成下一时刻的预测角。
        m_positionDeg += m_rateDegPerSec * dtSec;

        // 转台卡死、指令被拒或反馈长时间不更新时，限制预测角相对反馈的超前，
        // 防止内部位置无限积分。正常跟踪时超前量只有一两个伺服周期。
        if (m_config.maxLeadDeg > 0.0) {
            const double lead = m_positionDeg - feedbackDeg;
            if (lead > m_config.maxLeadDeg)
                m_positionDeg = feedbackDeg + m_config.maxLeadDeg;
            else if (lead < -m_config.maxLeadDeg)
                m_positionDeg = feedbackDeg - m_config.maxLeadDeg;
        }

        if (!std::isfinite(m_positionDeg)
                || !std::isfinite(m_rateDegPerSec)) {
            reset(feedbackDeg);
            return currentResult();
        }

        return currentResult();
    }

private:
    double filterLosRate(double losRateDegPerSec, double dtSec)
    {
        if (m_config.rateFilterTimeConstantSec <= 0.0) {
            m_filteredLosRateDegPerSec = losRateDegPerSec;
            m_filterInitialized = true;
            return m_filteredLosRateDegPerSec;
        }

        if (!m_filterInitialized) {
            m_filteredLosRateDegPerSec = losRateDegPerSec;
            m_filterInitialized = true;
        } else if (std::abs(losRateDegPerSec)
                   + m_config.rateFilterFastResetDeltaDegPerSec
                   < std::abs(m_filteredLosRateDegPerSec)) {
            // 大角速度突然回落到零附近时必须快速释放旧滤波状态，否则旧的
            // 正向/反向角速度会继续把转台推过目标，造成明显过冲。
            m_filteredLosRateDegPerSec = losRateDegPerSec;
        } else if (m_config.rateFilterResetOnSignChange
                   && losRateDegPerSec * m_filteredLosRateDegPerSec < 0.0
                   && std::max(std::abs(losRateDegPerSec),
                               std::abs(m_filteredLosRateDegPerSec))
                       > m_config.rateFilterSignResetMinDegPerSec) {
            // 残差越过零点说明转台角速度已经追上目标。立即释放旧方向，
            // 只有超过门限的反号才绕过低通，避免量化噪声反复触发。
            m_filteredLosRateDegPerSec = losRateDegPerSec;
        } else {
            const double innovation = std::abs(
                        losRateDegPerSec - m_filteredLosRateDegPerSec);
            const double timeConstant =
                    innovation > m_config.rateFilterFastSlewThresholdDegPerSec
                    ? m_config.rateFilterFastTimeConstantSec
                    : m_config.rateFilterTimeConstantSec;
            const double alpha = timeConstant > 0.0
                    ? 1.0 - std::exp(-dtSec / timeConstant)
                    : 1.0;
            m_filteredLosRateDegPerSec +=
                    alpha * (losRateDegPerSec - m_filteredLosRateDegPerSec);
        }
        return m_filteredLosRateDegPerSec;
    }

    StepResult currentResult() const
    {
        StepResult result;
        result.positionDeg = m_positionDeg;
        result.rateDegPerSec = m_rateDegPerSec;
        result.filteredLosRateDegPerSec = m_filteredLosRateDegPerSec;
        result.adapting = m_adapting;
        result.rateHeld = m_rateHeld;
        result.confirming = m_confirming;
        return result;
    }

    Config m_config;
    bool m_initialized = false;
    bool m_adapting = false;
    bool m_rateHeld = false;
    bool m_confirming = false;
    bool m_filterInitialized = false;
    int m_sameSignFrames = 0;
    int m_lastRateSign = 0;
    double m_filteredLosRateDegPerSec = 0.0;
    double m_positionDeg = 0.0;
    double m_rateDegPerSec = 0.0;
};

#endif // TRACKING_LOS_RATE_SMOOTHER_H
