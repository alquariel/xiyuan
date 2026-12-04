#include "egm/EgmPressureController.h"

#include <QThread>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace egm {

namespace {

// 把工具 +Z 轴由四元数（w,x,y,z）旋转到基坐标系，得到单位法向量。
// 退化（零四元数）时回退到 (0,0,1)，保证输出仍然有限。
void toolNormal(double w, double x, double y, double z, double* nx, double* ny, double* nz) {
    const double norm = std::sqrt(w * w + x * x + y * y + z * z);
    if (norm <= 1e-9) {
        *nx = 0.0;
        *ny = 0.0;
        *nz = 1.0;
        return;
    }
    w /= norm;
    x /= norm;
    y /= norm;
    z /= norm;
    // R * (0,0,1)
    *nx = 2.0 * (w * y + x * z);
    *ny = 2.0 * (y * z - w * x);
    *nz = 1.0 - 2.0 * (x * x + y * y);
}

}  // namespace

EgmPressureController::EgmPressureController(EgmPressureConfig config, QObject* parent)
    : QObject(parent),
      config_(std::move(config)),
      pressureSubscriber_(config_.ddsDomainId, config_.pressureTopic),
      monitorSubscriber_(config_.ddsDomainId, config_.robotMonitorTopic),
      server_(EgmUdpServerConfig{
          static_cast<quint16>(config_.udpPort),
          config_.controlPeriodMs,
          config_.correctionAgeMs,
          config_.receiveTimeoutMs,
          config_.zMaxMm}) {
    piConfig_.setpoint = config_.pressureSetpoint;
    piConfig_.kp = config_.kp;
    piConfig_.ki = config_.ki;
    piConfig_.kd = config_.kd;
    piConfig_.zMaxMm = config_.zMaxMm;
    piConfig_.dzMaxPerCycleMm = config_.dzMaxPerCycleMm;
    piConfig_.filterAlpha = config_.filterAlpha;
    piConfig_.deadband = config_.deadband;
    piConfig_.staleTimeoutMs = config_.staleTimeoutMs;
    piConfig_.rampRateMmPerS = config_.rampRateMmPerS;

    statusTimer_.setInterval(100);
    connect(&statusTimer_, &QTimer::timeout, this, &EgmPressureController::refreshStatus);
    statusTimer_.start();
}

EgmPressureController::~EgmPressureController() {
    statusTimer_.stop();
    stopWorkerNow();
}

bool EgmPressureController::isListening() const {
    return listening_;
}

bool EgmPressureController::isCorrectionEnabled() const {
    QMutexLocker locker(&paramMutex_);
    return correctionEnabled_;
}

bool EgmPressureController::startListening() {
    if (listening_) {
        return true;
    }

    {
        QMutexLocker locker(&paramMutex_);
        workerError_.clear();
    }

    if (!pressureSubscriber_.start()) {
        QMutexLocker locker(&paramMutex_);
        workerError_ = pressureSubscriber_.lastError();
        return false;
    }
    if (!monitorSubscriber_.start()) {
        const QString monitorError = monitorSubscriber_.lastError();
        pressureSubscriber_.stop();
        QMutexLocker locker(&paramMutex_);
        workerError_ = monitorError;
        return false;
    }

    pi_.reset();
    lastFrameAt_ = {};

    // UDP 收发与 PI 计算必须在专用线程内完成，不在 Qt 主线程
    // （主线程可能被 PLC 打印确认流程阻塞数秒）。
    launchServerThread();

    listening_ = true;
    stopping_ = false;
    refreshStatus();
    return true;
}

void EgmPressureController::launchServerThread() {
    serverThread_ = QThread::create([this]() {
        QString error;
        const bool ok = server_.run(
            [this](const EgmRobotFrame& frame, double dtSeconds) {
                return computeCorrection(frame, dtSeconds);
            },
            &error);
        if (!ok) {
            QMutexLocker locker(&paramMutex_);
            workerError_ = error;
        }
    });
    serverThread_->setObjectName("EgmUdpServer");
    serverThread_->start();
}

void EgmPressureController::stopListening() {
    if (!listening_ || stopping_) {
        return;
    }
    stopping_ = true;
    {
        QMutexLocker locker(&paramMutex_);
        correctionEnabled_ = false;
    }

    // 先让 PI 按 rampRate 平滑回零，再断开 UDP，避免控制器因 EGM 超时急停。
    const double rate = std::max(0.1, config_.rampRateMmPerS);
    const double rampMs = std::min(2000.0, config_.zMaxMm / rate * 1000.0) + 100.0;
    stopDeadline_ = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    QTimer::singleShot(static_cast<int>(rampMs), this, &EgmPressureController::tryFinishStop);
}

void EgmPressureController::tryFinishStop() {
    if (!stopping_) {
        return;
    }

    // 只要机器人还在发帧就不关闭 socket：先回零继续应答，等链路空闲
    // 1.5 s 后再真正退出，避免 RAPID 在 fine 停点/换段时收到 41830。
    const EgmUdpServerStatus server = server_.status();
    const bool robotIdle = !server.robotSeen || server.lastReceiveAgeMs >= 1500.0;
    if (robotIdle || std::chrono::steady_clock::now() >= stopDeadline_) {
        stopWorkerNow();
        return;
    }
    QTimer::singleShot(200, this, &EgmPressureController::tryFinishStop);
}

void EgmPressureController::setControlParameters(double setpoint, double kp, double ki,
                                                 double kd, double zMaxMm,
                                                 double dzMaxPerCycleMm) {
    QMutexLocker locker(&paramMutex_);
    piConfig_.setpoint = setpoint;
    piConfig_.kp = kp;
    piConfig_.ki = ki;
    piConfig_.kd = kd;
    piConfig_.zMaxMm = std::max(0.01, zMaxMm);
    piConfig_.dzMaxPerCycleMm = std::max(0.001, dzMaxPerCycleMm);
}

void EgmPressureController::setCorrectionEnabled(bool enabled) {
    QMutexLocker locker(&paramMutex_);
    correctionEnabled_ = enabled;
}

void EgmPressureController::requestZero() {
    QMutexLocker locker(&paramMutex_);
    zeroRequested_ = true;
    correctionEnabled_ = false;
}

EgmPressureController::Status EgmPressureController::status() const {
    Status result;
    result.listening = listening_ && !stopping_;

    const PressureSnapshot pressure = pressureSubscriber_.snapshot();
    const double pressureAgeMs = snapshotAgeMs(pressure.receivedAt);
    result.pressureMean = pressure.meanValue;
    result.pressureAgeMs = pressureAgeMs;
    result.ddsPressureOk = pressure.valid && pressure.windowReady && pressure.sensorRunning &&
                           pressureAgeMs <= config_.staleTimeoutMs;

    const RobotPoseSnapshot robot = monitorSubscriber_.snapshot();
    const double robotAgeMs = snapshotAgeMs(robot.receivedAt);
    result.ddsRobotOk = robot.valid && robotAgeMs <= config_.staleTimeoutMs;
    result.robotTcpZ = robot.z;

    const EgmUdpServerStatus server = server_.status();
    result.egmConnected = server.robotSeen && !server.linkTimeout;
    result.linkTimeout = server.linkTimeout;
    result.framesReceived = server.framesReceived;
    result.framesSent = server.framesSent;
    result.zCorrectionMm = server.lastSentZMm;

    {
        QMutexLocker locker(&paramMutex_);
        result.correctionEnabled = correctionEnabled_;
        result.lastError = workerError_;
    }

    if (result.lastError.isEmpty()) {
        if (!pressureSubscriber_.lastError().isEmpty()) {
            result.lastError = pressureSubscriber_.lastError();
        } else if (!monitorSubscriber_.lastError().isEmpty()) {
            result.lastError = monitorSubscriber_.lastError();
        }
    }
    return result;
}

void EgmPressureController::refreshStatus() {
    // 看门狗（监听常开）：若 UDP 工作线程因绑定失败等原因意外退出，
    // 每秒最多自动重启一次，下一次 RAPID 运行无需人工再点"开始监听"。
    if (listening_ && !stopping_) {
        const bool threadDead =
            serverThread_ == nullptr ||
            (!serverThread_->isRunning() && serverThread_->isFinished());
        if (threadDead) {
            const auto now = std::chrono::steady_clock::now();
            const bool canRetry =
                lastRestartAttempt_.time_since_epoch().count() == 0 ||
                std::chrono::duration<double>(now - lastRestartAttempt_).count() >= 1.0;
            if (canRetry) {
                lastRestartAttempt_ = now;
                if (serverThread_ != nullptr) {
                    serverThread_->wait(1000);
                    delete serverThread_;
                    serverThread_ = nullptr;
                }
                launchServerThread();
            }
        }
    }
    emit statusChanged(status());
}

void EgmPressureController::stopWorkerNow() {
    if (!listening_ && serverThread_ == nullptr) {
        return;
    }

    server_.requestStop();
    if (serverThread_ != nullptr) {
        serverThread_->wait(3000);
        delete serverThread_;
        serverThread_ = nullptr;
    }

    pressureSubscriber_.stop();
    monitorSubscriber_.stop();
    listening_ = false;
    stopping_ = false;
    emit statusChanged(status());
}

PathCorrection EgmPressureController::computeCorrection(const EgmRobotFrame& frame,
                                                        double dtSeconds) {
    const auto now = std::chrono::steady_clock::now();
    if (lastFrameAt_.time_since_epoch().count() != 0) {
        const double gapMs =
            std::chrono::duration<double, std::milli>(now - lastFrameAt_).count();
        // 链路中断后恢复：清空积分与上次输出，避免用旧压力状态继续压。
        if (gapMs > static_cast<double>(config_.receiveTimeoutMs)) {
            pi_.reset();
        }
    }
    lastFrameAt_ = now;

    PressurePiConfig piConfig;
    bool enabled = false;
    bool zero = false;
    {
        QMutexLocker locker(&paramMutex_);
        piConfig = piConfig_;
        enabled = correctionEnabled_;
        zero = zeroRequested_;
        zeroRequested_ = false;
    }

    // 仅调试：手动 z_corr 覆盖（RobotStudio 虚拟控制器开环验证）。
    // 只有页签上"启用修正"后才会生效，且仍受 zMax 限幅与每周期变化量限制。
    if (enabled && config_.manualZCorrMm != 0.0) {
        const double target = std::clamp(config_.manualZCorrMm, -config_.zMaxMm, config_.zMaxMm);
        const double step = std::max(0.001, config_.dzMaxPerCycleMm);
        manualOutputMm_ = (manualOutputMm_ < target)
                              ? std::min(target, manualOutputMm_ + step)
                              : std::max(target, manualOutputMm_ - step);
        return PathCorrection{0.0, 0.0, manualOutputMm_};
    }
    manualOutputMm_ = 0.0;

    pi_.setConfig(piConfig);
    if (zero) {
        pi_.reset();
    }

    const PressureSnapshot pressure = pressureSubscriber_.snapshot();
    PressurePiInput input;
    input.pressureMean = pressure.meanValue;
    input.sampleValid = pressure.valid && pressure.windowReady && pressure.sensorRunning;
    input.sampleAgeMs = snapshotAgeMs(pressure.receivedAt, now);
    input.correctionEnabled = enabled;

    // 导纳 PI：压力误差 -> 沿工具法向的累计高度修正 h_offset（mm）。
    const double heightMm = pi_.update(input, dtSeconds);

    // 把标量高度修正投影到基坐标系下的工具法向方向。
    double nx = 0.0;
    double ny = 0.0;
    double nz = 1.0;
    if (frame.feedbackValid) {
        toolNormal(frame.fbQ1, frame.fbQ2, frame.fbQ3, frame.fbQ4, &nx, &ny, &nz);
    }
    return PathCorrection{heightMm * nx, heightMm * ny, heightMm * nz};
}

}  // namespace egm
