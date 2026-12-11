#ifdef NDEBUG
#undef NDEBUG
#endif

#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <vector>

#include "protocol.hpp"
#include "store.hpp"

using fastkv::CommandHandler;
using fastkv::KVStore;
using namespace std::chrono_literals;

namespace {

const char* const kDbFile = "fastkv_test.db";

std::string run(CommandHandler& handler, const std::string& line) {
    return handler.execute(line).text;
}

void test_set_get_del() {
    KVStore store;
    assert(!store.get("missing"));

    store.set("name", "fastkv");
    assert(store.get("name") == "fastkv");

    store.set("name", "updated");
    assert(store.get("name") == "updated");

    store.set("empty", "");
    assert(store.get("empty") == "");

    assert(store.del("name"));
    assert(!store.del("name"));
    assert(!store.get("name"));

    store.set("b", "2");
    store.set("a", "1");
    assert((store.keys() == std::vector<std::string>{"a", "b", "empty"}));
}

void test_ttl_and_expiration() {
    KVStore store;
    assert(store.ttl("ghost") == KVStore::kNoKey);
    assert(!store.expire("ghost", 10));

    store.set("session", "abc");
    assert(store.ttl("session") == KVStore::kNoExpiry);

    assert(store.expire("session", 1));
    const auto ttl = store.ttl("session");
    assert(ttl >= 1 && ttl <= 1);
    assert(store.get("session") == "abc");

    std::this_thread::sleep_for(1100ms);
    assert(!store.get("session"));
    assert(store.ttl("session") == KVStore::kNoKey);
    assert(store.keys().empty());
}

void test_set_clears_ttl() {
    KVStore store;
    store.set("k", "v1");
    store.expire("k", 1);
    store.set("k", "v2");
    assert(store.ttl("k") == KVStore::kNoExpiry);

    std::this_thread::sleep_for(1100ms);
    assert(store.get("k") == "v2");
}

void test_expire_non_positive_deletes() {
    KVStore store;
    store.set("k", "v");
    assert(store.expire("k", 0));
    assert(!store.get("k"));
}

void test_expired_keys_hidden_from_keys_and_del() {
    KVStore store;
    store.set("short", "x");
    store.set("long", "y");
    store.expire("short", 1);
    store.expire("long", 100);

    std::this_thread::sleep_for(1100ms);
    assert((store.keys() == std::vector<std::string>{"long"}));
    assert(!store.del("short"));
}

void test_persistence_roundtrip() {
    std::remove(kDbFile);
    {
        KVStore store;
        store.set("plain", "hello");
        store.set("spaces", "a b  c");
        store.set("multiline", "line1\nline2\r\nline3");
        store.set("empty", "");
        store.set("temp", "keep me");
        store.expire("temp", 100);
        assert(store.save(kDbFile));
    }

    KVStore restored;
    restored.set("stale", "should vanish");
    assert(restored.load(kDbFile));

    assert(!restored.get("stale"));
    assert(restored.get("plain") == "hello");
    assert(restored.get("spaces") == "a b  c");
    assert(restored.get("multiline") == "line1\nline2\r\nline3");
    assert(restored.get("empty") == "");
    assert(restored.get("temp") == "keep me");

    const auto ttl = restored.ttl("temp");
    assert(ttl > 90 && ttl <= 100);
    assert(restored.ttl("plain") == KVStore::kNoExpiry);

    std::remove(kDbFile);
}

void test_persistence_skips_expired() {
    std::remove(kDbFile);
    KVStore store;
    store.set("gone", "soon");
    store.set("stays", "forever");
    store.expire("gone", 1);
    assert(store.save(kDbFile));

    std::this_thread::sleep_for(1100ms);

    KVStore restored;
    assert(restored.load(kDbFile));
    assert(!restored.get("gone"));
    assert(restored.get("stays") == "forever");
    std::remove(kDbFile);
}

void test_load_failures_leave_store_untouched() {
    KVStore store;
    store.set("safe", "value");

    assert(!store.load("definitely/not/a/real/file.db"));

    {
        std::ofstream bad(kDbFile, std::ios::binary);
        bad << "NOTAFASTKVFILE\n1\n";
    }
    assert(!store.load(kDbFile));

    {
        std::ofstream truncated(kDbFile, std::ios::binary);
        truncated << "FASTKV1\n2\n3 5 -1\nkeyva";
    }
    assert(!store.load(kDbFile));

    assert(store.get("safe") == "value");
    std::remove(kDbFile);
}

void test_save_to_bad_path_fails() {
    KVStore store;
    store.set("k", "v");
    assert(!store.save("no/such/directory/dump.db"));
}

void test_concurrent_writers() {
    KVStore store;
    constexpr int kThreads = 8;
    constexpr int kPerThread = 500;

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t) {
        threads.emplace_back([&store, t] {
            for (int i = 0; i < kPerThread; ++i) {
                const std::string key = "t" + std::to_string(t) + "-" + std::to_string(i);
                store.set(key, std::to_string(i));
                assert(store.get(key) == std::to_string(i));
            }
        });
    }
    for (auto& th : threads) th.join();

    assert(store.keys().size() == static_cast<std::size_t>(kThreads * kPerThread));
}

void test_tokenizer() {
    using fastkv::tokenize;
    assert((*tokenize("SET a b") == std::vector<std::string>{"SET", "a", "b"}));
    assert((*tokenize("  GET   key  ") == std::vector<std::string>{"GET", "key"}));
    assert((*tokenize("SET k \"hello world\"") ==
            std::vector<std::string>{"SET", "k", "hello world"}));
    assert((*tokenize("SET k \"say \\\"hi\\\"\"") == std::vector<std::string>{"SET", "k", "say \"hi\""}));
    assert((*tokenize("SET k \"\"") == std::vector<std::string>{"SET", "k", ""}));
    assert(tokenize("")->empty());
    assert(!tokenize("SET k \"open"));
}

void test_protocol_basic_commands() {
    KVStore store;
    CommandHandler h(store);

    assert(run(h, "PING") == "+PONG");
    assert(run(h, "SET name fastkv") == "+OK");
    assert(run(h, "GET name") == "$fastkv");
    assert(run(h, "GET nothing") == "$-1");
    assert(run(h, "DEL name") == ":1");
    assert(run(h, "DEL name") == ":0");

    assert(run(h, "set Mixed Case") == "+OK");
    assert(run(h, "gEt Mixed") == "$Case");

    assert(run(h, "SET greeting \"hello there\"") == "+OK");
    assert(run(h, "GET greeting") == "$hello there");
}

void test_protocol_ttl_and_keys() {
    KVStore store;
    CommandHandler h(store);

    assert(run(h, "KEYS") == "*0");
    assert(run(h, "TTL nope") == ":-2");

    run(h, "SET b 2");
    run(h, "SET a 1");
    assert(run(h, "KEYS") == "*2\r\n$a\r\n$b");
    assert(run(h, "TTL a") == ":-1");

    assert(run(h, "EXPIRE a 1") == ":1");
    assert(run(h, "EXPIRE nope 1") == ":0");
    assert(run(h, "TTL a") == ":1");

    std::this_thread::sleep_for(1100ms);
    assert(run(h, "GET a") == "$-1");
    assert(run(h, "TTL a") == ":-2");
    assert(run(h, "KEYS") == "*1\r\n$b");
}

void test_protocol_save_and_load() {
    std::remove(kDbFile);
    KVStore store;
    CommandHandler h(store);

    run(h, "SET color blue");
    run(h, "SET motto \"keep it simple\"");
    assert(run(h, std::string("SAVE ") + kDbFile) == "+OK");

    run(h, "DEL color");
    run(h, "SET extra 1");
    assert(run(h, std::string("LOAD ") + kDbFile) == "+OK");

    assert(run(h, "GET color") == "$blue");
    assert(run(h, "GET motto") == "$keep it simple");
    assert(run(h, "GET extra") == "$-1");

    assert(run(h, "LOAD missing_file.db").rfind("-ERR", 0) == 0);
    assert(run(h, "SAVE no/such/dir/x.db").rfind("-ERR", 0) == 0);
    std::remove(kDbFile);
}

void test_protocol_errors() {
    KVStore store;
    CommandHandler h(store);

    assert(run(h, "FLY away") == "-ERR unknown command 'FLY'");
    assert(run(h, "SET onlykey") == "-ERR wrong number of arguments for 'set' command");
    assert(run(h, "SET a b c") == "-ERR wrong number of arguments for 'set' command");
    assert(run(h, "GET") == "-ERR wrong number of arguments for 'get' command");
    assert(run(h, "DEL a b") == "-ERR wrong number of arguments for 'del' command");
    assert(run(h, "TTL") == "-ERR wrong number of arguments for 'ttl' command");
    assert(run(h, "KEYS *") == "-ERR wrong number of arguments for 'keys' command");
    assert(run(h, "SAVE") == "-ERR wrong number of arguments for 'save' command");
    assert(run(h, "EXPIRE k") == "-ERR wrong number of arguments for 'expire' command");

    run(h, "SET k v");
    assert(run(h, "EXPIRE k soon") == "-ERR value is not an integer or out of range");
    assert(run(h, "EXPIRE k 1.5") == "-ERR value is not an integer or out of range");
    assert(run(h, "EXPIRE k 99999999999999999999") ==
           "-ERR value is not an integer or out of range");

    assert(run(h, "SET k \"unterminated") == "-ERR unbalanced quotes");
    assert(run(h, "GET k") == "$v");
}

void test_protocol_blank_and_quit() {
    KVStore store;
    CommandHandler h(store);

    assert(h.execute("").text.empty());
    assert(h.execute("   \t ").text.empty());
    assert(!h.execute("PING").close);

    const auto bye = h.execute("QUIT");
    assert(bye.text == "+OK");
    assert(bye.close);
}

}  // namespace

#define RUN_TEST(fn)                         \
    do {                                     \
        std::cout << "  " #fn << " ... ";    \
        std::cout.flush();                   \
        fn();                                \
        std::cout << "ok\n";                 \
    } while (0)

int main() {
    std::cout << "running fastkv tests\n";

    RUN_TEST(test_set_get_del);
    RUN_TEST(test_ttl_and_expiration);
    RUN_TEST(test_set_clears_ttl);
    RUN_TEST(test_expire_non_positive_deletes);
    RUN_TEST(test_expired_keys_hidden_from_keys_and_del);
    RUN_TEST(test_persistence_roundtrip);
    RUN_TEST(test_persistence_skips_expired);
    RUN_TEST(test_load_failures_leave_store_untouched);
    RUN_TEST(test_save_to_bad_path_fails);
    RUN_TEST(test_concurrent_writers);
    RUN_TEST(test_tokenizer);
    RUN_TEST(test_protocol_basic_commands);
    RUN_TEST(test_protocol_ttl_and_keys);
    RUN_TEST(test_protocol_save_and_load);
    RUN_TEST(test_protocol_errors);
    RUN_TEST(test_protocol_blank_and_quit);

    std::cout << "all tests passed\n";
    return 0;
}