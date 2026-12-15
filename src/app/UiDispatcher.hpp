#pragma once

#include "core/Interfaces.hpp"

#include <deque>
#include <functional>
#include <mutex>

namespace lyrx::app {

class UiDispatcher final : public core::IAppDispatcher {
public:
    static constexpr unsigned int kDispatchMessageId = 0x8001; // WM_APP + 1

    void BindWindow(core::NativeWindowHandle hwnd);
    bool PostUiTask(std::function<void()> task) override;
    void DrainTasks();

private:
    std::mutex mutex_;
    core::NativeWindowHandle hwnd_ = 0;
    std::deque<std::function<void()>> queue_;
};

} // namespace lyrx::app
