# fastkv

A small in-memory key-value store with a Redis-flavoured text protocol.
Plain C++17, POSIX sockets, no third-party dependencies.

Maintained by [Reemesh123](https://github.com/Reemesh123).

## Build

```sh
git clone https://github.com/Reemesh123/fastkv.git
cd fastkv

make          # builds ./fastkv_server
make test     # builds and runs ./test_fastkv
make clean
```

Needs a C++17 compiler (g++ or clang++) and a POSIX system (Linux, macOS, BSD).

## Run

```sh
./fastkv_server                  # 127.0.0.1:6379
./fastkv_server 7000             # custom port
./fastkv_server 7000 0.0.0.0     # custom port, listen on all interfaces
```

The server binds to loopback by default. `SAVE` and `LOAD` take file paths
from the client, so only expose it on other interfaces on a network you trust.
Ctrl-C shuts it down cleanly.

## Try it

```sh
$ nc localhost 6379
SET name "Ada Lovelace"
+OK
GET name
$Ada Lovelace
EXPIRE name 30
:1
TTL name
:29
KEYS
*1
$name
DEL name
:1
GET name
$-1
FLY
-ERR unknown command 'FLY'
QUIT
+OK
```

`telnet localhost 6379` works the same way.

## Commands

| Command            | Reply                                                     |
|--------------------|-----------------------------------------------------------|
| `SET key value`    | `+OK` (also clears any TTL on the key)                    |
| `GET key`          | `$value`, or `$-1` if missing/expired                     |
| `DEL key`          | `:1` if deleted, `:0` if the key didn't exist             |
| `EXPIRE key secs`  | `:1` if set, `:0` if missing; `secs <= 0` deletes the key |
| `TTL key`          | seconds left, `:-1` no expiry, `:-2` no such key          |
| `KEYS`             | `*N` followed by one `$key` line per key, sorted          |
| `SAVE path`        | `+OK` or `-ERR ...`                                       |
| `LOAD path`        | `+OK` or `-ERR ...` (replaces the current dataset)        |
| `PING`             | `+PONG`                                                   |
| `QUIT`             | `+OK`, then the server closes the connection              |

Command names are case-insensitive. Wrap values containing spaces in double
quotes; inside quotes, `\"` and `\\` are escapes. Every reply ends with `\r\n`.

## Architecture

```
src/store.*      KVStore: the data, a mutex, expiry and persistence
src/protocol.*   tokenizer + CommandHandler: text line in, reply string out
src/main.cpp     TCP server: accept loop, one thread per connection
tests/           assert-based tests, no framework
```

- **Storage.** `KVStore` wraps an `unordered_map` behind a single mutex. Each
  entry holds its value and an optional expiry on `steady_clock`, so wall-clock
  jumps don't affect TTLs.
- **Expiration is lazy.** Every access checks the entry's deadline and erases
  it if it has passed. `KEYS` sweeps expired entries as it goes. There is no
  background reaper, so a key that is never touched again keeps its memory
  until something looks at it.
- **Persistence.** `SAVE` snapshots under the lock, then writes outside it,
  so disk I/O never blocks other clients. It writes to `<path>.tmp` and renames
  it into place, so a crash mid-save won't corrupt an existing dump. The format
  is length-prefixed, so values may contain any bytes. Expiries are stored as
  absolute timestamps, and keys that have already expired are skipped on both
  save and load. `LOAD` parses into a scratch map and swaps it in only if the
  whole file is valid.
- **Protocol layer.** `CommandHandler` knows nothing about sockets, which keeps
  it easy to unit test. It returns a `Reply` with the text and a `close` flag.
- **Server.** The accept thread polls with a short timeout so it notices
  SIGINT/SIGTERM, then half-closes every client socket and joins all worker
  threads before exiting. Finished workers are reaped as new connections
  arrive. Input lines are capped at 1 MiB.

## Limitations

- Replies are simplified (`$value`, not RESP bulk strings), so `redis-cli` and
  Redis client libraries won't work. Use `nc`/`telnet` or write a socket client.
- The protocol is line-based, so values can't contain raw newlines over the
  wire. They survive `SAVE`/`LOAD` fine if inserted through the C++ API.
- One lock for the whole store: simple and correct, not built for extreme
  write contention.
- Thread-per-connection suits hundreds of clients, not tens of thousands.