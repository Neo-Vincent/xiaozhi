#include "symbol_table.h"

#include <cstdio>
#include <fstream>
#include <sstream>

namespace kws {

bool SymbolTable::Load(const std::string& path) {
  std::ifstream is(path);
  if (!is) {
    std::fprintf(stderr, "[sym] cannot open %s\n", path.c_str());
    return false;
  }

  sym2id_.clear();
  id2sym_.clear();

  std::string sym;
  int32_t id;
  std::string line;
  while (std::getline(is, line)) {
    if (line.empty()) {
      continue;
    }
    std::istringstream iss(line);
    if (!(iss >> sym >> id)) {
      continue;
    }
    sym2id_[sym] = id;
    if (id >= static_cast<int32_t>(id2sym_.size())) {
      id2sym_.resize(id + 1);
    }
    id2sym_[id] = sym;
  }
  return !id2sym_.empty();
}

int32_t SymbolTable::GetId(const std::string& sym) const {
  auto it = sym2id_.find(sym);
  return it == sym2id_.end() ? -1 : it->second;
}

std::string SymbolTable::GetSym(int32_t id) const {
  if (id < 0 || id >= static_cast<int32_t>(id2sym_.size())) {
    return "";
  }
  return id2sym_[id];
}

bool SymbolTable::Contains(const std::string& sym) const {
  return sym2id_.count(sym) != 0;
}

}  // namespace kws