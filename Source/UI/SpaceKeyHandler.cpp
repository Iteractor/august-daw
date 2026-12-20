#include "SpaceKeyHandler.h"

namespace august::ui
{

namespace
{
std::function<bool()>& HandlerSlot()
{
    static std::function<bool()> handler;
    return handler;
}
} // namespace

void SetSpacePlaybackStopHandler (std::function<bool()> handler)
{
    HandlerSlot() = std::move (handler);
}

bool TryConsumeSpaceForPlaybackStop()
{
    auto& h = HandlerSlot();
    return h && h();
}

} // namespace august::ui
