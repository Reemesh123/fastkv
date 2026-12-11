#include "protocol.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>

namespace fastkv {

namespace {

std::string transform(std::string s, int (*fn)(int)) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [fn](unsigned char c) { return static_cast<char>(fn(c)); });
    return s;
}

std::string error(const std::string& msg) { return "-ERR " + msg; }

bool parse_int(const std::string& s, long long& out) {
    const char* first = s.data();
    const char* last = first + s.size();
    auto [ptr, ec] = std::from_chars(first, last, out);
    return ec == std::errc{} && ptr == last && !s.empty();
}

}  // namespace

std::optional<std::vector<std::string>> tokenize(const std::string& line) {
    std::vector<std::string> tokens;
    std::string current;
    bool in_token = false;
    bool quoted = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char c = line[i];
        if (quoted) {
            if (c == '\\' && i + 1 < line.size() && (line[i + 1] == '"' || line[i + 1] == '\\')) {
                current += line[++i];
            } else if (c == '"') {
                quoted = false;
            } else {
                current += c;
            }
        } else if (std::isspace(static_cast<unsigned char>(c))) {
            if (in_token) {
                tokens.push_back(std::move(current));
                current.clear();
                in_token = false;
            }
        } else if (c == '"') {
            quoted = true;
            in_token = true;
        } else {
            current += c;
            in_token = true;
        }
    }

    if (quoted) return std::nullopt;
    if (in_token) tokens.push_back(std::move(current));
    return tokens;
}

Reply CommandHandler::execute(const std::string& line) {
    auto tokens = tokenize(line);
    if (!tokens) return {error("unbalanced quotes")};
    if (tokens->empty()) return {};

    const auto& args = *tokens;
    const std::string cmd = transform(args[0], ::toupper);
    const std::size_t argc = args.size() - 1;

    auto wrong_arity = [&] {
        return Reply{error("wrong number of arguments for '" + transform(cmd, ::tolower) +
                           "' command")};
    };

    if (cmd == "PING") {
        if (argc != 0) return wrong_arity();
        return {"+PONG"};
    }
    if (cmd == "SET") {
        if (argc != 2) return wrong_arity();
        store_.set(args[1], args[2]);
        return {"+OK"};
    }
    if (cmd == "GET") {
        if (argc != 1) return wrong_arity();
        auto value = store_.get(args[1]);
        return {value ? "$" + *value : "$-1"};
    }
    if (cmd == "DEL") {
        if (argc != 1) return wrong_arity();
        return {store_.del(args[1]) ? ":1" : ":0"};
    }
    if (cmd == "EXPIRE") {
        if (argc != 2) return wrong_arity();
        long long seconds = 0;
        if (!parse_int(args[2], seconds)) return {error("value is not an integer or out of range")};
        return {store_.expire(args[1], seconds) ? ":1" : ":0"};
    }
    if (cmd == "TTL") {
        if (argc != 1) return wrong_arity();
        return {":" + std::to_string(store_.ttl(args[1]))};
    }
    if (cmd == "KEYS") {
        if (argc != 0) return wrong_arity();
        const auto keys = store_.keys();
        std::string text = "*" + std::to_string(keys.size());
        for (const auto& key : keys) text += "\r\n$" + key;
        return {text};
    }
    if (cmd == "SAVE") {
        if (argc != 1) return wrong_arity();
        if (!store_.save(args[1])) return {error("could not write '" + args[1] + "'")};
        return {"+OK"};
    }
    if (cmd == "LOAD") {
        if (argc != 1) return wrong_arity();
        if (!store_.load(args[1])) return {error("could not load '" + args[1] + "'")};
        return {"+OK"};
    }
    if (cmd == "QUIT") {
        return {"+OK", true};
    }

    return {error("unknown command '" + args[0] + "'")};
}

}  // namespace fastkv