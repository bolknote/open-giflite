CC = clang
CFLAGS = -std=c17 -Wall -Wextra -Wpedantic -O2
CFLAGS_DEBUG = -std=c17 -Wall -Wextra -Wpedantic -g -O0 -DDEBUG
LDFLAGS = -lgif

# Homebrew paths for giflib
BREW_PREFIX := $(shell brew --prefix 2>/dev/null || echo /opt/homebrew)
CFLAGS += -I$(BREW_PREFIX)/include
LDFLAGS += -L$(BREW_PREFIX)/lib

SRC_DIR = src
TEST_DIR = tests
BUILD_DIR = build

SRCS = $(SRC_DIR)/main.c $(SRC_DIR)/lzw.c $(SRC_DIR)/gif_process.c $(SRC_DIR)/utils.c
OBJS = $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SRCS))

# Test sources (exclude main.c, add test files)
TEST_SRCS = $(SRC_DIR)/lzw.c $(SRC_DIR)/gif_process.c $(SRC_DIR)/utils.c \
            $(TEST_DIR)/test_lzw.c $(TEST_DIR)/test_gif.c $(TEST_DIR)/test_runner.c
TEST_OBJS = $(BUILD_DIR)/lzw.o $(BUILD_DIR)/gif_process.o $(BUILD_DIR)/utils.o \
            $(BUILD_DIR)/test_lzw.o $(BUILD_DIR)/test_gif.o $(BUILD_DIR)/test_runner.o

TARGET = giflite
TEST_TARGET = test_giflite

.PHONY: all clean test debug test-pixel

all: $(BUILD_DIR) $(TARGET)

debug: CFLAGS = $(CFLAGS_DEBUG)
debug: clean all

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): $(OBJS)
	$(CC) $(OBJS) -o $@ $(LDFLAGS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(TEST_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CFLAGS) -I$(SRC_DIR) -c $< -o $@

$(TEST_TARGET): $(TEST_OBJS)
	$(CC) $(TEST_OBJS) -o $@ $(LDFLAGS)

test: $(BUILD_DIR) $(TEST_TARGET)
	./$(TEST_TARGET)

test-pixel: $(TARGET)
	@if [ -d "test" ]; then \
		./test_pixel_compare.sh; \
	else \
		echo "test/ directory not found - skipping pixel test"; \
	fi

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_TARGET)

