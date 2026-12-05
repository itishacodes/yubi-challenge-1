# Top-level automation. `make run` = build (-O3, C++20) -> ctest -> valuation -> 100k benchmark.
BUILD_DIR  ?= build
OUT_DIR    ?= output
BENCH_N    ?= 100000
THREADS    ?= 0
JOBS       ?= $(shell nproc 2>/dev/null || echo 4)
CMAKE      ?= cmake
CTEST      ?= ctest
BIN        := $(BUILD_DIR)/bond_engine

.PHONY: all build test run bench valuate clean

all: build

build:
	@$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=Release > /dev/null
	@$(CMAKE) --build $(BUILD_DIR) -j $(JOBS)

test: build
	@cd $(BUILD_DIR) && $(CTEST) --output-on-failure -j $(JOBS)

valuate: build
	@./$(BIN) --bonds data/sample_bonds.csv --curves data/yield_curves.csv --holidays data/holidays.csv --out-dir $(OUT_DIR) --threads $(THREADS)

run: test
	@./$(BIN) --bonds data/sample_bonds.csv --curves data/yield_curves.csv --holidays data/holidays.csv --out-dir $(OUT_DIR) \
	          --threads $(THREADS) --bench $(BENCH_N)

bench: build
	@./$(BIN) --bonds data/sample_bonds.csv --curves data/yield_curves.csv --holidays data/holidays.csv --out-dir $(OUT_DIR) \
	          --threads $(THREADS) --bench $(BENCH_N) --no-table --no-verify

clean:
	@rm -rf $(BUILD_DIR) $(OUT_DIR)
