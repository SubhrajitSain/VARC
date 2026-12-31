CC ?= gcc
TARGET = varc
SRC = varc.c

BASE_FLAGS = -O3 -march=native -flto -fomit-frame-pointer -pthread -Wall -Wextra
EXTRA_FLAGS ?=

PGO_DIR = .pgo_data
TRAIN_DIR = .pgo_train_dataset
TRAIN_ARC = .pgo_train.varc
SILESIA_ZIP = silesia.zip
SILESIA_DIR = silesia
SILESIA_ARC = silesia.varc
SILESIA_URL = https://mattmahoney.net/dc/silesia.zip

VARC ?= ./varc
PREFIX ?= /usr

.PHONY: all good ultra standard clean ensure-varc ensure-silesia test gzip_test zstd_test install uninstall

all: standard

ensure-silesia:
	@if [ ! -d "$(SILESIA_DIR)" ]; then \
		echo "[*] downloading Silesia corpus..."; \
		curl -sSL -o $(SILESIA_ZIP) $(SILESIA_URL) || wget -qO $(SILESIA_ZIP) $(SILESIA_URL); \
		mkdir -p $(SILESIA_DIR); \
		unzip -q $(SILESIA_ZIP) -d $(SILESIA_DIR); \
		rm -f $(SILESIA_ZIP); \
	fi

ensure-varc:
	@if [ "$(origin VARC)" = "command line" ] || [ "$(origin VARC)" = "environment" ]; then \
		if [ ! -x "$(VARC)" ]; then \
			echo "[x] provided VARC binary '$(VARC)' does not exist or is not executable!"; \
			exit 1; \
		fi; \
	else \
		if [ ! -x "$(VARC)" ]; then \
			echo "[!] $(VARC) not found, building with '$(MAKE) ultra'..."; \
			$(MAKE) ultra; \
		fi; \
	fi

standard: clean
	@echo "[*] building $(TARGET) with standard LTO..."
	$(CC) $(BASE_FLAGS) $(EXTRA_FLAGS) $(SRC) -o $(TARGET)
	@echo "[s] build complete: ./$(TARGET)"

good: clean
	@mkdir -p $(PGO_DIR)
	@echo "[*] [1/4] compiling base binary..."
	$(CC) $(BASE_FLAGS) $(EXTRA_FLAGS) -fprofile-generate=$(PGO_DIR) $(SRC) -o $(TARGET)
	@echo "[*] [2/4] generating training data & profiling..."
	@mkdir -p $(TRAIN_DIR)
	@for i in $$(seq 1 15); do cat $(SRC) >> $(TRAIN_DIR)/sample_code.c; done
	@for i in $$(seq 1 20); do echo "VARC_SYSTEM_ROOTFS_PARAM_TEST_ENTRY_$$i=1" >> $(TRAIN_DIR)/sample_config.cfg; done
	./$(TARGET) -c -f $(TRAIN_ARC) -v $(TRAIN_DIR)
	./$(TARGET) -t -f $(TRAIN_ARC) -v
	@echo "[*] [3/4] compiling good PGO-optimized binary with LTO..."
	@rm -f $(TARGET)
	$(CC) $(BASE_FLAGS) -fprofile-use=$(PGO_DIR) -fprofile-correction $(SRC) -o $(TARGET)
	@echo "[*] [4/4] cleaning up build artifacts..."
	@rm -rf $(PGO_DIR) $(TRAIN_DIR) $(TRAIN_ARC)
	@echo "[s] build complete: ./$(TARGET)"

ultra: clean ensure-silesia
	@mkdir -p $(PGO_DIR)
	@echo "[*] [1/4] compiling base binary..."
	$(CC) $(BASE_FLAGS) $(EXTRA_FLAGS) -fprofile-generate=$(PGO_DIR) $(SRC) -o $(TARGET)
	@echo "[*] [2/4] training on Silesia corpus..."
	./$(TARGET) -c -f $(SILESIA_ARC) -v $(SILESIA_DIR)
	./$(TARGET) -t -f $(SILESIA_ARC) -v
	@echo "[*] [3/4] compiling ultra Silesia-trained PGO + LTO binary..."
	@rm -f $(TARGET)
	$(CC) $(BASE_FLAGS) -fprofile-use=$(PGO_DIR) -fprofile-correction $(SRC) -o $(TARGET)
	@echo "[*] [4/4] cleaning up build artifacts..."
	@rm -rf $(PGO_DIR) $(SILESIA_ARC)
	@echo "[s] build complete: ./$(TARGET)"

test: ensure-varc ensure-silesia
	@echo "[i] testing VARC (max settings) against Silesia corpus."
	@echo "[i] VARC binary: $(VARC)"
	@rm -f test_bench.varc
	@echo "[*] compressing with VARC..."
	@T0=$$(date +%s%N); \
	$(VARC) -c -q -f test_bench.varc $(SILESIA_DIR) > /dev/null; \
	T1=$$(date +%s%N); \
	C_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T1 - $$T0)/1000000000}"); \
	C_SIZE=$$(stat -c %s test_bench.varc 2>/dev/null || stat -f %z test_bench.varc); \
	echo "[*] testing decompression..."; \
	T2=$$(date +%s%N); \
	$(VARC) -t -f test_bench.varc > /dev/null; \
	T3=$$(date +%s%N); \
	D_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T3 - $$T2)/1000000000}"); \
	ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -c %s {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	if [ "$$ORIG_BYTES" -eq 0 ]; then \
		ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -f %z {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	fi; \
	RATIO=$$(awk "BEGIN {printf \"%.2f\", ($$C_SIZE * 100.0) / $$ORIG_BYTES}"); \
	D_SPEED=$$(awk "BEGIN {printf \"%.2f\", ($$ORIG_BYTES / 1048576.0) / $$D_TIME}"); \
	C_SIZE_MB=$$(awk "BEGIN {printf \"%.2f\", $$C_SIZE / 1048576.0}"); \
	echo ""; \
	printf "%-10s | %-12s | %-10s | %-12s | %-14s | %-14s\n" "Engine" "Comp Size" "Ratio" "Comp Time" "Decomp Time" "Decomp Speed"; \
	echo "------------------------------------------------------------------------------------------"; \
	printf "%-10s | %-9s MB | %-9s%% | %-10s s | %-12s s | %-8s MB/s\n" "VARC" "$$C_SIZE_MB" "$$RATIO" "$$C_TIME" "$$D_TIME" "$$D_SPEED";
	@rm -f test_bench.varc

gzip_test: ensure-varc ensure-silesia
	@if ! command -v gzip >/dev/null 2>&1; then \
		echo "[x] 'gzip' command not found."; \
		exit 1; \
	fi
	@echo "[i] testing VARC (max settings) against GZIP -9 on Silesia."
	@rm -f bench.varc bench.tar.gz
	@echo "[*] [1/4] compressing with VARC..."
	@T0=$$(date +%s%N); \
	$(VARC) -c -f bench.varc -q -9 $(SILESIA_DIR) > /dev/null; \
	T1=$$(date +%s%N); \
	VARC_C_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T1 - $$T0)/1000000000}"); \
	VARC_SIZE=$$(stat -c %s bench.varc 2>/dev/null || stat -f %z bench.varc); \
	echo "[*] [2/4] testing decompression with VARC..."; \
	T2=$$(date +%s%N); \
	$(VARC) -t -f bench.varc > /dev/null; \
	T3=$$(date +%s%N); \
	VARC_D_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T3 - $$T2)/1000000000}"); \
	echo "[*] [3/4] compressing with GZIP..."; \
	T4=$$(date +%s%N); \
	tar -cf - $(SILESIA_DIR) | gzip -9 > bench.tar.gz; \
	T5=$$(date +%s%N); \
	GZIP_C_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T5 - $$T4)/1000000000}"); \
	GZIP_SIZE=$$(stat -c %s bench.tar.gz 2>/dev/null || stat -f %z bench.tar.gz); \
	echo "[*] [4/4] testing decompression with GZIP..."; \
	T6=$$(date +%s%N); \
	gzip -t bench.tar.gz; \
	T7=$$(date +%s%N); \
	GZIP_D_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T7 - $$T6)/1000000000}"); \
	ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -c %s {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	if [ "$$ORIG_BYTES" -eq 0 ]; then \
		ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -f %z {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	fi; \
	VARC_RATIO=$$(awk "BEGIN {printf \"%.2f\", ($$VARC_SIZE * 100.0) / $$ORIG_BYTES}"); \
	GZIP_RATIO=$$(awk "BEGIN {printf \"%.2f\", ($$GZIP_SIZE * 100.0) / $$ORIG_BYTES}"); \
	VARC_D_SPD=$$(awk "BEGIN {printf \"%.2f\", ($$ORIG_BYTES / 1048576.0) / $$VARC_D_TIME}"); \
	GZIP_D_SPD=$$(awk "BEGIN {printf \"%.2f\", ($$ORIG_BYTES / 1048576.0) / $$GZIP_D_TIME}"); \
	VARC_MB=$$(awk "BEGIN {printf \"%.2f\", $$VARC_SIZE / 1048576.0}"); \
	GZIP_MB=$$(awk "BEGIN {printf \"%.2f\", $$GZIP_SIZE / 1048576.0}"); \
	echo ""; \
	printf "%-10s | %-12s | %-10s | %-12s | %-14s | %-14s\n" "Engine" "Comp Size" "Ratio" "Comp Time" "Decomp Time" "Decomp Speed"; \
	echo "------------------------------------------------------------------------------------------"; \
	printf "%-10s | %-9s MB | %-9s%% | %-10s s | %-12s s | %-8s MB/s\n" "VARC" "$$VARC_MB" "$$VARC_RATIO" "$$VARC_C_TIME" "$$VARC_D_TIME" "$$VARC_D_SPD"; \
	printf "%-10s | %-9s MB | %-9s%% | %-10s s | %-12s s | %-8s MB/s\n" "GZIP" "$$GZIP_MB" "$$GZIP_RATIO" "$$GZIP_C_TIME" "$$GZIP_D_TIME" "$$GZIP_D_SPD"; \
	if [ $$VARC_SIZE -lt $$GZIP_SIZE ]; then \
		SAVED=$$(awk "BEGIN {printf \"%.2f\", ($$GZIP_SIZE - $$VARC_SIZE)/1048576.0}"); \
		echo "VARC beats GZIP by $$SAVED MB on Silesia!"; \
	else \
		echo "VARC did not beat GZIP on the test."; \
	fi;
	@rm -f bench.varc bench.tar.gz

zstd_test: ensure-varc ensure-silesia
	@if ! command -v zstd >/dev/null 2>&1; then \
		echo "[x] 'zstd' command not found."; \
		exit 1; \
	fi
	@echo "[i] testing VARC (max settings) against Zstd -19 on Silesia."
	@rm -f bench.varc bench.tar.zst
	@echo "[*] [1/4] compressing with VARC..."
	@T0=$$(date +%s%N); \
	$(VARC) -c -f bench.varc -q -9 $(SILESIA_DIR) > /dev/null; \
	T1=$$(date +%s%N); \
	VARC_C_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T1 - $$T0)/1000000000}"); \
	VARC_SIZE=$$(stat -c %s bench.varc 2>/dev/null || stat -f %z bench.varc); \
	echo "[*] [2/4] testing decompression with VARC..."; \
	T2=$$(date +%s%N); \
	$(VARC) -t -f bench.varc > /dev/null; \
	T3=$$(date +%s%N); \
	VARC_D_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T3 - $$T2)/1000000000}"); \
	echo "[*] [3/4] compressing with ZSTD..."; \
	T4=$$(date +%s%N); \
	tar -cf - $(SILESIA_DIR) | zstd -19 -q > bench.tar.zst; \
	T5=$$(date +%s%N); \
	ZSTD_C_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T5 - $$T4)/1000000000}"); \
	ZSTD_SIZE=$$(stat -c %s bench.tar.zst 2>/dev/null || stat -f %z bench.tar.zst); \
	echo "[*] [4/4] testing decompression with ZSTD..."; \
	T6=$$(date +%s%N); \
	zstd -t -q bench.tar.zst; \
	T7=$$(date +%s%N); \
	ZSTD_D_TIME=$$(awk "BEGIN {printf \"%.3f\", ($$T7 - $$T6)/1000000000}"); \
	ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -c %s {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	if [ "$$ORIG_BYTES" -eq 0 ]; then \
		ORIG_BYTES=$$(find "$(SILESIA_DIR)" -type f -exec stat -f %z {} + 2>/dev/null | awk '{s+=$$1} END {print s+0}'); \
	fi; \
	VARC_RATIO=$$(awk "BEGIN {printf \"%.2f\", ($$VARC_SIZE * 100.0) / $$ORIG_BYTES}"); \
	ZSTD_RATIO=$$(awk "BEGIN {printf \"%.2f\", ($$ZSTD_SIZE * 100.0) / $$ORIG_BYTES}"); \
	VARC_D_SPD=$$(awk "BEGIN {printf \"%.2f\", ($$ORIG_BYTES / 1048576.0) / $$VARC_D_TIME}"); \
	ZSTD_D_SPD=$$(awk "BEGIN {printf \"%.2f\", ($$ORIG_BYTES / 1048576.0) / $$ZSTD_D_TIME}"); \
	VARC_MB=$$(awk "BEGIN {printf \"%.2f\", $$VARC_SIZE / 1048576.0}"); \
	ZSTD_MB=$$(awk "BEGIN {printf \"%.2f\", $$ZSTD_SIZE / 1048576.0}"); \
	echo ""; \
	printf "%-10s | %-12s | %-10s | %-12s | %-14s | %-14s\n" "Engine" "Comp Size" "Ratio" "Comp Time" "Decomp Time" "Decomp Speed"; \
	echo "------------------------------------------------------------------------------------------"; \
	printf "%-10s | %-9s MB | %-9s%% | %-10s s | %-12s s | %-8s MB/s\n" "VARC" "$$VARC_MB" "$$VARC_RATIO" "$$VARC_C_TIME" "$$VARC_D_TIME" "$$VARC_D_SPD"; \
	printf "%-10s | %-9s MB | %-9s%% | %-10s s | %-12s s | %-8s MB/s\n" "ZSTD" "$$ZSTD_MB" "$$ZSTD_RATIO" "$$ZSTD_C_TIME" "$$ZSTD_D_TIME" "$$ZSTD_D_SPD"; \
	if [ $$VARC_SIZE -lt $$ZSTD_SIZE ]; then \
		SAVED=$$(awk "BEGIN {printf \"%.2f\", ($$ZSTD_SIZE - $$VARC_SIZE)/1048576.0}"); \
		echo "VARC beats ZSTD by $$SAVED MB on Silesia!"; \
	else \
		echo "VARC did not beat ZSTD on the test."; \
	fi;
	@rm -f bench.varc bench.tar.zst

clean:
	@echo "[*] cleaning..."
	@rm -rf $(TARGET) $(PGO_DIR) $(TRAIN_DIR) $(TRAIN_ARC) $(SILESIA_ARC) *.gcda *.gcno test_bench.varc bench.varc bench.tar.gz bench.tar.zst

install: $(VARC)
	@echo "[*] installing $(VARC) to $(PREFIX)/bin/varc..."
	cp -v $(VARC) $(PREFIX)/bin/varc && chmod +x $(PREFIX)/bin/varc
	@echo "[s] installed VARC successfully, run using: varc"

uninstall:
	@echo "[*] uninstalling $(PREFIX)/bin/varc..."
	rm -fv $(PREFIX)/bin/varc
	@echo "[s] uninstalled VARC successfully."