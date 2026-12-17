// DynaCopy - M3 glob and filter tests.
// SPDX-License-Identifier: GPL-3.0-or-later

#include "dynacopy/filter.h"
#include "test_support.h"

int main() {
    TEST_BEGIN("test_filters");

    CHECK(dynacopy::GlobMatcher().empty());

    dynacopy::GlobMatcher temp({"*.tmp"});
    CHECK(temp.matches("a.tmp"));
    CHECK(temp.matches("dir/a.tmp"));
    CHECK(!temp.matches("a.txt"));

    dynacopy::GlobMatcher modules({"node_modules/"});
    CHECK(modules.matches("node_modules"));
    CHECK(modules.matches("node_modules/pkg/index.js"));
    CHECK(modules.matches("packages/app/node_modules/pkg/index.js"));
    CHECK(!modules.matches("node_modules2/index.js"));

    dynacopy::GlobMatcher git({".git/"});
    CHECK(git.matches(".git"));
    CHECK(git.matches(".git/config"));
    CHECK(!git.matches("src/git/config"));

    dynacopy::GlobMatcher recursive({"**/*.tmp"});
    CHECK(recursive.matches("a.tmp"));
    CHECK(recursive.matches("a/b/c.tmp"));
    CHECK(!recursive.matches("a/b/c.txt"));

    dynacopy::GlobMatcher star({"a/*/c"});
    CHECK(star.matches("a/b/c"));
    CHECK(!star.matches("a/b/d/c"));

    dynacopy::GlobMatcher question({"a/?/c"});
    CHECK(question.matches("a/b/c"));
    CHECK(!question.matches("a/bb/c"));

    dynacopy::GlobMatcher subtree({"src/**"});
    CHECK(subtree.matches("src"));
    CHECK(subtree.matches("src/a"));
    CHECK(subtree.matches("src/a/b"));
    CHECK(!subtree.matches("srcs/a"));

    dynacopy::PathFilter whitelist({"*.txt"}, {"node_modules/", "*.tmp"});
    CHECK(whitelist.has_includes());
    CHECK(whitelist.selected("a.txt"));
    CHECK(!whitelist.selected("a.log"));
    CHECK(!whitelist.selected("a.tmp"));
    CHECK(!whitelist.selected("node_modules/a.txt"));
    CHECK(whitelist.protected_from_mirror("a.log"));
    CHECK(whitelist.protected_from_mirror("node_modules/a.txt"));
    CHECK(!whitelist.protected_from_mirror("a.txt"));

    dynacopy::PathFilter excludes_only({}, {"build/", "*.log"});
    CHECK(excludes_only.selected("src/main.cpp"));
    CHECK(!excludes_only.selected("src/debug.log"));
    CHECK(!excludes_only.selected("build/out/app"));
    CHECK(excludes_only.protected_from_mirror("build/out/app"));
    CHECK(!excludes_only.protected_from_mirror("src/main.cpp"));

    TEST_END("test_filters");
}
