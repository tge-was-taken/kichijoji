#include "scrub.h"
#include <doctest.h>
#include <string>

using namespace smt;

namespace {
std::string scrub(const std::string &text) {
    std::string out(text.size() * 2 + 64, 0);
    out.resize(scrubPersonalData(text.data(), static_cast<u32>(text.size()), out.data(), static_cast<u32>(out.size())));
    return out;
}
}

TEST_CASE("home paths") {
    setScrubNames("", "");
    CHECK(scrub("open C:\\Users\\Jane Doe\\AppData\\kichijoji.log failed") == "open ~\\AppData\\kichijoji.log failed");
    CHECK(scrub("d:/users/jane/x") == "~/x");
    CHECK(scrub("{\"f\":\"C:\\\\Users\\\\jane\\\\a.txt\"}") == "{\"f\":\"~\\\\a.txt\"}");
    CHECK(scrub("at /home/jane/.local/share/kichijoji/save") == "at ~/.local/share/kichijoji/save");
    CHECK(scrub("/Users/jane/Library") == "~/Library");
    CHECK(scrub("/home/jane is the path") == "~ is the path");
    CHECK(scrub("/usr/share/home/x /homes/y") == "/usr/share/home/x /homes/y");
}

TEST_CASE("emails") {
    setScrubNames("", "");
    CHECK(scrub("mail jane.doe+x@example.co.uk now") == "mail <email> now");
    CHECK(scrub("write to a@b.com.") == "write to <email>.");
    CHECK(scrub("at @home and x@y") == "at @home and x@y");
}

TEST_CASE("user and computer names") {
    setScrubNames("jane", "DESKTOP-7K2");
    CHECK(scrub("user Jane on desktop-7k2: ok") == "user <user> on <host>: ok");
    CHECK(scrub("janet planes") == "janet planes");
    setScrubNames("jo", "");
    CHECK(scrub("jo") == "jo");
    setScrubNames("", "");
}

TEST_CASE("output is cut to its size") {
    char out[8];
    CHECK(scrubPersonalData("0123456789", 10, out, sizeof out) == 7);
    CHECK(std::string(out) == "0123456");
}
