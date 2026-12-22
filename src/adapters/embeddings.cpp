#include "core/project.hpp"

#include <cmath>
#include <fstream>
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
    config.embeddings = true;
    config.pooling_type = LLAMA_POOLING_TYPE_LAST;
    candidate->context.reset(llama_init_from_model(weights, config));
    if (!candidate->context || candidate->dimensions <= 0 ||
        llama_pooling_type(candidate->context.get()) != LLAMA_POOLING_TYPE_LAST) {
        reason = "model_initialization_failed";
        return;
    }
    key = digest(digest_file(path) + ":qwen3-gguf-tokenizer:last:eos:l2:line-v1:" +
                 std::to_string(candidate->dimensions) + ":" + string(instruction));
    model = std::move(candidate);
#endif
}

std::vector<float> Embeddings::encode(const string& text, bool query) {
    if (!model) return {};
#ifdef BRANCHLORE_LLAMA
    auto* ctx = model->context.get();
    auto* vocab = llama_model_get_vocab(model->weights.get());
    auto input = query ? string(instruction) + text : text;
    std::vector<llama_token> tokens(llama_n_ctx(ctx));
    int count = llama_tokenize(vocab, input.data(), static_cast<int32_t>(input.size()),
                               tokens.data(), static_cast<int32_t>(tokens.size()) - 1, false, false);
    auto eos = llama_vocab_eos(vocab);
    if (count <= 0 || eos == LLAMA_TOKEN_NULL) throw ModelError("model_tokenization_failed");
    tokens[count++] = eos;
    llama_memory_clear(llama_get_memory(ctx), true);
    if (llama_decode(ctx, llama_batch_get_one(tokens.data(), count)) != 0)
        throw ModelError("model_decode_failed");
    auto* values = llama_get_embeddings_seq(ctx, 0);
    if (!values) throw ModelError("model_pooling_failed");
    std::vector<float> result(values, values + model->dimensions);
    double norm = 0;
    for (double x : result) norm += x * x;
    if (!std::isfinite(norm) || norm <= 0) throw ModelError("invalid_embedding");
    for (auto& x : result) x /= std::sqrt(norm);
    return result;
#else
    (void)text;
    (void)query;
    throw ModelError("llama_backend_not_built");
#endif
}
}
