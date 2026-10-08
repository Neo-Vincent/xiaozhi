#include "keyword_decoder.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace kws {
namespace {

void LogSoftmax(float* x, int32_t n) {
  float m = x[0];
  for (int32_t i = 1; i < n; ++i) {
    m = std::max(m, x[i]);
  }
  float sum = 0.0f;
  for (int32_t i = 0; i < n; ++i) {
    sum += std::exp(x[i] - m);
  }
  float lse = m + std::log(sum);
  for (int32_t i = 0; i < n; ++i) {
    x[i] -= lse;
  }
}

struct Candidate {
  float score;
  int32_t hyp_index;
  int32_t token;
  float log_prob;
};

}  // namespace

KeywordDecoder::KeywordDecoder(MnnEncoder* encoder, MnnDecoder* decoder,
                               MnnJoiner* joiner, ContextGraphPtr graph,
                               int32_t max_active_paths,
                               int32_t num_trailing_blanks, int32_t unk_id)
    : encoder_(encoder),
      decoder_(decoder),
      joiner_(joiner),
      graph_(std::move(graph)),
      max_active_paths_(max_active_paths),
      num_trailing_blanks_threshold_(num_trailing_blanks),
      unk_id_(unk_id),
      context_size_(decoder->ContextSize()) {
  Reset();
}

void KeywordDecoder::Reset() {
  std::vector<int64_t> blanks(context_size_, -1);
  blanks.back() = 0;  // blank id is 0
  hyps_ = Hypotheses(std::vector<Hypothesis>{
      Hypothesis(blanks, 0, graph_ ? graph_->Root() : nullptr)});
}

void KeywordDecoder::Decode(const std::vector<float>& encoder_out,
                            int32_t num_frames,
                            std::vector<KeywordResult>* results) {
  const int32_t vocab = joiner_->VocabSize();
  const int32_t dim = encoder_->OutDim();

  std::vector<int64_t> blanks(context_size_, -1);
  blanks.back() = 0;

  for (int32_t t = 0; t < num_frames; ++t) {
    std::vector<Hypothesis> prev = hyps_.Vec();

    // Run the prediction network for each active hypothesis.
    std::vector<std::vector<float>> dec_outs(prev.size());
    for (size_t i = 0; i < prev.size(); ++i) {
      std::vector<int64_t> y(context_size_);
      const auto& ys = prev[i].ys;
      for (int32_t j = 0; j < context_size_; ++j) {
        y[j] = ys[ys.size() - context_size_ + j];
      }
      decoder_->Run(y.data(), &dec_outs[i]);
    }

    const float* enc_frame = encoder_out.data() + static_cast<size_t>(t) * dim;

    std::vector<Candidate> cands;
    cands.reserve(prev.size() * vocab);
    std::vector<float> logit;
    for (size_t i = 0; i < prev.size(); ++i) {
      joiner_->Run(enc_frame, dec_outs[i].data(), &logit);
      LogSoftmax(logit.data(), vocab);
      float base = static_cast<float>(prev[i].log_prob);
      for (int32_t k = 0; k < vocab; ++k) {
        cands.push_back(Candidate{logit[k] + base, static_cast<int32_t>(i), k,
                                  logit[k]});
      }
    }

    int32_t k = std::min<int32_t>(max_active_paths_,
                                  static_cast<int32_t>(cands.size()));
    std::partial_sort(cands.begin(), cands.begin() + k, cands.end(),
                      [](const Candidate& a, const Candidate& b) {
                        return a.score > b.score;
                      });

    Hypotheses hyps;
    for (int32_t c = 0; c < k; ++c) {
      const Candidate& cand = cands[c];
      Hypothesis new_hyp = prev[cand.hyp_index];
      float context_score = 0.0f;
      const ContextState* context_state = new_hyp.context_state;

      if (cand.token != 0 && cand.token != unk_id_) {
        new_hyp.ys.push_back(cand.token);
        new_hyp.timestamps.push_back(t + frame_offset_);
        new_hyp.ys_probs.push_back(std::exp(cand.log_prob));
        new_hyp.num_trailing_blanks = 0;

        auto context_res =
            graph_->ForwardOneStep(context_state, cand.token);
        context_score = std::get<0>(context_res);
        new_hyp.context_state = std::get<1>(context_res);
        // Start matching from the start state, forget the decoder history.
        if (new_hyp.context_state->token == -1) {
          new_hyp.ys = blanks;
          new_hyp.timestamps.clear();
          new_hyp.ys_probs.clear();
        }
      } else {
        ++new_hyp.num_trailing_blanks;
      }
      new_hyp.log_prob += cand.log_prob + context_score;
      hyps.Add(std::move(new_hyp));
    }

    Hypothesis best = hyps.GetMostProbable(false);
    auto status = graph_->IsMatched(best.context_state);
    if (status.first) {
      const ContextState* matched = status.second;
      float ys_prob = 0.0f;
      for (int32_t i = 0; i < matched->level; ++i) {
        ys_prob += best.ys_probs[i];
      }
      ys_prob /= matched->level;

      if (best.num_trailing_blanks > num_trailing_blanks_threshold_ &&
          ys_prob >= matched->ac_threshold) {
        KeywordResult r;
        r.keyword = matched->phrase;
        r.tokens.assign(best.ys.end() - matched->level, best.ys.end());
        r.timestamps.assign(best.timestamps.end() - matched->level,
                            best.timestamps.end());
        results->push_back(std::move(r));
        hyps = Hypotheses(std::vector<Hypothesis>{
            Hypothesis(blanks, 0, graph_->Root())});
      }
    }

    hyps_ = std::move(hyps);
  }

  num_trailing_blanks_ = hyps_.GetMostProbable(false).num_trailing_blanks;
  frame_offset_ += num_frames;
}

}  // namespace kws