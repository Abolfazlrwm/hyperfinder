#ifndef HYPERFINDER_TERMINAL_TEXT_H
#define HYPERFINDER_TERMINAL_TEXT_H

#include <string>
#include <string_view>

namespace hyperfinder {

// File names and file contents are attacker-controlled text. Written to a
// terminal unchanged, an ESC sequence in a name such as "\x1b]0;owned\x07" or
// "\x1b[2J" retitles the window, clears the screen or hides the lines around
// it. These helpers make such text inert before it reaches a terminal.
//
// What counts as a control character: the C0 range 0x00-0x1F (a tab is kept
// when `keep_tab` is set, because content lines legitimately contain tabs),
// DEL 0x7F, and the C1 range U+0080-U+009F, whose UTF-8 form C2 80 - C2 9F
// some terminals honour as CSI, OSC and friends. Everything else - printable
// ASCII, valid or invalid UTF-8 above that - passes through untouched.

// True when `text` contains at least one control character as defined above.
bool containsControlCharacters(std::string_view text, bool keep_tab = false);

// Returns `text` with every byte of every control character replaced by '?'.
// The replacement is length-preserving (a two-byte C1 character becomes
// "??"), so an offset computed on the original - a highlighted match span,
// for instance - is still valid in the result.
std::string neutralizeControlCharacters(std::string_view text, bool keep_tab = false);

}  // namespace hyperfinder

#endif  // HYPERFINDER_TERMINAL_TEXT_H
