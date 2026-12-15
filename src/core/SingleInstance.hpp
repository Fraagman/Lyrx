#pragma once

#include <cstdint>
#include <memory>
#include <string_view>

namespace lyrx::core {

class SingleInstance {
public:
    explicit SingleInstance(std::wstring_view mutexName = L"Local\\Lyrx.SingleInstance.Mutex");
    ~SingleInstance();

    SingleInstance(const SingleInstance&) = delete;
    SingleInstance& operator=(const SingleInstance&) = delete;
    SingleInstance(SingleInstance&&) noexcept;
    SingleInstance& operator=(SingleInstance&&) noexcept;

    [[nodiscard]] bool TryAcquire();
    [[nodiscard]] bool IsPrimaryInstance() const noexcept;
    void SignalExistingInstance(std::wstring_view windowClassName = L"LyrxMainOverlayWindow",
                                std::uint32_t activateMessage = 0) const;

    [[nodiscard]] static std::uint32_t GetActivateMessageId();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace lyrx::core
