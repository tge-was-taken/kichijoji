#include "card_dialog.h"
#include "config.h"
#include "crash.h"
#include "dialog.h"
#include "log.h"
#include <SDL3/SDL.h>

namespace smt {
void showCardNotice(const std::string &text) {
    const HangWatchHold hold;
    const std::string message = text + "\n\nLog: " + (getLogPath()[0] ? getLogPath() : "(none)");
    runDialog({appName, message, {"OK"}, 0, {}});
}

void showCardProblem(Card &card) {
    const HangWatchHold hold;
    enum Button : s32 { proceed, openFolder, restore };
    const bool canRestore = card.hasBackup();
    const std::string text = "The memory card file is damaged, so the game sees a card error and will not format it.\n\n" +
        card.getProblem() + "\n\n" + (canRestore ? "A backup of the card is available." : "There is no usable backup.") +
        "\nLog: " + (getLogPath()[0] ? getLogPath() : "(none)");
    std::vector<std::string> buttons{"Continue without the card", "Open saves folder"};
    if (canRestore)
        buttons.push_back("Restore backup");
    bool restored = false;
    runDialog({appName, text, std::move(buttons), proceed, [&](s32 button) {
        if (button == openFolder) {
            const std::string folder = card.getFile().parent_path().string();
            SDL_OpenURL(("file://" + std::string(folder[0] == '/' ? "" : "/") + folder).c_str());
            return false;
        }
        restored = button == restore && card.restoreBackup();
        return button != restore || restored;
    }});
    if (restored)
        runDialog({appName, "The memory card was restored from the backup.", {"OK"}, 0, {}});
}
}
