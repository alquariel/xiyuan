#include "egm/PressurePiController.h"

#include <algorithm>
#include <cmath>

namespace egm {

namespace {
double clampValue(double value, double low, double high) {
    return std::max(low, std::min(high, value));
}
}  // namespace

PressurePiController::PressurePiController(const PressurePiConfig& config) : config_(config) {}

void PressurePiController::setConfig(const PressurePiConfig& config) {
    config_ = config;
    // 不重置 integralTerm_ / outputMm_：整定过程中保持连续。
}

const PressurePiConfig& PressurePiController::config() const {
    return config_;
}

void PressurePiController::reset() {
    outputMm_ = 0.0;
    integralTerm_ = 0.0;
    prevPressure_ = 0.0;
    lastRawPressure_ = 0.0;
    hasPrevPressure_ = false;
    saturated_ = false;
}

double PressurePiController::update(const PressurePiInput& input, double dtSeconds) {
    if (dtSeconds <= 0.0) {
        return outputMm_;
    }

    const bool sampleFresh =
        input.sampleValid && input.sampleAgeMs <= config_.staleTimeoutMs;

    // 未使能、样本无效或超时：按 rampRate 平滑回零，并清掉积分，避免恢复时突然发力。
    if (!input.correctionEnabled || !sampleFresh) {
        integralTerm_ = 0.0;
        hasPrevPressure_ = false;
        saturated_ = false;
        outputMm_ = rampTowardZero(dtSeconds);
        return outputMm_;
    }

    // 压力低通：alpha 越小越平滑；alpha = 1 表示不滤波；非法值按不滤波处理。
    const bool hadPrev = hasPrevPressure_;
    double alpha = config_.filterAlpha;
    if (!(alpha > 0.0 && alpha <= 1.0)) {
        alpha = 1.0;
    }
    if (!hasPrevPressure_) {
        prevPressure_ = input.pressureMean;
        hasPrevPressure_ = true;
    } else {
        prevPressure_ = alpha * input.pressureMean + (1.0 - alpha) * prevPressure_;
    }
    const double pressure = prevPressure_;

    // 压力误差（死区内视为 0）。
    double error = pressure - config_.setpoint;
    if (std::abs(error) < config_.deadband) {
        error = 0.0;
    }

    // 微分阻尼项：对测量值求导，首帧为 0，避免启用瞬间尖峰。
    double derivative = 0.0;
    if (config_.kd > 0.0 && hadPrev) {
        derivative = clampValue(config_.kd * (pressure - lastRawPressure_) / dtSeconds,
                                -config_.zMaxMm, config_.zMaxMm);
    }
    lastRawPressure_ = pressure;

    // 积分项试算（夹在 ±zMax 内，防止 windup）。
    // 积分项试算：积分项 + 积分项系数 * 误差 * 时间间隔。
    const double integralNext = clampValue(
        integralTerm_ + config_.ki * error * dtSeconds,
        -config_.zMaxMm,
        config_.zMaxMm);

    // 导纳式速度增量：本周期沿法向的位移增量，再按 dzMax 限速。
    // 导纳式速度增量：比例项 * 误差 + 微分项 * 误差导数 + 积分项。
    double delta = config_.kp * error + derivative + integralNext;
    delta = clampValue(delta, -config_.dzMaxPerCycleMm, config_.dzMaxPerCycleMm);

    // 积分成累计高度，并按 zMax 限幅。
    const double heightNext = clampValue(outputMm_ + delta, -config_.zMaxMm, config_.zMaxMm);

    // 已达上限且误差方向继续加剧饱和 -> 冻结积分（anti-windup）。
    const bool saturatedPositive = heightNext >= config_.zMaxMm && error > 0.0;
    const bool saturatedNegative = heightNext <= -config_.zMaxMm && error < 0.0;
    if (!saturatedPositive && !saturatedNegative) {
        integralTerm_ = integralNext;
    }

    outputMm_ = heightNext;
    saturated_ = std::abs(outputMm_) >= config_.zMaxMm - 1e-12;
    return outputMm_;
}

double PressurePiController::rampTowardZero(double dtSeconds) {
    const double step = config_.rampRateMmPerS * dtSeconds;
    if (outputMm_ > 0.0) {
        return std::max(0.0, outputMm_ - step);
    }
    if (outputMm_ < 0.0) {
        return std::min(0.0, outputMm_ + step);
    }
    return 0.0;
}

double PressurePiController::outputMm() const {
    return outputMm_;
}

double PressurePiController::integralTerm() const {
    return integralTerm_;
}

bool PressurePiController::saturated() const {
    return saturated_;
}

}  // namespace egm
