# Resource Limit Runner - build rules
#
# Targets:
#   make            build the runner and the test helper programs
#   make test       build, then run the automated test suite
#   make clean      remove build output

CC      ?= cc
CFLAGS  ?= -std=c11 -O2 -g -Wall -Wextra -Wpedantic
CPPFLAGS += -D_POSIX_C_SOURCE=200809L

BIN      := bin
OBJ      := build
TARGET   := $(BIN)/rlrun
SOURCES  := src/main.c src/limit.c src/monitor.c src/report.c src/util.c \
            src/calibrate.c src/attribute.c
OBJECTS  := $(patsubst src/%.c,$(OBJ)/%.o,$(SOURCES))

HELPERS  := cpu_burn mem_hog fd_hog quick sleeper file_writer mem_near
HELPER_BINS := $(addprefix $(BIN)/,$(HELPERS))

.PHONY: all test clean check

all: $(TARGET) $(HELPER_BINS)

LDLIBS  := -lm

UNIT     := $(BIN)/unit_tests
UNIT_SRC := tests/unit_tests.c src/calibrate.c src/attribute.c src/util.c

$(TARGET): $(OBJECTS) | $(BIN)
	$(CC) $(CFLAGS) -o $@ $(OBJECTS) $(LDLIBS)

$(UNIT): $(UNIT_SRC) $(wildcard src/*.h) | $(BIN)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $(UNIT_SRC) $(LDLIBS)

$(OBJ)/%.o: src/%.c | $(OBJ)
	$(CC) $(CFLAGS) $(CPPFLAGS) -c -o $@ $<

$(BIN)/%: tests/programs/%.c | $(BIN)
	$(CC) $(CFLAGS) $(CPPFLAGS) -o $@ $<

$(BIN) $(OBJ):
	mkdir -p $@

test: all $(UNIT)
	./$(UNIT)
	python3 tests/run_tests.py

check: test

clean:
	rm -rf $(BIN) $(OBJ)

# Rebuild when a header changes.
$(OBJECTS): $(wildcard src/*.h)
