#include "refresh.h"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace smt {
namespace {
std::string readText(const std::filesystem::path &path) {
    std::ifstream file(path);
    std::string text;
    std::getline(file, text);
    return text;
}

std::vector<u8> readBytes(const std::filesystem::path &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}
}

std::vector<u8> readMonitorEdid(void *, const std::string &displayName, std::string &source) {
    struct Connector {
        std::string name;
        std::vector<u8> edid;
    };
    std::vector<Connector> connected;
    std::error_code error;
    // Connectors are cardN-NAME, beside the cards themselves.
    for (const auto &entry : std::filesystem::directory_iterator("/sys/class/drm", error)) {
        const std::string name = entry.path().filename().string();
        const std::size_t dash = name.find('-');
        if (!name.starts_with("card") || dash == std::string::npos || readText(entry.path() / "status") != "connected")
            continue;
        if (std::vector<u8> edid = readBytes(entry.path() / "edid"); !edid.empty())
            connected.push_back({name.substr(dash + 1), std::move(edid)});
    }
    const Connector *found = connected.size() == 1 ? &connected.front() : nullptr;
    for (const Connector &connector : connected)
        if (displayName.find(connector.name) != std::string::npos) {
            found = &connector;
            break;
        }
    if (!found)
        for (const Connector &connector : connected)
            if (const std::string monitor = getEdidName(connector.edid);
                !monitor.empty() && displayName.find(monitor) != std::string::npos) {
                found = &connector;
                break;
            }
    if (!found) {
        source = std::to_string(connected.size()) + " connected DRM connectors, none matched";
        return {};
    }
    source = "DRM connector " + found->name;
    return found->edid;
}
}
