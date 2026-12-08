#include "scrub.h"
#include <cstdlib>
#include <cstring>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace smt {
namespace {
constexpr u32 maxName = 128, minName = 3;
char userText[maxName];
char hostText[maxName];

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }
bool isAlnum(char c) { return (c >= '0' && c <= '9') || (lower(c) >= 'a' && lower(c) <= 'z'); }
bool isEmailChar(char c) { return isAlnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-'; }
bool isDomainChar(char c) { return isAlnum(c) || c == '.' || c == '-'; }

void copyName(char *to, std::string_view name) {
    if (name.size() < minName || name.size() >= maxName)
        to[0] = 0;
    else {
        std::memcpy(to, name.data(), name.size());
        to[name.size()] = 0;
    }
}

bool isMatchAt(const char *text, u32 length, u32 at, const char *word) {
    const u32 count = static_cast<u32>(std::strlen(word));
    if (at + count > length)
        return false;
    for (u32 i = 0; i < count; ++i)
        if (lower(text[at + i]) != lower(word[i]))
            return false;
    return true;
}

bool matchesName(const char *text, u32 length, u32 at, const char *name) {
    if (!name[0] || !isMatchAt(text, length, at, name))
        return false;
    const u32 end = at + static_cast<u32>(std::strlen(name));
    return (at == 0 || !isAlnum(text[at - 1])) && (end >= length || !isAlnum(text[end]));
}

/// Length of a path separator at `at` (a slash, a backslash, or a backslash doubled in JSON), else 0
u32 getSeparatorLength(const char *text, u32 length, u32 at) {
    if (at >= length)
        return 0;
    if (text[at] == '/')
        return 1;
    if (text[at] != '\\')
        return 0;
    return at + 1 < length && text[at + 1] == '\\' ? 2 : 1;
}

/// Length of the prefix before a user name: "C:\Users\", "/home/", "/Users/" at `at`, else 0
u32 getHomePrefixLength(const char *text, u32 length, u32 at) {
    if (at > 0 && isAlnum(text[at - 1]))
        return 0;
    u32 i = at;
    if (i + 1 < length && isAlnum(text[i]) && text[i + 1] == ':' && getSeparatorLength(text, length, i + 2)) {
        i += 2 + getSeparatorLength(text, length, i + 2);
        if (!isMatchAt(text, length, i, "Users"))
            return 0;
        i += 5;
        const u32 separator = getSeparatorLength(text, length, i);
        return separator ? i + separator - at : 0;
    }
    if (text[i] != '/')
        return 0;
    for (const char *folder : {"/home/", "/Users/"})
        if (std::strncmp(text + i, folder, std::strlen(folder)) == 0 && i + std::strlen(folder) < length)
            return static_cast<u32>(std::strlen(folder));
    return 0;
}

bool isNameEnd(char c) {
    return c == '/' || c == '\\' || c == '"' || c == '\'' || c == '\n' || c == '\r' || c == '\t' || c == '<' || c == '>' ||
        c == '|' || c == '*' || c == '?' || c == ':' || c == 0;
}

struct Writer {
    char *out;
    u32 size, length = 0;
    void put(char c) {
        if (length + 1 < size)
            out[length++] = c;
    }
    void put(const char *text) {
        for (; *text; ++text)
            put(*text);
    }
};
}

void setScrubNames(std::string_view userName, std::string_view computerName) {
    copyName(userText, userName);
    copyName(hostText, computerName);
}

void readScrubNames(std::string_view userName) {
    char host[maxName] = {};
#ifdef _WIN32
    DWORD size = sizeof host;
    if (!GetComputerNameA(host, &size))
        host[0] = 0;
#else
    if (gethostname(host, sizeof host - 1) != 0)
        host[0] = 0;
#endif
    setScrubNames(userName, host);
}

u32 scrubPersonalData(const char *text, u32 length, char *out, u32 outSize) {
    Writer w{out, outSize};
    for (u32 i = 0; i < length && w.length + 1 < outSize;) {
        if (const u32 prefix = getHomePrefixLength(text, length, i)) {
            u32 end = i + prefix;
            const u32 nameStart = end;
            // A Windows name may hold spaces, but only when a separator follows it.
            const bool spaced = text[i] != '/';
            while (end < length && !isNameEnd(text[end]) && (spaced || text[end] != ' '))
                ++end;
            if (spaced && !getSeparatorLength(text, length, end))
                for (end = nameStart; end < length && !isNameEnd(text[end]) && text[end] != ' ';)
                    ++end;
            if (end > nameStart) {
                w.put('~');
                i = end;
                continue;
            }
        }
        if (text[i] == '@' && i > 0 && w.length > 0 && isEmailChar(out[w.length - 1])) {
            u32 end = i + 1, dots = 0;
            while (end < length && isDomainChar(text[end]))
                dots += text[end++] == '.';
            while (end > i + 1 && text[end - 1] == '.') {
                --end;
                --dots;
            }
            if (dots > 0 && end > i + 1) {
                while (w.length > 0 && isEmailChar(out[w.length - 1]))
                    --w.length;
                w.put("<email>");
                i = end;
                continue;
            }
        }
        if (matchesName(text, length, i, userText)) {
            w.put("<user>");
            i += static_cast<u32>(std::strlen(userText));
            continue;
        }
        if (matchesName(text, length, i, hostText)) {
            w.put("<host>");
            i += static_cast<u32>(std::strlen(hostText));
            continue;
        }
        w.put(text[i++]);
    }
    out[w.length] = 0;
    return w.length;
}
}
