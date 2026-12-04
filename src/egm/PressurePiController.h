#pragma once

namespace egm {

// 导纳式压力闭环参数（当前实现 P + I，kd 预留）。
//
// 导纳模型：把压力误差当作“广义力”，控制器先算出一个速度型增量
//   delta_h = kp * e + ki * ∫e dt   (每周期增量, mm)
// 再积分成累计高度 h_offset（沿工具法向的位移, mm）。
// 因此 kp 等效于 1/阻尼，ki 相当于额外的力积分项。
// 压力单位为传感器原始单位，输出单位为 mm。
struct PressurePiConfig {
    double setpoint = 0.0;            // 目标压力
    double kp = 0.0;                  // mm / 压力单位（导纳增益）
    double ki = 0.0;                  // mm / (压力单位 * s)
    double kd = 0.0;                  // 预留；当前只实现 PI
    double zMaxMm = 3.0;              // 累计高度限幅（沿法向）
    double dzMaxPerCycleMm = 0.1;     // 每周期最大增量（速度限幅）
    double filterAlpha = 1.0;         // 压力低通系数 (0,1]；1 = 不滤波
    double deadband = 0.0;            // 压力误差死区，小于该值视为 0
    double staleTimeoutMs = 300.0;    // 压力样本失效阈值
    double rampRateMmPerS = 5.0;      // 失效/关闭时回零速率
};

// 单个控制周期的输入快照。
struct PressurePiInput {
    double pressureMean = 0.0;        // 压力窗口均值
    bool sampleValid = false;         // window_ready && sensor_running
    double sampleAgeMs = 0.0;         // 距最近一次样本的时长
    bool correctionEnabled = false;   // 页签上的修正使能
};

// 纯逻辑导纳 PI 控制器：无 Qt / 无网络依赖，便于单元测试。
//
//   工具 +Z = 离开工件表面（抬刀）
//   pressureMean > setpoint（压力过大）-> 高度增量 > 0 -> 抬刀
//   pressureMean < setpoint（压力不足）-> 高度增量 < 0 -> 下压
class PressurePiController {
public:
    PressurePiController() = default;
    explicit PressurePiController(const PressurePiConfig& config);

    // 热更新参数：不重置积分与输出，避免整定过程中产生扰动。
    void setConfig(const PressurePiConfig& config);
    const PressurePiConfig& config() const;

    // 清零积分、滤波历史与输出（停机、回滚时使用）。
    void reset();

    // 执行一个控制周期，返回沿工具法向的累计高度修正 h_offset（mm）。
    double update(const PressurePiInput& input, double dtSeconds);

    double outputMm() const;
    double integralTerm() const;
    bool saturated() const;

private:
    double rampTowardZero(double dtSeconds);

    PressurePiConfig config_;
    double outputMm_ = 0.0;          // 累计高度 h_offset（沿工具法向）
    double integralTerm_ = 0.0;
    double prevPressure_ = 0.0;      // 低通滤波后的上一拍压力
    double lastRawPressure_ = 0.0;   // 微分项使用的上一拍压力
    bool hasPrevPressure_ = false;
    bool saturated_ = false;
};

}  // namespace egm
