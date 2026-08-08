CC ?= cc
CFLAGS ?= -O2
CPPFLAGS ?=
LDFLAGS ?=
LDLIBS ?=

STANDARD_FLAGS = -std=c17
WARNING_FLAGS = -Wall -Wextra -Wpedantic
STRICT_WARNING_FLAGS = -Wshadow -Wconversion -Wsign-conversion -Wformat=2 \
	-Wundef -Wcast-qual
DEPENDENCY_FLAGS = -MMD -MP
ALL_CFLAGS = $(CFLAGS) $(STANDARD_FLAGS) $(WARNING_FLAGS) \
	$(EXTRA_WARNING_FLAGS) $(SANITIZERS)
ALL_LDFLAGS = $(LDFLAGS) $(SANITIZERS)
CPPFLAGS += -D_POSIX_C_SOURCE=200809L
ifeq ($(shell uname -s),Darwin)
CPPFLAGS += -D_DARWIN_C_SOURCE
endif

# Use system giflib by default. Homebrew installations need their keg path,
# while Linux distributions normally expose giflib in the compiler defaults.
GIFLIB_PREFIX ?= $(shell brew --prefix giflib 2>/dev/null)
ifneq ($(strip $(GIFLIB_PREFIX)),)
CPPFLAGS += -I$(GIFLIB_PREFIX)/include
LDFLAGS += -L$(GIFLIB_PREFIX)/lib
endif
LDLIBS += -lgif

SRC_DIR = src
TEST_DIR = tests
BUILD_DIR = build

SRCS = $(SRC_DIR)/main.c $(SRC_DIR)/lzw.c $(SRC_DIR)/gif_process.c $(SRC_DIR)/utils.c
OBJS = $(patsubst $(SRC_DIR)/%.c,$(BUILD_DIR)/%.o,$(SRCS))

TEST_OBJS = $(BUILD_DIR)/lzw.o $(BUILD_DIR)/gif_process.o $(BUILD_DIR)/utils.o \
            $(BUILD_DIR)/test_lzw.o $(BUILD_DIR)/test_gif.o $(BUILD_DIR)/test_runner.o
DEPS = $(OBJS:.o=.d) $(TEST_OBJS:.o=.d)

TARGET = giflite
TEST_TARGET = test_giflite

.PHONY: all clean debug test test-unit test-cli test-pixel test-corpus sanitize analyze strict

all: $(TARGET)

debug: clean
	$(MAKE) CFLAGS="-O0 -g -DDEBUG" all

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(TARGET): $(OBJS)
	$(CC) $(ALL_LDFLAGS) $(OBJS) -o $@ $(LDLIBS)

$(BUILD_DIR)/%.o: $(SRC_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) $(DEPENDENCY_FLAGS) -c $< -o $@

$(BUILD_DIR)/%.o: $(TEST_DIR)/%.c | $(BUILD_DIR)
	$(CC) $(CPPFLAGS) $(ALL_CFLAGS) $(DEPENDENCY_FLAGS) -I$(SRC_DIR) -I$(TEST_DIR) -c $< -o $@

$(TEST_TARGET): $(TEST_OBJS)
	$(CC) $(ALL_LDFLAGS) $(TEST_OBJS) -o $@ $(LDLIBS)

test: test-unit test-cli

test-unit: $(TEST_TARGET)
	./$(TEST_TARGET)

test-cli: $(TARGET)
	bash $(TEST_DIR)/test_cli.sh

test-pixel test-corpus: $(TARGET)
	@if [ -d ".ignore/test" ]; then \
		bash $(TEST_DIR)/test_corpus.sh; \
	else \
		echo ".ignore GIF corpus not found - skipping corpus test"; \
	fi

sanitize: clean
	$(MAKE) SANITIZERS="-fsanitize=address,undefined -fno-omit-frame-pointer" CFLAGS="-O1 -g" test

strict: clean
	$(MAKE) CFLAGS="-O2 -Werror" EXTRA_WARNING_FLAGS="$(STRICT_WARNING_FLAGS)" test

analyze:
	cppcheck --enable=warning,performance,portability --std=c11 \
		-I$(SRC_DIR) -I$(TEST_DIR) --suppress=missingIncludeSystem \
		--error-exitcode=1 $(SRC_DIR) $(TEST_DIR)

clean:
	rm -rf $(BUILD_DIR) $(TARGET) $(TEST_TARGET)

-include $(DEPS)
