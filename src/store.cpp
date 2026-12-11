#include "store.hpp"

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace fastkv {

namespace {

using std::chrono::duration_cast;
using std::chrono::milliseconds;
using std::chrono::system_clock;

constexpr char kMagic[] = "FASTKV1";
constexpr long long kMaxTtlSeconds = 100LL * 365 * 24 * 3600;

long long epoch_ms(system_clock::time_point tp) {
    return duration_cast<milliseconds>(tp.time_since_epoch()).count();
}

}  // namespace

bool KVStore::is_expired(const Entry& entry, Clock::time_point now) {
    return entry.expires_at && *entry.expires_at <= now;
}

KVStore::Map::iterator KVStore::find_live(const std::string& key, Clock::time_point now) {
    auto it = data_.find(key);
    if (it != data_.end() && is_expired(it->second, now)) {
        data_.erase(it);
        return data_.end();
    }
    return it;
}

void KVStore::set(const std::string& key, std::string value) {
    std::lock_guard<std::mutex> lock(mutex_);
    data_[key] = Entry{std::move(value), std::nullopt};
}

std::optional<std::string> KVStore::get(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = find_live(key, Clock::now());
    if (it == data_.end()) return std::nullopt;
    return it->second.value;
}

bool KVStore::del(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    auto it = find_live(key, now);
    if (it == data_.end()) return false;
    data_.erase(it);
    return true;
}

bool KVStore::expire(const std::string& key, long long seconds) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    auto it = find_live(key, now);
    if (it == data_.end()) return false;
    if (seconds <= 0) {
        data_.erase(it);
        return true;
    }
    seconds = std::min(seconds, kMaxTtlSeconds);
    it->second.expires_at = now + std::chrono::seconds(seconds);
    return true;
}

long long KVStore::ttl(const std::string& key) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto now = Clock::now();
    auto it = find_live(key, now);
    if (it == data_.end()) return kNoKey;
    if (!it->second.expires_at) return kNoExpiry;
    return std::chrono::ceil<std::chrono::seconds>(*it->second.expires_at - now).count();
}

std::vector<std::string> KVStore::keys() {
    std::vector<std::string> result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = Clock::now();
        for (auto it = data_.begin(); it != data_.end();) {
            if (is_expired(it->second, now)) {
                it = data_.erase(it);
            } else {
                result.push_back(it->first);
                ++it;
            }
        }
    }
    std::sort(result.begin(), result.end());
    return result;
}

// File layout:
//   FASTKV1\n
//   <entry count>\n
//   then per entry: <key len> <value len> <expiry epoch ms or -1>\n<key><value>\n
bool KVStore::save(const std::string& path) {
    struct Row {
        std::string key;
        std::string value;
        long long expires_ms;
    };

    // Snapshot under the lock, do the disk I/O outside of it.
    std::vector<Row> rows;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto now = Clock::now();
        const auto wall = epoch_ms(system_clock::now());
        rows.reserve(data_.size());
        for (const auto& [key, entry] : data_) {
            if (is_expired(entry, now)) continue;
            long long expires_ms = -1;
            if (entry.expires_at) {
                expires_ms = wall + duration_cast<milliseconds>(*entry.expires_at - now).count();
            }
            rows.push_back({key, entry.value, expires_ms});
        }
    }

    const std::string tmp_path = path + ".tmp";
    {
        std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << kMagic << '\n' << rows.size() << '\n';
        for (const auto& row : rows) {
            out << row.key.size() << ' ' << row.value.size() << ' ' << row.expires_ms << '\n';
            out.write(row.key.data(), static_cast<std::streamsize>(row.key.size()));
            out.write(row.value.data(), static_cast<std::streamsize>(row.value.size()));
            out << '\n';
        }
        out.flush();
        if (!out) {
            out.close();
            std::remove(tmp_path.c_str());
            return false;
        }
    }

    if (std::rename(tmp_path.c_str(), path.c_str()) != 0) {
        std::remove(tmp_path.c_str());
        return false;
    }
    return true;
}

bool KVStore::load(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return false;

    in.seekg(0, std::ios::end);
    const auto end_pos = in.tellg();
    if (end_pos < 0) return false;
    const auto file_size = static_cast<unsigned long long>(end_pos);
    in.seekg(0, std::ios::beg);

    std::string magic;
    std::getline(in, magic);
    if (magic != kMagic) return false;

    unsigned long long count = 0;
    if (!(in >> count)) return false;

    const auto now = Clock::now();
    const auto wall = epoch_ms(system_clock::now());

    // Parse into a scratch map so a corrupt file never clobbers live data.
    Map loaded;
    for (unsigned long long i = 0; i < count; ++i) {
        unsigned long long key_len = 0, value_len = 0;
        long long expires_ms = -1;
        if (!(in >> key_len >> value_len >> expires_ms)) return false;
        if (in.get() != '\n') return false;
        if (key_len > file_size || value_len > file_size) return false;

        std::string key(key_len, '\0');
        std::string value(value_len, '\0');
        if (!in.read(key.data(), static_cast<std::streamsize>(key_len))) return false;
        if (!in.read(value.data(), static_cast<std::streamsize>(value_len))) return false;
        if (in.get() != '\n') return false;

        Entry entry{std::move(value), std::nullopt};
        if (expires_ms >= 0) {
            const long long remaining = expires_ms - wall;
            if (remaining <= 0) continue;
            entry.expires_at = now + milliseconds(remaining);
        }
        loaded[std::move(key)] = std::move(entry);
    }

    std::lock_guard<std::mutex> lock(mutex_);
    data_ = std::move(loaded);
    return true;
}

}  // namespace fastkv