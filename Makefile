CC      ?= clang
CFLAGS  ?= -Wall -Wextra -std=c11 -O2 -D_GNU_SOURCE
LDFLAGS ?= -lm
SRC  = $(wildcard src/*.c)
TARGET = mxy
all: $(TARGET)
$(TARGET): $(SRC)
	$(CC) $(CFLAGS) -o $@ $(SRC) $(LDFLAGS)
clean:
	rm -f $(TARGET)
test: $(TARGET)
	./$(TARGET) --检查

check: $(TARGET)
	bash test/run_tests.sh
.PHONY: all clean test
