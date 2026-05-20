#ifndef COMMON_H
#define COMMON_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "sha256.h"

#define DEFAULT_PORT 9090
#define DEFAULT_SERVER_HOST "127.0.0.1"
#define DEFAULT_FILE_DIR "server_files"
#define DEFAULT_DOWNLOAD_DIR "downloads"
#define DEFAULT_LOG_FILE "server.log"

#define BACKLOG 16
#define BUFFER_SIZE 8192
#define MAX_LINE 1024
#define MAX_FILENAME 255

ssize_t read_line(int fd, char *buf, size_t maxlen);
int send_all(int fd, const void *buf, size_t len);
int safe_filename(const char *name);
int join_path(char *out, size_t outsz, const char *dir, const char *filename);
off_t regular_file_size(const char *path);
int sha256_file_hex(const char *path, char hex[SHA256_HEX_LENGTH + 1]);
void print_errno(const char *context);

#endif
