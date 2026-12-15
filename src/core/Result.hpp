#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <variant>

namespace lyrx::core {

enum class ErrorCode : std::uint32_t {
    Ok = 0,
    InvalidArgument,
    NotFound,
    IoFailure,
    NetworkFailure,
    ParseFailure,
    Win32Failure,
    WinRtFailure,
    DeviceLost,
    Cancelled,
    AlreadyRunning
};

struct ErrorInfo {
    ErrorCode code = ErrorCode::Ok;
    std::int32_t nativeCode = 0;
    std::string message;
};

template <typename T>
class Result {
public:
    static Result Ok(T value) {
        return Result(std::move(value));
    }

    static Result Err(ErrorCode code, std::string message, std::int32_t nativeCode = 0) {
        return Result(ErrorInfo{code, nativeCode, std::move(message)});
    }

    [[nodiscard]] bool ok() const noexcept {
        return std::holds_alternative<T>(storage_);
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return ok();
    }

    [[nodiscard]] const T& value() const& {
        return std::get<T>(storage_);
    }

    [[nodiscard]] T& value() & {
        return std::get<T>(storage_);
    }

    [[nodiscard]] T&& value() && {
        return std::get<T>(std::move(storage_));
    }

    [[nodiscard]] const ErrorInfo& error() const& {
        return std::get<ErrorInfo>(storage_);
    }

private:
    explicit Result(T value) : storage_(std::move(value)) {}
    explicit Result(ErrorInfo error) : storage_(std::move(error)) {}

    std::variant<T, ErrorInfo> storage_;
};

template <>
class Result<void> {
public:
    static Result Ok() {
        return Result(true, ErrorInfo{});
    }

    static Result Err(ErrorCode code, std::string message, std::int32_t nativeCode = 0) {
        return Result(false, ErrorInfo{code, nativeCode, std::move(message)});
    }

    [[nodiscard]] bool ok() const noexcept {
        return ok_;
    }

    [[nodiscard]] explicit operator bool() const noexcept {
        return ok_;
    }

    [[nodiscard]] const ErrorInfo& error() const& noexcept {
        return error_;
    }

private:
    Result(bool ok, ErrorInfo error) : ok_(ok), error_(std::move(error)) {}

    bool ok_ = false;
    ErrorInfo error_;
};

} // namespace lyrx::core
