#include "core/project.hpp"

#include <cmath>
#include <fstream>
#include <mutex>
#ifdef BRANCHLORE_LLAMA
#include <gguf.h>
#include <llama.h>
#endif

namespace lore {
#ifdef BRANCHLORE_LLAMA
namespace {
constexpr string_view instruction =
    "Instruct: Given a code search query, retrieve relevant source code and documentation\nQuery: ";

struct Backend {
    Backend() {
        llama_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
        llama_backend_init();
    }
    ~Backend() { llama_backend_free(); }
};
}

struct Embeddings::Model {
    std::unique_ptr<llama_model, decltype(&llama_model_free)> weights{nullptr, llama_model_free};
    std::unique_ptr<llama_context, decltype(&llama_free)> context{nullptr, llama_free};
    int dimensions = 0;
};
#else
struct Embeddings::Model {};
#endif

Embeddings::~Embeddings() = default;
Embeddings::Embeddings(Embeddings&&) noexcept = default;
Embeddings& Embeddings::operator=(Embeddings&&) noexcept = default;

Embeddings& Embeddings::shared(const fs::path& path) {
    static std::mutex mutex;
    static std::unique_ptr<Embeddings> cached;
    static fs::path cached_path;
    static std::uintmax_t cached_size = 0;
    static fs::file_time_type cached_mtime{};
    static Embeddings unconfigured{fs::path{}};
    std::lock_guard lock(mutex);
    if (path.empty()) return unconfigured;
    std::error_code ec;
    auto size = fs::is_regular_file(path, ec) ? fs::file_size(path, ec) : 0;
    auto mtime = ec ? fs::file_time_type{} : fs::last_write_time(path, ec);
    if (!cached || cached_path != path || cached_size != size || cached_mtime != mtime || ec) {
        cached = std::make_unique<Embeddings>(path);
        cached_path = path;
        cached_size = size;
        cached_mtime = mtime;
    }
    return *cached;
}

Embeddings::Embeddings(const fs::path& path) {
    if (path.empty()) {
        reason = "model_not_configured";
        return;
    }
    std::error_code ec;
    if (!fs::is_regular_file(path, ec)) {
        reason = "model_unavailable";
        return;
    }
    std::ifstream stream(path, std::ios::binary);
    char header[24];
    if (!stream.read(header, sizeof(header)) || string_view(header, 4) != "GGUF" ||
        (header[4] != 2 && header[4] != 3) || header[5] || header[6] || header[7]) {
        reason = "invalid_gguf";
        return;
    }
#ifndef BRANCHLORE_LLAMA
    reason = "llama_backend_not_built";
#else
    ggml_log_set([](ggml_log_level, const char*, void*) {}, nullptr);
    std::unique_ptr<gguf_context, decltype(&gguf_free)> info(
        gguf_init_from_file(path.c_str(), {true, nullptr}), gguf_free);
    if (!info) {
        reason = "invalid_gguf";
        return;
    }
    auto metadata = [&](const char* field) {
        auto id = gguf_find_key(info.get(), field);
        if (id < 0 || gguf_get_kv_type(info.get(), id) != GGUF_TYPE_STRING) return string{};
        return string(gguf_get_val_str(info.get(), id));
    };
    if (metadata("general.architecture") != "qwen3" ||
        lower(metadata("general.name")).find("embedding") == string::npos ||
        !gguf_get_n_tensors(info.get()) || gguf_find_key(info.get(), "split.count") >= 0) {
        reason = "incompatible_model";
        return;
    }
    info.reset();
    static Backend backend;
    auto candidate = std::make_unique<Model>();
    auto params = llama_model_default_params();
    params.n_gpu_layers = BRANCHLORE_GPU_LAYERS;
    params.check_tensors = true;
    candidate->weights.reset(llama_model_load_from_file(path.c_str(), params));
    auto* weights = candidate->weights.get();
    if (!weights) {
        reason = "model_load_failed";
        return;
    }
    candidate->dimensions = llama_model_n_embd_out(weights);
    auto config = llama_context_default_params();
    config.n_ctx = config.n_batch = config.n_ubatch = 4096;
    config.n_seq_max = 8;
    config.kv_unified = false;
    config.embeddings = true;
    config.pooling_type = LLAMA_POOLING_TYPE_LAST;
    candidate->context.reset(llama_init_from_model(weights, config));
    if (!candidate->context || candidate->dimensions <= 0 ||
        llama_pooling_type(candidate->context.get()) != LLAMA_POOLING_TYPE_LAST) {
        reason = "model_initialization_failed";
        return;
    }
    key = digest(digest_file(path) + ":qwen3-gguf-tokenizer:last:eos:l2:path-line-v1:" +
                 std::to_string(candidate->dimensions) + ":" + string(instruction));
    model = std::move(candidate);
#endif
}

namespace {
#ifdef BRANCHLORE_LLAMA
std::vector<float> normalize(const float* values, int dimensions) {
    if (!values) throw ModelError("model_pooling_failed");
    std::vector<float> result(values, values + dimensions);
    double norm = 0;
    for (double x : result) norm += x * x;
    if (!std::isfinite(norm) || norm <= 0) throw ModelError("invalid_embedding");
    for (auto& x : result) x /= std::sqrt(norm);
    return result;
}

std::vector<llama_token> tokenize(llama_context* ctx, const string& input) {
    auto* vocab = llama_model_get_vocab(llama_get_model(ctx));
    std::vector<llama_token> tokens(llama_n_ctx(ctx));
    int count = llama_tokenize(vocab, input.data(), static_cast<int32_t>(input.size()),
                               tokens.data(), static_cast<int32_t>(tokens.size()) - 1, false, false);
    auto eos = llama_vocab_eos(vocab);
    if (count <= 0 || eos == LLAMA_TOKEN_NULL) throw ModelError("model_tokenization_failed");
    tokens[count++] = eos;
    tokens.resize(static_cast<size_t>(count));
    return tokens;
}
#endif
}

std::vector<float> Embeddings::encode(const string& text, bool query) {
    auto many = encode_many({text}, query);
    return many.empty() ? std::vector<float>{} : std::move(many.front());
}

std::vector<std::vector<float>> Embeddings::encode_many(const std::vector<string>& texts, bool query) {
    std::vector<std::vector<float>> out;
    if (!model || texts.empty()) return out;
#ifdef BRANCHLORE_LLAMA
    auto* ctx = model->context.get();
    const int seq_max = static_cast<int>(llama_n_seq_max(ctx));
    const int batch_max = static_cast<int>(llama_n_batch(ctx));
    size_t index = 0;
    while (index < texts.size()) {
        std::vector<std::vector<llama_token>> tokenized;
        int tokens_used = 0;
        while (index < texts.size() && static_cast<int>(tokenized.size()) < seq_max) {
            auto input = query ? string(instruction) + texts[index] : texts[index];
            auto tokens = tokenize(ctx, input);
            if (!tokenized.empty() && tokens_used + static_cast<int>(tokens.size()) > batch_max) break;
            if (static_cast<int>(tokens.size()) > batch_max) throw ModelError("model_tokenization_failed");
            tokens_used += static_cast<int>(tokens.size());
            tokenized.push_back(std::move(tokens));
            ++index;
        }
        llama_memory_clear(llama_get_memory(ctx), true);
        llama_batch batch = llama_batch_init(tokens_used, 0, 1);
        int cursor = 0;
        for (size_t seq = 0; seq < tokenized.size(); ++seq) {
            for (size_t i = 0; i < tokenized[seq].size(); ++i) {
                batch.token[cursor] = tokenized[seq][i];
                batch.pos[cursor] = static_cast<llama_pos>(i);
                batch.n_seq_id[cursor] = 1;
                batch.seq_id[cursor][0] = static_cast<llama_seq_id>(seq);
                batch.logits[cursor] = i + 1 == tokenized[seq].size();
                ++cursor;
            }
        }
        batch.n_tokens = cursor;
        if (llama_decode(ctx, batch) != 0) {
            llama_batch_free(batch);
            throw ModelError("model_decode_failed");
        }
        for (size_t seq = 0; seq < tokenized.size(); ++seq)
            out.push_back(normalize(llama_get_embeddings_seq(ctx, static_cast<llama_seq_id>(seq)),
                                    model->dimensions));
        llama_batch_free(batch);
    }
    return out;
#else
    (void)query;
    throw ModelError("llama_backend_not_built");
#endif
}
}
