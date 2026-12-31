// Whose stored checks scan() accepts, and whether it sees that the ignore file of the user changed while it ran. No command
// can cause either at will, so this calls them.
#include "adapters/git.hpp"

#include "adapters/posix.hpp"
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <thread>

using namespace lore;

int main() {
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        std::cout << (ok ? "ok: " : "FAILED: ") << what << '\n';
        failures += !ok;
    };
    string name = utf8_path(fs::temp_directory_path() / "branchlore-snapshot-XXXXXX");
    if (!lore_mkdtemp(name.data())) {
        std::cerr << "no temporary directory\n";
        return 1;
    }
    const auto base = fs::canonical(name);
    const auto mine = base / "mine", other = base / "other";
    // A file that the checks reject shows whether they ran. Assembled here so this source has no secret in it.
    const auto text = "gh" + ("p_" + string(36, 'A')) + "\n";
    for (const auto& root : {mine, other}) {
        fs::create_directory(root);
        std::ofstream(root / "plain.txt", std::ios::binary) << "plain\n";
        std::ofstream(root / "rejected.txt", std::ios::binary) << text;
    }
    const PassedChecks passed{digest(utf8_path(mine)), {{"rejected.txt", digest(text)}}, true};
    auto accepts = [](const fs::path& root, const PassedChecks* checks) {
        auto inv = scan(root, checks);
        if (!inv.files.contains("plain.txt") || inv.hashes.size() != inv.files.size()) throw Error("incomplete_scan");
        return inv.files.contains("rejected.txt");
    };

    expect(!accepts(mine, nullptr), "without stored checks the file is rejected");
    expect(accepts(mine, &passed), "a stored check is used for the root it belongs to");
    expect(!accepts(other, &passed), "a stored check is ignored for another root with the same files");

    auto changed = passed;
    changed.current = false;
    expect(!accepts(mine, &changed), "stored checks that are not current are ignored");
    changed = passed;
    changed.project.clear();
    expect(!accepts(mine, &changed), "stored checks without a root are ignored");
    changed = passed;
    changed.hashes["rejected.txt"] = digest("something else");
    expect(!accepts(mine, &changed), "a stored check of other content is ignored");

    const auto rules = base / "config/git/ignore";
    fs::create_directories(rules.parent_path());
    lore_setenv("HOME", utf8_path(base).c_str(), 1);
    lore_setenv("XDG_CONFIG_HOME", utf8_path(base / "config").c_str(), 1);
    lore_setenv("GIT_CONFIG_NOSYSTEM", "1", 1);
    lore_setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);
    lore_setenv("GIT_CONFIG_PARAMETERS", "", 1);
    lore_setenv("GIT_CONFIG_COUNT", "", 1);
    auto write = [&](const char* text) { std::ofstream(rules, std::ios::trunc | std::ios::binary) << text; };
    auto changed_after = [&](const char* before, const char* after) {
        write(before);
        GitScope scope(mine);
        write(after);
        try {
            scope.check_unchanged();
        } catch (const Error& error) {
            return string_view(error.what()) == "snapshot_changed";
        }
        return false;
    };
    expect(changed_after("", "plain.txt\n"), "an ignore file that was empty for a moment is noticed");
    expect(changed_after("a\n", "a\nplain.txt\n"), "and one of which a part was missing");
    expect(!changed_after("a\n", "a\n"), "the same rules are no change");

    const auto global = base / "global";
    lore_setenv("GIT_CONFIG_GLOBAL", utf8_path(global).c_str(), 1);
    std::ofstream(global) << "[user]\n\tname = a\n";
#ifdef _WIN32
    // cmd.exe does not treat single quotes as quoting, so the Windows command uses double quotes.
    const string init = "git init -q \"" + mine.string() + "\"";
#else
    const string init = "git init -q '" + mine.string() + "'";
#endif
    if (std::system(init.c_str())) {
        std::cerr << "git init failed\n";
        return 1;
    }
    // git init writes core.ignorecase=true when the volume ignores case.
    // Local config would hide the later change of the global setting that this check looks for.
#ifdef _WIN32
    const string get_case = "git -C \"" + mine.string() + "\" config --get core.ignorecase >NUL";
    const string unset = "git -C \"" + mine.string() + "\" config --unset core.ignorecase";
#else
    const string get_case = "git -C '" + mine.string() + "' config --get core.ignorecase >/dev/null";
    const string unset = "git -C '" + mine.string() + "' config --unset core.ignorecase";
#endif
    if (std::system(get_case.c_str()) == 0 && std::system(unset.c_str())) {
        std::cerr << "git init failed\n";
        return 1;
    }
    {
        GitScope scope(mine);
        std::ofstream(global, std::ios::trunc) << "[user]\n\tname = b\n";
        try {
            scope.check_unchanged();
            expect(true, "an unrelated rewrite of Git configuration is no change");
        } catch (const Error&) {
            expect(false, "an unrelated rewrite of Git configuration is no change");
        }
        std::ofstream(global, std::ios::trunc) << "[core]\n\tignorecase = true\n";
        bool seen_case = false;
        try {
            scope.check_unchanged();
        } catch (const Error& error) {
            seen_case = string_view(error.what()) == "snapshot_changed";
        }
        expect(seen_case, "a change of core.ignorecase is noticed");
    }
    lore_setenv("GIT_CONFIG_GLOBAL", "/dev/null", 1);

    write("");
    std::atomic<bool> done = false;
    std::thread editor([&] {
        for (bool all = false; !done; all = !all) {
            const auto next = rules.parent_path() / "next";
            std::ofstream(next, std::ios::binary) << (all ? "" : "plain.txt\n");
#ifdef _WIN32
            std::error_code ec;
            fs::remove(rules, ec);
#endif
            fs::rename(next, rules);
        }
    });
    bool seen = false;
    for (const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(30); !seen && std::chrono::steady_clock::now() < end;) {
        try {
            scan(mine, nullptr);
        } catch (const Error& error) {
            seen = string_view(error.what()) == "snapshot_changed";
        }
    }
    done = true;
    editor.join();
    expect(seen, "a scan during which it changes is refused");

    fs::remove_all(base);
    return failures != 0;
}
