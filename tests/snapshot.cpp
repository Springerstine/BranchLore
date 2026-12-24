// Whose stored checks scan() accepts. No command can pass the checks of one root to another, so this calls it.
#include "core/project.hpp"

#include <unistd.h>
#include <cstdlib>
#include <fstream>
#include <iostream>

using namespace lore;

int main() {
    int failures = 0;
    auto expect = [&](bool ok, const char* what) {
        std::cout << (ok ? "ok: " : "FAILED: ") << what << '\n';
        failures += !ok;
    };
    string name = (fs::temp_directory_path() / "branchlore-snapshot-XXXXXX").string();
    if (!mkdtemp(name.data())) {
        std::cerr << "no temporary directory\n";
        return 1;
    }
    const auto base = fs::canonical(name);
    const auto mine = base / "mine", other = base / "other";
    // A file that the checks reject shows whether they ran. Assembled here so this source has no secret in it.
    const auto text = "gh" + ("p_" + string(36, 'A')) + "\n";
    for (const auto& root : {mine, other}) {
        fs::create_directory(root);
        std::ofstream(root / "plain.txt") << "plain\n";
        std::ofstream(root / "rejected.txt") << text;
    }
    const PassedChecks passed{digest(mine.string()), {{"rejected.txt", digest(text)}}, true};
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

    fs::remove_all(base);
    return failures != 0;
}
