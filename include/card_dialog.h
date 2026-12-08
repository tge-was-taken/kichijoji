#pragma once
#include "card.h"

namespace smt {
/// A damaged card: names the failed check and the file, and offers to restore the newest backup, open the saves
/// folder, or go on without a card. Returns when the player has chosen.
void showCardProblem(Card &card);
/// A message box with the text of Card::takeNotice.
void showCardNotice(const std::string &text);
}
