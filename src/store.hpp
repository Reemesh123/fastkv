#pragma once

#include <chrono>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace fastkv {

class KVStore {
public:
    using Clock = std::chrono::steady_clock;

    static constexpr long long kNoKey = -2;     // returned by ttl() for missing keys
    static constexpr long long kNoExpiry = -1;  // returned by ttl() for persistent keys

    void set(const std::string& key, std::string value);
    std::optional<std::string> get(const std::string& key);
    bool del(const std::string& key);

    // seconds <= 0 deletes the key. Returns false if the key does not exist.
    bool expire(const std::string& key, long long seconds);

    // Remaining lifetime in whole seconds (rounded up), kNoExpiry or kNoKey.
    long long ttl(const std::string& key);

    // Sorted list of live keys.
    std::vector<std::string> keys();

    bool save(const std::string& path);
    bool load(const std::string& path);

private:
    struct Entry {
        std::string value;
        std::optional<Clock::time_point> expires_at;
    };
    using Map = std::unordered_map<std::string, Entry>;

    static bool is_expired(const Entry& entry, Clock::time_point now);

    // Caller must hold mutex_. Drops the entry if it has expired.
    Map::iterator find_live(const std::string& key, Clock::time_point now);

    std::mutex mutex_;
    Map data_;
};

}  // namespace fastkv