// 测试用途：看门狗线程在 UI 心跳停顿时挂起 UI 线程并采集调用栈，输出 RT_STALL。
#pragma once

#include <cstdint>
#include <memory>

class QObject;

namespace Manual {
class UiStallSampler final {
public:
    explicit UiStallSampler(int thresholdMs = 1000);
    ~UiStallSampler();
    UiStallSampler(const UiStallSampler&) = delete;
    UiStallSampler& operator=(const UiStallSampler&) = delete;
    // 在 UI 线程周期调用；停止更新即视为卡顿。
    void MarkUiTick();
    // 传入 UI 线程 id；看门狗线程只在心跳超时后挂起并采样。
    void Start(unsigned long uiThreadId);
    void Stop();
    // 基准自身的长 I/O（截图、日志落盘）不计入 UI 卡顿。
    void SetPaused(bool isPaused);

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};

// 在 window 上安装 20 ms 心跳定时器并启动看门狗；返回的对象需存活到基准结束。
std::shared_ptr<UiStallSampler> BeginUiStallWatch(QObject* parent, int thresholdMs = 1000);
}
