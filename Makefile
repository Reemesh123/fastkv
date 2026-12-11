CXX      ?= g++
CXXFLAGS ?= -std=c++17 -O2 -pthread -Wall -Wextra
CPPFLAGS += -Isrc -MMD -MP

BUILD   := build
LIB_OBJ := $(BUILD)/store.o $(BUILD)/protocol.o

.PHONY: all test clean

all: fastkv_server

fastkv_server: $(LIB_OBJ) $(BUILD)/main.o
	$(CXX) $(CXXFLAGS) $^ -o $@

test_fastkv: $(LIB_OBJ) $(BUILD)/test_fastkv.o
	$(CXX) $(CXXFLAGS) $^ -o $@

test: test_fastkv
	./test_fastkv

$(BUILD)/%.o: src/%.cpp | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD)/%.o: tests/%.cpp | $(BUILD)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(BUILD):
	mkdir -p $@

clean:
	rm -rf $(BUILD) fastkv_server test_fastkv

-include $(wildcard $(BUILD)/*.d)