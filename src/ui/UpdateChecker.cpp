#include "ui/UpdateChecker.hpp"

#include "core/Logger.hpp"

#include <windows.h>
#include <shellapi.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <array>
#include <charconv>
#include <string>
#include <thread>

namespace lyrx::ui {

namespace {

constexpr const char* kFallbackReleasePageUrl = "https://github.com/Fraagman/Lyrx/releases/latest";

std::wstring Utf8ToWide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring wide(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), wide.data(), needed);
    return wide;
}

std::array<int, 3> ParseSemver(std::string_view tag) {
    if (!tag.empty() && (tag.front() == 'v' || tag.front() == 'V')) {
        tag.remove_prefix(1);
    }
    const std::size_t dashPos = tag.find('-');
    if (dashPos != std::string_view::npos) {
        tag = tag.substr(0, dashPos);
    }

    std::array<int, 3> parts{0, 0, 0};
    for (std::size_t idx = 0; idx < 3 && !tag.empty(); ++idx) {
        const std::size_t dot = tag.find('.');
        const std::string_view piece = (dot == std::string_view::npos) ? tag : tag.substr(0, dot);
        int val = 0;
        std::from_chars(piece.data(), piece.data() + piece.size(), val);
        parts[idx] = val;
        if (dot == std::string_view::npos) {
            break;
        }
        tag.remove_prefix(dot + 1);
    }
    return parts;
}

struct WinHttpHandle {
    HINTERNET h = nullptr;
    ~WinHttpHandle() {
        if (h != nullptr) {
            WinHttpCloseHandle(h);
        }
    }
};

core::Result<std::string> FetchLatestReleaseJson(
    std::string_view owner,
    std::string_view repo,
    std::string_view currentVersion) {
    const std::wstring ua = Utf8ToWide(
        std::string("Lyrx/") + (currentVersion.empty() ? "0.1.0" : std::string(currentVersion)) +
        " (https://github.com/Fraagman/Lyrx)");
    WinHttpHandle session{WinHttpOpen(
        ua.c_str(),
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0)};
    if (!session.h) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NetworkFailure,
            "WinHttpOpen failed",
            static_cast<std::int32_t>(GetLastError()));
    }

    WinHttpSetTimeouts(session.h, 5000, 5000, 5000, 10000);

    WinHttpHandle connect{WinHttpConnect(session.h, L"api.github.com", INTERNET_DEFAULT_HTTPS_PORT, 0)};
    if (!connect.h) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NetworkFailure,
            "WinHttpConnect failed",
            static_cast<std::int32_t>(GetLastError()));
    }

    const std::wstring path = Utf8ToWide(std::string("/repos/") + std::string(owner) + "/" + std::string(repo) + "/releases/latest");
    WinHttpHandle request{WinHttpOpenRequest(
        connect.h,
        L"GET",
        path.c_str(),
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        WINHTTP_FLAG_SECURE)};
    if (!request.h) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NetworkFailure,
            "WinHttpOpenRequest failed",
            static_cast<std::int32_t>(GetLastError()));
    }

    const wchar_t* headers = L"Accept: application/vnd.github+json\r\n";
    if (!WinHttpSendRequest(request.h, headers, static_cast<DWORD>(-1L), WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request.h, nullptr)) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NetworkFailure,
            "GitHub release check request failed",
            static_cast<std::int32_t>(GetLastError()));
    }

    DWORD statusCode = 0;
    DWORD statusSize = sizeof(statusCode);
    WinHttpQueryHeaders(
        request.h,
        WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX,
        &statusCode,
        &statusSize,
        WINHTTP_NO_HEADER_INDEX);

    if (statusCode == 404) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NotFound,
            "No releases published yet on GitHub.",
            404);
    }
    if (statusCode != 200) {
        return core::Result<std::string>::Err(
            core::ErrorCode::NetworkFailure,
            "GitHub Releases returned HTTP " + std::to_string(statusCode),
            static_cast<std::int32_t>(statusCode));
    }

    std::string body;
    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request.h, &available) || available == 0) {
            break;
        }
        const std::size_t oldSize = body.size();
        body.resize(oldSize + available);
        DWORD readBytes = 0;
        if (!WinHttpReadData(request.h, body.data() + oldSize, available, &readBytes)) {
            return core::Result<std::string>::Err(
                core::ErrorCode::NetworkFailure,
                "WinHttpReadData failed",
                static_cast<std::int32_t>(GetLastError()));
        }
        body.resize(oldSize + readBytes);
    }

    return core::Result<std::string>::Ok(std::move(body));
}

} // namespace

struct UpdateChecker::Impl {
    Impl(core::IAppDispatcher& disp, std::string owner, std::string repo)
        : dispatcher(disp), repoOwner(std::move(owner)), repoName(std::move(repo)) {}

    core::IAppDispatcher& dispatcher;
    std::string repoOwner;
    std::string repoName;
    std::atomic<bool> inFlight{false};
};

UpdateChecker::UpdateChecker(core::IAppDispatcher& dispatcher, std::string repoOwner, std::string repoName)
    : impl_(std::make_shared<Impl>(dispatcher, std::move(repoOwner), std::move(repoName))) {}

UpdateChecker::~UpdateChecker() = default;

bool UpdateChecker::IsNewerSemver(std::string_view candidateTag, std::string_view currentVersion) {
    const auto cand = ParseSemver(candidateTag);
    const auto curr = ParseSemver(currentVersion);
    return cand > curr;
}

void UpdateChecker::OpenReleasePage(std::string_view url) {
    if (url.empty()) {
        return;
    }
    const std::wstring wideUrl = Utf8ToWide(url);
    ShellExecuteW(nullptr, L"open", wideUrl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void UpdateChecker::CheckForUpdatesAsync(
    std::string_view currentVersion,
    std::function<void(core::Result<core::UpdateReleaseInfo>)> callback) {
    if (!callback) {
        return;
    }
    if (impl_->inFlight.exchange(true)) {
        return;
    }

    auto state = impl_;
    const std::string currentVerStr(currentVersion);

    std::thread([state, currentVerStr, cb = std::move(callback)]() mutable {
        auto httpRes = FetchLatestReleaseJson(state->repoOwner, state->repoName, currentVerStr);
        core::Result<core::UpdateReleaseInfo> finalRes = core::Result<core::UpdateReleaseInfo>::Err(
            core::ErrorCode::NetworkFailure, "Unknown error");

        if (!httpRes.ok()) {
            finalRes = core::Result<core::UpdateReleaseInfo>::Err(
                httpRes.error().code, httpRes.error().message, httpRes.error().nativeCode);
        } else {
            try {
                const auto j = nlohmann::json::parse(httpRes.value());
                core::UpdateReleaseInfo info;
                info.latestVersion = j.value("tag_name", "");
                info.releaseNotes = j.value("body", "");
                info.releaseUrl = j.value("html_url", std::string(kFallbackReleasePageUrl));
                if (info.releaseUrl.empty()) {
                    info.releaseUrl = kFallbackReleasePageUrl;
                }
                info.updateAvailable = IsNewerSemver(info.latestVersion, currentVerStr);
                finalRes = core::Result<core::UpdateReleaseInfo>::Ok(std::move(info));
            } catch (const std::exception& ex) {
                finalRes = core::Result<core::UpdateReleaseInfo>::Err(
                    core::ErrorCode::ParseFailure,
                    std::string("Failed to parse GitHub release JSON: ") + ex.what());
            }
        }

        state->inFlight.store(false);
        state->dispatcher.PostUiTask([cb = std::move(cb), res = std::move(finalRes)]() mutable {
            cb(std::move(res));
        });
    }).detach();
}

} // namespace lyrx::ui
