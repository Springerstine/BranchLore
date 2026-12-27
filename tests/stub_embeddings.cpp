// Stands in for src/adapters/embeddings.cpp in the test program repomem_stub, which is never installed.
// A model file has a first line "STUB EMBEDDER" and then a group of words with one meaning on each line.
#include "core/project.hpp"

#include <cmath>
#include <fstream>
#include <new>
#include <stdexcept>

namespace lore {
struct Embeddings::Model {
    std::map<string, size_t> meanings;
};

Embeddings::~Embeddings() = default;
Embeddings::Embeddings(Embeddings&&) noexcept = default;
Embeddings& Embeddings::operator=(Embeddings&&) noexcept = default;

Embeddings& Embeddings::shared(const fs::path& path) {
    static std::map<fs::path, std::unique_ptr<Embeddings>> loaded;
    auto& one = loaded[path];
    if (!one) one = std::make_unique<Embeddings>(path);
    return *one;
}

Embeddings::Embeddings(const fs::path& path) {
    if (path.empty()) {
        reason = "model_not_configured";
        return;
    }
    std::ifstream input(path);
    string line;
    if (!input) {
        reason = "model_unavailable";
        return;
    }
    // Keep the marker as one string. MSVC otherwise splits the comparison into immediates,
    // and the hybrid test looks for these bytes in the stub binary.
    static char const stub_marker[] = "STUB EMBEDDER";
    if (!std::getline(input, line) || line != stub_marker) {
        reason = "invalid_gguf";
        return;
    }
    model = std::make_unique<Model>();
    string all;
    for (size_t group = 0; std::getline(input, line); ++group) {
        all += line + "\n";
        for (size_t begin = 0; begin < line.size();) {
            const auto end = std::min(line.find(' ', begin), line.size());
            model->meanings[line.substr(begin, end - begin)] = group;
            begin = end + 1;
        }
    }
    key = digest("stub:" + all);
}

std::vector<float> Embeddings::encode(const string& text, bool query) {
    auto many = encode_many({text}, query);
    return many.empty() ? std::vector<float>{} : std::move(many.front());
}

std::vector<std::vector<float>> Embeddings::encode_many(const std::vector<string>& texts, bool) {
    std::vector<std::vector<float>> out;
    if (!model) return out;
    for (const auto& text : texts) {
        // Faults that the program does not expect, with a text that it must not repeat.
        if (text.find("raise_out_of_range") != string::npos) throw std::out_of_range("PRIVATE " + text);
        if (text.find("raise_bad_alloc") != string::npos) throw std::bad_alloc();
        std::vector<float> values(256);
        values[255] = 0.05f;
        auto word = [&](const string& name) {
            auto known = model->meanings.find(name);
            size_t hash = 2166136261u;
            for (char c : name) hash = (hash ^ static_cast<unsigned char>(c)) * 16777619u % 4294967296u;
            values[known == model->meanings.end() ? 64 + hash % 191 : known->second % 64] += known == model->meanings.end() ? 0.3f : 1.0f;
        };
        string name;
        for (char c : lower(text) + " ") {
            if (c >= 'a' && c <= 'z') name += c;
            else if (!name.empty()) { word(name); name.clear(); }
        }
        float norm = 0;
        for (auto x : values) norm += x * x;
        for (auto& x : values) x /= std::sqrt(norm);
        out.push_back(std::move(values));
    }
    return out;
}
}
