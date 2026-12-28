#include "core/setup.hpp"
#include "adapters/posix.hpp"

#include <openssl/crypto.h>

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>

using namespace lore;

namespace {

int failures = 0;

void expect(bool ok, const char* what) {
    std::cout << (ok ? "ok: " : "FAILED: ") << what << '\n';
    failures += !ok;
}

fs::path make_dir(const fs::path& path, int mode = 0700) {
    fs::create_directories(path);
    fs::permissions(path, static_cast<fs::perms>(mode), fs::perm_options::replace);
    return path;
}

void write_file(const fs::path& path) {
    fs::create_directories(path.parent_path());
    std::ofstream(path) << "archive\n";
}

Project project_at(const fs::path& root, const fs::path& database) {
    Project project;
    project.root = root;
    project.database = database;
    return project;
}

}  // namespace

int main() {
    const auto base = fs::temp_directory_path() / ("branchlore-setup-" + std::to_string(lore_geteuid()) + "-" +
                                                   std::to_string(std::rand()));
    fs::remove_all(base);
    const auto root = make_dir(base / "root");
    const auto state = make_dir(base / "state");
    const auto folder = make_dir(state / "project");
    const auto grammars = make_dir(base / "grammars");
    const char* previous_grammars = std::getenv("BRANCHLORE_GRAMMARS");
    const string saved_grammars = previous_grammars ? previous_grammars : "";

    auto project = project_at(root, folder / "index.sqlite");
    expect(setup_status(project).state_ready, "a private state directory is usable");

    const auto missing = project_at(root, base / "missing" / "index.sqlite");
    expect(!setup_status(missing).state_ready, "a missing state directory stays not ready");

#ifndef _WIN32
    fs::permissions(folder, fs::perms::owner_all | fs::perms::group_read, fs::perm_options::replace);
    expect(!setup_status(project).state_ready, "a state directory open to the group is not ready");
    fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace);

    fs::permissions(folder, fs::perms::owner_read | fs::perms::owner_exec, fs::perm_options::replace);
    expect(!setup_status(project).state_ready, "a private directory that cannot be written is not ready");
    fs::permissions(folder, fs::perms::owner_all, fs::perm_options::replace);

    write_file(folder / "index.sqlite");
    fs::permissions(folder / "index.sqlite", fs::perms::owner_read, fs::perm_options::replace);
    expect(!setup_status(project).state_ready, "a database that cannot be written is not ready");
    fs::permissions(folder / "index.sqlite", fs::perms::owner_read | fs::perms::owner_write, fs::perm_options::replace);
    fs::remove(folder / "index.sqlite");

    const auto linked = base / "linked-state";
    fs::create_directory_symlink(folder, linked);
    expect(!setup_status(project_at(root, linked / "index.sqlite")).state_ready,
           "a symlink state directory is not ready");

    write_file(folder / "index.sqlite");
    fs::remove(folder / "index.sqlite");
    fs::create_symlink(root / "outside", folder / "index.sqlite");
    expect(!setup_status(project).state_ready, "a symlink database is not ready");
    fs::remove(folder / "index.sqlite");
#endif

    lore_setenv("BRANCHLORE_GRAMMARS", utf8_path(grammars).c_str(), 1);
    expect(!setup_status(project).grammars_ready, "missing grammar archives stay not ready");
    for (auto name : {"c-v0.24.1.a", "cpp-v0.23.4.a", "ruby-v0.23.1-p1.a", "javascript-v0.25.0.a",
                      "python-v0.25.0-p1.a"})
        write_file(grammars / name);
    expect(!setup_status(project).grammars_ready, "the original five grammar archives alone stay not ready");
    for (auto name : {"rust-v0.24.2.a", "typescript-v0.23.2.a", "tsx-v0.23.2.a"})
        write_file(grammars / name);
    expect(setup_status(project).grammars_ready, "the eight pinned grammar archives are ready");
#ifndef _WIN32
    fs::remove(grammars / "python-v0.25.0-p1.a");
    fs::create_symlink(grammars / "c-v0.24.1.a", grammars / "python-v0.25.0-p1.a");
    expect(!setup_status(project).grammars_ready, "a symlink grammar archive is not ready");
    fs::remove(grammars / "python-v0.25.0-p1.a");
    write_file(grammars / "python-v0.25.0-p1.a");
#endif

#ifdef BRANCHLORE_LLAMA
    expect(setup_status(project).llama_ready, "a llama-enabled process reports the embeddings library");
#else
    expect(!setup_status(project).llama_ready, "a missing embeddings library stays not ready");
#endif

    const bool openssl_35 = OPENSSL_version_major() > 3 ||
                            (OPENSSL_version_major() == 3 && OPENSSL_version_minor() >= 5);
    expect(setup_status(project).signing_tools == openssl_35,
           "signing tools follow OpenSSL 3.5 and both signature algorithms");

    const auto report = setup_report(project);
    const auto status = setup_status(project);
    expect(report.at("state_ready").as_bool() == status.state_ready, "setup_report copies state_ready");
    expect(report.at("grammars_ready").as_bool() == status.grammars_ready, "setup_report copies grammars_ready");
    expect(report.at("llama_ready").as_bool() == status.llama_ready, "setup_report copies llama_ready");
    expect(report.at("signing_tools").as_bool() == status.signing_tools, "setup_report copies signing_tools");

    expect(soft_reminder("").empty(), "an empty topic has nothing to remind");
    expect(soft_reminder("unknown").empty(), "an unknown topic has nothing to remind");
    for (auto topic : {"review", "reject", "revoke", "setup", "signing"}) {
        const auto note = soft_reminder(topic);
        expect(note.size() == 3, "a reminder has topic, note and approval");
        expect(note.at("topic").as_string() == topic, "a reminder keeps the topic");
        expect(note.at("approval").as_string() == "interactive_terminal",
               "a reminder leaves approval to an interactive terminal");
        const auto text = std::string(note.at("note").as_string());
        expect(text.size() >= 2 && text.front() == '"' && text.back() == '"',
               "a reminder note is quoted operator guidance");
        expect(text.find("approve this") == std::string::npos, "a reminder is not an approval instruction");
    }

    if (saved_grammars.empty()) lore_setenv("BRANCHLORE_GRAMMARS", "", 1);
    else lore_setenv("BRANCHLORE_GRAMMARS", saved_grammars.c_str(), 1);
    fs::remove_all(base);
    return failures ? 1 : 0;
}
