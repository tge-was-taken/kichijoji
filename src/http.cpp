#include "http.h"
#include "config.h"
#include "version.h"
#include <format>
#include <mutex>
#ifdef _WIN32
#include <windows.h>
#include <winhttp.h>
#else
#include <dlfcn.h>
#endif

namespace smt {
namespace {
constexpr u64 maxResponseSize = 512ull << 20;
constexpr u32 connectSeconds = 15;
constexpr u32 stallSeconds = 30;

std::string getUserAgent() { return std::string(appId) + "/" + smtVersion; }

#ifdef _WIN32
struct InternetHandle {
    HINTERNET handle = nullptr;
    InternetHandle(HINTERNET h) : handle(h) {}
    ~InternetHandle() {
        if (handle)
            WinHttpCloseHandle(handle);
    }
    InternetHandle(const InternetHandle &) = delete;
    InternetHandle &operator=(const InternetHandle &) = delete;
    operator HINTERNET() const { return handle; }
};

std::wstring widen(const std::string &text) {
    std::wstring out(MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<s32>(text.size()), nullptr, 0), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.data(), static_cast<s32>(text.size()), out.data(), static_cast<s32>(out.size()));
    return out;
}

std::string getWinHttpError(const char *call) { return std::format("{}: error {}", call, GetLastError()); }
#else
constexpr u32 maxRedirects = 8;

// libcurl's ABI: option numbers and calls from curl.h, loaded with dlopen so the game does not need it to start.
using Curl = void;
struct CurlList;
enum CurlOption : s32 {
    curlWriteData = 10001, curlUrl = 10002, curlPostFields = 10015, curlUserAgent = 10018, curlLowSpeedLimit = 19,
    curlLowSpeedTime = 20, curlHttpHeader = 10023, curlNoProgress = 43, curlFailOnError = 45, curlPost = 47,
    curlFollowLocation = 52, curlXferInfoData = 10057, curlMaxRedirs = 68, curlConnectTimeout = 78, curlNoSignal = 99,
    curlPostFieldSizeLarge = 30120, curlProtocols = 181, curlRedirProtocols = 182, curlWriteFunction = 20011,
    curlXferInfoFunction = 20219,
};
// curl_easy_setopt reads a C long for these options.
using CurlLong = long;
constexpr CurlLong curlProtoHttps = 1 << 1;
constexpr CurlLong curlGlobalDefault = 3;

struct CurlCalls {
    s32 (*globalInit)(CurlLong);
    Curl *(*easyInit)();
    s32 (*easySetopt)(Curl *, CurlOption, ...);
    s32 (*easyPerform)(Curl *);
    void (*easyCleanup)(Curl *);
    const char *(*easyStrerror)(s32);
    CurlList *(*slistAppend)(CurlList *, const char *);
    void (*slistFreeAll)(CurlList *);
};

const CurlCalls *loadCurl(std::string &error) {
    static CurlCalls calls{};
    static std::string loadError;
    static std::once_flag once;
    std::call_once(once, [] {
        void *library = nullptr;
        for (const char *name : {"libcurl.so.4", "libcurl-gnutls.so.4", "libcurl.so"})
            if ((library = dlopen(name, RTLD_NOW | RTLD_LOCAL)))
                break;
        if (!library) {
            loadError = "libcurl.so.4 is not installed";
            return;
        }
        auto load = [&](auto &call, const char *name) {
            call = reinterpret_cast<std::remove_reference_t<decltype(call)>>(dlsym(library, name));
            if (!call)
                loadError = std::string("libcurl has no ") + name;
        };
        load(calls.globalInit, "curl_global_init");
        load(calls.easyInit, "curl_easy_init");
        load(calls.easySetopt, "curl_easy_setopt");
        load(calls.easyPerform, "curl_easy_perform");
        load(calls.easyCleanup, "curl_easy_cleanup");
        load(calls.easyStrerror, "curl_easy_strerror");
        load(calls.slistAppend, "curl_slist_append");
        load(calls.slistFreeAll, "curl_slist_free_all");
        if (loadError.empty() && calls.globalInit(curlGlobalDefault) != 0)
            loadError = "curl_global_init failed";
    });
    error = loadError;
    return loadError.empty() ? &calls : nullptr;
}

struct Transfer {
    std::vector<u8> *out;
    std::stop_token stop;
    bool tooLarge = false;
};

size_t onCurlData(char *data, size_t size, size_t count, void *context) {
    auto *transfer = static_cast<Transfer *>(context);
    const size_t bytes = size * count;
    if (transfer->out->size() + bytes > maxResponseSize) {
        transfer->tooLarge = true;
        return 0;
    }
    transfer->out->insert(transfer->out->end(), data, data + bytes);
    return bytes;
}

s32 onCurlProgress(void *context, s64, s64, s64, s64) {
    return static_cast<Transfer *>(context)->stop.stop_requested() ? 1 : 0;
}
#endif
}

std::string sendHttp(const HttpRequest &request, std::vector<u8> &out, std::stop_token stop) {
    out.clear();
#ifdef _WIN32
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    const std::wstring url = widen(request.url);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS)
        return std::format("{}: not an https URL: {}", __func__, request.url);
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const std::wstring path = std::wstring(parts.lpszUrlPath, parts.dwUrlPathLength) +
        std::wstring(parts.lpszExtraInfo ? parts.lpszExtraInfo : L"", parts.dwExtraInfoLength);
    InternetHandle session(WinHttpOpen(widen(getUserAgent()).c_str(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0));
    if (!session)
        return getWinHttpError("WinHttpOpen");
    WinHttpSetTimeouts(session, 0, connectSeconds * 1000, stallSeconds * 1000, stallSeconds * 1000);
    InternetHandle connection(WinHttpConnect(session, host.c_str(), parts.nPort, 0));
    if (!connection)
        return getWinHttpError("WinHttpConnect");
    InternetHandle handle(WinHttpOpenRequest(connection, request.body.empty() ? L"GET" : L"POST", path.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    if (!handle)
        return getWinHttpError("WinHttpOpenRequest");
    std::wstring headers;
    for (const std::string &header : request.headers)
        headers += widen(header) + L"\r\n";
    if (!WinHttpSendRequest(handle, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(),
            static_cast<DWORD>(headers.size()), const_cast<u8 *>(request.body.data()),
            static_cast<DWORD>(request.body.size()), static_cast<DWORD>(request.body.size()), 0))
        return getWinHttpError("WinHttpSendRequest");
    if (!WinHttpReceiveResponse(handle, nullptr))
        return getWinHttpError("WinHttpReceiveResponse");
    DWORD status = 0, size = sizeof(status);
    if (!WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
            &status, &size, WINHTTP_NO_HEADER_INDEX))
        return getWinHttpError("WinHttpQueryHeaders");
    if (status >= 400)
        return std::format("{}: HTTP {} for {}", __func__, status, request.url);
    for (;;) {
        if (stop.stop_requested())
            return std::format("{}: stopped", __func__);
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(handle, &available))
            return getWinHttpError("WinHttpQueryDataAvailable");
        if (available == 0)
            break;
        if (out.size() + available > maxResponseSize)
            return std::format("{}: response too large", __func__);
        const size_t used = out.size();
        out.resize(used + available);
        DWORD read = 0;
        if (!WinHttpReadData(handle, out.data() + used, available, &read))
            return getWinHttpError("WinHttpReadData");
        out.resize(used + read);
    }
    return {};
#else
    std::string error;
    const CurlCalls *curl = loadCurl(error);
    if (!curl)
        return std::format("{}: {}", __func__, error);
    Curl *handle = curl->easyInit();
    if (!handle)
        return std::format("{}: curl_easy_init failed", __func__);
    CurlList *headers = nullptr;
    for (const std::string &header : request.headers)
        headers = curl->slistAppend(headers, header.c_str());
    Transfer transfer{&out, stop};
    const std::string agent = getUserAgent();
    curl->easySetopt(handle, curlUrl, request.url.c_str());
    curl->easySetopt(handle, curlProtocols, curlProtoHttps);
    curl->easySetopt(handle, curlRedirProtocols, curlProtoHttps);
    curl->easySetopt(handle, curlFollowLocation, CurlLong{1});
    curl->easySetopt(handle, curlMaxRedirs, static_cast<CurlLong>(maxRedirects));
    curl->easySetopt(handle, curlFailOnError, CurlLong{1});
    curl->easySetopt(handle, curlNoSignal, CurlLong{1});
    curl->easySetopt(handle, curlUserAgent, agent.c_str());
    curl->easySetopt(handle, curlConnectTimeout, static_cast<CurlLong>(connectSeconds));
    curl->easySetopt(handle, curlLowSpeedLimit, CurlLong{1});
    curl->easySetopt(handle, curlLowSpeedTime, static_cast<CurlLong>(stallSeconds));
    curl->easySetopt(handle, curlWriteFunction, onCurlData);
    curl->easySetopt(handle, curlWriteData, &transfer);
    curl->easySetopt(handle, curlNoProgress, CurlLong{0});
    curl->easySetopt(handle, curlXferInfoFunction, onCurlProgress);
    curl->easySetopt(handle, curlXferInfoData, &transfer);
    if (headers)
        curl->easySetopt(handle, curlHttpHeader, headers);
    if (!request.body.empty()) {
        curl->easySetopt(handle, curlPost, CurlLong{1});
        curl->easySetopt(handle, curlPostFields, request.body.data());
        curl->easySetopt(handle, curlPostFieldSizeLarge, static_cast<s64>(request.body.size()));
    }
    const s32 result = curl->easyPerform(handle);
    curl->easyCleanup(handle);
    if (headers)
        curl->slistFreeAll(headers);
    if (transfer.tooLarge)
        return std::format("{}: response too large", __func__);
    if (result != 0)
        return std::format("{}: {}: {}", __func__, request.url, curl->easyStrerror(result));
    return {};
#endif
}

std::string fetchHttp(const std::string &url, std::vector<u8> &out, std::stop_token stop) {
    return sendHttp({url, {}, {}}, out, stop);
}
}
