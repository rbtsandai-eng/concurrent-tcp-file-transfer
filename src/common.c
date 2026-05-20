#include "common.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

ssize_t read_line(int fd, char *buf, size_t maxlen)
{
    size_t used = 0;

    if (maxlen == 0) {
        return -1;
    }

    while (used + 1 < maxlen) {
        char c;
        ssize_t n = recv(fd, &c, 1, 0);

        if (n == 1) {
            if (c == '\n') {
                break;
            }
            if (c != '\r') {
                buf[used++] = c;
            }
        } else if (n == 0) {
            break;
        } else {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
    }

    buf[used] = '\0';
    return (ssize_t)used;
}

int send_all(int fd, const void *buf, size_t len)
{
    const char *p = (const char *)buf;
    size_t sent = 0;

    while (sent < len) {
        ssize_t n = send(fd, p + sent, len - sent, 0);
        if (n > 0) {
            sent += (size_t)n;
        } else if (n < 0 && errno == EINTR) {
            continue;
        } else {
            return -1;
        }
    }

    return 0;
}

int safe_filename(const char *name)
{
    size_t i;

    if (name == NULL || name[0] == '\0' || strlen(name) > MAX_FILENAME) {
        return 0;
    }

    if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0) {
        return 0;
    }

    for (i = 0; name[i] != '\0'; ++i) {
        unsigned char c = (unsigned char)name[i];
        if (!(isalnum(c) || c == '.' || c == '_' || c == '-')) {
            return 0;
        }
    }

    return 1;
}

int join_path(char *out, size_t outsz, const char *dir, const char *filename)
{
    int n;

    if (out == NULL || dir == NULL || filename == NULL) {
        return -1;
    }

    n = snprintf(out, outsz, "%s/%s", dir, filename);
    if (n < 0 || (size_t)n >= outsz) {
        return -1;
    }

    return 0;
}

off_t regular_file_size(const char *path)
{
    struct stat st;

    if (stat(path, &st) != 0) {
        return -1;
    }
    if (!S_ISREG(st.st_mode)) {
        return -1;
    }
    return st.st_size;
}

int sha256_file_hex(const char *path, char hex[SHA256_HEX_LENGTH + 1])
{
    int fd;
    ssize_t n;
    uint8_t buf[BUFFER_SIZE];
    uint8_t digest[SHA256_DIGEST_LENGTH];
    SHA256_CTX ctx;

    fd = open(path, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    sha256_init(&ctx);
    while ((n = read(fd, buf, sizeof(buf))) > 0) {
        sha256_update(&ctx, buf, (size_t)n);
    }

    if (n < 0) {
        close(fd);
        return -1;
    }

    close(fd);
    sha256_final(&ctx, digest);
    sha256_to_hex(digest, hex);
    return 0;
}

void print_errno(const char *context)
{
    fprintf(stderr, "%s: %s\n", context, strerror(errno));
}
