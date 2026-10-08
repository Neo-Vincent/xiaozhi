#include "kws.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <sstream>

namespace kws {
namespace {

// Find the first `prefix*.mnn` file in `dir`. Uses POSIX dirent (not
// std::filesystem) so the code also builds with older toolchains (the
// ReSpeaker helper is cross-compiled with a conservative stdlib).
std::string FindModel(const std::string& dir, const std::string& prefix) {
  DIR* d = opendir(dir.c_str());
  if (d == nullptr) {
    return "";
  }
  std::string found;
  for (struct dirent* ent = readdir(d); ent != nullptr; ent = readdir(d)) {
    const std::string name = ent->d_name;
    if (name.rfind(prefix, 0) == 0 && name.size() > 4 &&
        name.compare(name.size() - 4, 4, ".mnn") == 0) {
      found = dir + "/" + name;
      break;
    }
  }
  closedir(d);
  return found;
}

}  // namespace

KeywordSpotter::KeywordSpotter() = default;
KeywordSpotter::~KeywordSpotter() = default;

bool KeywordSpotter::EncodeKeywords(
    const std::string& keywords, std::vector<std::vector<int32_t>>* token_ids,
    std::vector<std::string>* phrases, std::vector<float>* scores,
    std::vector<float>* thresholds) {
  token_ids->clear();
  phrases->clear();
  scores->clear();
  thresholds->clear();

  std::vector<float> tmp_scores;
  std::vector<float> tmp_thresholds;
  std::vector<std::string> tmp_phrases;

  bool has_scores = false;
  bool has_thresholds = false;
  bool has_phrases = false;
  bool ok = true;

  std::istringstream lines(keywords);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.find_first_not_of(" \t\r\n") == std::string::npos) {
      continue;
    }
    std::vector<int32_t> ids;
    float score = 0.0f;
    float threshold = 0.0f;
    std::string phrase;

    std::istringstream iss(line);
    std::string word;
    while (iss >> word) {
      if (sym_.Contains(word)) {
        ids.push_back(sym_.GetId(word));
      } else if (!word.empty() && word[0] == ':') {
        score = std::stof(word.substr(1));
        has_scores = true;
      } else if (!word.empty() && word[0] == '#') {
        threshold = std::stof(word.substr(1));
        has_thresholds = true;
      } else if (!word.empty() && word[0] == '@') {
        phrase = word.substr(1);
        has_phrases = true;
      } else {
        std::fprintf(stderr,
                     "[kws] token '%s' not in tokens.txt (line: %s)\n",
                     word.c_str(), line.c_str());
        ok = false;
      }
    }
    token_ids->push_back(std::move(ids));
    tmp_scores.push_back(score);
    tmp_thresholds.push_back(threshold);
    tmp_phrases.push_back(phrase);
  }

  if (has_scores) {
    *scores = tmp_scores;
  }
  if (has_thresholds) {
    *thresholds = tmp_thresholds;
  }
  if (has_phrases) {
    *phrases = tmp_phrases;
  }
  return ok;
}

bool KeywordSpotter::Init(const std::string& model_dir,
                          const std::string& keywords,
                          const KwsConfig& config) {
  config_ = config;

  const std::string enc = FindModel(model_dir, "encoder-");
  const std::string dec = FindModel(model_dir, "decoder-");
  const std::string join = FindModel(model_dir, "joiner-");
  const std::string tokens = model_dir + "/tokens.txt";
  if (enc.empty() || dec.empty() || join.empty()) {
    std::fprintf(stderr, "[kws] missing encoder/decoder/joiner in %s\n",
                 model_dir.c_str());
    return false;
  }
  if (!sym_.Load(tokens)) {
    return false;
  }

  if (!encoder_.Init(enc, config_.num_threads) ||
      !decoder_.Init(dec, config_.num_threads) ||
      !joiner_.Init(join, config_.num_threads)) {
    return false;
  }

  int32_t unk_id = sym_.GetId("<unk>");

  std::vector<std::vector<int32_t>> token_ids;
  std::vector<std::string> phrases;
  std::vector<float> scores;
  std::vector<float> thresholds;
  if (!EncodeKeywords(keywords, &token_ids, &phrases, &scores, &thresholds)) {
    std::fprintf(stderr, "[kws] some keyword tokens are unknown\n");
  }
  for (size_t i = 0; i < token_ids.size(); ++i) {
    std::fprintf(stderr, "[kws] keyword %zu: %zu tokens", i,
                 token_ids[i].size());
    if (i < phrases.size()) {
      std::fprintf(stderr, " (%s)", phrases[i].c_str());
    }
    std::fprintf(stderr, "\n");
  }

  graph_ = std::make_shared<ContextGraph>(token_ids, config_.keywords_score,
                                          config_.keywords_threshold, scores,
                                          phrases, thresholds);

  kw_decoder_ = std::make_unique<KeywordDecoder>(
      &encoder_, &decoder_, &joiner_, graph_, config_.max_active_paths,
      config_.num_trailing_blanks, unk_id);

  chunk_size_ = encoder_.ChunkSize();
  chunk_shift_ = encoder_.OutFrames() * 4;  // subsampling factor 4
  std::fprintf(stderr, "[kws] ready (chunk=%d shift=%d unk=%d)\n", chunk_size_,
               chunk_shift_, unk_id);
  return true;
}

void KeywordSpotter::AcceptWaveform(const float* waveform, int32_t n) {
  if (n > 0) {
    feat_.AcceptWaveform(waveform, n);
  }
}

void KeywordSpotter::InputFinished() { feat_.InputFinished(); }

bool KeywordSpotter::IsReady() const {
  return num_processed_frames_ + chunk_size_ < feat_.NumFramesReady();
}

void KeywordSpotter::DecodeOneChunk(std::vector<KeywordResult>* results) {
  std::vector<float> feats = feat_.GetFrames(num_processed_frames_, chunk_size_);
  num_processed_frames_ += chunk_shift_;

  std::vector<float> encoder_out;
  encoder_.Run(feats.data(), &encoder_out);
  kw_decoder_->Decode(encoder_out, encoder_.OutFrames(), results);

  // The keyword stream re-arms itself after ~1.5 s of trailing silence.
  float trailing_silence = kw_decoder_->NumTrailingBlanks() * 4 * 0.01f;
  if (trailing_silence > 1.5f) {
    kw_decoder_->Reset();
  }
}

void KeywordSpotter::Flush(std::vector<KeywordResult>* results) {
  const int32_t ready = feat_.NumFramesReady();
  if (num_processed_frames_ >= ready) {
    return;
  }
  const int32_t fd = config_.feature_dim;
  const int32_t avail = ready - num_processed_frames_;
  const int32_t take = std::min(avail, chunk_size_);

  std::vector<float> feats(static_cast<size_t>(chunk_size_) * fd, 0.0f);
  std::vector<float> got = feat_.GetFrames(num_processed_frames_, take);
  std::memcpy(feats.data(), got.data(), got.size() * sizeof(float));

  const float* last = feats.data() + static_cast<size_t>(take - 1) * fd;
  for (int32_t i = take; i < chunk_size_; ++i) {
    std::memcpy(feats.data() + static_cast<size_t>(i) * fd, last,
                sizeof(float) * fd);
  }
  num_processed_frames_ += chunk_shift_;

  std::vector<float> encoder_out;
  encoder_.Run(feats.data(), &encoder_out);
  kw_decoder_->Decode(encoder_out, encoder_.OutFrames(), results);
}

void KeywordSpotter::Decode(std::vector<KeywordResult>* results) {
  while (IsReady()) {
    DecodeOneChunk(results);
  }
  Flush(results);
}

void KeywordSpotter::DecodeAvailable(std::vector<KeywordResult>* results) {
  while (IsReady()) {
    DecodeOneChunk(results);
  }
}

void KeywordSpotter::Reset() {
  if (kw_decoder_ != nullptr) {
    kw_decoder_->Reset();
  }
}

}  // namespace kws