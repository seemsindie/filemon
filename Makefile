CC ?= cc
CXX ?= c++
CPPFLAGS ?=
CFLAGS ?= -O2 -g
CXXFLAGS ?= -O2 -g
LDFLAGS ?=
LDLIBS ?=
BUILD ?= build
WARN = -Wall -Wextra -Wpedantic -Werror
POSIX = -D_XOPEN_SOURCE=700
INCLUDES = -I.
ifeq ($(shell uname -s),Darwin)
POSIX += -D_DARWIN_C_SOURCE
LDLIBS += -framework CoreServices -framework CoreFoundation
endif
C_BUILD = $(CC) $(CPPFLAGS) $(POSIX) $(INCLUDES) $(CFLAGS) $(WARN) -std=c99
CXX_BUILD = $(CXX) $(CPPFLAGS) $(POSIX) $(INCLUDES) $(CXXFLAGS) $(WARN) -std=c++11

.PHONY: all examples test sanitize valgrind clean format-check docs-check
all: examples
examples: $(BUILD)/watch $(BUILD)/callbacks

$(BUILD):
	mkdir -p $@

$(BUILD)/watch: examples/watch.c filemon.h | $(BUILD)
	$(C_BUILD) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/callbacks: examples/callbacks.c filemon.h | $(BUILD)
	$(C_BUILD) $< -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/test: tests/test.c filemon.h | $(BUILD)
	$(C_BUILD) $< -o $@ $(LDFLAGS) -pthread $(LDLIBS)

$(BUILD)/test-poll: tests/test.c filemon.h | $(BUILD)
	$(C_BUILD) -DFILEMON_NO_INOTIFY -DFILEMON_NO_FSEVENTS $< -o $@ $(LDFLAGS) -pthread $(LDLIBS)

$(BUILD)/test-native: tests/test.c filemon.h | $(BUILD)
	$(C_BUILD) -DFILEMON_NO_POLL $< -o $@ $(LDFLAGS) -pthread $(LDLIBS)

$(BUILD)/implementation.o: tests/implementation.c filemon.h | $(BUILD)
	$(C_BUILD) -c $< -o $@

$(BUILD)/client.o: tests/client.c filemon.h | $(BUILD)
	$(CC) $(CPPFLAGS) $(INCLUDES) $(CFLAGS) $(WARN) -std=c99 -c $< -o $@

$(BUILD)/link-c: $(BUILD)/implementation.o $(BUILD)/client.o
	$(CC) $^ -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/implementation-cpp.o: tests/implementation.c filemon.h | $(BUILD)
	$(CXX_BUILD) -x c++ -c $< -o $@

$(BUILD)/client-cpp.o: tests/client.c filemon.h | $(BUILD)
	$(CXX) $(CPPFLAGS) $(INCLUDES) $(CXXFLAGS) $(WARN) -std=c++11 -x c++ -c $< -o $@

$(BUILD)/link-cpp: $(BUILD)/implementation-cpp.o $(BUILD)/client-cpp.o
	$(CXX) $^ -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/link-mixed: $(BUILD)/implementation.o $(BUILD)/client-cpp.o
	$(CXX) $^ -o $@ $(LDFLAGS) $(LDLIBS)

$(BUILD)/contract: tests/contract.c filemon.h | $(BUILD)
	$(C_BUILD) $< -o $@ $(LDFLAGS) -pthread $(LDLIBS)

format-check:
	clang-format --dry-run --Werror filemon.h examples/*.c tests/*.c

docs-check:
	clang -std=c99 -I. -Wdocumentation -Werror -fsyntax-only tests/client.c

test: $(BUILD)/contract $(BUILD)/test $(BUILD)/test-poll $(BUILD)/test-native $(BUILD)/link-c $(BUILD)/link-cpp $(BUILD)/link-mixed
	$(BUILD)/contract
	$(BUILD)/test
	$(BUILD)/test-poll
	$(BUILD)/test-native
	$(BUILD)/link-c
	$(BUILD)/link-cpp
	$(BUILD)/link-mixed

sanitize:
	$(MAKE) BUILD=$(BUILD)/sanitize CFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined' CXXFLAGS='-O1 -g -fno-omit-frame-pointer -fsanitize=address,undefined' LDFLAGS='$(LDFLAGS) -fsanitize=address,undefined' test

valgrind: $(BUILD)/test
	valgrind --quiet --leak-check=full --show-leak-kinds=all --errors-for-leak-kinds=all --track-fds=yes --error-exitcode=1 $(BUILD)/test

clean:
	rm -rf -- $(BUILD)
