#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netdb.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    const char *host;
    int port;
    const char *output_dir;
    int resume;
    long long limit_bytes;
    int first_file_index;
} client_options_t;

static void usage(const char *prog)
{
    fprintf(stderr,
            "Usage: %s [options] file1 [file2 ...]\n"
            "Options:\n"
            "  -h HOST             Server host (default %s)\n"
            "  -p PORT             Server port (default %d)\n"
            "  -o DIR              Download directory (default %s)\n"
            "  --no-resume         Always restart files from byte 0\n"
            "  --limit-bytes N     Stop after receiving N bytes (demo interruption)\n",
            prog, DEFAULT_SERVER_HOST, DEFAULT_PORT, DEFAULT_DOWNLOAD_DIR);
}

static int parse_port(const char *text)
{
    char *end = NULL;
    long value = strtol(text, &end, 10);

    if (text == NULL || *text == '\0' || *end != '\0' || value < 1 || value > 65535) {
        return -1;
    }
    return (int)value;
}

static long long parse_nonnegative_ll(const char *text)
{
    char *end = NULL;
    long long value = strtoll(text, &end, 10);

    if (text == NULL || *text == '\0' || *end != '\0' || value < 0) {
        return -1;
    }
    return value;
}

static int parse_options(int argc, char **argv, client_options_t *opts)
{
    int i;

    opts->host = DEFAULT_SERVER_HOST;
    opts->port = DEFAULT_PORT;
    opts->output_dir = DEFAULT_DOWNLOAD_DIR;
    opts->resume = 1;
    opts->limit_bytes = -1;
    opts->first_file_index = argc;

    for (i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "-h") == 0 && i + 1 < argc) {
            opts->host = argv[++i];
        } else if (strcmp(argv[i], "-p") == 0 && i + 1 < argc) {
            opts->port = parse_port(argv[++i]);
            if (opts->port < 0) {
                return -1;
            }
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            opts->output_dir = argv[++i];
        } else if (strcmp(argv[i], "--no-resume") == 0) {
            opts->resume = 0;
        } else if (strcmp(argv[i], "--limit-bytes") == 0 && i + 1 < argc) {
            opts->limit_bytes = parse_nonnegative_ll(argv[++i]);
            if (opts->limit_bytes < 0) {
                return -1;
            }
        } else if (argv[i][0] == '-') {
            return -1;
        } else {
            opts->first_file_index = i;
            return 0;
        }
    }

    return opts->first_file_index < argc ? 0 : -1;
}

static int connect_to_server(const char *host, int port)
{
    int fd;
    struct sockaddr_in addr;

    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        print_errno("socket");
        return -1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((uint16_t)port);

    if (inet_pton(AF_INET, host, &addr.sin_addr) != 1) {
        struct hostent *he = gethostbyname(host);
        if (he == NULL || he->h_addrtype != AF_INET || he->h_length <= 0) {
            fprintf(stderr, "Could not resolve host: %s\n", host);
            close(fd);
            return -1;
        }
        memcpy(&addr.sin_addr, he->h_addr_list[0], sizeof(addr.sin_addr));
    }

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        print_errno("connect");
        close(fd);
        return -1;
    }

    return fd;
}

static int ensure_directory(const char *dir)
{
    struct stat st;

    if (stat(dir, &st) == 0) {
        return S_ISDIR(st.st_mode) ? 0 : -1;
    }

    if (mkdir(dir, 0755) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int send_get(int sock, const char *filename, long long offset)
{
    char line[MAX_LINE];
    int n = snprintf(line, sizeof(line), "GET %s %lld\n", filename, offset);

    if (n < 0 || (size_t)n >= sizeof(line)) {
        return -1;
    }
    return send_all(sock, line, (size_t)n);
}

static int receive_payload(int sock, int out_fd, long long expected,
                           long long *received, long long *remaining_limit)
{
    unsigned char buf[BUFFER_SIZE];

    *received = 0;
    while (*received < expected) {
        size_t want = sizeof(buf);
        ssize_t n;
        ssize_t written;

        if ((long long)want > expected - *received) {
            want = (size_t)(expected - *received);
        }
        if (*remaining_limit >= 0 && (long long)want > *remaining_limit) {
            want = (size_t)*remaining_limit;
        }
        if (want == 0) {
            return 1;
        }

        n = recv(sock, buf, want, 0);
        if (n > 0) {
            size_t off = 0;
            while (off < (size_t)n) {
                written = write(out_fd, buf + off, (size_t)n - off);
                if (written > 0) {
                    off += (size_t)written;
                } else if (written < 0 && errno == EINTR) {
                    continue;
                } else {
                    return -1;
                }
            }
            *received += n;
            if (*remaining_limit >= 0) {
                *remaining_limit -= n;
            }
        } else if (n == 0) {
            return -1;
        } else if (errno != EINTR) {
            return -1;
        }
    }

    return 0;
}

static int verify_checksum(const char *path, const char *expected_hash)
{
    char actual[SHA256_HEX_LENGTH + 1];

    if (sha256_file_hex(path, actual) != 0) {
        return -1;
    }

    return strcmp(actual, expected_hash) == 0 ? 0 : 1;
}

static int download_one(int sock, const client_options_t *opts, const char *filename,
                        long long *remaining_limit)
{
    char out_path[PATH_MAX];
    char header[MAX_LINE];
    char status[16] = {0};
    char hash[SHA256_HEX_LENGTH + 1] = {0};
    long long local_size = 0;
    long long full_size = 0;
    long long start = 0;
    long long bytes_expected = 0;
    long long bytes_received = 0;
    int out_fd;
    int rc;

    if (!safe_filename(filename)) {
        fprintf(stderr, "%s: invalid filename; use letters, digits, dot, dash or underscore\n",
                filename);
        return -1;
    }

    if (join_path(out_path, sizeof(out_path), opts->output_dir, filename) != 0) {
        fprintf(stderr, "%s: output path too long\n", filename);
        return -1;
    }

    if (opts->resume) {
        off_t size = regular_file_size(out_path);
        if (size > 0) {
            local_size = (long long)size;
        }
    }
    start = local_size;

    if (send_get(sock, filename, start) != 0) {
        print_errno("send");
        return -1;
    }

    if (read_line(sock, header, sizeof(header)) <= 0) {
        fprintf(stderr, "%s: server closed connection before header\n", filename);
        return -1;
    }

    if (sscanf(header, "%15s", status) != 1) {
        fprintf(stderr, "%s: malformed response header\n", filename);
        return -1;
    }

    if (strcmp(status, "ERR") == 0) {
        char code[64] = {0};
        char message[256] = {0};
        sscanf(header, "%15s %63s %255s", status, code, message);
        fprintf(stderr, "%s: server error %s (%s)\n", filename, code, message);
        return -1;
    }

    if (strcmp(status, "OK") != 0 ||
        sscanf(header, "%15s %lld %lld %lld %64s", status, &full_size, &start,
               &bytes_expected, hash) != 5) {
        fprintf(stderr, "%s: malformed OK header: %s\n", filename, header);
        return -1;
    }

    if (start != local_size) {
        fprintf(stderr, "%s: server returned unexpected start offset %lld\n", filename,
                start);
        return -1;
    }

    out_fd = open(out_path, O_CREAT | O_WRONLY, 0644);
    if (out_fd < 0) {
        print_errno("open output");
        return -1;
    }

    if (start == 0 && ftruncate(out_fd, 0) != 0) {
        print_errno("truncate output");
        close(out_fd);
        return -1;
    }

    if (lseek(out_fd, (off_t)start, SEEK_SET) < 0) {
        print_errno("seek output");
        close(out_fd);
        return -1;
    }

    rc = receive_payload(sock, out_fd, bytes_expected, &bytes_received, remaining_limit);
    close(out_fd);

    if (rc == 1) {
        printf("%s: interrupted after %lld bytes in this run, partial file saved\n",
               filename, bytes_received);
        return 2;
    }
    if (rc != 0) {
        fprintf(stderr, "%s: failed while receiving payload\n", filename);
        return -1;
    }

    printf("%s: received %lld bytes (offset %lld, total size %lld)\n",
           filename, bytes_received, start, full_size);

    if (regular_file_size(out_path) != (off_t)full_size) {
        fprintf(stderr, "%s: local size does not match server size\n", filename);
        return -1;
    }

    rc = verify_checksum(out_path, hash);
    if (rc == 0) {
        printf("%s: checksum OK (%s)\n", filename, hash);
        return 0;
    }
    if (rc > 0) {
        fprintf(stderr, "%s: checksum mismatch\n", filename);
    } else {
        fprintf(stderr, "%s: checksum calculation failed\n", filename);
    }
    return -1;
}

int main(int argc, char **argv)
{
    client_options_t opts;
    int sock;
    int i;
    int failures = 0;
    long long remaining_limit;

    if (parse_options(argc, argv, &opts) != 0) {
        usage(argv[0]);
        return 1;
    }

    if (ensure_directory(opts.output_dir) != 0) {
        print_errno("download directory");
        return 1;
    }

    sock = connect_to_server(opts.host, opts.port);
    if (sock < 0) {
        return 1;
    }

    remaining_limit = opts.limit_bytes;
    for (i = opts.first_file_index; i < argc; ++i) {
        int rc = download_one(sock, &opts, argv[i], &remaining_limit);
        if (rc == 2) {
            close(sock);
            return 2;
        }
        if (rc != 0) {
            failures++;
        }
    }

    send_all(sock, "QUIT\n", 5);
    close(sock);

    return failures == 0 ? 0 : 1;
}
