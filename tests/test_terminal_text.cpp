#include "doctest/doctest.h"

#include <hyperfinder/terminal_text.h>

#include <string>

using hyperfinder::containsControlCharacters;
using hyperfinder::neutralizeControlCharacters;

TEST_CASE("plain names pass through untouched") {
    for (const std::string name :
         {"report.txt", "notes (1) & todo.md", "\xd8\xb9\xd9\x84\xdb\x8c.txt",
          "caf\xc3\xa9 \xf0\x9f\x98\x80.log", ""}) {
        CHECK_FALSE(containsControlCharacters(name));
        CHECK(neutralizeControlCharacters(name) == name);
    }
}

TEST_CASE("terminal escape sequences in a file name are made inert") {
    // OSC window-title change and a screen clear: the classic name-borne
    // terminal injections.
    const std::string retitle = "a\x1b]0;owned\x07.txt";
    CHECK(containsControlCharacters(retitle));
    CHECK(neutralizeControlCharacters(retitle) == "a?]0;owned?.txt");

    CHECK(neutralizeControlCharacters("\x1b[2Jx") == "?[2Jx");
    CHECK(neutralizeControlCharacters(std::string("nul\0byte", 8)) == "nul?byte");
    CHECK(neutralizeControlCharacters("line\nbreak\rreturn") == "line?break?return");
    CHECK(neutralizeControlCharacters("del\x7f") == "del?");
}

TEST_CASE("C1 controls are replaced byte for byte, keeping the length") {
    // U+009B is a one-character CSI on terminals that honour C1 controls.
    const std::string csi = "x\xc2\x9b"
                            "31mred";
    CHECK(containsControlCharacters(csi));
    const std::string safe = neutralizeControlCharacters(csi);
    CHECK(safe == "x??31mred");
    CHECK(safe.size() == csi.size());

    // U+00A0 (C2 A0) is the first printable code point after the C1 block.
    CHECK_FALSE(containsControlCharacters("nb\xc2\xa0sp"));
    // A lone C2 at the end is malformed UTF-8, not a control character.
    CHECK_FALSE(containsControlCharacters("end\xc2"));
}

TEST_CASE("tabs survive in content lines but not in names") {
    CHECK_FALSE(containsControlCharacters("key\tvalue", true));
    CHECK(neutralizeControlCharacters("key\tvalue", true) == "key\tvalue");
    CHECK(containsControlCharacters("key\tvalue", false));
    CHECK(neutralizeControlCharacters("key\tvalue", false) == "key?value");
}
