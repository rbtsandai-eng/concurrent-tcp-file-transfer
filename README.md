# Concurrent TCP File Transfer Server in C

A synchronous, concurrent TCP file transfer application written in C, built for
an Operating Systems and Network Programming assignment. The server uses one
POSIX thread (`pthread`) per accepted connection, serves files from a default
directory, supports multiple file requests over the same TCP connection,
computes SHA-256 checksums, maintains a thread-safe log file, and supports
**resumed transfers** from an arbitrary byte offset.

---

## Table of Contents

1. [Features](#features)
2. [Project Layout](#project-layout)
3. [Build](#build)
4. [Run — Server](#run--server)
5. [Run — Client](#run--client)
6. [Application Protocol](#application-protocol)
7. [Concurrent Clients (Demo)](#concurrent-clients-demo)
8. [Partial Transfer & Resume (Demo)](#partial-transfer--resume-demo)
9. [Logging](#logging)
10. [Automated Tests](#automated-tests)
11. [License](#license)

---

## Features

| # | Requirement                                | Implementation |
|---|--------------------------------------------|----------------|
| 1 | Concurrent server                          | One `pthread` per accepted client, detached |
| 2 | Multiple files per connection              | Client loops over filename list; server reads commands until `QUIT` |
| 3 | File-integrity verification                | Streaming **SHA-256** computed on both ends and compared |
| 4 | Logging & monitoring                       | Thread-safe append to `server.log` (timestamp, IP, file, offset, bytes, status) |
| 5 | Partial transfer / resume                  | Client passes local file size as `start_offset`; server `lseek()`s and sends the tail |
| 6 | Explicit byte range                        | `GETRANGE <filename> <start> <end>` |
| 7 | Safety                                     | Filename validation (no `/`, no `..`); regular-file check; bounded 8 KiB buffers |

---

## Project Layout

```text
.
├── Makefile                  # build rules; targets: all, test, clean
├── README.md                 # this file
│
├── include/
│   ├── common.h              # shared helpers + constants
│   └── sha256.h              # SHA-256 API
├── src/
│   ├── server.c              # accept loop + per-client thread
│   ├── client.c              # CLI client with resume support
│   ├── common.c              # send_all, read_line, safe_filename, sha256_file_hex
│   └── sha256.c              # self-contained SHA-256 (no OpenSSL dependency)
├── tests/
│   └── run_tests.sh          # automated end-to-end tests (bash)
└── server_files/             # sample files served by the server
```

---

## Build

Requires `gcc` (or any C11 compiler), `make`, and POSIX threads (default on
Linux). No third-party libraries are required — SHA-256 is implemented in
`src/sha256.c`.

```bash
make
```

This produces:

- `bin/server`
- `bin/client`

To clean:

```bash
make clean
```

---

## Run — Server

```bash
./bin/server [port] [file_directory] [log_file]
```

Defaults: port `9090`, directory `server_files`, log file `server.log`.

```bash
./bin/server 9090 server_files server.log
# Server listening on port 9090, serving directory 'server_files'
# Log file: server.log
```

---

## Run — Client

```bash
./bin/client [options] file1 [file2 ...]
```

| Option              | Default       | Description |
|---------------------|---------------|-------------|
| `-h HOST`           | `127.0.0.1`   | Server host |
| `-p PORT`           | `9090`        | Server port |
| `-o DIR`            | `downloads`   | Local download directory |
| `--no-resume`       | (resume on)   | Always start each file from byte 0 |
| `--limit-bytes N`   | (no limit)    | Stop after receiving N bytes (demo interruption) |

Two files in a single connection:

```bash
./bin/client -p 9090 -o downloads hello.txt readme_sample.txt
```

Expected output:

```text
hello.txt: received 87 bytes (offset 0, total size 87)
hello.txt: checksum OK (e3b0c4...)
readme_sample.txt: received 134 bytes (offset 0, total size 134)
readme_sample.txt: checksum OK (b94d27...)
```

---

## Application Protocol

Text headers followed by a binary payload. One newline (`\n`) terminates each
header line.

### Client → Server

```text
GET      <filename> <start_offset>
GETRANGE <filename> <start_offset> <end_offset>
QUIT
```

### Server → Client (success)

```text
OK <full_file_size> <start_offset> <payload_size> <sha256_of_full_file>
<binary payload of payload_size bytes>
```

### Server → Client (error)

```text
ERR <code> <message>
```

Error codes: `BAD_NAME`, `NOT_FOUND`, `BAD_RANGE`, `SERVER_ERROR`, `BAD_REQUEST`.

---

## Concurrent Clients (Demo)

```bash
./bin/client -p 9090 -o downloads/client_a hello.txt readme_sample.txt &
./bin/client -p 9090 -o downloads/client_b readme_sample.txt hello.txt &
wait
```

The server creates one `pthread` per accepted connection. Each thread uses
blocking sockets, but all threads run independently.

---

## Partial Transfer & Resume (Demo)

```bash
# 1. Create a 512 KiB sample file
dd if=/dev/zero of=server_files/big.bin bs=1024 count=512

# 2. Start the download but cut it off after 100,000 bytes
./bin/client -p 9090 -o downloads --limit-bytes 100000 big.bin
# big.bin: interrupted after 100000 bytes in this run, partial file saved

# 3. Resume — client detects local size and sends GET big.bin 100000
./bin/client -p 9090 -o downloads big.bin
# big.bin: received 424288 bytes (offset 100000, total size 524288)
# big.bin: checksum OK (...)
```

SHA-256 is computed over the **whole file**, so a successful checksum after
resume proves that both halves were concatenated correctly.

---

## Logging

Each successful or failed transfer adds one line to the log:

```text
2026-05-19 10:29:21 | client=127.0.0.1 | file=big.bin     | offset=0      | bytes=524288/524288 | status=SUCCESS
2026-05-19 10:29:21 | client=127.0.0.1 | file=big.bin     | offset=100000 | bytes=424288/424288 | status=SUCCESS
2026-05-19 10:29:21 | client=127.0.0.1 | file=missing.txt | offset=0      | bytes=0/0           | status=ERROR_NOT_FOUND
```

Writes are serialised with a `pthread_mutex_t` so lines from concurrent threads
never interleave.

---

## Automated Tests

```bash
make test
```

The script `tests/run_tests.sh` covers:

1. Multiple files over one connection
2. Invalid (missing) file request
3. Explicit `GETRANGE` byte-range request (via `/dev/tcp`)
4. Two concurrent clients
5. Interrupted transfer + resume
6. Log content verification (`grep` for expected entries)

Expected final line: `All tests passed.`

---

## License

Academic submission. All rights reserved by the author.
