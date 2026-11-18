#include "InputCallbackHandler.h"

#include <algorithm>
#include <utility>

InputCallbackHandler::InputCallbackHandler(
    Callback callback,
    std::vector<InteractionEventKind> eventKinds,
    std::vector<InteractionInternal::RouterEventKind> routerEventKinds)
    : m_callback(
        [callback = std::move(callback)](const InteractionEvent& event) {
            return InteractionDispatch{
                callback ? callback(event) : InteractionResult{},
                nullptr };
        })
    , m_eventKinds(std::move(eventKinds))
    , m_routerEventKinds(std::move(routerEventKinds))
{
}

InputCallbackHandler::InputCallbackHandler(
    RoutedCallback callback,
    std::vector<InteractionEventKind> eventKinds,
    std::vector<InteractionInternal::RouterEventKind> routerEventKinds)
    : m_callback(std::move(callback))
    , m_eventKinds(std::move(eventKinds))
    , m_routerEventKinds(std::move(routerEventKinds))
{
}

InteractionInternal::RouterInteractionResult InputCallbackHandler::Send(
    const InteractionInternal::RouterEvent& eve)
{
    return Route(eve).result;
}

InteractionDispatch InputCallbackHandler::Route(
    const InteractionInternal::RouterEvent& eve)
{
    if (!m_callback || !GetEventMatched(eve)) {
        return {};
    }

    return m_callback(eve.event);
}

bool InputCallbackHandler::GetEventMatched(
    const InteractionInternal::RouterEvent& event) const
{
    if (event.routerKind) {
        if (m_routerEventKinds.empty()) return m_eventKinds.empty();
        return std::find(m_routerEventKinds.begin(), m_routerEventKinds.end(),
            *event.routerKind) != m_routerEventKinds.end();
    }
    if (m_eventKinds.empty()) return true;
    return std::find(m_eventKinds.begin(), m_eventKinds.end(), event.event.eventKind)
        != m_eventKinds.end();
}
