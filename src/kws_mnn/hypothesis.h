#ifndef KWS_MNN_HYPOTHESIS_H_
#define KWS_MNN_HYPOTHESIS_H_

#include <algorithm>
#include <cmath>
#include <limits>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "context_graph.h"

namespace kws {

inline double LogAdd(double a, double b) {
  if (a < b) {
    std::swap(a, b);
  }
  if (b == -std::numeric_limits<double>::infinity()) {
    return a;
  }
  return a + std::log1p(std::exp(b - a));
}

struct Hypothesis {
  std::vector<int64_t> ys;
  std::vector<int32_t> timestamps;
  std::vector<float> ys_probs;
  double log_prob = 0;
  const ContextState* context_state = nullptr;
  int32_t num_trailing_blanks = 0;

  Hypothesis() = default;
  Hypothesis(const std::vector<int64_t>& ys, double log_prob,
             const ContextState* context_state = nullptr)
      : ys(ys), log_prob(log_prob), context_state(context_state) {}

  std::string Key() const {
    std::ostringstream os;
    std::string sep;
    for (auto i : ys) {
      os << sep << i;
      sep = "-";
    }
    return os.str();
  }
};

class Hypotheses {
 public:
  Hypotheses() = default;

  explicit Hypotheses(std::vector<Hypothesis> hyps) {
    for (auto& h : hyps) {
      hyps_dict_[h.Key()] = std::move(h);
    }
  }

  void Add(Hypothesis hyp) {
    auto key = hyp.Key();
    auto it = hyps_dict_.find(key);
    if (it == hyps_dict_.end()) {
      hyps_dict_[key] = std::move(hyp);
    } else {
      it->second.log_prob = LogAdd(it->second.log_prob, hyp.log_prob);
    }
  }

  Hypothesis GetMostProbable(bool length_norm) const {
    return std::max_element(
               hyps_dict_.begin(), hyps_dict_.end(),
               [length_norm](const auto& left, const auto& right) -> bool {
                 if (!length_norm) {
                   return left.second.log_prob < right.second.log_prob;
                 }
                 return left.second.log_prob / left.second.ys.size() <
                        right.second.log_prob / right.second.ys.size();
               })
        ->second;
  }

  int32_t Size() const { return static_cast<int32_t>(hyps_dict_.size()); }

  void Clear() { hyps_dict_.clear(); }

  std::vector<Hypothesis> Vec() const {
    std::vector<Hypothesis> ans;
    ans.reserve(hyps_dict_.size());
    for (const auto& p : hyps_dict_) {
      ans.push_back(p.second);
    }
    return ans;
  }

  auto begin() const { return hyps_dict_.begin(); }
  auto end() const { return hyps_dict_.end(); }

 private:
  std::unordered_map<std::string, Hypothesis> hyps_dict_;
};

}  // namespace kws

#endif  // KWS_MNN_HYPOTHESIS_H_