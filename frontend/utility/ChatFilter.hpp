#pragma once

#include <string>
#include <unordered_set>

/** Rules for chat messages, free of UI so they can be tested on their own. */
namespace ChatFilter {

/** True for the usual crypto chat scams: asking for a recovery phrase, "send one, get two back",
 *  airdrop and signal-group links. Look-alike letters and invisible characters are undone first. */
bool IsScam(const std::string &utf8);

/** True when showing the message on stream could look like a recovery phrase or key, which would let a viewer
 *  trigger the broadcast guard on purpose. */
bool LooksLikeSecret(const std::string &utf8, const std::unordered_set<std::string> &seedWords);

} // namespace ChatFilter
