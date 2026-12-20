#include "os/LinuxDownloader.h"

#include "core/Log.h"
#include "core/Sha256.h"

#include <cstdio>
#include <filesystem>
#include <vector>

#ifdef LWF_HAVE_CURL
#include <curl/curl.h>
#endif

namespace lwf::download {
namespace {

std::string HostOf(const std::string& url) {
    const std::string scheme = url.find("https://") == 0 ? "https://" : "http://";
    const std::size_t start = url.rfind(scheme, 0) == 0 ? scheme.size() : 0;
    const std::size_t slash = url.find('/', start);
    return url.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
}

std::string LowerHex(std::string text) {
    for (char& c : text) {
        c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    }
    return text;
}

}  // namespace

bool Available() {
#ifdef LWF_HAVE_CURL
    return true;
#else
    return false;
#endif
}

#ifdef LWF_HAVE_CURL

namespace {

struct FetchContext {
    FILE* file = nullptr;
    std::function<void(const Progress&)> progress;
    std::uint64_t downloaded = 0;
};

std::size_t WriteCallback(char* ptr, std::size_t size, std::size_t nmemb, void* userdata) {
    FetchContext* ctx = static_cast<FetchContext*>(userdata);
    const std::size_t bytes = size * nmemb;
    if (std::fwrite(ptr, 1, bytes, ctx->file) != bytes) {
        return 0;  // write error -> abort the transfer
    }
    ctx->downloaded += bytes;
    if (ctx->progress) {
        Progress p;
        p.downloaded_bytes = ctx->downloaded;
        ctx->progress(p);
    }
    return bytes;
}

int ProgressCallback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    // Cancellation is not part of the v1 surface; keep the transfer moving.
    (void)userdata;
    return 0;
}

}  // namespace

Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress) {
    Result result;
    if (sha256.size() != 64 ||
        sha256.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos) {
        result.error = "refusing to download without a valid sha256 pin (FR-03)";
        return result;
    }
    const std::string part_path = dest_path + ".part";
    std::error_code ec;
    std::filesystem::create_directories(
        std::filesystem::path(dest_path).parent_path(), ec);  // best effort

    FetchContext ctx;
    ctx.file = std::fopen(part_path.c_str(), "wb");
    if (ctx.file == nullptr) {
        result.error = "could not open " + part_path + " for writing";
        return result;
    }
    ctx.progress = progress;

    // The host is logged BEFORE the first byte leaves the machine (FR-03:
    // consent surface names the host; audits can see the contact).
    lwf::Log::Info("downloading model from " + HostOf(url) + " (" +
                   std::to_string(ctx.downloaded) + " bytes so far, verifying sha256 " +
                   sha256.substr(0, 12) + "..)");

    CURL* curl = ::curl_easy_init();
    if (curl == nullptr) {
        std::fclose(ctx.file);
        std::filesystem::remove(part_path, ec);
        result.error = "curl_easy_init failed";
        return result;
    }
    ::curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
    ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
    ::curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    ::curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
    ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    // Pinned TLS expectations: no downgrade, no silent retries, no
    // credentials - a plain anonymous HTTPS GET of a public model file.
    ::curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
    ::curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
    ::curl_easy_setopt(curl, CURLOPT_USERAGENT, "local-wisper-flow");
    ::curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
    const CURLcode code = ::curl_easy_perform(curl);
    char error_buffer[CURL_ERROR_SIZE] = {};
    (void)error_buffer;
    std::fclose(ctx.file);
    long http_code = 0;
    ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    ::curl_easy_cleanup(curl);
    if (code != CURLE_OK) {
        std::filesystem::remove(part_path, ec);
        result.error = std::string("download failed (") + ::curl_easy_strerror(code) +
                       ", http " + std::to_string(http_code) + ")";
        return result;
    }

    bool hash_ok = false;
    const std::string digest = lwf_sha256::HexDigestOfFile(part_path, hash_ok);
    if (!hash_ok || LowerHex(digest) != LowerHex(sha256)) {
        std::filesystem::remove(part_path, ec);
        result.error = "sha256 mismatch - the download did not match its pin and was removed";
        return result;
    }
    std::error_code rename_ec;
    std::filesystem::rename(part_path, dest_path, rename_ec);
    if (rename_ec) {
        std::filesystem::remove(part_path, ec);
        result.error = "verified, but could not move the file into place: " + rename_ec.message();
        return result;
    }
    lwf::Log::Info("model download verified (sha256 ok): " + dest_path);
    result.ok = true;
    result.path = dest_path;
    return result;
}

#else  // !LWF_HAVE_CURL

Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress) {
    (void)url;
    (void)progress;
    (void)sha256;
    Result result;
    result.error =
        "this build has no downloader (libcurl dev headers were absent at configure "
        "time). Install libcurl4-openssl-dev, rebuild (see docs/UBUNTU_DEPS.md), or "
        "download the model manually into " +
        dest_path;
    return result;
}

#endif  // LWF_HAVE_CURL

}  // namespace lwf::download
