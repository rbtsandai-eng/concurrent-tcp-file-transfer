CC ?= gcc
CFLAGS ?= -Wall -Wextra -Wpedantic -std=c11 -O2 -g -Iinclude -D_POSIX_C_SOURCE=200809L
LDFLAGS ?= -pthread

BIN_DIR := bin
BUILD_DIR := build
SERVER := $(BIN_DIR)/server
CLIENT := $(BIN_DIR)/client

SERVER_OBJS := $(BUILD_DIR)/server.o $(BUILD_DIR)/common.o $(BUILD_DIR)/sha256.o
CLIENT_OBJS := $(BUILD_DIR)/client.o $(BUILD_DIR)/common.o $(BUILD_DIR)/sha256.o

.PHONY: all clean dirs run-server test

all: dirs $(SERVER) $(CLIENT)

dirs:
	mkdir -p $(BIN_DIR) $(BUILD_DIR) server_files downloads

$(SERVER): $(SERVER_OBJS) | dirs
	$(CC) $(SERVER_OBJS) -o $@ $(LDFLAGS)

$(CLIENT): $(CLIENT_OBJS) | dirs
	$(CC) $(CLIENT_OBJS) -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: src/%.c include/common.h include/sha256.h | dirs
	$(CC) $(CFLAGS) -c $< -o $@

run-server: all
	./$(SERVER) 9090 server_files server.log

test: all
	./tests/run_tests.sh

clean:
	rm -rf $(BUILD_DIR) $(BIN_DIR)
