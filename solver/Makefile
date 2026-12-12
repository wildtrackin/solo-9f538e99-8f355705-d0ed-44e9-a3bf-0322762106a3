# vacsolve 求解库 Makefile
# 目标：
#   make            生成 build/libvacsolve.so 与 build/libvacsolve.a
#   make check      ASan+UBSan 下构建并运行验收测试（两档精度对照 / 16 MiB / 场景复现）
#   make refgen     生成 n=960 参考值（慢，约 1 分钟）
#   make clean

CXX ?= g++
CXXFLAGS ?= -O2 -std=c++17 -Wall -Wextra -fPIC
SANFLAGS := -fsanitize=address,undefined -fno-omit-frame-pointer -g

BUILD := build
INC := -Iinclude

LIB_SRC := src/vacsolve.cpp
LIB_OBJ := $(BUILD)/vacsolve.o

.PHONY: all check refgen clean

all: $(BUILD)/libvacsolve.so $(BUILD)/libvacsolve.a

$(BUILD):
	mkdir -p $(BUILD)

$(LIB_OBJ): $(LIB_SRC) include/vacsolve.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INC) -c $< -o $@

$(BUILD)/libvacsolve.so: $(LIB_OBJ)
	$(CXX) -shared -o $@ $^

$(BUILD)/libvacsolve.a: $(LIB_OBJ)
	ar rcs $@ $^

# ---- 测试（ASan + UBSan）----
$(BUILD)/test_solver: tests/test_solver.cpp $(LIB_SRC) include/vacsolve.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(SANFLAGS) $(INC) tests/test_solver.cpp $(LIB_SRC) -o $@

check: $(BUILD)/test_solver
	ASAN_OPTIONS=detect_leaks=1 UBSAN_OPTIONS=halt_on_error=1 ./$(BUILD)/test_solver

# ---- 参考值生成（非 ASan，n=960）----
$(BUILD)/refgen: tests/refgen.cpp $(LIB_SRC) include/vacsolve.h | $(BUILD)
	$(CXX) $(CXXFLAGS) $(INC) tests/refgen.cpp $(LIB_SRC) -o $@

refgen: $(BUILD)/refgen
	./$(BUILD)/refgen 960

clean:
	rm -rf $(BUILD)
