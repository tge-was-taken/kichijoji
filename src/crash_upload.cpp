#include "crash_upload.h"
#include "config.h"
#if SMT_PUBLIC_RELEASE
#include "crash.h"
#include "http.h"
#include "log.h"
#include "scrub.h"
#include "update.h"
#include "version.h"
#include <cstring>
#include <filesystem>
#include <sentry.h>
#include <vector>
#endif

namespace smt {
#if SMT_PUBLIC_RELEASE
namespace {
bool started = false;

/// Removes the user and server name from the event and scrubs every string in it, through its JSON text.
sentry_value_t scrubEvent(sentry_value_t event) {
    sentry_value_remove_by_key(event, "server_name");
    sentry_value_remove_by_key(event, "user");
    char *json = sentry_value_to_json(event);
    if (!json)
        return event;
    const u32 length = static_cast<u32>(std::strlen(json));
    std::vector<char> scrubbed(length + 1);
    scrubbed.resize(scrubPersonalData(json, length, scrubbed.data(), static_cast<u32>(scrubbed.size())) + 1);
    sentry_free(json);
    const sentry_value_t result = sentry_value_from_json(scrubbed.data(), scrubbed.size() - 1);
    if (sentry_value_is_null(result))
        return event;
    sentry_value_decref(event);
    return result;
}

sentry_value_t dropPersonalData(sentry_value_t event, sentry_hint_t *, void *) { return scrubEvent(event); }

sentry_value_t dropPersonalDataOnCrash(const sentry_ucontext_t *, sentry_value_t event, sentry_hint_t *, void *) {
    return scrubEvent(event);
}

void sendCrashMessage(const char *cause) {
    sentry_value_t event = sentry_value_new_message_event(SENTRY_LEVEL_FATAL, "crash", cause);
    sentry_value_t tags = sentry_value_new_object();
    sentry_value_set_by_key(tags, "crash.kind", sentry_value_new_string(std::strncmp(cause, "hang", 4) == 0 ? "hang" : "terminate"));
    sentry_value_set_by_key(event, "tags", tags);
    sentry_capture_event(event);
    sentry_flush(3000);
}

void sendWarningMessage(const char *cause) {
    sentry_value_t event = sentry_value_new_message_event(SENTRY_LEVEL_WARNING, "null access", cause);
    sentry_value_t tags = sentry_value_new_object();
    sentry_value_set_by_key(tags, "crash.kind", sentry_value_new_string("null-access"));
    sentry_value_set_by_key(event, "tags", tags);
    sentry_capture_event(event);
}

#ifndef _WIN32
// The Linux build has no transport of its own: events go out through sendHttp. crashpad_handler sends minidumps.
struct Endpoint {
    std::string url;
    std::string auth;
};

/// The envelope endpoint of a DSN "https://KEY@HOST/PROJECT". @return false when the DSN has another form
bool parseDsn(std::string_view dsn, Endpoint &out) {
    const std::size_t scheme = dsn.find("://"), at = dsn.find('@'), slash = dsn.rfind('/');
    if (scheme == dsn.npos || at == dsn.npos || slash == dsn.npos || at < scheme || slash < at)
        return false;
    const std::string_view key = dsn.substr(scheme + 3, at - scheme - 3), host = dsn.substr(at + 1, slash - at - 1);
    out.url = std::string(dsn.substr(0, scheme + 3)) + std::string(host) + "/api/" + std::string(dsn.substr(slash + 1)) +
        "/envelope/";
    out.auth = "X-Sentry-Auth: Sentry sentry_version=7, sentry_key=" + std::string(key) + ", sentry_client=" + std::string(appId) + "/" + smtVersion;
    return true;
}

void sendEnvelope(sentry_envelope_t *envelope, void *state) {
    const auto &endpoint = *static_cast<const Endpoint *>(state);
    std::size_t size = 0;
    char *data = sentry_envelope_serialize(envelope, &size);
    sentry_envelope_free(envelope);
    if (!data)
        return;
    const HttpRequest request{endpoint.url, {endpoint.auth, "Content-Type: application/x-sentry-envelope"},
        {reinterpret_cast<const u8 *>(data), size}};
    std::vector<u8> response;
    if (const std::string error = sendHttp(request, response, {}); !error.empty())
        logWarning("%s: %s", __func__, error.c_str());
    sentry_free(data);
}

Endpoint endpoint;
#endif
}

bool startCrashUpload(const std::string &logDir) {
    if (started || logDir.empty())
        return started;
    const std::filesystem::path logs(logDir), lastCrash = logs / lastCrashName, lastLog = logs / lastLogName;
    std::error_code error;
    std::filesystem::remove(lastCrash, error);
    std::filesystem::remove(lastLog, error);
    sentry_options_t *options = sentry_options_new();
    if (!sentry_options_get_dsn(options))    // SENTRY_DSN, for the tests
        sentry_options_set_dsn(options, SMT_SENTRY_DSN);
    sentry_options_set_release(options, (std::string(appId) + "@" + smtVersion).c_str());
    sentry_options_set_auto_session_tracking(options, 0);
    sentry_options_set_before_send(options, dropPersonalData, nullptr);
    sentry_options_set_on_crash(options, dropPersonalDataOnCrash, nullptr);
#ifdef _WIN32
    sentry_options_set_handler_pathw(options, (getExePath().parent_path() / "crashpad_handler.exe").c_str());
    sentry_options_set_database_pathw(options, (logs / "crash-uploads").c_str());
    sentry_options_add_attachmentw(options, lastCrash.c_str());
    sentry_options_add_attachmentw(options, lastLog.c_str());
#else
    sentry_options_set_handler_path(options, (getExePath().parent_path() / "crashpad_handler").c_str());
    sentry_options_set_database_path(options, (logs / "crash-uploads").c_str());
    sentry_options_add_attachment(options, lastCrash.c_str());
    sentry_options_add_attachment(options, lastLog.c_str());
    if (!parseDsn(sentry_options_get_dsn(options), endpoint)) {
        logWarning("%s: bad DSN", __func__);
        sentry_options_free(options);
        return false;
    }
    sentry_transport_t *transport = sentry_transport_new(sendEnvelope);
    sentry_transport_set_state(transport, &endpoint);
    sentry_options_set_transport(options, transport);
#endif
    if (sentry_init(options) != 0) {
        logWarning("%s: sentry_init failed", __func__);
        return false;
    }
    takeBackCrashHandlers();
    setCrashUpload(sendCrashMessage, sendWarningMessage);
    started = true;
    logInfo("crash reports on");
    return true;
}

void stopCrashUpload() {
    if (!started)
        return;
    setCrashUpload(nullptr, nullptr);
    sentry_close();
    started = false;
}
#else
bool startCrashUpload(const std::string &) { return false; }
void stopCrashUpload() {}
#endif
}
