#include "os/LinuxDownloader.h"

#include "core/Log.h"
#include "core/Sha256.h"

#include <sys/statvfs.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

#ifdef LWF_HAVE_CURL
#include <curl/curl.h>
#endif

namespace lwf::download {

// --- D-11 (R15-6) decision helpers ------------------------------------------
// Pure, curl-free helpers compiled in EVERY configuration: lwf_tests builds
// this file without LWF_HAVE_CURL and drives them directly
// (tests/test_linux_downloader.cpp), so they must not touch curl types.

std::uint64_t ComputeResumeOffset(std::uint64_t existing_bytes,
                                  std::uint64_t header_total) {
    if (header_total > 0 && existing_bytes > header_total) {
        return 0;  // stale partial from another artifact: restart, never resume
    }
    return existing_bytes;
}

std::uint64_t ExistingPartBytes(const std::string& part_path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(part_path, ec)) {
        return 0;
    }
    const std::uintmax_t size = std::filesystem::file_size(part_path, ec);
    if (ec) {
        return 0;
    }
    return static_cast<std::uint64_t>(size);
}

bool ShouldAttemptDiskPreflight(std::uint64_t expected_total) {
    return expected_total > 0;
}

DiskPreflight EvaluateDiskPreflight(std::uint64_t free_bytes,
                                    std::uint64_t expected_total) {
    if (expected_total == 0) {
        // Unknown size: the documented kPreflightMinFreeBytes floor is the
        // margin (header comment explains why a floor and not strict >).
        return free_bytes >= kPreflightMinFreeBytes ? DiskPreflight::kProceed
                                                    : DiskPreflight::kInsufficient;
    }
    // Strictly greater: the difference is the safety margin, and it also
    // absorbs filesystem block rounding (statvfs counts whole blocks).
    return free_bytes > expected_total ? DiskPreflight::kProceed
                                       : DiskPreflight::kInsufficient;
}

ResumeRecovery PlanResumeRecovery(bool resume_attempted, bool perform_ok,
                                  long http_code, bool range_rejected) {
    if (!resume_attempted) {
        // A fresh attempt has no resume state to recover: any completed
        // transfer proceeds to the hash gate, any failure is final.
        return perform_ok ? ResumeRecovery::kProceed : ResumeRecovery::kFail;
    }
    if (perform_ok) {
        // 206 Partial Content is the only success that means the server
        // honored the range; anything else (in practice a full-body 200)
        // leaves the appended .part corrupt.
        return http_code == 206 ? ResumeRecovery::kProceed
                                : ResumeRecovery::kRestartFresh;
    }
    // Failure: only a range rejection is recoverable - the .part may
    // already be complete (a resume request at exactly the file size
    // answers 416).
    return range_rejected ? ResumeRecovery::kVerifyExistingPart
                          : ResumeRecovery::kFail;
}

bool Available() {
#ifdef LWF_HAVE_CURL
    return true;
#else
    return false;
#endif
}

#ifdef LWF_HAVE_CURL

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

struct FetchContext {
    FILE* file = nullptr;
    CURL* curl = nullptr;  // R10-6: the easy handle, for Content-Length queries
    std::function<void(const Progress&)> progress;
    std::uint64_t downloaded = 0;
    std::uint64_t total = 0;  // R10-6: Content-Length once known; 0 = unknown
    // D-11 (R15-6): resumed mirrors whether THIS attempt asked the server
    // for a range; resume_offset is the byte prefix already in the .part,
    // so the 206 Content-Length (which carries only the remaining bytes)
    // can be turned back into absolute Progress totals; disk_checked keeps
    // the free-space re-check to one statvfs per transfer; callback_error
    // carries the preflight message when this callback aborts the transfer.
    bool resumed = false;
    std::uint64_t resume_offset = 0;
    bool disk_checked = false;
    std::string stat_dir;
    std::string callback_error;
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
        p.total_bytes = ctx->total;
        ctx->progress(p);
    }
    return bytes;
}

int ProgressCallback(void* userdata, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    // Cancellation is not part of the v1 surface; keep the transfer moving.
    // R10-6: this is where the transfer size is learned. The xferinfo totals
    // are 0 for every transfer whose size is unknown (chunked), so ask the
    // easy handle for the header's Content-Length; anything positive is
    // cached in ctx->total and surfaced by WriteCallback's progress reports.
    // D-1 (R24-5): the _T variant (curl_off_t) replaces the double variant
    // deprecated in 7.55.0 - same semantics, negative means unknown.
    FetchContext* ctx = static_cast<FetchContext*>(userdata);
    curl_off_t content_length = -1;
    if (ctx->curl != nullptr &&
        ::curl_easy_getinfo(ctx->curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T,
                            &content_length) == CURLE_OK &&
        content_length > 0) {
        // D-11 (R15-6): a 206 answer reports only the REMAINING bytes; the
        // resumed prefix is added back so Progress stays absolute.
        ctx->total = static_cast<std::uint64_t>(content_length) +
                     (ctx->resumed ? ctx->resume_offset : 0);
    }
    // D-11 (R15-6): the free-space re-check runs exactly once per transfer,
    // and only once a size is known. A failing statvfs is not fatal - the
    // write path surfaces the real error; the check exists to fail early
    // and clearly instead of mid-write.
    if (!ctx->disk_checked && ShouldAttemptDiskPreflight(ctx->total)) {
        ctx->disk_checked = true;
        const std::uint64_t still_to_write =
            ctx->downloaded < ctx->total ? ctx->total - ctx->downloaded : 0;
        if (still_to_write > 0) {
            struct statvfs vfs {};
            if (::statvfs(ctx->stat_dir.c_str(), &vfs) == 0) {
                const std::uint64_t free_bytes =
                    static_cast<std::uint64_t>(vfs.f_bavail) *
                    static_cast<std::uint64_t>(vfs.f_frsize);
                if (EvaluateDiskPreflight(free_bytes, still_to_write) ==
                    DiskPreflight::kInsufficient) {
                    ctx->callback_error =
                        "not enough free space on " + ctx->stat_dir + ": " +
                        std::to_string(free_bytes) + " bytes available, " +
                        std::to_string(still_to_write) + " bytes still to download";
                    return 1;  // aborts the transfer (CURLE_ABORTED_BY_CALLBACK)
                }
            }
        }
    }
    return 0;
}

}  // namespace

Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress,
             std::uint64_t expected_size) {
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

    // D-11 (R15-6): disk preflight BEFORE the host is contacted. A known
    // size (e.g. a size-aware caller passing the models.json size) gets
    // the strict free > size rule; an unknown size gets the documented
    // kPreflightMinFreeBytes floor. A statvfs failure itself is not fatal:
    // the preflight only exists to fail early and clearly, the write path
    // still reports real write errors.
    const std::filesystem::path dest_dir =
        std::filesystem::path(dest_path).parent_path();
    const std::string stat_dir =
        dest_dir.empty() ? std::string(".") : dest_dir.string();
    struct statvfs vfs {};
    if (::statvfs(stat_dir.c_str(), &vfs) == 0) {
        const std::uint64_t free_bytes =
            static_cast<std::uint64_t>(vfs.f_bavail) *
            static_cast<std::uint64_t>(vfs.f_frsize);
        if (EvaluateDiskPreflight(free_bytes, expected_size) ==
            DiskPreflight::kInsufficient) {
            result.error =
                "not enough free space on " + stat_dir + ": " +
                std::to_string(free_bytes) + " bytes available, " +
                (expected_size > 0
                     ? "the download needs " + std::to_string(expected_size)
                     : "at least " + std::to_string(kPreflightMinFreeBytes) +
                           " required (download size unknown)");
            return result;
        }
    }

    // D-11 (R15-6): resume an interrupted .part instead of restarting from
    // byte 0. The offset seeds ctx.downloaded so Progress reports stay
    // absolute; a stale partial larger than a known total restarts instead.
    const std::uint64_t resume_offset =
        ComputeResumeOffset(ExistingPartBytes(part_path), expected_size);
    if (resume_offset > 0) {
        lwf::Log::Info("resuming an interrupted download: " + part_path + " has " +
                       std::to_string(resume_offset) +
                       " bytes, asking the server for the rest");
    }

    // The host is logged BEFORE the first byte leaves the machine (FR-03:
    // consent surface names the host; audits can see the contact).
    lwf::Log::Info("downloading model from " + HostOf(url) + " (" +
                   std::to_string(resume_offset) + " bytes so far, verifying sha256 " +
                   sha256.substr(0, 12) + "..)");

    // D-11 (R15-6): at most two transfers - the (possibly resumed) attempt,
    // then one clean truncated restart if the server turned out to ignore
    // ranges or the resumed prefix failed its pin.
    bool resumed = resume_offset > 0;
    for (int attempt = 0; attempt < 2; ++attempt) {
        FetchContext ctx;
        ctx.resumed = resumed;
        ctx.resume_offset = resumed ? resume_offset : 0;
        ctx.stat_dir = stat_dir;
        ctx.file = std::fopen(part_path.c_str(), resumed ? "ab" : "wb");
        if (ctx.file == nullptr) {
            result.error = "could not open " + part_path + " for writing";
            return result;
        }
        ctx.progress = progress;
        ctx.downloaded = resumed ? resume_offset : 0;

        CURL* curl = ::curl_easy_init();
        if (curl == nullptr) {
            std::fclose(ctx.file);
            // D-11 (R15-6): the failure is unrelated to the .part content;
            // it stays behind as valid resume state for the next attempt.
            result.error = "curl_easy_init failed";
            return result;
        }
        ::curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        ::curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, WriteCallback);
        ::curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
        ::curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        ::curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, ProgressCallback);
        ::curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &ctx);
        ::curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        // R10-1: a stalled server must not hang `model install` forever. The
        // connect phase gets a hard cap, and a transfer that keeps delivering
        // less than 1 KiB/s for 30 s aborts (CURLE_OPERATION_TIMEDOUT) into
        // the failure path with an honest error - D-11 (R15-6) now keeps the
        // partial .part behind so the next attempt resumes instead of
        // restarting from byte 0.
        ::curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        ::curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
        ::curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
        // Pinned TLS expectations: no downgrade, no silent retries, no
        // credentials - a plain anonymous HTTPS GET of a public model file.
        ::curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "https");
        ::curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "https");
        ::curl_easy_setopt(curl, CURLOPT_USERAGENT, "local-wisper-flow");
        ::curl_easy_setopt(curl, CURLOPT_FAILONERROR, 1L);
        // D-11 (R15-6): ask the server for the bytes after the interrupted
        // prefix. A server that answers a range request with a full body is
        // detected via the response code below and restarts truncated.
        if (resumed) {
            ::curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                               static_cast<curl_off_t>(resume_offset));
        }
        ctx.curl = curl;  // R10-6: ProgressCallback reads Content-Length from it
        const CURLcode code = ::curl_easy_perform(curl);
        char error_buffer[CURL_ERROR_SIZE] = {};
        (void)error_buffer;
        std::fclose(ctx.file);
        long http_code = 0;
        ::curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
        ::curl_easy_cleanup(curl);

        // D-11 (R15-6): range rejections surface under FAILONERROR as
        // CURLE_HTTP_RETURNED_ERROR with HTTP 416, as CURLE_RANGE_ERROR
        // ("RANGE command did not work"), or as CURLE_BAD_DOWNLOAD_RESUME.
        const bool range_rejected =
            code == CURLE_RANGE_ERROR || code == CURLE_BAD_DOWNLOAD_RESUME ||
            (code == CURLE_HTTP_RETURNED_ERROR && http_code == 416);
        const ResumeRecovery recovery =
            PlanResumeRecovery(resumed, code == CURLE_OK, http_code, range_rejected);

        if (recovery == ResumeRecovery::kRestartFresh) {
            // The server ignored the Range request and sent the whole body
            // (HTTP 200): the appended .part mixes the old prefix with a
            // full copy and can never pass the hash gate. Truncate (the
            // next iteration opens "wb") and restart once.
            lwf::Log::Info("server answered a resume request with http " +
                           std::to_string(http_code) +
                           " - restarting the download from byte 0");
            resumed = false;
            continue;
        }
        if (recovery == ResumeRecovery::kFail) {
            // D-11 (R15-6): the .part stays - it is exactly the resume seed
            // the next attempt needs, and the sha256 gate below still
            // protects every accepted file.
            if (ctx.callback_error.empty()) {
                result.error = std::string("download failed (") +
                               ::curl_easy_strerror(code) + ", http " +
                               std::to_string(http_code) + "); partial file kept at " +
                               part_path + ", the next attempt resumes from it";
            } else {
                result.error = ctx.callback_error + "; partial file kept at " +
                               part_path + ", the next attempt resumes from it";
            }
            return result;
        }

        // kProceed (a completed transfer) and kVerifyExistingPart (the
        // range was rejected and the .part may already be the complete
        // file - verify instead of re-downloading): the sha256 gate decides.
        bool hash_ok = false;
        const std::string digest = lwf_sha256::HexDigestOfFile(part_path, hash_ok);
        if (!hash_ok || LowerHex(digest) != LowerHex(sha256)) {
            if (resumed) {
                // D-11 (R15-6): a resumed prefix that fails its pin is stale
                // or corrupt - one clean truncated restart is cheaper than
                // failing the install. A FRESH transfer that fails its pin
                // is a server-side artifact problem: a retry would return
                // identical bytes, so the file is removed and reported
                // honestly.
                lwf::Log::Info("resumed .part failed its sha256 pin - restarting the "
                               "download from byte 0");
                resumed = false;
                continue;
            }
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
    // Unreachable while every iteration either returns or clears `resumed`
    // (attempt two cannot restart again); kept so the function always
    // returns a Result.
    result.error = "download did not complete after the resume fallback";
    return result;
}

#else  // !LWF_HAVE_CURL

Result Fetch(const std::string& url, const std::string& dest_path,
             const std::string& sha256,
             const std::function<void(const Progress&)>& progress,
             std::uint64_t expected_size) {
    (void)url;
    (void)progress;
    (void)sha256;
    (void)expected_size;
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
