#pragma once
#include "types.h"
#include <array>
#include <atomic>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace smt {
/// Builds made by the release workflow (SMT_PUBLIC_RELEASE): only they update themselves and send crash reports.
inline constexpr bool publicRelease = SMT_PUBLIC_RELEASE != 0;

/// One archive of a release for one platform, as release.json lists it.
struct ReleaseFile {
    std::string os;    ///< windows, linux
    std::string arch;  ///< x86_64
    std::string name;  ///< the release asset's file name, a tar.xz
    u64 size = 0;
    std::string sha256;  ///< 64 lowercase hex digits
};

/// release.json (format 1): the newest release and its archives.
struct Release {
    std::string version;  ///< X.Y.Z
    std::string notes;
    std::vector<ReleaseFile> files;
};

using Ed25519Key = std::array<u8, 32>;
/// The key release.json is signed with; its private half is the RELEASE_SIGNING_KEY secret of the repository.
extern const Ed25519Key releasePublicKey;
/// The platform this build updates: "windows" or "linux", and "x86_64".
extern const char *const updateOs;
extern const char *const updateArch;

/// Reads release.json. @return the release, or nothing with `error` set
std::optional<Release> parseRelease(std::string_view json, std::string &error);
/// Whether `signature` (base64 of 64 bytes) is `key`'s Ed25519 signature of exactly `message`.
bool verifySignature(std::span<const u8> message, std::string_view signature, const Ed25519Key &key);
/// Whether `version` is X.Y.Z with nothing after it; dev builds (X.Y.Z-N-gHASH, X.Y.Z-dev+HASH) never update.
bool isReleaseVersion(std::string_view version);
/// <0, 0 or >0 as release version a is older than, the same as or newer than b.
s32 compareVersions(std::string_view a, std::string_view b);
/// The archive for os and arch, or null.
const ReleaseFile *findReleaseFile(const Release &release, std::string_view os, std::string_view arch);
/// Unpacks a tar.xz into `folder`, dropping the archive's top folder. Names with "..", absolute paths, backslashes or
/// colons are refused. @return an error, empty on success
std::string unpackTarXz(std::span<const u8> archive, const std::filesystem::path &folder);

/// The update folder beside the executable: staged/ (the unpacked next release, complete once ready.txt holds its
/// version) and old/ (the files an install replaced, deleted at the next start).
struct UpdateFolder {
    std::filesystem::path exeDir;
    std::filesystem::path getRoot() const { return exeDir / ".update"; }
    std::filesystem::path getStaged() const { return getRoot() / "staged"; }
    std::filesystem::path getReady() const { return getRoot() / "ready.txt"; }
    std::filesystem::path getOld() const { return getRoot() / "old"; }
};

/// The version staged and ready to install, empty when none.
std::string getStagedVersion(const UpdateFolder &folder);
/// Moves the staged release's files (its release-files.txt) over the installed ones; the replaced files, and the
/// installed files the new release no longer has, go to old/. The running executable can be among them: it is
/// renamed, not deleted. A failed move puts back what was moved. @return an error, empty on success
std::string installStagedUpdate(const UpdateFolder &folder);
/// Deletes the staged release, after an install failed.
void discardStagedUpdate(const UpdateFolder &folder);
/// Deletes old/ and a staging folder left by a cut-off download. Errors are ignored: a file still open stays for the
/// next start.
void cleanUpdateFolder(const UpdateFolder &folder);

/// Downloads `url` into `out`. @return an error, empty on success
using FetchFunction = std::function<std::string(const std::string &url, std::vector<u8> &out, std::stop_token stop)>;

/// Where an update check finds release.json and the archives.
struct UpdateSource {
    std::string releaseUrl;  ///< release.json; its signature is at releaseUrl + ".sig"
    std::string downloadUrl; ///< archives at downloadUrl + "v" + version + "/" + name
};
/// The latest release of the GitHub repository.
UpdateSource getGitHubSource();
/// release.json and v<version>/ archives in a local folder (tests).
UpdateSource getFolderSource(const std::filesystem::path &folder);
/// A FetchFunction that reads a local file.
std::string fetchFile(const std::string &path, std::vector<u8> &out, std::stop_token stop);

/// What an update check found: a newer release staged and ready, or why not.
struct UpdateResult {
    std::string readyVersion;  ///< staged and ready to install, empty when not
    std::string notes;
    std::string error;         ///< why the check failed, empty when it did not
};

/// Checks for a release newer than `currentVersion`, downloads it, checks its size and SHA-256 and stages it.
UpdateResult checkForUpdate(const UpdateFolder &folder, std::string_view currentVersion, const UpdateSource &source,
    const FetchFunction &fetch, const Ed25519Key &key, std::stop_token stop);

/// Runs checkForUpdate on a thread of its own; the window polls takeReady.
class UpdateCheck {
public:
    void start(const UpdateFolder &folder, std::string currentVersion, UpdateSource source, FetchFunction fetch,
        const Ed25519Key &key);
    /// The release that became ready since the last call, once.
    std::optional<UpdateResult> takeReady();
    /// Whether a check is running.
    bool isRunning() const { return running.load(); }
    /// Stops a running check and waits for it.
    void stop();

private:
    std::mutex lock;
    std::optional<UpdateResult> ready;
    std::atomic<bool> running = false;
    std::jthread thread;
};

/// The full path of the running executable.
std::filesystem::path getExePath();
#ifdef _WIN32
/// The command line that starts `exe` with `args` (args[0] excluded), each quoted for CommandLineToArgvW.
std::wstring getCommandLine(const std::filesystem::path &exe, std::span<char *const> args);
#endif
/// Starts `exe` with `args` (args[0] excluded) as a new process that outlives this one. @return an error, empty on success
std::string startProcess(const std::filesystem::path &exe, std::span<char *const> args);
/// Waits until `parent`, the process that started this one, has ended, at most `milliseconds`.
void waitForParentExit(u32 parent, u32 milliseconds);
}
