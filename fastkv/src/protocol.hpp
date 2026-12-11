#pragma once

#include <optional>
#include <string>
#include <vector>

#include "store.hpp"

namespace fastkv {

struct Reply {
    std::string text;  // no trailing CRLF; empty means "send nothing"
    bool close = false;
};

// Splits a line on whitespace. Double quotes group words; inside quotes
// \" and \\ are escapes. Returns nullopt on unbalanced quotes.
std::optional<std::vector<std::string>> tokenize(const std::string& line);

class CommandHandler {
public:
    explicit CommandHandler(KVStore& store) : store_(store) {}

    Reply execute(const std::string& line);

private:
    KVStore& store_;
};

}  // namespace fastkv