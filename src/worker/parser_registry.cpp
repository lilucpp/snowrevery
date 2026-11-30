// Copyright 2026 Snowrevery Team. All rights reserved.
// Use of this source code is governed by an Apache-2.0 license.

#include "worker/parser_registry.h"

#include <algorithm>
#include <utility>

#include "common/logger.h"
#include "worker/l1_text_parser.h"
#include "worker/l2_office_parser.h"
#include "worker/l3_image_parser.h"

namespace snowrevery {
namespace worker {

void ParserRegistry::RegisterParser(std::unique_ptr<IDocumentParser> parser) {
  if (!parser) return;
  std::lock_guard<std::mutex> lock(mutex_);
  parsers_.push_back(std::move(parser));
  // Sort descending by Priority (highest priority evaluated first)
  std::stable_sort(parsers_.begin(), parsers_.end(),
                   [](const std::unique_ptr<IDocumentParser> &a, const std::unique_ptr<IDocumentParser> &b) {
                     return a->Priority() > b->Priority();
                   });
}

namespace {

template <typename Fn>
bool ParseWithChain(std::mutex &mutex, const std::vector<std::unique_ptr<IDocumentParser>> &parsers,
                    const ParseContext &ctx, ExtractedDocument *out_doc, const char *mode_label, Fn &&invoke) {
  if (!out_doc) return false;
  out_doc->outcome = ParseOutcome::kOk;
  out_doc->error_message.clear();
  std::lock_guard<std::mutex> lock(mutex);
  for (const auto &parser : parsers) {
    if (parser->CanHandle(ctx)) {
      const bool ok = invoke(*parser);
      if (!ok) {
        if (out_doc->outcome == ParseOutcome::kOk) {
          out_doc->outcome = ParseOutcome::kFailed;
        }
        if (out_doc->error_message.empty()) {
          out_doc->error_message = parser->Name() + " failed to parse " + mode_label;
        }
      }
      return ok;
    }
  }
  LOG_WARN("[ParserRegistry] No registered parser claimed {} '{}' (ext: '{}')", mode_label, ctx.file_path, ctx.ext);
  out_doc->outcome = ParseOutcome::kFailed;
  out_doc->error_message = "No registered parser claimed extension '" + ctx.ext + "'";
  return false;
}

}  // namespace

bool ParserRegistry::ParseDocument(const ParseContext &ctx, ExtractedDocument *out_doc) {
  return ParseWithChain(mutex_, parsers_, ctx, out_doc, "document",
                        [&](IDocumentParser &p) { return p.Parse(ctx, out_doc); });
}

bool ParserRegistry::ParseBufferDocument(const char *raw_bytes, size_t raw_size, const ParseContext &ctx,
                                         ExtractedDocument *out_doc) {
  return ParseWithChain(mutex_, parsers_, ctx, out_doc, "memory buffer",
                        [&](IDocumentParser &p) { return p.ParseBuffer(raw_bytes, raw_size, ctx, out_doc); });
}

bool ParserRegistry::IsSupported(const std::string &ext) const {
  std::lock_guard<std::mutex> lock(mutex_);
  ParseContext dummy;
  dummy.ext = ext;
  return std::any_of(parsers_.begin(), parsers_.end(),
                     [&dummy](const auto &parser) { return parser->CanHandle(dummy); });
}

void ParserRegistry::CheckIdleUnload(double idle_seconds) {
  std::lock_guard<std::mutex> lock(mutex_);
  for (const auto &parser : parsers_) {
    parser->CheckIdleUnload(idle_seconds);
  }
}

size_t ParserRegistry::size() const {
  std::lock_guard<std::mutex> lock(mutex_);
  return parsers_.size();
}

std::unique_ptr<ParserRegistry> ParserRegistry::CreateDefaultRegistry(const std::string &models_dir) {
  auto registry = std::make_unique<ParserRegistry>();
  registry->RegisterParser(std::make_unique<L3ImageParser>(ocr::OcrMode::kNormal, models_dir));
  registry->RegisterParser(std::make_unique<L2OfficeParser>());
  registry->RegisterParser(std::make_unique<L1TextParser>());
  return registry;
}

}  // namespace worker
}  // namespace snowrevery
