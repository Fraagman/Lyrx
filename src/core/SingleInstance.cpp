#include "core/SingleInstance.hpp"

#include <windows.h>

#include <string>

namespace lyrx::core {

struct SingleInstance::Impl {
    std::wstring mutexName;
    HANDLE mutexHandle = nullptr;
    bool isPrimary = false;

    ~Impl() {
        if (mutexHandle != nullptr) {
            CloseHandle(mutexHandle);
            mutexHandle = nullptr;
        }
    }
};

SingleInstance::SingleInstance(std::wstring_view mutexName)
    : impl_(std::make_unique<Impl>()) {
    impl_->mutexName = std::wstring(mutexName);
}

SingleInstance::~SingleInstance() = default;
SingleInstance::SingleInstance(SingleInstance&&) noexcept = default;
SingleInstance& SingleInstance::operator=(SingleInstance&&) noexcept = default;

bool SingleInstance::TryAcquire() {
    if (impl_->mutexHandle != nullptr) {
        return impl_->isPrimary;
    }

    HANDLE handle = CreateMutexW(nullptr, FALSE, impl_->mutexName.c_str());
    if (handle == nullptr) {
        impl_->isPrimary = false;
        return false;
    }

    const DWORD lastErr = GetLastError();
    impl_->mutexHandle = handle;
    impl_->isPrimary = (lastErr != ERROR_ALREADY_EXISTS);
    return impl_->isPrimary;
}

bool SingleInstance::IsPrimaryInstance() const noexcept {
    return impl_ && impl_->isPrimary;
}

void SingleInstance::SignalExistingInstance(std::wstring_view windowClassName,
                                            std::uint32_t activateMessage) const {
    const std::wstring className(windowClassName);
    HWND existing = FindWindowW(className.c_str(), nullptr);
    if (existing == nullptr) {
        return;
    }

    const UINT msg = (activateMessage != 0)
                         ? static_cast<UINT>(activateMessage)
                         : static_cast<UINT>(GetActivateMessageId());
    PostMessageW(existing, msg, 0, 0);
}

std::uint32_t SingleInstance::GetActivateMessageId() {
    static const UINT msgId = RegisterWindowMessageW(L"Lyrx.ActivateSettings");
    return static_cast<std::uint32_t>(msgId);
}

} // namespace lyrx::core
