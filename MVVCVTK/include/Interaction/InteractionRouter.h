#pragma once
#include <cstddef>
#include <memory>
#include <vector>
#include "IInteractionHandler.h"

// ─────────────────────────────────────────────────────────────────────
// RouterDispatchMode — Dispatch 策略
//
//   FirstMatch : 找到第一个 isHandled=true 的 Handler 后立即停止（默认）
//                适用于：鼠标点击、移动、滚轮等互斥性事件
//
//   Broadcast  : 所有 Handler 均执行，忽略 isHandled 标志
//                适用于：TimerEvent（心跳更新 + 渲染 + 其他逻辑均需触发）
// ─────────────────────────────────────────────────────────────────────
enum class RouterDispatchMode
{
    FirstMatch,
    Broadcast
};

// ─────────────────────────────────────────────────────────────────────
// InteractionRouter — 将 InteractionEvent 分发给已注册的 Handler 列表
//
// 用法：
//   router.AttachHandler(std::make_unique<TimeUpdateHandler>(...));
//   router.AttachHandler(std::make_unique<Viewer2DHandler>(...));
//   ...
//   InteractionResult r = router.Dispatch(eve, RouterDispatchMode::FirstMatch);
//   if (r.isPropagationStopped) callback->SetAbortFlag(1);
// ─────────────────────────────────────────────────────────────────────
class InteractionRouter
{
public:
    // 挂接一个 Handler（按挂接顺序分发，先挂接的优先级高）
    bool AttachHandler(std::unique_ptr<IInteractionHandler> handler);

    // 清空所有 Handler（通常在重新 BuildRouter 时调用）
    bool ClearHandlers();

    // 取消当前精确 capture generation；不匹配时成功 no-op。
    InteractionResult CancelCapture(
        const InteractionCaptureKey& key,
        const InteractionInternal::RouterEvent& eve);
    InteractionResult CancelCapture(
        const InteractionCaptureKey& key,
        const InteractionEvent& eve)
    {
        return CancelCapture(key, InteractionInternal::RouterEvent{eve, std::nullopt});
    }

    // 先收口 active capture，再对其余 Handler 广播 Cancel。
    bool GetHasCapture() const noexcept { return m_capture&&m_capture->GetIsActive(); }
    InteractionResult CancelCurrentCapture(const InteractionInternal::RouterEvent& event);
    InteractionResult CancelCurrentCapture(const InteractionEvent& event)
    {
        return CancelCurrentCapture(InteractionInternal::RouterEvent{event, std::nullopt});
    }
    InteractionResult SendCancel(const InteractionInternal::RouterEvent& eve);
    InteractionResult SendCancel(const InteractionEvent& eve)
    {
        return SendCancel(InteractionInternal::RouterEvent{eve, std::nullopt});
    }

    bool GetIsIdle() const noexcept
    {
        return (!m_capture||!m_capture->GetIsActive()) && m_dispatchDepth == 0;
    }

    // 分发事件
    // - FirstMatch：第一个 isHandled=true 后停止，返回其结果（传播停止状态聚合）
    // - Broadcast ：所有 Handler 均执行，传播停止状态取 OR 聚合
    InteractionResult Dispatch(const InteractionInternal::RouterEvent& eve,
        RouterDispatchMode mode = RouterDispatchMode::FirstMatch);
    InteractionResult Dispatch(const InteractionEvent& eve,
        RouterDispatchMode mode = RouterDispatchMode::FirstMatch)
    {
        return Dispatch(InteractionInternal::RouterEvent{eve, std::nullopt}, mode);
    }

private:
    // Router 独占 Handler，vector 顺序即 FirstMatch 优先级；ClearHandlers/析构会销毁全部实例。
    std::vector<std::unique_ptr<IInteractionHandler>> m_handlers;
    // Router 是每个 Context 的唯一 capture owner。
    std::unique_ptr<IInteractionCapture> m_capture;
    // 仅用于 full Cancel 跳过已由 continuation 成功取消的父 Handler。
    IInteractionHandler* m_captureHandler = nullptr;
    std::size_t m_dispatchDepth = 0;
};
