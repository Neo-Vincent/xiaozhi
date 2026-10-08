#ifndef KWS_MNN_SYMBOL_TABLE_H_
#define KWS_MNN_SYMBOL_TABLE_H_

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace kws {

class SymbolTable {
 public:
  bool Load(const std::string& path);

  // Return the id of `sym`, or -1 if absent.
  int32_t GetId(const std::string& sym) const;

  // Return the symbol of `id`, or an empty string if absent.
  std::string GetSym(int32_t id) const;

  bool Contains(const std::string& sym) const;

  int32_t NumSymbols() const { return static_cast<int32_t>(id2sym_.size()); }

 private:
  std::unordered_map<std::string, int32_t> sym2id_;
  std::vector<std::string> id2sym_;
};

}  // namespace kws

#endif  // KWS_MNN_SYMBOL_TABLE_H_