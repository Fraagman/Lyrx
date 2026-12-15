#include "app/UiDispatcher.hpp"

#include <windows.h>

namespace lyrx::app {

void UiDispatcher::BindWindow(core::NativeWindowHandle hwnd) {
    std::scoped_lock lock(mutex_);
    hwnd_ = hwnd;
}

bool UiDispatcher::PostUiTask(std::function<void()> task) {
    if (!task) {
        return false;
    }

    HWND target = nullptr;
    {
        std::scoped_lock lock(mutex_);
        queue_.push_back(std::move(task));
        target = reinterpret_cast<HWND>(hwnd_);
    }

    if (target == nullptr) {
        return false;
    }
    return PostMessageW(target, kDispatchMessageId, 0, 0) != FALSE;
}

void UiDispatcher::DrainTasks() {
    std::deque<std::function<void()>> local;
    {
        std::scoped_lock lock(mutex_);
        local.swap(queue_);
    }
    for (auto& fn : local) {
        if (fn) {
            fn();
        }
    }
}

} // namespace lyrx::app
