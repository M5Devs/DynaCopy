// DynaCopy - clipboard format parsing tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include <string>
#include <vector>

#include "dynacopy/clipboard.h"
#include "test_support.h"

namespace {

std::string expected(const std::string& posix) {
#if defined(_WIN32)
    std::string out = posix;
    for (char& ch : out) {
        if (ch == '/') {
            ch = '\\';
        }
    }
    return out;
#else
    return posix;
#endif
}

}  // namespace

int main() {
    TEST_BEGIN("test_clipboard");

    CHECK(dynacopy::clipboard::operation_from_dropeffect(1) ==
          dynacopy::clipboard::Operation::Copy);
    CHECK(dynacopy::clipboard::operation_from_dropeffect(2) ==
          dynacopy::clipboard::Operation::Move);
    CHECK(dynacopy::clipboard::operation_from_dropeffect(0) ==
          dynacopy::clipboard::Operation::Unknown);

    dynacopy::clipboard::Files gnome;
    CHECK(dynacopy::clipboard::parse_gnome_copied_files(
        "copy\nfile:///tmp/a.txt\nfile:///tmp/with%20space.txt\n", gnome));
    CHECK(gnome.operation == dynacopy::clipboard::Operation::Copy);
    CHECK_EQ(gnome.paths.size(), 2);
    CHECK_STR(gnome.paths[0], expected("/tmp/a.txt"));
    CHECK_STR(gnome.paths[1], expected("/tmp/with space.txt"));

    dynacopy::clipboard::Files cut;
    CHECK(dynacopy::clipboard::parse_gnome_copied_files(
        "cut\nfile:///tmp/cut.txt\n", cut));
    CHECK(cut.operation == dynacopy::clipboard::Operation::Move);
    CHECK_EQ(cut.paths.size(), 1);

    dynacopy::clipboard::Files kde;
    CHECK(dynacopy::clipboard::parse_kde_cutselection(
        "cut\nfile:///home/user/kde.txt\n", kde));
    CHECK(kde.operation == dynacopy::clipboard::Operation::Move);

    std::vector<std::string> uris;
    CHECK(dynacopy::clipboard::parse_uri_list(
        "# comment\nfile:///tmp/one\nfile:///tmp/two\n", uris));
    CHECK_EQ(uris.size(), 2);
    CHECK_STR(uris[0], expected("/tmp/one"));
    CHECK_STR(uris[1], expected("/tmp/two"));

    dynacopy::clipboard::Files invalid;
    CHECK(!dynacopy::clipboard::parse_gnome_copied_files("garbage\n", invalid));
    CHECK(invalid.paths.empty());

    TEST_END("test_clipboard");
}
