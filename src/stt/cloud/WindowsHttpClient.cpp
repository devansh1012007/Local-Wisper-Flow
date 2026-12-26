#include "stt/cloud/WindowsHttpClient.h"

#include <windows.h>
#include <winhttp.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace {

// R19-2: WinHTTP's synchronous API has no in-band cancellation, but closing
// the request handle from another thread aborts the blocked call with
// ERROR_WINHTTP_OPERATION_CANCELLED. The watcher polls the cancel token and
// performs that close at most once; Stop() joins the thread first, so the
// close can never race this side's own cleanup.
class CancelWatcher {
public:
    explicit CancelWatcher(const std::atomic<bool>* cancel) : cancel_(cancel) {}

    ~CancelWatcher() { Stop(); }

    CancelWatcher(const CancelWatcher&) = delete;
    CancelWatcher& operator=(const CancelWatcher&) = delete;

    void SetHandle(HINTERNET handle) {
        std::lock_guard<std::mutex> lock(mutex_);
        handle_ = handle;
    }

    // Joins the poll thread; true when the watcher already closed the handle
    // (in which case Execute must not close it again).
    bool Stop() {
        done_.store(true, std::memory_order_relaxed);
        if (thread_.joinable()) {
            thread_.join();
        }
        return closed_by_cancel_.load(std::memory_order_relaxed);
    }

    void Start() {
        if (cancel_ != nullptr && !started_) {
            started_ = true;
            thread_ = std::thread([this] { Poll(); });
        }
    }

private:
    void Poll() {
        while (!done_.load(std::memory_order_relaxed)) {
            if (cancel_->load(std::memory_order_relaxed)) {
                std::lock_guard<std::mutex> lock(mutex_);
                if (handle_ != nullptr) {
                    WinHttpCloseHandle(handle_);
                    handle_ = nullptr;
                    closed_by_cancel_.store(true, std::memory_order_relaxed);
                    return;
                }
                // Handle not opened yet - keep polling until it appears so
                // an early cancel still aborts the transfer.
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    const std::atomic<bool>* cancel_ = nullptr;
    HINTERNET handle_ = nullptr;  // guarded by mutex_
    std::mutex mutex_;
    std::atomic<bool> done_{false};
    std::atomic<bool> closed_by_cancel_{false};
    bool started_ = false;
    std::thread thread_;
};

std::string WideToUtf8(const std::wstring& wide) {
    if (wide.empty()) {
        return {};
    }
    const int size = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(),
                                         static_cast<int>(wide.size()), nullptr, 0, nullptr,
                                         nullptr);
    std::string out(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(),
                        size, nullptr, nullptr);
    return out;
}

std::wstring Utf8ToWide(const std::string& text) {
    if (text.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, text.c_str(),
                                         static_cast<int>(text.size()), nullptr, 0);
    std::wstring out(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), static_cast<int>(text.size()), out.data(),
                        size);
    return out;
}

std::vector<std::pair<std::string, std::string>> ParseResponseHeaders(const std::wstring& raw) {
    std::vector<std::pair<std::string, std::string>> headers;
    std::size_t pos = 0;
    while (pos < raw.size()) {
        std::size_t stop = raw.find(L"\r\n", pos);
        stop = stop == std::wstring::npos ? raw.size() : stop;
        const std::wstring line = raw.substr(pos, stop - pos);
        pos = stop + 2;
        const std::size_t colon = line.find(L':');
        if (colon == std::wstring::npos || colon == 0) {
            continue;  // status line and malformed lines
        }
        std::size_t value_begin = colon + 1;
        while (value_begin < line.size() && line[value_begin] == L' ') {
            ++value_begin;
        }
        headers.emplace_back(WideToUtf8(line.substr(0, colon)),
                             WideToUtf8(line.substr(value_begin)));
    }
    return headers;
}

}  // namespace

WindowsHttpClient::~WindowsHttpClient() {
    // Issue #38: the session handle is closed exactly once, with the client
    // (connections and request handles were already closed per call).
    if (session_ != nullptr) {
        WinHttpCloseHandle(static_cast<HINTERNET>(session_));
        session_ = nullptr;
    }
}

HttpResponse WindowsHttpClient::Post(const HttpRequest& request) {
    return Post(request, nullptr);
}

HttpResponse WindowsHttpClient::Post(const HttpRequest& request, const std::atomic<bool>* cancel) {
    return Execute(request, L"POST", cancel);
}

HttpResponse WindowsHttpClient::Get(const HttpRequest& request) {
    return Execute(request, L"GET", nullptr);
}

HttpResponse WindowsHttpClient::Execute(const HttpRequest& request, const wchar_t* verb,
                                        const std::atomic<bool>* cancel) {
    const int timeout_ms = request.timeout_ms > 0 ? request.timeout_ms : 15000;
    HINTERNET connection = nullptr;
    HINTERNET handle = nullptr;
    CancelWatcher watcher(cancel);

    // Issue #38: the session is owned by the client (created once, on the
    // first request) instead of being opened and torn down per Post.
    // WinHTTP pools keep-alive connections per session handle, so every
    // request after the first reuses the server's TLS connection. If the
    // open fails, session_ stays null and the next Execute retries it.
    if (session_ == nullptr) {
        session_ = WinHttpOpen(L"LocalWisperFlow", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                               WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    }
    const HINTERNET session = static_cast<HINTERNET>(session_);

    auto fail = [&](HttpTransportErrorKind kind, const char* context) {
        // Capture the error before any close call can clobber it.
        const DWORD error = GetLastError();
        const bool cancelled = watcher.Stop();
        if (!cancelled && handle != nullptr) {
            WinHttpCloseHandle(handle);
        }
        if (connection != nullptr) {
            WinHttpCloseHandle(connection);
        }
        // Issue #38: the session handle is deliberately NOT closed here -
        // it is owned by the client and the next request reuses its pooled
        // connections; only this request's handles die with the failure.
        // R18-1: a WinHTTP timeout (12002) must surface as Timeout - the
        // providers branch on the kind to pick their retry/error category.
        if (kind == HttpTransportErrorKind::Network && error == ERROR_WINHTTP_TIMEOUT) {
            kind = HttpTransportErrorKind::Timeout;
        }
        throw HttpTransportError(kind, std::string(context) + " failed (WinHttp error " +
                                                 std::to_string(error) + ")");
    };

    if (session == nullptr) {
        fail(HttpTransportErrorKind::Network, "WinHttpOpen");
    }
    connection = WinHttpConnect(session, Utf8ToWide(request.host).c_str(),
                                INTERNET_DEFAULT_HTTPS_PORT, 0);
    if (connection == nullptr) {
        fail(HttpTransportErrorKind::Network, "WinHttpConnect");
    }
    handle = WinHttpOpenRequest(connection, verb, Utf8ToWide(request.path).c_str(), nullptr,
                                WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                WINHTTP_FLAG_SECURE);
    if (handle == nullptr) {
        fail(HttpTransportErrorKind::Network, "WinHttpOpenRequest");
    }
    // R19-2: from here on the watcher may abort the transfer once *cancel
    // flips; every exit path goes through fail() or the tail below, both of
    // which Stop() the watcher before closing the handle themselves.
    watcher.SetHandle(handle);
    watcher.Start();

    const int ms = timeout_ms;
    WinHttpSetTimeouts(handle, ms, ms, ms, ms);

    std::wstring extra_headers;
    for (const auto& header : request.headers) {
        extra_headers += Utf8ToWide(header.first) + L": " + Utf8ToWide(header.second) + L"\r\n";
    }
    if (!request.content_type.empty()) {
        extra_headers += L"Content-Type: " + Utf8ToWide(request.content_type) + L"\r\n";
    }

    const DWORD total = static_cast<DWORD>(request.body.size());
    if (!WinHttpSendRequest(handle, extra_headers.c_str(),
                            static_cast<DWORD>(extra_headers.size()),
                            request.body.empty() ? WINHTTP_NO_REQUEST_DATA
                                                 : const_cast<LPBYTE>(request.body.data()),
                            total, total, 0)) {
        fail(HttpTransportErrorKind::Network, "WinHttpSendRequest");
    }
    if (!WinHttpReceiveResponse(handle, 0)) {
        fail(HttpTransportErrorKind::Network, "WinHttpReceiveResponse");
    }

    HttpResponse response;
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    // R18-3: an unchecked failure leaves status_code == 0, which the
    // providers classify as an opaque Network/Unknown outcome.
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status_code, &status_size,
                             WINHTTP_NO_HEADER_INDEX)) {
        fail(HttpTransportErrorKind::Network, "WinHttpQueryHeaders(status)");
    }
    response.status = static_cast<int>(status_code);

    DWORD raw_size = 0;
    WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF, WINHTTP_HEADER_NAME_BY_INDEX,
                        WINHTTP_NO_OUTPUT_BUFFER, &raw_size, WINHTTP_NO_HEADER_INDEX);
    if (GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        std::wstring raw(static_cast<std::size_t>(raw_size / sizeof(wchar_t)), L'\0');
        if (WinHttpQueryHeaders(handle, WINHTTP_QUERY_RAW_HEADERS_CRLF,
                                WINHTTP_HEADER_NAME_BY_INDEX, raw.data(), &raw_size,
                                WINHTTP_NO_HEADER_INDEX)) {
            response.headers = ParseResponseHeaders(raw);
        }
    }

    for (;;) {
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(handle, &available)) {
            fail(HttpTransportErrorKind::Network, "WinHttpQueryDataAvailable");
        }
        if (available == 0) {
            break;
        }
        std::vector<std::uint8_t> chunk(available, 0);
        DWORD read = 0;
        if (!WinHttpReadData(handle, chunk.data(), available, &read)) {
            fail(HttpTransportErrorKind::Network, "WinHttpReadData");
        }
        chunk.resize(read);
        response.body.insert(response.body.end(), chunk.begin(), chunk.end());
    }

    const bool cancelled = watcher.Stop();
    if (!cancelled) {
        WinHttpCloseHandle(handle);
    }
    WinHttpCloseHandle(connection);
    // Issue #38: the session handle stays open for the client's lifetime so
    // the next clip's request can reuse its pooled connection.
    return response;
}
