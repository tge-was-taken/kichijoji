#include "card.h"
#include <doctest.h>
#include <fstream>
#include <numeric>
#include <vector>
#ifndef _WIN32
#include <csignal>
#include <sys/resource.h>
#include <unistd.h>
#endif

using namespace smt;

namespace {
/// A fresh folder per test; the card file is memory-card.mcd in it.
std::filesystem::path getCardPath(const char *name) {
    const std::filesystem::path folder = std::filesystem::temp_directory_path() / "smt-card-test" / name;
    std::error_code ignored;
    std::filesystem::permissions(folder, std::filesystem::perms::owner_all, ignored);
    std::filesystem::remove_all(folder, ignored);
    std::filesystem::create_directories(folder);
    return folder / "memory-card.mcd";
}

std::vector<u8> readBytes(const std::filesystem::path &path) {
    std::ifstream stream(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
}

void writeBytes(const std::filesystem::path &path, const std::vector<u8> &bytes) {
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

/// Formats a card with the file SAVE of one block and writes `fill` bytes to it, then waits for the commit.
void saveFill(Card &card, u8 fill) {
    if (!card.isFormatted()) {
        REQUIRE(card.format() == CardResult::ok);
        REQUIRE(card.createFile("SAVE", 1) == CardResult::ok);
    }
    const std::vector<u8> data(64, fill);
    REQUIRE(card.write("SAVE", 0, data) == CardResult::ok);
    REQUIRE(card.finishCommit() == CardResult::ok);
}

/// The first byte of SAVE, or -1 when the card has no such file.
int getFill(Card &card) {
    std::vector<u8> data(64);
    return card.read("SAVE", 0, data) == CardResult::ok ? data[0] : -1;
}

u32 countBackups(const std::filesystem::path &path) {
    u32 count = 0;
    for (u32 i = 1; i <= 8; ++i)
        count += std::filesystem::exists(path.parent_path() / "backup" / ("memory-card." + std::to_string(i) + ".mcd"));
    return count;
}
}

TEST_CASE("a card with no file is not inserted") {
    Card card{std::filesystem::path()};
    CHECK_FALSE(card.isInserted());
    CHECK(card.checkExists() == CardResult::noCard);
    CHECK(card.format() == CardResult::noCard);
}

TEST_CASE("an unformatted card is new, then fails to accept") {
    Card card(getCardPath("smt-card-blank.mcd"));
    CHECK(card.checkExists() == CardResult::newCard);
    CHECK(card.accept() == CardResult::notFormatted);
    CHECK(card.checkExists() == CardResult::ok);
    CHECK(card.format() == CardResult::ok);
    CHECK(card.accept() == CardResult::ok);
}

TEST_CASE("a formatted card accepts as new once") {
    const std::filesystem::path path = getCardPath("smt-card-new.mcd");
    {
        Card card(path);
        CHECK(card.accept() == CardResult::notFormatted);
        CHECK(card.format() == CardResult::ok);
    }
    Card card(path);
    CHECK(card.checkExists() == CardResult::newCard);
    CHECK(card.accept() == CardResult::newCard);
    CHECK(card.checkExists() == CardResult::ok);
    CHECK(card.accept() == CardResult::ok);
}

TEST_CASE("a file round trips through the image and a reload") {
    const std::filesystem::path path = getCardPath("smt-card-roundtrip.mcd");
    std::vector<u8> data(2 * cardBlockSize);
    std::iota(data.begin(), data.end(), u8{3});
    {
        Card card(path);
        REQUIRE(card.format() == CardResult::ok);
        CHECK(card.createFile("BISLPS-03170-DDS1", 2) == CardResult::ok);
        CHECK(card.createFile("BISLPS-03170-DDS1", 1) == CardResult::exists);
        CHECK(card.write("BISLPS-03170-DDS1", 0, data) == CardResult::ok);
        CHECK(card.write("BISLPS-03170-DDS1", cardBlockSize + 1, data) == CardResult::badRange);
        CHECK(card.write("MISSING", 0, data) == CardResult::noFile);
    }
    Card card(path);
    REQUIRE(card.isFormatted());
    const std::vector<CardEntry> entries = card.getEntries();
    REQUIRE(entries.size() == 1);
    CHECK(entries[0].name == "BISLPS-03170-DDS1");
    CHECK(entries[0].size == 2 * cardBlockSize);
    std::vector<u8> read(data.size());
    CHECK(card.read("BISLPS-03170-DDS1", 0, read) == CardResult::ok);
    CHECK(read == data);
    std::vector<u8> part(100);
    CHECK(card.read("BISLPS-03170-DDS1", cardBlockSize - 50, part) == CardResult::ok);
    CHECK(std::equal(part.begin(), part.end(), data.begin() + cardBlockSize - 50));
}

TEST_CASE("blocks run out and a deleted file frees its blocks") {
    Card card(getCardPath("smt-card-full.mcd"));
    REQUIRE(card.format() == CardResult::ok);
    CHECK(card.createFile("A", 10) == CardResult::ok);
    CHECK(card.createFile("B", 6) == CardResult::full);
    CHECK(card.createFile("B", 5) == CardResult::ok);
    CHECK(card.deleteFile("A") == CardResult::ok);
    CHECK(card.deleteFile("A") == CardResult::noFile);
    CHECK(card.createFile("C", 10) == CardResult::ok);
    CHECK(card.getEntries().size() == 2);
}

TEST_CASE("a failed write reports ioError and leaves the card as it was") {
    const std::filesystem::path path = getCardPath("ioerror");
    Card card(path);
    saveFill(card, 0x5A);
    // A directory in place of the file makes every commit fail.
    std::filesystem::remove(path);
    std::filesystem::create_directory(path);
    const std::vector<u8> other(16, 0x33);
    CHECK(card.write("SAVE", 0, other) == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ioError);
    CHECK(getFill(card) == 0x5A);
    CHECK(card.createFile("MORE", 1) == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ioError);
    CHECK(card.deleteFile("SAVE") == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ioError);
    CHECK(card.format() == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ioError);
    CHECK(card.getEntries().size() == 1);
    CHECK(getFill(card) == 0x5A);
    const std::string notice = card.takeNotice();
    CHECK(notice.find(path.string()) != std::string::npos);
    CHECK(card.takeNotice().empty());
    std::filesystem::remove(path);
}

TEST_CASE("a commit lets the game go on and the card file holds the change") {
    const std::filesystem::path path = getCardPath("commit");
    Card card(path);
    saveFill(card, 1);
    saveFill(card, 2);
    CHECK_FALSE(card.isCommitting());
    CHECK(std::filesystem::exists(path));
    CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));
    CHECK(checkCardImage(readBytes(path)).empty());
    Card same(path);
    CHECK(same.isReadOnly());
    CHECK(getFill(same) == 2);
}

TEST_CASE("a commit stopped at any step leaves the previous or the new card") {
    struct Stop {
        CommitStep step;
        u32 index;
        int expected;
    };
    // Rotation runs one rename per backup that exists, then writes the first backup; with 2 saves before, backups 1
    // exist, so indexes 0 and 1 are in it.
    const Stop stops[] = {{CommitStep::writeTmp, 0, 1}, {CommitStep::flushTmp, 0, 1}, {CommitStep::rotateBackups, 0, 1},
        {CommitStep::rotateBackups, 1, 1}, {CommitStep::replace, 0, 1}, {CommitStep::afterReplace, 0, 2}};
    for (const Stop &stop : stops) {
        CAPTURE(static_cast<int>(stop.step));
        CAPTURE(stop.index);
        const std::filesystem::path path = getCardPath("fault");
        {
            Card card(path);
            saveFill(card, 0);
            saveFill(card, 1);
            bool hit = false;
            card.getStore().fault = [&](CommitStep step, u32 index) {
                hit = hit || (step == stop.step && index == stop.index);
                return step == stop.step && index == stop.index;
            };
            const std::vector<u8> data(64, 2);
            REQUIRE(card.write("SAVE", 0, data) == CardResult::ok);
            CHECK(card.finishCommit() == CardResult::ioError);
            CHECK(hit);
        }
        Card card(path);
        REQUIRE_FALSE(card.isDamaged());
        CHECK(getFill(card) == stop.expected);
        CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));
        CHECK(checkCardImage(readBytes(path)).empty());
    }
}

TEST_CASE("a damaged card file is a card error and is left as it is") {
    const std::filesystem::path path = getCardPath("damaged");
    std::vector<u8> good;
    {
        Card card(path);
        saveFill(card, 7);
        good = readBytes(path);
    }
    REQUIRE(good.size() == cardSize);
    std::vector<std::pair<const char *, std::vector<u8>>> cases;
    cases.push_back({"truncated", std::vector<u8>(good.begin(), good.begin() + 5000)});
    cases.push_back({"empty", {}});
    cases.push_back({"too long", [&] { auto v = good; v.resize(cardSize + 128); return v; }()});
    cases.push_back({"all zero", std::vector<u8>(cardSize, 0)});
    cases.push_back({"bad header", [&] { auto v = good; v[0] = 'X'; return v; }()});
    cases.push_back({"bad header checksum", [&] { auto v = good; v[5] ^= 1; return v; }()});
    cases.push_back({"bad directory checksum", [&] { auto v = good; v[3 * cardFrameSize + 20] ^= 1; return v; }()});
    cases.push_back({"self link", [&] {
        auto v = good;
        v[1 * cardFrameSize + 8] = 1;  // block 1 links to itself
        v[1 * cardFrameSize + 9] = 0;
        u8 sum = 0;
        for (u32 i = 0; i < 127; ++i)
            sum ^= v[cardFrameSize + i];
        v[cardFrameSize + 127] = sum;
        return v;
    }()});
    for (const auto &[name, bytes] : cases) {
        CAPTURE(name);
        writeBytes(path, bytes);
        Card card(path);
        CHECK(card.isDamaged());
        CHECK(card.isInserted());
        CHECK(card.getProblem().find(path.string()) != std::string::npos);
        CHECK(card.checkExists() == CardResult::damaged);
        CHECK(card.accept() == CardResult::damaged);
        CHECK(card.format() == CardResult::damaged);
        CHECK(card.createFile("X", 1) == CardResult::damaged);
        CHECK(card.getEntries().empty());
        CHECK(readBytes(path) == bytes);
    }
}

TEST_CASE("a leftover tmp file is deleted, or used when the card file is gone or damaged") {
    const std::filesystem::path path = getCardPath("tmp");
    std::vector<u8> first, second;
    {
        Card card(path);
        saveFill(card, 1);
        first = readBytes(path);
        saveFill(card, 2);
        second = readBytes(path);
    }
    const std::filesystem::path tmp = path.string() + ".tmp";
    writeBytes(path, first);
    writeBytes(tmp, std::vector<u8>(100, 9));
    {
        Card card(path);
        CHECK(getFill(card) == 1);
        CHECK_FALSE(std::filesystem::exists(tmp));
    }
    std::filesystem::remove(path);
    writeBytes(tmp, second);
    {
        Card card(path);
        CHECK(getFill(card) == 2);
        CHECK(readBytes(path) == second);
        CHECK_FALSE(std::filesystem::exists(tmp));
    }
    writeBytes(path, std::vector<u8>(300, 1));
    writeBytes(tmp, first);
    {
        Card card(path);
        CHECK_FALSE(card.isDamaged());
        CHECK(getFill(card) == 1);
        CHECK(std::filesystem::exists(path.string() + ".damaged"));
    }
}

TEST_CASE("backups rotate to the newest five, only when different, and a damaged card restores from one") {
    const std::filesystem::path path = getCardPath("backup");
    {
        Card card(path);
        saveFill(card, 1);
        CHECK(countBackups(path) == 2);  // the format and the file's creation were commits too
        for (u8 fill = 2; fill <= 9; ++fill)
            saveFill(card, fill);
        CHECK(countBackups(path) == 5);
        CHECK_FALSE(std::filesystem::exists(path.parent_path() / "backup" / "memory-card.6.mcd"));
        const std::vector<u8> same(64, 9);
        REQUIRE(card.write("SAVE", 0, same) == CardResult::ok);
        REQUIRE(card.finishCommit() == CardResult::ok);
        REQUIRE(card.write("SAVE", 0, same) == CardResult::ok);
        REQUIRE(card.finishCommit() == CardResult::ok);
        const std::vector<u8> newest = readBytes(path.parent_path() / "backup" / "memory-card.1.mcd");
        CHECK(readBytes(path) == newest);
    }
    {
        Card newest(path.parent_path() / "backup" / "memory-card.1.mcd");
        CHECK(getFill(newest) == 9);
    }
    writeBytes(path, std::vector<u8>(cardSize, 0));
    Card card(path);
    REQUIRE(card.isDamaged());
    CHECK(card.hasBackup());
    CHECK(card.restoreBackup());
    CHECK_FALSE(card.isDamaged());
    CHECK(getFill(card) == 9);
    CHECK(std::filesystem::exists(path.string() + ".damaged"));
}

TEST_CASE("a second card on the same file is read only") {
    const std::filesystem::path path = getCardPath("lock");
    Card first(path);
    saveFill(first, 4);
    Card second(path);
    CHECK(second.isReadOnly());
    CHECK_FALSE(second.takeNotice().empty());
    CHECK(getFill(second) == 4);
    CHECK(second.createFile("MORE", 1) == CardResult::ioError);
    const std::vector<u8> data(8, 1);
    CHECK(second.write("SAVE", 0, data) == CardResult::ioError);
    CHECK(second.format() == CardResult::ioError);
    CHECK(getFill(first) == 4);
    CHECK(readBytes(path).size() == cardSize);
}

#ifndef _WIN32
TEST_CASE("a read only folder and a full disk fail the commit and keep the card file") {
    const std::filesystem::path path = getCardPath("readonly");
    Card card(path);
    saveFill(card, 3);
    const std::vector<u8> before = readBytes(path);
    const std::vector<u8> data(64, 8);
    if (geteuid() != 0) {
        std::filesystem::permissions(path.parent_path(), std::filesystem::perms::owner_read | std::filesystem::perms::owner_exec);
        CHECK(card.write("SAVE", 0, data) == CardResult::ok);
        CHECK(card.finishCommit() == CardResult::ioError);
        std::filesystem::permissions(path.parent_path(), std::filesystem::perms::owner_all);
        CHECK(readBytes(path) == before);
        CHECK(getFill(card) == 3);
        CHECK_FALSE(card.takeNotice().empty());
    }
    // A write limit stands in for a full disk: the tmp file can't be written.
    std::signal(SIGXFSZ, SIG_IGN);
    rlimit old{};
    getrlimit(RLIMIT_FSIZE, &old);
    rlimit small = old;
    small.rlim_cur = 4096;
    setrlimit(RLIMIT_FSIZE, &small);
    CHECK(card.write("SAVE", 0, data) == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ioError);
    setrlimit(RLIMIT_FSIZE, &old);
    CHECK(readBytes(path) == before);
    CHECK(getFill(card) == 3);
    CHECK_FALSE(std::filesystem::exists(path.string() + ".tmp"));
    CHECK(card.write("SAVE", 0, data) == CardResult::ok);
    CHECK(card.finishCommit() == CardResult::ok);
    CHECK(getFill(card) == 8);
}
#endif

TEST_CASE("a card file that can't be read is damaged, not blank") {
    const std::filesystem::path path = getCardPath("unreadable");
    std::filesystem::create_directory(path);
    Card card(path);
    CHECK(card.isDamaged());
    CHECK(card.checkExists() == CardResult::damaged);
    std::filesystem::remove(path);
}
