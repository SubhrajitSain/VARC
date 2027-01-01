# VARC: Vacuum ARChive v1

### **A zero-dependency, single-file compression and archival engine in C that out-decompresses GZIP by ~5.17 MB and outruns Zstd -19 on compression and decompression speed, on the Silesia corpus, all in ~2000 lines.**

**VARC** packs files, directories, symlinks, and special nodes cleanly, all inside one self-contained C file (`varc.c`, **1,989 lines**) with zero external libraries. It pairs **2 MB blocks**, **deep LZ77 search with repeat offsets**, **canonical Huffman coding**, **multi-threaded compression with ordered block writing**, **multi-threaded decompression with ordered block consumption**, **CRC32 block integrity verification**, and **path/symlink safety hardening**; built for high compression ratios and blasting decompression throughput out the roof.

---

## Install Guide

### What You Need

* A C99/C11/C17 compiler (`gcc` or `clang`) with `pthread` support.
* `make` for building with the `Makefile`.

### Build from Source (`varc.c`)

Kindly check the `Makefile` first to inspect the exact build flags and targets for your setup, then run any one below according to your choice and needs.

```bash
# Standard build (fastest compile/encode, worse in compression)
make standard

# Good build (balanced ratio and speed)
make good

# Ultra build (maximum ratio and throughput)
make ultra

```

Install or uninstall system-wide:

```bash
sudo make install
sudo make uninstall

```

### Benchmark VARC

```bash
# Benchmark VARC against GZIP -9 on the Silesia corpus
make clean ultra gzip_test

# Benchmark VARC against Zstd -19 on the Silesia corpus
make clean ultra zstd_test

```

---

## Usage

```text
Create:     varc -c -f <archive.varc> [options] <path1> [path2 ...]
Extract:    varc -x -f <archive.varc> [options]
Test:       varc -t -f <archive.varc> [options]

```

### CLI Options

* `-j <N>` - Number of worker threads for compression and decompression *(default: all CPU cores)*
* `-f <file>` - Input or output archive file *(required)*
* `-v, --verbose` - Enable verbose file and block progress logs
* `-q, --quiet` - Quiet mode; suppress summary statistics
* `-C <dir>` - Target extraction directory
* `-1` .. `-9` - Compression level (`1` = fastest, `9` = maximum ratio, default = `9`)

### Everyday Examples

#### 1. Create an Archive

```bash
./varc -c -f silesia.varc -9 silesia

```

#### 2. Verbose Mode + Custom Thread Count

```bash
./varc -c -f silesia.varc -v -9 -j 2 silesia

```

#### 3. Test Archive Integrity (Dry Run, Does NOT Write Files)

```bash
./varc -t -f silesia.varc -v

```

#### 4. Extract Into a Target Folder

```bash
mkdir -pv extracted && ./varc -x -f silesia.varc -C extracted -v

```

---

## Benchmarks (Silesia Corpus)

Measured on the Silesia corpus (`211,939,393` bytes) using VARC's `ultra` build (`62,225,289` bytes / `59.34 MB` at **29.36%**).

### VARC vs. GZIP -9 (`make clean ultra gzip_test`)

| Metric | VARC | GZIP | Direct Comparison (VARC vs. GZIP -9) |
| --- | --- | --- | --- |
| **Compressed Size** | **59.34 MB** | 64.51 MB | VARC is **1.09x** smaller (**5.17 MB** / **8.01%** smaller) |
| **Compression Ratio** | **29.36%** | 31.92% | VARC is **2.56 percentage points** lower (**8.02%** lower ratio) |
| **Compression Time** | 96.848 s | **34.206 s** | VARC is **2.83x** slower (**+62.642 s** / **+183.13%** longer) |
| **Decompression Time** | **0.534 s** | 2.046 s | VARC is **3.83x** faster (**1.512 s** / **73.90%** less time) |
| **Decompression Speed** | **378.50 MB/s** | 98.79 MB/s | VARC is **3.83x** faster (**+279.71 MB/s** / **+283.14%** higher speed) |

### VARC vs. Zstd -19 (`make clean ultra zstd_test`)

| Metric | VARC | Zstd | Direct Comparison (VARC vs. Zstd -19) |
| --- | --- | --- | --- |
| **Compressed Size** | 59.34 MB | **50.50 MB** | Zstd -19 is **1.18x** smaller (**8.84 MB** / **14.90%** smaller) |
| **Compression Ratio** | 29.36% | **24.99%** | Zstd -19 is **4.37 percentage points** lower (**14.88%** lower ratio) |
| **Compression Time** | **92.627 s** | 166.914 s | VARC is **1.80x** faster (**74.287 s** / **44.51%** less time) |
| **Decompression Time** | **0.417 s** | 0.614 s | VARC is **1.47x** faster (**0.197 s** / **32.08%** less time) |
| **Decompression Speed** | **484.70 MB/s** | 329.19 MB/s | VARC is **1.47x** faster (**+155.51 MB/s** / **+47.24%** higher speed) |

> Actual timings and speeds vary across CPUs, core counts, and storage. Both tests were run on the same device, with an Intel i3 7th Gen CPU and 4GB of RAM alongside 16GB of swap space, run from within VS Code with Brave Web Browser idle in the background for memory efficiency and speed testing.

---

## License & Authors

* **License:** MIT License
* **Author:** Subhrajit Sain (© 2026)
