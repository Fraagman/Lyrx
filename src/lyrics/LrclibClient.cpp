#include "lyrics/LrclibClient.hpp"

#include "core/Logger.hpp"

#include <windows.h>
#include <winhttp.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace lyrx::lyrics {

namespace {

constexpr wchar_t kLrclibHost[] = L"lrclib.net";
constexpr wchar_t kUserAgentWide[] = L"Lyrx/1.0 (https://github.com/lyrx/lyrx)";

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

std::string UrlEncodeUtf8(std::string_view value) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        const bool isUnreserved =
            (c >= 'A' && c <= 'Z') ||
            (c >= 'a' && c <= 'z') ||
            (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~';
        if (isUnreserved) {
            out.push_back(static_cast<char>(c));
        } else if (c == ' ') {
            out.push_back('+');
        } else {
            out.push_back('%');
            out.push_back(kHex[(c >> 4) & 0x0F]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

class WinHttpHandle {
public:
    WinHttpHandle() = default;
    explicit WinHttpHandle(HINTERNET h) noexcept : handle_(h) {}
    ~WinHttpHandle() { Reset(); }

    WinHttpHandle(const WinHttpHandle&) = delete;
    WinHttpHandle& operator=(const WinHttpHandle&) = delete;

    WinHttpHandle(WinHttpHandle&& other) noexcept
        : handle_(std::exchange(other.handle_, nullptr)) {}

    WinHttpHandle& operator=(WinHttpHandle&& other) noexcept {
        if (this != &other) {
            Reset();
            handle_ = std::exchange(other.handle_, nullptr);
        }
        return *this;
    }

    void Reset(HINTERNET h = nullptr) noexcept {
        if (handle_ != nullptr) {
            WinHttpCloseHandle(handle_);
        }
        handle_ = h;
    }

    [[nodiscard]] HINTERNET Get() const noexcept { return handle_; }
    [[nodiscard]] explicit operator bool() const noexcept { return handle_ != nullptr; }

    HINTERNET Release() noexcept { return std::exchange(handle_, nullptr); }

private:
    HINTERNET handle_ = nullptr;
};

std::string JsonStringField(const nlohmann::json& obj, const char* key) {
    auto it = obj.find(key);
    if (it != obj.end() && it->is_string()) {
        return it->get<std::string>();
    }
    return {};
}

std::optional<LrclibRecord> ParseRecordJson(const nlohmann::json& obj, bool fromExactGet) {
    if (!obj.is_object()) {
        return std::nullopt;
    }
    LrclibRecord rec;
    rec.id = obj.value("id", std::int64_t{0});
    rec.trackName = JsonStringField(obj, "trackName");
    if (rec.trackName.empty()) {
        rec.trackName = JsonStringField(obj, "name");
    }
    rec.artistName = JsonStringField(obj, "artistName");
    rec.albumName = JsonStringField(obj, "albumName");
    if (obj.contains("duration") && obj["duration"].is_number()) {
        rec.durationMs = static_cast<std::int64_t>(std::llround(obj["duration"].get<double>() * 1000.0));
    }
    rec.instrumental = obj.value("instrumental", false);
    rec.lyricsfileYaml = JsonStringField(obj, "lyricsfile");
    rec.syncedLyrics = JsonStringField(obj, "syncedLyrics");
    rec.plainLyrics = JsonStringField(obj, "plainLyrics");
    rec.fromExactGet = fromExactGet;

    if (rec.lyricsfileYaml.empty() && rec.syncedLyrics.empty() && rec.plainLyrics.empty() && !rec.instrumental) {
        return std::nullopt;
    }
    return rec;
}

} // namespace

struct LrclibClient::Impl {
    std::mutex sessionMutex;
    WinHttpHandle session;

    std::mutex activeReqMutex;
    HINTERNET activeRequest = nullptr;

    bool EnsureSession() {
        std::scoped_lock lock(sessionMutex);
        if (session) {
            return true;
        }
        session.Reset(WinHttpOpen(
            kUserAgentWide,
            WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
            WINHTTP_NO_PROXY_NAME,
            WINHTTP_NO_PROXY_BYPASS,
            0));
        if (!session) {
            const DWORD err = GetLastError();
            core::Logger::LogHr(core::LogLevel::Error, "LRCLIB", "WinHttpOpen", static_cast<std::int32_t>(err));
            return false;
        }
        WinHttpSetTimeouts(session.Get(), 5000, 5000, 8000, 8000);
        return true;
    }

    void RegisterActiveRequest(HINTERNET req) {
        std::scoped_lock lock(activeReqMutex);
        activeRequest = req;
    }

    void ClearAndCloseActiveRequest(HINTERNET req) {
        HINTERNET toClose = nullptr;
        {
            std::scoped_lock lock(activeReqMutex);
            if (activeRequest == req) {
                toClose = std::exchange(activeRequest, nullptr);
            }
        }
        if (toClose != nullptr) {
            WinHttpCloseHandle(toClose);
        }
    }

    void CancelActive() {
        HINTERNET toClose = nullptr;
        {
            std::scoped_lock lock(activeReqMutex);
            toClose = std::exchange(activeRequest, nullptr);
        }
        if (toClose != nullptr) {
            WinHttpCloseHandle(toClose);
        }
    }

    struct HttpResponse {
        DWORD statusCode = 0;
        std::string body;
    };

    core::Result<HttpResponse> PerformGet(std::wstring_view pathAndQuery, const std::atomic<bool>& cancelFlag) {
        if (cancelFlag.load(std::memory_order_acquire)) {
            return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
        }
        if (!EnsureSession()) {
            return core::Result<HttpResponse>::Err(core::ErrorCode::NetworkFailure, "WinHTTP session unavailable");
        }

        WinHttpHandle connect(WinHttpConnect(session.Get(), kLrclibHost, INTERNET_DEFAULT_HTTPS_PORT, 0));
        if (!connect) {
            const DWORD err = GetLastError();
            return core::Result<HttpResponse>::Err(
                core::ErrorCode::NetworkFailure, "WinHttpConnect failed", static_cast<std::int32_t>(err));
        }

        const std::wstring pathStr(pathAndQuery);
        HINTERNET rawReq = WinHttpOpenRequest(
            connect.Get(),
            L"GET",
            pathStr.c_str(),
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            WINHTTP_FLAG_SECURE);
        if (rawReq == nullptr) {
            const DWORD err = GetLastError();
            return core::Result<HttpResponse>::Err(
                core::ErrorCode::NetworkFailure, "WinHttpOpenRequest failed", static_cast<std::int32_t>(err));
        }

        RegisterActiveRequest(rawReq);
        struct ActiveGuard {
            Impl* self;
            HINTERNET req;
            ~ActiveGuard() { self->ClearAndCloseActiveRequest(req); }
        } guard{this, rawReq};

        if (cancelFlag.load(std::memory_order_acquire)) {
            return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
        }

        const wchar_t extraHeaders[] = L"Accept: application/json\r\n";
        if (!WinHttpSendRequest(
                rawReq,
                extraHeaders,
                static_cast<DWORD>(-1),
                WINHTTP_NO_REQUEST_DATA,
                0,
                0,
                0)) {
            const DWORD err = GetLastError();
            if (cancelFlag.load(std::memory_order_acquire) || err == ERROR_WINHTTP_OPERATION_CANCELLED) {
                return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
            }
            return core::Result<HttpResponse>::Err(
                core::ErrorCode::NetworkFailure, "WinHttpSendRequest failed", static_cast<std::int32_t>(err));
        }

        if (!WinHttpReceiveResponse(rawReq, nullptr)) {
            const DWORD err = GetLastError();
            if (cancelFlag.load(std::memory_order_acquire) || err == ERROR_WINHTTP_OPERATION_CANCELLED) {
                return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
            }
            return core::Result<HttpResponse>::Err(
                core::ErrorCode::NetworkFailure, "WinHttpReceiveResponse failed", static_cast<std::int32_t>(err));
        }

        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        WinHttpQueryHeaders(
            rawReq,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            WINHTTP_HEADER_NAME_BY_INDEX,
            &statusCode,
            &statusSize,
            WINHTTP_NO_HEADER_INDEX);

        std::string body;
        constexpr std::size_t kMaxResponseBytes = 4ULL * 1024ULL * 1024ULL;
        for (;;) {
            if (cancelFlag.load(std::memory_order_acquire)) {
                return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
            }

            DWORD available = 0;
            if (!WinHttpQueryDataAvailable(rawReq, &available)) {
                const DWORD err = GetLastError();
                if (cancelFlag.load(std::memory_order_acquire) || err == ERROR_WINHTTP_OPERATION_CANCELLED) {
                    return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
                }
                return core::Result<HttpResponse>::Err(
                    core::ErrorCode::NetworkFailure, "WinHttpQueryDataAvailable failed", static_cast<std::int32_t>(err));
            }
            if (available == 0) {
                break;
            }
            if (body.size() + available > kMaxResponseBytes) {
                return core::Result<HttpResponse>::Err(
                    core::ErrorCode::NetworkFailure, "LRCLIB response exceeded 4 MB limit");
            }

            const std::size_t prevSize = body.size();
            body.resize(prevSize + available);
            DWORD bytesRead = 0;
            if (!WinHttpReadData(rawReq, body.data() + prevSize, available, &bytesRead)) {
                const DWORD err = GetLastError();
                if (cancelFlag.load(std::memory_order_acquire) || err == ERROR_WINHTTP_OPERATION_CANCELLED) {
                    return core::Result<HttpResponse>::Err(core::ErrorCode::Cancelled, "Request cancelled");
                }
                return core::Result<HttpResponse>::Err(
                    core::ErrorCode::NetworkFailure, "WinHttpReadData failed", static_cast<std::int32_t>(err));
            }
            body.resize(prevSize + bytesRead);
            if (bytesRead == 0) {
                break;
            }
        }

        return core::Result<HttpResponse>::Ok(HttpResponse{statusCode, std::move(body)});
    }

    core::Result<std::vector<LrclibRecord>> ExecuteSearchPath(
        std::string_view pathAndQueryUtf8,
        const std::atomic<bool>& cancelFlag) {
        auto res = PerformGet(Utf8ToWide(pathAndQueryUtf8), cancelFlag);
        if (!res.ok()) {
            return core::Result<std::vector<LrclibRecord>>::Err(
                res.error().code, res.error().message, res.error().nativeCode);
        }

        const auto& http = res.value();
        if (http.statusCode == 404) {
            return core::Result<std::vector<LrclibRecord>>::Ok({});
        }
        if (http.statusCode < 200 || http.statusCode >= 300) {
            return core::Result<std::vector<LrclibRecord>>::Err(
                core::ErrorCode::NetworkFailure,
                "LRCLIB /api/search HTTP error",
                static_cast<std::int32_t>(http.statusCode));
        }

        try {
            const auto json = nlohmann::json::parse(http.body);
            if (!json.is_array()) {
                return core::Result<std::vector<LrclibRecord>>::Err(
                    core::ErrorCode::ParseFailure, "LRCLIB /api/search did not return a JSON array");
            }

            std::vector<LrclibRecord> records;
            records.reserve(json.size());
            for (const auto& item : json) {
                if (auto rec = ParseRecordJson(item, false)) {
                    records.push_back(std::move(*rec));
                }
            }
            return core::Result<std::vector<LrclibRecord>>::Ok(std::move(records));
        } catch (const std::exception& ex) {
            return core::Result<std::vector<LrclibRecord>>::Err(
                core::ErrorCode::ParseFailure, std::string("LRCLIB /api/search JSON parse error: ") + ex.what());
        }
    }
};

LrclibClient::LrclibClient()
    : impl_(std::make_unique<Impl>()) {}

LrclibClient::~LrclibClient() {
    CancelActiveRequests();
}

void LrclibClient::CancelActiveRequests() {
    impl_->CancelActive();
}

core::Result<LrclibRecord> LrclibClient::GetExact(
    const core::MediaTrackInfo& track,
    const std::atomic<bool>& cancelFlag) {
    if (track.title.empty()) {
        return core::Result<LrclibRecord>::Err(core::ErrorCode::InvalidArgument, "Track title is empty");
    }

    std::string query = "/api/get?track_name=" + UrlEncodeUtf8(track.title);
    if (!track.artist.empty()) {
        query += "&artist_name=" + UrlEncodeUtf8(track.artist);
    }
    if (!track.album.empty()) {
        query += "&album_name=" + UrlEncodeUtf8(track.album);
    }
    if (track.durationMs > 0) {
        const std::int64_t durSec = std::max<std::int64_t>(1, (track.durationMs + 500) / 1000);
        query += "&duration=" + std::to_string(durSec);
    }

    auto res = impl_->PerformGet(Utf8ToWide(query), cancelFlag);
    if (!res.ok()) {
        return core::Result<LrclibRecord>::Err(res.error().code, res.error().message, res.error().nativeCode);
    }

    const auto& http = res.value();
    if (http.statusCode == 404) {
        return core::Result<LrclibRecord>::Err(core::ErrorCode::NotFound, "LRCLIB /api/get returned 404");
    }
    if (http.statusCode < 200 || http.statusCode >= 300) {
        return core::Result<LrclibRecord>::Err(
            core::ErrorCode::NetworkFailure,
            "LRCLIB /api/get HTTP error",
            static_cast<std::int32_t>(http.statusCode));
    }

    try {
        const auto json = nlohmann::json::parse(http.body);
        const auto parsed = ParseRecordJson(json, true);
        if (!parsed.has_value()) {
            return core::Result<LrclibRecord>::Err(core::ErrorCode::NotFound, "LRCLIB /api/get had no lyrics");
        }
        return core::Result<LrclibRecord>::Ok(*parsed);
    } catch (const std::exception& ex) {
        return core::Result<LrclibRecord>::Err(
            core::ErrorCode::ParseFailure, std::string("LRCLIB /api/get JSON parse error: ") + ex.what());
    }
}

core::Result<std::vector<LrclibRecord>> LrclibClient::Search(
    const core::MediaTrackInfo& track,
    const std::atomic<bool>& cancelFlag) {
    if (track.title.empty()) {
        return core::Result<std::vector<LrclibRecord>>::Err(
            core::ErrorCode::InvalidArgument, "Track title is empty");
    }

    std::string query = "/api/search?track_name=" + UrlEncodeUtf8(track.title);
    if (!track.artist.empty()) {
        query += "&artist_name=" + UrlEncodeUtf8(track.artist);
    }
    return impl_->ExecuteSearchPath(query, cancelFlag);
}

core::Result<std::vector<LrclibRecord>> LrclibClient::SearchByQuery(
    std::string_view queryText,
    const std::atomic<bool>& cancelFlag) {
    if (queryText.empty()) {
        return core::Result<std::vector<LrclibRecord>>::Err(
            core::ErrorCode::InvalidArgument, "Search query is empty");
    }
    const std::string query = "/api/search?q=" + UrlEncodeUtf8(queryText);
    return impl_->ExecuteSearchPath(query, cancelFlag);
}

} // namespace lyrx::lyrics
