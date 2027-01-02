CC        ?= gcc
BUILD_DIR ?= /tmp/xeno-video-build
CFLAGS_W  ?= -Wall -Wextra -Werror
XV_FLAGS  ?= -Wno-unused-function -Wno-array-bounds
SIMD      ?= -mavx2 -mbmi2 -mfma
INC        = -I video
SAN        = -fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer

.PHONY: all lib cli test asan portable nvenc-check fuzz bench wasm verify-py clean

all: lib cli

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

lib: $(BUILD_DIR)
	$(CC) -std=gnu99 -O3 -fPIC -shared $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(INC) video/xeno_video.c -o $(BUILD_DIR)/libxeno_video.so -lm
	$(CC) -std=gnu99 -O3 -fPIC -c $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(INC) video/xeno_video.c -o $(BUILD_DIR)/xeno_video.o
	ar rcs $(BUILD_DIR)/libxeno_video.a $(BUILD_DIR)/xeno_video.o

cli: lib
	$(CC) -std=c99 -O3 $(CFLAGS_W) $(INC) video/xeno_video_cli.c $(BUILD_DIR)/libxeno_video.a -o $(BUILD_DIR)/xeno_video_cli -lm

nvenc-check: $(BUILD_DIR)
	$(CC) -std=c99 -O2 -fPIC $(CFLAGS_W) -DNVX_CUDA_STUB $(INC) -c video/xeno_nvenc.c -o $(BUILD_DIR)/xeno_nvenc_stub.o
	$(CC) -std=c99 -O1 -g $(CFLAGS_W) $(SAN) -DNVX_CUDA_STUB $(INC) -Wl,--wrap=dlopen -Wl,--wrap=dlsym video/xeno_nvenc.c tests/test_nvenc_unit.c -o $(BUILD_DIR)/test_nvenc_unit -ldl -pthread
	$(BUILD_DIR)/test_nvenc_unit

test: cli nvenc-check
	$(CC) -std=c99 -O3 $(CFLAGS_W) video/test_lazarus.c -o $(BUILD_DIR)/test_lazarus
	$(BUILD_DIR)/test_lazarus
	$(CC) -std=c99 -O3 $(CFLAGS_W) -DXVL_TEST_WRAP_ALLOC -Wl,--wrap=malloc -Wl,--wrap=calloc -Wl,--wrap=realloc video/test_lazarus_hardening.c -o $(BUILD_DIR)/test_lazarus_hardening
	$(BUILD_DIR)/test_lazarus_hardening
	$(CC) -std=gnu99 -O3 $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(INC) video/test_xv_v2.c -o $(BUILD_DIR)/test_xv_v2 -lm
	$(BUILD_DIR)/test_xv_v2
	$(BUILD_DIR)/xeno_video_cli selftest

asan: $(BUILD_DIR) nvenc-check
	$(CC) -std=c99 -O1 -g $(CFLAGS_W) $(SAN) video/test_lazarus.c -o $(BUILD_DIR)/test_lazarus_san
	$(BUILD_DIR)/test_lazarus_san
	$(CC) -std=c99 -O1 -g $(CFLAGS_W) $(SAN) video/test_lazarus_hardening.c -o $(BUILD_DIR)/test_lazarus_hardening_san
	$(BUILD_DIR)/test_lazarus_hardening_san
	$(CC) -std=gnu99 -O1 -g $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(SAN) $(INC) video/test_xv_v2.c -o $(BUILD_DIR)/test_xv_v2_san -lm
	$(BUILD_DIR)/test_xv_v2_san
	$(CC) -std=gnu99 -O1 -g $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(SAN) $(INC) tests/test_fuzz_corpus.c -o $(BUILD_DIR)/test_fuzz_san -lm
	$(BUILD_DIR)/test_fuzz_san

portable: $(BUILD_DIR)
	$(CC) -std=gnu99 -O2 -mno-avx2 $(CFLAGS_W) $(XV_FLAGS) $(INC) video/test_xv_v2.c -o $(BUILD_DIR)/test_xv_v2_port -lm
	$(BUILD_DIR)/test_xv_v2_port
	$(CC) -std=gnu99 -O2 -mno-avx2 $(CFLAGS_W) $(XV_FLAGS) $(INC) video/xeno_video.c -c -o $(BUILD_DIR)/xeno_video_port.o
	$(CC) -std=c99 -O2 $(CFLAGS_W) $(INC) video/xeno_video_cli.c $(BUILD_DIR)/xeno_video_port.o -o $(BUILD_DIR)/xeno_video_cli_port -lm
	$(BUILD_DIR)/xeno_video_cli_port selftest

fuzz: $(BUILD_DIR)
	$(CC) -std=gnu99 -O3 $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(INC) tests/test_fuzz_corpus.c -o $(BUILD_DIR)/test_fuzz -lm
	$(BUILD_DIR)/test_fuzz

bench: $(BUILD_DIR)
	$(CC) -std=gnu99 -O3 $(SIMD) $(CFLAGS_W) $(XV_FLAGS) $(INC) video/bench_ci.c -o $(BUILD_DIR)/bench_ci -lm
	$(BUILD_DIR)/bench_ci

wasm: cli
	clang --target=wasm32 -std=c99 -O3 -ffreestanding -fno-builtin -nostdlib $(CFLAGS_W) -Wno-unused-function -I video/wasm_shim -I video -Wl,--no-entry -Wl,--export-dynamic -Wl,--initial-memory=262144 video/xeno_wasm_decoder.c -o $(BUILD_DIR)/xeno_wasm_decoder.wasm
	node tests/test_wasm_decoder.mjs $(BUILD_DIR)/xeno_wasm_decoder.wasm $(BUILD_DIR)/xeno_video_cli

verify-py:
	python3 -m py_compile video/*.py tests/*.py
	python3 video/verify_integrity.py
	python3 tests/test_xv01_compat.py
	python3 -m unittest tests/test_swarm_visual.py tests/test_playwright_recorder.py tests/test_xeno_dataset.py -v

clean:
	rm -rf $(BUILD_DIR)
