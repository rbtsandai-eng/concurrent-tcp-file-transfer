#include "common.h"

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

typedef struct {
    int client_fd;
    struct sockaddr_in client_addr;
    char file_dir[PATH_MAX];
    char log_file[PATH_MAX];
} client_task_t;

static pthread_mutex_t log_mutex = PTHREAD_MUTEX_INITIALIZER;

static void timestamp(char *buf, size_t len)
{
    time_t now = time(NULL);
    struct tm tm_now;

    localtime_r(&now, &tm_now);
    strftime(buf, len, "%Y-%m-%d %H:%M:%S", &tm_now);
}

static void log_request(const char *log_file, const char *client_ip,
                        const char *filename, long long offset,
                        long long bytes_sent, long long bytes_expected,
                        const char *status)
{
    FILE *fp;
    char ts[32];

    timestamp(ts, sizeof(ts));

    pthread_mutex_lock(&log_mutex);
    fp = fopen(log_file, "a");
    if (fp != NULL) {
        fprintf(fp,
                "%s | client=%s | file=%s | offset=%lld | bytes=%lld/%lld | status=%s\n",
                ts, client_ip, filename, offset, bytes_sent, bytes_expected, status);
        fclose(fp);
    }
    pthread_mutex_unlock(&log_mutex);
}

static int send_error(int client_fd, const char *code, const char *message)
{
    char line[MAX_LINE];
    int n = snprintf(line, sizeof(line), "ERR %s %s\n", code, message);

    if (n < 0 || (size_t)n >= sizeof(line)) {
        return -1;
    }
    return send_all(client_fd, line, (size_t)n);
}

static int send_file_range(client_task_t *task, const char *client_ip,
                           const char *filename, long long start,
                           long long end)
{
    char path[PATH_MAX];
    char hash[SHA256_HEX_LENGTH + 1];
    char header[MAX_LINE];
    unsigned char buf[BUFFER_SIZE];
    off_t full_size;
    long long last_byte;
    long long bytes_expected;
    long long bytes_sent = 0;
    int fd;
    int header_len;
    const char *status = "SUCCESS";

    if (!safe_filename(filename)) {
        send_error(task->client_fd, "BAD_NAME", "invalid_filename");
        log_request(task->log_file, client_ip, filename, start, 0, 0, "ERROR_BAD_NAME");
        return -1;
    }

    if (join_path(path, sizeof(path), task->file_dir, filename) != 0) {
        send_error(task->client_fd, "SERVER_ERROR", "path_too_long");
        log_request(task->log_file, client_ip, filename, start, 0, 0, "ERROR_PATH");
        return -1;
    }

    full_size = regular_file_size(path);
    if (full_size < 0) {
        send_error(task->client_fd, "NOT_FOUND", "file_not_found");
        log_request(task->log_file, client_ip, filename, start, 0, 0, "ERROR_NOT_FOUND");
        return -1;
    }

    if (start < 0 || start > (long long)full_size) {
        send_error(task->client_fd, "BAD_RANGE", "invalid_start_offset");
        log_request(task->log_file, client_ip, filename, start, 0, 0, "ERROR_BAD_RANGE");
        return -1;
    }

    if (full_size == 0 || start == (long long)full_size) {
        last_byte = start - 1;
    } else if (end < 0 || end >= (long long)full_size) {
        last_byte = (long long)full_size - 1;
    } else {
        last_byte = end;
    }

    if (last_byte < start - 1) {
        send_error(task->client_fd, "BAD_RANGE", "invalid_end_offset");
        log_request(task->log_file, client_ip, filename, start, 0, 0, "ERROR_BAD_RANGE");
        return -1;
    }

    bytes_expected = last_byte >= start ? (last_byte - start + 1) : 0;

    if (sha256_file_hex(path, hash) != 0) {
        send_error(task->client_fd, "SERVER_ERROR", "checksum_failed");
        log_request(task->log_file, client_ip, filename, start, 0, bytes_expected,
                    "ERROR_CHECKSUM");
        return -1;
    }

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        send_error(task->client_fd, "SERVER_ERROR", "open_failed");
        log_request(task->log_file, client_ip, filename, start, 0, bytes_expected,
                    "ERROR_OPEN");
        return -1;
    }

    if (lseek(fd, (off_t)start, SEEK_SET) < 0) {
        close(fd);
        send_error(task->client_fd, "SERVER_ERROR", "seek_failed");
        log_request(task->log_file, client_ip, filename, start, 0, bytes_expected,
                    "ERROR_SEEK");
        return -1;
    }

    header_len = snprintf(header, sizeof(header), "OK %lld %lld %lld %s\n",
                          (long long)full_size, start, bytes_expected, hash);
    if (header_len < 0 || (size_t)header_len >= sizeof(header) ||
        send_all(task->client_fd, header, (size_t)header_len) != 0) {
        close(fd);
        log_request(task->log_file, client_ip, filename, start, 0, bytes_expected,
                    "ERROR_SEND_HEADER");
        return -1;
    }

    while (bytes_sent < bytes_expected) {
        size_t want = sizeof(buf);
        ssize_t n;

        if ((long long)want > bytes_expected - bytes_sent) {
            want = (size_t)(bytes_expected - bytes_sent);
        }

        n = read(fd, buf, want);
        if (n > 0) {
            if (send_all(task->client_fd, buf, (size_t)n) != 0) {
                status = "ERROR_CLIENT_DISCONNECTED";
                break;
            }
            bytes_sent += n;
        } else if (n == 0) {
            status = "ERROR_UNEXPECTED_EOF";
            break;
        } else if (errno != EINTR) {
            status = "ERROR_READ";
            break;
        }
    }

    close(fd);
    if (bytes_sent != bytes_expected && strcmp(status, "SUCCESS") == 0) {
        status = "ERROR_PARTIAL_SEND";
    }

    log_request(task->log_file, client_ip, filename, start, bytes_sent, bytes_expected,
                status);
    return strcmp(status, "SUCCESS") == 0 ? 0 : -1;
}

static void *client_thread(void *arg)
{
    client_task_t *task = (client_task_t *)arg;
    char client_ip[INET_ADDRSTRLEN];
    char line[MAX_LINE];
    ssize_t n;

    inet_ntop(AF_INET, &task->client_addr.sin_addr, client_ip, sizeof(client_ip));

    while ((n = read_line(task->client_fd, line, sizeof(line))) > 0) {
        char cmd[16] = {0};
        char filename[MAX_FILENAME + 1] = {0};
        long long start = 0;
        long long end = -1;
        int fields = sscanf(line, "%15s %255s %lld %lld", cmd, filename, &start, &end);

        if (fields >= 1 && strcmp(cmd, "QUIT") == 0) {
            break;
        }

        if (fields == 3 && strcmp(cmd, "GET") == 0) {
            send_file_range(task, client_ip, filename, start, -1);
        } else if (fields == 4 && strcmp(cmd, "GETRANGE") == 0) {
            send_file_range(task, client_ip, filename, start, end);
        } else {
            send_error(task->client_fd, "BAD_REQUEST", "expected_GET_filename_offset");
            log_request(task->log_file, client_ip, fields >= 2 ? filename : "-",
                        0, 0, 0, "ERROR_BAD_REQUEST");
        }
    }

    close(task->client_fd);
    free(task);
    return NULL;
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

static void usage(const char *prog)
{
    fprintf(stderr, "Usage: %s [port] [file_directory] [log_file]\n", prog);
    fprintf(stderr, "Default: %d %s %s\n", DEFAULT_PORT, DEFAULT_FILE_DIR,
            DEFAULT_LOG_FILE);
}

int main(int argc, char **argv)
{
    int port = DEFAULT_PORT;
    const char *file_dir = DEFAULT_FILE_DIR;
    const char *log_file = DEFAULT_LOG_FILE;
    int server_fd;
    int opt = 1;
    struct sockaddr_in addr;

    if (argc > 1) {
        port = parse_port(argv[1]);
        if (port < 0) {
            usage(argv[0]);
            return 1;
        }
    }
    if (argc > 2) {
        file_dir = argv[2];
    }
    if (argc > 3) {
        log_file = argv[3];
    }
    if (argc > 4) {
        usage(argv[0]);
        return 1;
    }

    signal(SIGPIPE, SIG_IGN);

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd < 0) {
        print_errno("socket");
        return 1;
    }

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) != 0) {
        print_errno("setsockopt");
        close(server_fd);
        return 1;
    }

    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)port);

    if (bind(server_fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        print_errno("bind");
        close(server_fd);
        return 1;
    }

    if (listen(server_fd, BACKLOG) != 0) {
        print_errno("listen");
        close(server_fd);
        return 1;
    }

    printf("Server listening on port %d, serving directory '%s'\n", port, file_dir);
    printf("Log file: %s\n", log_file);

    for (;;) {
        client_task_t *task;
        socklen_t addr_len = sizeof(struct sockaddr_in);
        pthread_t tid;

        task = calloc(1, sizeof(*task));
        if (task == NULL) {
            fprintf(stderr, "calloc failed\n");
            continue;
        }

        task->client_fd = accept(server_fd, (struct sockaddr *)&task->client_addr,
                                 &addr_len);
        if (task->client_fd < 0) {
            if (errno != EINTR) {
                print_errno("accept");
            }
            free(task);
            continue;
        }

        snprintf(task->file_dir, sizeof(task->file_dir), "%s", file_dir);
        snprintf(task->log_file, sizeof(task->log_file), "%s", log_file);

        if (pthread_create(&tid, NULL, client_thread, task) != 0) {
            print_errno("pthread_create");
            close(task->client_fd);
            free(task);
            continue;
        }
        pthread_detach(tid);
    }
}
