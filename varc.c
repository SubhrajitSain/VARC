/////////////////////////////////////////////////////
/* * * * * * * * * * * * * * * * * * * * * * * * * */
/*                                                 */
/*             VARC: Vacuum Archive v1             */
/*             -----------------------             */
/*                                                 */
/* Its' a file compression engine. In one file.    */
/* With zero extra dependencies.                   */
/*                                                 */
/* (c) 2026 VARC by Subhrajit Sain.                */
/* All rights reserved.                            */
/* Licensed under the MIT License.                 */
/*                                                 */
/* https://github.com/MrrpOS/varc                  */
/*                                                 */
/* * * * * * * * * * * * * * * * * * * * * * * * * */
/////////////////////////////////////////////////////

#define _GNU_SOURCE
#define _FILE_OFFSET_BITS 64

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <pthread.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <direct.h>
#define mkdir(p, m) _mkdir(p)
#define lstat(p, b) stat(p, b)
#define S_ISLNK(m) 0
#define S_ISFIFO(m) 0
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISBLK(m) 0
#define makedev(maj, min) 0
#define major(dev) 0
#define minor(dev) 0
#else
#include <dirent.h>
#include <unistd.h>
#include <utime.h>
#include <sys/sysmacros.h>
#endif

#ifdef _MSC_VER
#include <intrin.h>
#endif

#define VARC_MAGIC          0x43524156u
#define VARC_VERSION        1
#define VARC_BLOCK_SIZE     (2 * 1024 * 1024)
#define VARC_HASH_BITS      20
#define VARC_HASH_SIZE      (1 << VARC_HASH_BITS)

#define NUM_LIT_LEN         286
#define NUM_DIST            45
#define MAX_CODE_LEN        12
#define LUT_BITS            12

enum VarcEntryType {
    VARC_TYPE_REG  = 1,
    VARC_TYPE_DIR  = 2,
    VARC_TYPE_LNK  = 3,
    VARC_TYPE_FIFO = 4,
    VARC_TYPE_CHR  = 5,
    VARC_TYPE_BLK  = 6
};

typedef struct {
    bool verbose;
    bool quiet;
    int  level;
    int  max_chain;
    int  jobs;
    const char *target_dir;
} VarcConfig;

static VarcConfig g_cfg = {
    .verbose = false,
    .quiet = false,
    .level = 9,
    .max_chain = 1024,
    .jobs = 0,
    .target_dir = NULL
};

static inline void write_u16_le(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static inline uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}
static inline void write_u32_le(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static inline uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void write_u64_le(uint8_t *p, uint64_t v) {
    write_u32_le(p, (uint32_t)v);
    write_u32_le(p + 4, (uint32_t)(v >> 32));
}
static inline uint64_t read_u64_le(const uint8_t *p) {
    return (uint64_t)read_u32_le(p) | ((uint64_t)read_u32_le(p + 4) << 32);
}

static uint32_t crc32_tab[16][256];
static void init_crc32(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int j = 0; j < 8; j++) {
            c = (c & 1) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        crc32_tab[0][i] = c;
    }
    for (uint32_t i = 0; i < 256; i++) {
        for (int j = 1; j < 16; j++) {
            crc32_tab[j][i] = crc32_tab[0][crc32_tab[j - 1][i] & 0xFF] ^ (crc32_tab[j - 1][i] >> 8);
        }
    }
}

static uint32_t update_crc32(uint32_t crc, const uint8_t *buf, size_t len) {
    crc = ~crc;
    const uint8_t *p = buf;
    while (len >= 16) {
        uint32_t l0 = read_u32_le(p) ^ crc;
        uint32_t l1 = read_u32_le(p + 4);
        uint32_t l2 = read_u32_le(p + 8);
        uint32_t l3 = read_u32_le(p + 12);
        crc = crc32_tab[15][l0 & 0xFF] ^
              crc32_tab[14][(l0 >> 8) & 0xFF] ^
              crc32_tab[13][(l0 >> 16) & 0xFF] ^
              crc32_tab[12][(l0 >> 24) & 0xFF] ^
              crc32_tab[11][l1 & 0xFF] ^
              crc32_tab[10][(l1 >> 8) & 0xFF] ^
              crc32_tab[9][(l1 >> 16) & 0xFF] ^
              crc32_tab[8][(l1 >> 24) & 0xFF] ^
              crc32_tab[7][l2 & 0xFF] ^
              crc32_tab[6][(l2 >> 8) & 0xFF] ^
              crc32_tab[5][(l2 >> 16) & 0xFF] ^
              crc32_tab[4][(l2 >> 24) & 0xFF] ^
              crc32_tab[3][l3 & 0xFF] ^
              crc32_tab[2][(l3 >> 8) & 0xFF] ^
              crc32_tab[1][(l3 >> 16) & 0xFF] ^
              crc32_tab[0][(l3 >> 24) & 0xFF];
        p += 16;
        len -= 16;
    }
    while (len--) {
        crc = crc32_tab[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    }
    return ~crc;
}

static uint32_t len_base[29];
static uint8_t  len_extra_bits[29];
static uint32_t dist_base[NUM_DIST];
static uint8_t  dist_extra_bits[NUM_DIST];

static void init_codec_tables(void) {
    uint32_t cur_len = 3;
    for (int i = 0; i < 28; i++) {
        len_base[i] = cur_len;
        len_extra_bits[i] = (i < 8) ? 0 : ((i - 4) >> 2);
        cur_len += (1U << len_extra_bits[i]);
    }
    len_base[28] = cur_len;
    len_extra_bits[28] = 16;

    dist_base[0] = 0; dist_extra_bits[0] = 0;
    dist_base[1] = 0; dist_extra_bits[1] = 0;
    dist_base[2] = 0; dist_extra_bits[2] = 0;

    uint32_t cur_dist = 1;
    for (int i = 3; i < NUM_DIST; i++) {
        dist_base[i] = cur_dist;
        dist_extra_bits[i] = (i < 7) ? 0 : ((i - 5) >> 1);
        cur_dist += (1U << dist_extra_bits[i]);
    }
}

static inline uint16_t bit_reverse16(uint16_t code, int len) {
    uint16_t res = 0;
    for (int i = 0; i < len; i++) {
        res = (res << 1) | ((code >> i) & 1);
    }
    return res;
}

typedef struct {
    uint8_t *ptr;
    uint64_t bit_buf;
    int bit_count;
} BitWriter;

static inline void bw_init(BitWriter *bw, uint8_t *dst) {
    bw->ptr = dst;
    bw->bit_buf = 0;
    bw->bit_count = 0;
}

static inline void bw_write(BitWriter *bw, uint32_t val, int bits) {
    if (bits < 32) val &= ((1U << bits) - 1);
    bw->bit_buf |= ((uint64_t)val << bw->bit_count);
    bw->bit_count += bits;
    if (bw->bit_count >= 32) {
        write_u32_le(bw->ptr, (uint32_t)bw->bit_buf);
        bw->ptr += 4;
        bw->bit_buf >>= 32;
        bw->bit_count -= 32;
    }
}

static inline void bw_flush(BitWriter *bw) {
    while (bw->bit_count > 0) {
        *bw->ptr++ = (uint8_t)(bw->bit_buf & 0xFF);
        bw->bit_buf >>= 8;
        bw->bit_count -= 8;
    }
}

typedef struct {
    const uint8_t *ptr;
    const uint8_t *end;
    uint64_t bit_buf;
    int bit_count;
} BitReader;

static inline void br_init(BitReader *br, const uint8_t *src, size_t len) {
    br->ptr = src;
    br->end = src + len;
    br->bit_buf = 0;
    br->bit_count = 0;
}

static inline void br_fill(BitReader *br) {
    if (br->bit_count <= 32) {
        if (br->bit_count == 0 && br->ptr + 8 <= br->end) {
            br->bit_buf = read_u64_le(br->ptr);
            br->ptr += 8;
            br->bit_count = 64;
        } else if (br->ptr + 4 <= br->end) {
            uint32_t val = read_u32_le(br->ptr);
            br->ptr += 4;
            br->bit_buf |= ((uint64_t)val << br->bit_count);
            br->bit_count += 32;
        } else {
            while (br->bit_count <= 56 && br->ptr < br->end) {
                br->bit_buf |= ((uint64_t)(*br->ptr++) << br->bit_count);
                br->bit_count += 8;
            }
            if (br->ptr >= br->end && br->bit_count < 32) {
                br->bit_count = 32;
            }
        }
    }
}

static inline uint32_t br_peek(BitReader *br, int bits) {
    return (uint32_t)(br->bit_buf & ((1ULL << bits) - 1));
}

static inline void br_consume(BitReader *br, int bits) {
    if (bits > br->bit_count) {
        br->bit_buf = 0;
        br->bit_count = 0;
    } else {
        br->bit_buf >>= bits;
        br->bit_count -= bits;
    }
}

static inline uint32_t br_read(BitReader *br, int bits) {
    br_fill(br);
    uint32_t val = (uint32_t)(br->bit_buf & ((1ULL << bits) - 1));
    br_consume(br, bits);
    return val;
}

typedef struct {
    uint32_t freq;
    int16_t left;
    int16_t right;
} HNode;

static void heap_sift_down(int *heap, int heap_size, const HNode *nodes, int idx) {
    while ((idx << 1) + 1 < heap_size) {
        int left = (idx << 1) + 1;
        int right = left + 1;
        int sm = idx;
        if (nodes[heap[left]].freq < nodes[heap[sm]].freq) sm = left;
        if (right < heap_size && nodes[heap[right]].freq < nodes[heap[sm]].freq) sm = right;
        if (sm != idx) {
            int tmp = heap[idx]; heap[idx] = heap[sm]; heap[sm] = tmp;
            idx = sm;
        } else break;
    }
}

static void heap_sift_up(int *heap, const HNode *nodes, int idx) {
    while (idx > 0) {
        int p = (idx - 1) >> 1;
        if (nodes[heap[idx]].freq < nodes[heap[p]].freq) {
            int tmp = heap[idx]; heap[idx] = heap[p]; heap[p] = tmp;
            idx = p;
        } else break;
    }
}

static void generate_canonical_codes(const uint8_t *bit_len, int num_symbols, uint16_t *codes) {
    uint16_t bl_count[MAX_CODE_LEN + 1] = {0};
    for (int i = 0; i < num_symbols; i++) {
        if (bit_len[i] > 0 && bit_len[i] <= MAX_CODE_LEN) {
            bl_count[bit_len[i]]++;
        }
    }
    uint16_t next_code[MAX_CODE_LEN + 1] = {0};
    uint16_t code = 0;
    bl_count[0] = 0;
    for (int bits = 1; bits <= MAX_CODE_LEN; bits++) {
        code = (code + bl_count[bits - 1]) << 1;
        next_code[bits] = code;
    }
    for (int i = 0; i < num_symbols; i++) {
        int len = bit_len[i];
        if (len > 0) {
            codes[i] = bit_reverse16(next_code[len]++, len);
        } else {
            codes[i] = 0;
        }
    }
}

static void build_huffman_tree(const uint32_t *freq, int num_symbols, uint8_t *bit_len, uint16_t *codes) {
    int active[NUM_LIT_LEN];
    int n_active = 0;
    for (int i = 0; i < num_symbols; i++) {
        bit_len[i] = 0;
        codes[i] = 0;
        if (freq[i] > 0) active[n_active++] = i;
    }

    if (n_active == 0) return;
    if (n_active == 1) {
        bit_len[active[0]] = 1;
        codes[active[0]] = 0;
        return;
    }

    HNode nodes[NUM_LIT_LEN * 2];
    int heap[NUM_LIT_LEN * 2];
    int heap_size = 0;

    for (int i = 0; i < n_active; i++) {
        int sym = active[i];
        nodes[sym].freq = freq[sym];
        nodes[sym].left = -1;
        nodes[sym].right = -1;
        heap[heap_size++] = sym;
    }

    for (int i = (heap_size >> 1) - 1; i >= 0; i--) {
        heap_sift_down(heap, heap_size, nodes, i);
    }

    int next_node = num_symbols;
    while (heap_size > 1) {
        int n1 = heap[0];
        heap[0] = heap[--heap_size];
        heap_sift_down(heap, heap_size, nodes, 0);

        int n2 = heap[0];
        heap[0] = heap[--heap_size];
        heap_sift_down(heap, heap_size, nodes, 0);

        int p = next_node++;
        nodes[p].freq = nodes[n1].freq + nodes[n2].freq;
        nodes[p].left = n1;
        nodes[p].right = n2;

        heap[heap_size++] = p;
        heap_sift_up(heap, nodes, heap_size - 1);
    }

    int stack[NUM_LIT_LEN * 2];
    int depth[NUM_LIT_LEN * 2];
    int top = 0;
    stack[top] = heap[0];
    depth[top] = 0;
    top++;

    while (top > 0) {
        top--;
        int u = stack[top];
        int d = depth[top];
        if (nodes[u].left == -1) {
            bit_len[u] = (uint8_t)(d > MAX_CODE_LEN ? MAX_CODE_LEN : d);
        } else {
            stack[top] = nodes[u].right; depth[top] = d + 1; top++;
            stack[top] = nodes[u].left;  depth[top] = d + 1; top++;
        }
    }

    while (1) {
        uint32_t total = 0;
        for (int i = 0; i < num_symbols; i++) {
            if (bit_len[i] > 0) total += (1U << (MAX_CODE_LEN - bit_len[i]));
        }
        if (total <= (1U << MAX_CODE_LEN)) break;
        int best_sym = -1;
        for (int i = 0; i < num_symbols; i++) {
            if (bit_len[i] > 0 && bit_len[i] < MAX_CODE_LEN) {
                if (best_sym == -1 || bit_len[i] < bit_len[best_sym]) {
                    best_sym = i;
                }
            }
        }
        if (best_sym != -1) bit_len[best_sym]++;
        else break;
    }

    generate_canonical_codes(bit_len, num_symbols, codes);
}

static void build_lut(const uint8_t *bit_len, const uint16_t *codes, int num_symbols, uint16_t *lut) {
    memset(lut, 0, (1 << LUT_BITS) * sizeof(uint16_t));
    for (int s = 0; s < num_symbols; s++) {
        int len = bit_len[s];
        if (len > 0 && len <= LUT_BITS) {
            uint16_t code = codes[s];
            uint16_t val = (uint16_t)((s << 4) | len);
            int step = 1 << len;
            for (int idx = code; idx < (1 << LUT_BITS); idx += step) {
                lut[idx] = val;
            }
        }
    }
}

static inline uint32_t decode_symbol(BitReader *br, const uint16_t *lut) {
    if (br->bit_count < LUT_BITS) {
        br_fill(br);
    }
    uint32_t peek = (uint32_t)(br->bit_buf & ((1ULL << LUT_BITS) - 1));
    uint16_t entry = lut[peek];
    int len = entry & 0x0F;
    if (len == 0) {
        return 0xDEADC0DE;
    }
    br->bit_buf >>= len;
    br->bit_count -= len;
    return (uint32_t)(entry >> 4);
}

typedef struct {
    uint16_t sym;
    uint8_t  dist_code;
    uint16_t extra_len;
    uint32_t extra_dist;
    uint8_t  len_bits;
    uint8_t  dist_bits;
} LzToken;

typedef struct {
    int32_t head[VARC_HASH_SIZE];
    int32_t prev[VARC_BLOCK_SIZE];
    LzToken tokens[VARC_BLOCK_SIZE + 1];
    uint8_t comp_staging[VARC_BLOCK_SIZE * 2 + 65536];
} LzContext;

static inline uint32_t hash4(const uint8_t *p) {
    uint32_t v = read_u32_le(p);
    return (v * 0x9E3779B1u) >> (32 - VARC_HASH_BITS);
}

static inline bool is_match_profitable(size_t len, uint32_t dist, int rep_idx) {
    if (rep_idx >= 0) return true;
    if (len == 3) return dist <= 512;
    if (len == 4) return dist <= 32768;
    return true;
}

static inline size_t common_match_len(const uint8_t *s1, const uint8_t *s2, size_t max_l) {
    size_t l = 0;
    while (l + 8 <= max_l) {
        uint64_t diff = read_u64_le(s1 + l) ^ read_u64_le(s2 + l);
        if (diff != 0) {
            #if defined(__GNUC__) || defined(__clang__)
            return l + (size_t)(__builtin_ctzll(diff) >> 3);
            #elif defined(_MSC_VER)
            unsigned long idx;
            _BitScanForward64(&idx, diff);
            return l + (size_t)(idx >> 3);
            #else
            while (l < max_l && s1[l] == s2[l]) l++;
            return l;
            #endif
        }
        l += 8;
    }
    while (l < max_l && s1[l] == s2[l]) l++;
    return l;
}

static size_t varc_compress_block(const uint8_t *src, size_t src_len, uint8_t *dst, LzContext *ctx) {
    if (src_len == 0) return 0;

    memset(ctx->head, -1, sizeof(ctx->head));
    size_t num_tokens = 0;
    uint32_t freq_ll[NUM_LIT_LEN] = {0};
    uint32_t freq_d[NUM_DIST] = {0};

    size_t cur = 0;
    uint32_t rep[3] = {1, 4, 8};

    while (cur < src_len) {
        size_t best_len = 0;
        uint32_t best_dist = 0;
        int best_rep = -1;

        for (int r = 0; r < 3; r++) {
            if (rep[r] > 0 && cur >= rep[r]) {
                const uint8_t *s1 = src + cur;
                const uint8_t *s2 = src + cur - rep[r];
                size_t max_l = src_len - cur;
                if (max_l > 65535) max_l = 65535;
                size_t l = common_match_len(s1, s2, max_l);
                if (l >= 3 && l > best_len) {
                    best_len = l;
                    best_dist = rep[r];
                    best_rep = r;
                }
            }
        }

        if (cur + 4 <= src_len) {
            uint32_t h = hash4(&src[cur]);
            int32_t pos = ctx->head[h];
            ctx->prev[cur] = pos;
            ctx->head[h] = (int32_t)cur;

            int depth = 0;
            while (pos != -1 && (cur - pos) < VARC_BLOCK_SIZE && depth++ < g_cfg.max_chain) {
                int32_t next_pos = ctx->prev[pos];
                if (next_pos != -1) {
                    #if defined(__GNUC__) || defined(__clang__)
                    __builtin_prefetch(&src[next_pos], 0, 0);
                    #elif defined(_MSC_VER)
                    _mm_prefetch((const char *)&src[next_pos], _MM_HINT_T0);
                    #endif
                }

                if (cur + best_len < src_len && src[pos + best_len] == src[cur + best_len] && src[pos] == src[cur]) {
                    const uint8_t *s1 = src + cur;
                    const uint8_t *s2 = src + pos;
                    size_t max_l = src_len - cur;
                    if (max_l > 65535) max_l = 65535;
                    size_t l = common_match_len(s1, s2, max_l);
                    size_t min_improvement = (best_rep >= 0) ? 2 : 1;
                    if (l >= best_len + min_improvement) {
                        uint32_t d = (uint32_t)(cur - pos);
                        if (is_match_profitable(l, d, -1)) {
                            best_len = l;
                            best_dist = d;
                            best_rep = -1;
                            if (l >= 2048) break;
                        }
                    }
                }
                pos = next_pos;
            }
        }

        if (best_len >= 3 && cur + 1 < src_len && g_cfg.level >= 4) {
            size_t next_best_len = 0;
            uint32_t next_best_dist = 0;
            int next_best_rep = -1;

            for (int r = 0; r < 3; r++) {
                if (rep[r] > 0 && (cur + 1) >= rep[r]) {
                    const uint8_t *s1 = src + cur + 1;
                    const uint8_t *s2 = src + cur + 1 - rep[r];
                    size_t max_l = src_len - (cur + 1);
                    if (max_l > 65535) max_l = 65535;
                    size_t l = common_match_len(s1, s2, max_l);
                    if (l >= 3 && l > next_best_len) {
                        next_best_len = l;
                        next_best_dist = rep[r];
                        next_best_rep = r;
                    }
                }
            }

            if (cur + 5 <= src_len && cur + 1 + best_len < src_len) {
                uint32_t h_next = hash4(&src[cur + 1]);
                int32_t pos = ctx->head[h_next];
                int depth = 0;
                int max_d = g_cfg.max_chain / 2;
                while (pos != -1 && ((cur + 1) - pos) < VARC_BLOCK_SIZE && depth++ < max_d) {
                    int32_t next_pos = ctx->prev[pos];
                    if (next_pos != -1) {
                        #if defined(__GNUC__) || defined(__clang__)
                        __builtin_prefetch(&src[next_pos], 0, 0);
                        #elif defined(_MSC_VER)
                        _mm_prefetch((const char *)&src[next_pos], _MM_HINT_T0);
                        #endif
                    }

                    if (src[pos + best_len] == src[cur + 1 + best_len] && src[pos] == src[cur + 1]) {
                        const uint8_t *s1 = src + cur + 1;
                        const uint8_t *s2 = src + pos;
                        size_t max_l = src_len - (cur + 1);
                        if (max_l > 65535) max_l = 65535;
                        size_t l = common_match_len(s1, s2, max_l);
                        if (l > next_best_len) {
                            uint32_t d = (uint32_t)((cur + 1) - pos);
                            if (is_match_profitable(l, d, -1)) {
                                next_best_len = l;
                                next_best_dist = d;
                                next_best_rep = -1;
                            }
                        }
                    }
                    pos = next_pos;
                }
            }

            if (best_len <= 4 && next_best_len <= best_len && cur + 2 < src_len && g_cfg.level >= 6) {
                size_t step2_len = 0;
                if (cur + 6 <= src_len) {
                    uint32_t h2 = hash4(&src[cur + 2]);
                    int32_t pos2 = ctx->head[h2];
                    int depth2 = 0;
                    int max_d2 = g_cfg.max_chain / 4;
                    while (pos2 != -1 && ((cur + 2) - pos2) < VARC_BLOCK_SIZE && depth2++ < max_d2) {
                        if (src[pos2] == src[cur + 2]) {
                            size_t max_l = src_len - (cur + 2);
                            if (max_l > 65535) max_l = 65535;
                            size_t l = common_match_len(src + cur + 2, src + pos2, max_l);
                            if (l > step2_len) {
                                step2_len = l;
                                if (l >= 16) break;
                            }
                        }
                        pos2 = ctx->prev[pos2];
                    }
                }
                if (step2_len >= 8) {
                    best_len = 0;
                }
            }

            if (best_len > 0) {
                if (next_best_len > best_len + 1) {
                    best_len = 0;
                } else if (next_best_len == best_len + 1) {
                    if (best_len <= 5 || next_best_dist < (best_dist >> 2)) {
                        best_len = 0;
                    }
                } else if (next_best_len == best_len) {
                    if (next_best_rep >= 0 && best_rep == -1) {
                        best_len = 0;
                    } else if (best_rep == -1 && next_best_rep == -1 && next_best_dist < (best_dist >> 3)) {
                        best_len = 0;
                    }
                }
            }
        }

        if (best_len >= 3) {
            if (best_rep == -1) {
                if (best_dist == rep[0]) {
                    best_rep = 0;
                } else if (best_dist == rep[1]) {
                    best_rep = 1;
                } else if (best_dist == rep[2]) {
                    best_rep = 2;
                }
            }
            int slot_len = 0;
            uint16_t extra_len = 0;
            uint8_t len_bits = 0;
            if (best_len >= 259) {
                slot_len = 28;
                extra_len = (uint16_t)(best_len - 259);
                len_bits = 16;
            } else {
                while (slot_len < 27 && best_len >= len_base[slot_len + 1]) slot_len++;
                extra_len = (uint16_t)(best_len - len_base[slot_len]);
                len_bits = len_extra_bits[slot_len];
            }

            int slot_dist = 0;
            uint32_t extra_dist = 0;
            uint8_t dist_bits = 0;

            if (best_rep == 0) {
                slot_dist = 0;
            } else if (best_rep == 1) {
                slot_dist = 1;
                uint32_t t = rep[1]; rep[1] = rep[0]; rep[0] = t;
            } else if (best_rep == 2) {
                slot_dist = 2;
                uint32_t t = rep[2]; rep[2] = rep[1]; rep[1] = rep[0]; rep[0] = t;
            } else {
                slot_dist = 3;
                while (slot_dist < (NUM_DIST - 1) && best_dist >= dist_base[slot_dist + 1]) slot_dist++;
                extra_dist = best_dist - dist_base[slot_dist];
                dist_bits = dist_extra_bits[slot_dist];
                rep[2] = rep[1];
                rep[1] = rep[0];
                rep[0] = best_dist;
            }

            uint16_t match_sym = (uint16_t)(257 + slot_len);
            ctx->tokens[num_tokens++] = (LzToken){
                .sym = match_sym,
                .dist_code = (uint8_t)slot_dist,
                .extra_len = extra_len,
                .extra_dist = extra_dist,
                .len_bits = len_bits,
                .dist_bits = dist_bits
            };
            freq_ll[match_sym]++;
            freq_d[slot_dist]++;

            size_t step = 1;
            for (size_t k = 1; k < best_len && (cur + k + 4 <= src_len); k += step) {
                uint32_t h4 = hash4(&src[cur + k]);
                ctx->prev[cur + k] = ctx->head[h4];
                ctx->head[h4] = (int32_t)(cur + k);
                if (g_cfg.level < 9) {
                    if (g_cfg.level >= 7) {
                        if (k > 128) step = 3;
                        else if (k > 48) step = 2;
                    } else {
                        if (k > 24) step = 3;
                    }
                }
            }
            cur += best_len;
        } else {
            uint8_t lit = src[cur++];
            ctx->tokens[num_tokens++] = (LzToken){
                .sym = lit,
                .dist_code = 0,
                .extra_len = 0,
                .extra_dist = 0,
                .len_bits = 0,
                .dist_bits = 0
            };
            freq_ll[lit]++;
        }
    }

    ctx->tokens[num_tokens++] = (LzToken){ .sym = 256, .dist_code = 0, .extra_len = 0, .extra_dist = 0, .len_bits = 0, .dist_bits = 0 };
    freq_ll[256]++;

    uint8_t bit_len_ll[NUM_LIT_LEN];
    uint16_t codes_ll[NUM_LIT_LEN];
    uint8_t bit_len_d[NUM_DIST];
    uint16_t codes_d[NUM_DIST];

    build_huffman_tree(freq_ll, NUM_LIT_LEN, bit_len_ll, codes_ll);
    build_huffman_tree(freq_d, NUM_DIST, bit_len_d, codes_d);

    BitWriter bw;
    bw_init(&bw, dst);

    for (int i = 0; i < NUM_LIT_LEN; i++) {
        bw_write(&bw, bit_len_ll[i], 4);
    }
    for (int i = 0; i < NUM_DIST; i++) {
        bw_write(&bw, bit_len_d[i], 4);
    }

    for (size_t i = 0; i < num_tokens; i++) {
        LzToken *t = &ctx->tokens[i];
        bw_write(&bw, codes_ll[t->sym], bit_len_ll[t->sym]);
        if (t->sym >= 257) {
            if (t->len_bits) bw_write(&bw, t->extra_len, t->len_bits);
            bw_write(&bw, codes_d[t->dist_code], bit_len_d[t->dist_code]);
            if (t->dist_bits) bw_write(&bw, t->extra_dist, t->dist_bits);
        }
    }
    bw_flush(&bw);

    return (size_t)(bw.ptr - dst);
}

static bool varc_decompress_block(const uint8_t *src, size_t src_len, uint8_t *dst, size_t orig_size) {
    BitReader br;
    br_init(&br, src, src_len);

    uint8_t bit_len_ll[NUM_LIT_LEN];
    uint16_t codes_ll[NUM_LIT_LEN] = {0};
    uint8_t bit_len_d[NUM_DIST];
    uint16_t codes_d[NUM_DIST] = {0};

    for (int i = 0; i < NUM_LIT_LEN; i++) bit_len_ll[i] = (uint8_t)br_read(&br, 4);
    for (int i = 0; i < NUM_DIST; i++)    bit_len_d[i]  = (uint8_t)br_read(&br, 4);

    generate_canonical_codes(bit_len_ll, NUM_LIT_LEN, codes_ll);
    generate_canonical_codes(bit_len_d, NUM_DIST, codes_d);

    uint16_t lut_ll[1 << LUT_BITS];
    uint16_t lut_d[1 << LUT_BITS];
    build_lut(bit_len_ll, codes_ll, NUM_LIT_LEN, lut_ll);
    build_lut(bit_len_d, codes_d, NUM_DIST, lut_d);

    size_t out_idx = 0;
    uint32_t rep[3] = {1, 4, 8};

    while (out_idx < orig_size) {
        uint32_t sym = decode_symbol(&br, lut_ll);
        if (sym == 0xDEADC0DE) {
            fprintf(stderr, "[x] corrupt huffman code encountered in block\n");
            return false;
        }
        if (sym < 256) {
            dst[out_idx++] = (uint8_t)sym;
        } else if (sym == 256) {
            break;
        } else {
            int slot_len = (int)sym - 257;
            if (slot_len < 0 || slot_len >= 29) {
                fprintf(stderr, "[x] corrupt length symbol encountered in block\n");
                return false;
            }
            uint32_t match_len = len_base[slot_len];
            uint8_t e_bits = len_extra_bits[slot_len];
            if (e_bits) match_len += br_read(&br, e_bits);

            uint32_t slot_dist = decode_symbol(&br, lut_d);
            if (slot_dist == 0xDEADC0DE || slot_dist >= NUM_DIST) {
                fprintf(stderr, "[x] corrupt distance code encountered in block\n");
                return false;
            }
            uint32_t dist = 0;

            if (slot_dist == 0) {
                dist = rep[0];
            } else if (slot_dist == 1) {
                dist = rep[1];
                rep[1] = rep[0];
                rep[0] = dist;
            } else if (slot_dist == 2) {
                dist = rep[2];
                rep[2] = rep[1];
                rep[1] = rep[0];
                rep[0] = dist;
            } else {
                dist = dist_base[slot_dist];
                uint8_t d_bits = dist_extra_bits[slot_dist];
                if (d_bits) dist += br_read(&br, d_bits);
                rep[2] = rep[1];
                rep[1] = rep[0];
                rep[0] = dist;
            }

            if (dist == 0 || dist > out_idx || match_len > orig_size - out_idx) {
                fprintf(stderr, "[x] corrupt match distance or length detected\n");
                return false;
            }

            size_t match_pos = out_idx - dist;
            uint8_t *op = dst + out_idx;
            const uint8_t *ip = dst + match_pos;

            if (dist == 1) {
                memset(op, op[-1], match_len);
            } else if (dist >= 8) {
                size_t rem = match_len;
                while (rem >= 8) {
                    write_u64_le(op, read_u64_le(ip));
                    op += 8;
                    ip += 8;
                    rem -= 8;
                }
                while (rem > 0) {
                    *op++ = *ip++;
                    rem--;
                }
            } else if (dist == 4 && match_len >= 8) {
                size_t rem = match_len;
                uint32_t pat32 = read_u32_le(ip);
                uint64_t pat64 = (uint64_t)pat32 | ((uint64_t)pat32 << 32);
                while (rem >= 8) {
                    write_u64_le(op, pat64);
                    op += 8;
                    ip += 8;
                    rem -= 8;
                }
                while (rem > 0) {
                    *op++ = *ip++;
                    rem--;
                }
            } else {
                for (size_t i = 0; i < match_len; i++) {
                    op[i] = ip[i];
                }
            }
            out_idx += match_len;
        }
    }
    return true;
}

typedef struct Job {
    size_t   block_id;
    uint8_t *uncomp_buf;
    size_t   uncomp_size;
    uint8_t *comp_buf;
    size_t   comp_size;
    uint32_t crc;
    bool     is_comp;
    bool     done;
    struct Job *next;
} Job;

typedef struct {
    pthread_t      *workers;
    pthread_t       writer_thread;
    int             num_threads;
    Job            *queue_head;
    Job            *queue_tail;
    pthread_mutex_t queue_lock;
    pthread_cond_t  cond_work;
    pthread_cond_t  cond_space;
    pthread_cond_t  cond_done;
    bool            shutdown;
    bool            input_finished;
    size_t          in_flight;
    size_t          max_in_flight;
    LzContext     **lz_contexts;
    Job           **pending_blocks;
    size_t          pending_cap;
    size_t          next_write_id;
    FILE           *out_fp;
    uint64_t        total_out;
    bool            write_error;
} ThreadPool;

typedef struct {
    ThreadPool *tp;
    int thread_id;
} WorkerArg;

static void *worker_func(void *arg) {
    WorkerArg *warg = (WorkerArg *)arg;
    ThreadPool *tp = warg->tp;
    int thread_id = warg->thread_id;
    free(warg);
    LzContext *ctx = tp->lz_contexts[thread_id];

    while (1) {
        pthread_mutex_lock(&tp->queue_lock);
        while (!tp->queue_head && !tp->shutdown) {
            pthread_cond_wait(&tp->cond_work, &tp->queue_lock);
        }
        if (tp->shutdown && !tp->queue_head) {
            pthread_mutex_unlock(&tp->queue_lock);
            break;
        }

        Job *job = tp->queue_head;
        tp->queue_head = job->next;
        if (!tp->queue_head) tp->queue_tail = NULL;
        pthread_mutex_unlock(&tp->queue_lock);

        job->crc = update_crc32(0, job->uncomp_buf, job->uncomp_size);
        size_t c_size = varc_compress_block(job->uncomp_buf, job->uncomp_size, ctx->comp_staging, ctx);

        pthread_mutex_lock(&tp->queue_lock);
        if (c_size > 0 && c_size < job->uncomp_size) {
            uint8_t *cbuf = malloc(c_size);
            if (cbuf) {
                memcpy(cbuf, ctx->comp_staging, c_size);
                job->is_comp = true;
                job->comp_size = c_size;
                job->comp_buf = cbuf;
            } else {
                job->is_comp = false;
                job->comp_size = job->uncomp_size;
                job->comp_buf = NULL;
            }
        } else {
            job->is_comp = false;
            job->comp_size = job->uncomp_size;
            job->comp_buf = NULL;
        }
        job->done = true;
        pthread_cond_broadcast(&tp->cond_done);
        pthread_mutex_unlock(&tp->queue_lock);
    }
    return NULL;
}

static void *writer_func(void *arg) {
    ThreadPool *tp = (ThreadPool *)arg;

    while (1) {
        pthread_mutex_lock(&tp->queue_lock);
        while (1) {
            Job *job = tp->pending_blocks[tp->next_write_id % tp->pending_cap];
            if (job && job->block_id == tp->next_write_id && job->done) {
                break;
            }
            if (tp->input_finished && tp->in_flight == 0) {
                pthread_mutex_unlock(&tp->queue_lock);
                return NULL;
            }
            pthread_cond_wait(&tp->cond_done, &tp->queue_lock);
        }

        size_t idx = tp->next_write_id % tp->pending_cap;
        Job *job = tp->pending_blocks[idx];
        tp->pending_blocks[idx] = NULL;
        pthread_mutex_unlock(&tp->queue_lock);

        uint8_t blk_hdr[13];
        write_u32_le(blk_hdr, (uint32_t)job->comp_size);
        write_u32_le(blk_hdr + 4, (uint32_t)job->uncomp_size);
        write_u32_le(blk_hdr + 8, job->crc);
        blk_hdr[12] = job->is_comp ? 1 : 0;

        bool ok = (fwrite(blk_hdr, 1, 13, tp->out_fp) == 13);
        if (ok) {
            if (job->is_comp) {
                ok = (fwrite(job->comp_buf, 1, job->comp_size, tp->out_fp) == job->comp_size);
            } else {
                ok = (fwrite(job->uncomp_buf, 1, job->uncomp_size, tp->out_fp) == job->uncomp_size);
            }
        }
        if (!ok) {
            fprintf(stderr, "[x] failed writing block to archive: %s\n", strerror(errno));
            pthread_mutex_lock(&tp->queue_lock);
            tp->write_error = true;
            pthread_mutex_unlock(&tp->queue_lock);
        } else {
            tp->total_out += 13 + job->comp_size;
        }

        if (g_cfg.verbose && !g_cfg.quiet) {
            printf("[i] pck blk  #%zu: %zu -> %zu bytes (%.2f%%)\n",
                   job->block_id + 1, job->uncomp_size, job->comp_size,
                   (double)job->comp_size * 100.0 / job->uncomp_size);
        }

        free(job->uncomp_buf);
        if (job->comp_buf) {
            free(job->comp_buf);
        }
        free(job);

        pthread_mutex_lock(&tp->queue_lock);
        tp->next_write_id++;
        tp->in_flight--;
        pthread_cond_broadcast(&tp->cond_space);
        pthread_mutex_unlock(&tp->queue_lock);
    }
    return NULL;
}

static ThreadPool *thread_pool_create(int num_threads, FILE *out_fp) {
    ThreadPool *tp = calloc(1, sizeof(ThreadPool));
    if (!tp) return NULL;
    tp->num_threads = num_threads;
    tp->out_fp = out_fp;
    tp->max_in_flight = (size_t)num_threads * 2 + 2;
    tp->pending_cap = tp->max_in_flight * 2;
    tp->pending_blocks = calloc(tp->pending_cap, sizeof(Job *));

    pthread_mutex_init(&tp->queue_lock, NULL);
    pthread_cond_init(&tp->cond_work, NULL);
    pthread_cond_init(&tp->cond_space, NULL);
    pthread_cond_init(&tp->cond_done, NULL);

    tp->lz_contexts = malloc((size_t)num_threads * sizeof(LzContext *));
    tp->workers = malloc((size_t)num_threads * sizeof(pthread_t));
    for (int i = 0; i < num_threads; i++) {
        tp->lz_contexts[i] = malloc(sizeof(LzContext));
    }

    int started = 0;
    for (int i = 0; i < num_threads; i++) {
        WorkerArg *warg = malloc(sizeof(WorkerArg));
        if (!warg) break;
        warg->tp = tp;
        warg->thread_id = i;
        if (pthread_create(&tp->workers[started], NULL, worker_func, warg) != 0) {
            free(warg);
            break;
        }
        started++;
    }
    tp->num_threads = started;
    pthread_create(&tp->writer_thread, NULL, writer_func, tp);

    return tp;
}

static void thread_pool_submit(ThreadPool *tp, uint8_t *buffer, size_t size, size_t block_id) {
    pthread_mutex_lock(&tp->queue_lock);
    while (tp->in_flight >= tp->max_in_flight) {
        pthread_cond_wait(&tp->cond_space, &tp->queue_lock);
    }

    Job *job = calloc(1, sizeof(Job));
    job->block_id = block_id;
    job->uncomp_buf = buffer;
    job->uncomp_size = size;

    tp->pending_blocks[block_id % tp->pending_cap] = job;
    tp->in_flight++;

    if (!tp->queue_tail) {
        tp->queue_head = tp->queue_tail = job;
    } else {
        tp->queue_tail->next = job;
        tp->queue_tail = job;
    }

    pthread_cond_broadcast(&tp->cond_work);
    pthread_mutex_unlock(&tp->queue_lock);
}

static bool thread_pool_destroy(ThreadPool *tp) {
    pthread_mutex_lock(&tp->queue_lock);
    tp->input_finished = true;
    pthread_cond_broadcast(&tp->cond_done);
    pthread_mutex_unlock(&tp->queue_lock);

    pthread_join(tp->writer_thread, NULL);

    pthread_mutex_lock(&tp->queue_lock);
    tp->shutdown = true;
    pthread_cond_broadcast(&tp->cond_work);
    bool had_err = tp->write_error;
    pthread_mutex_unlock(&tp->queue_lock);

    for (int i = 0; i < tp->num_threads; i++) {
        pthread_join(tp->workers[i], NULL);
        free(tp->lz_contexts[i]);
    }

    free(tp->workers);
    free(tp->lz_contexts);
    free(tp->pending_blocks);

    pthread_mutex_destroy(&tp->queue_lock);
    pthread_cond_destroy(&tp->cond_work);
    pthread_cond_destroy(&tp->cond_space);
    pthread_cond_destroy(&tp->cond_done);
    free(tp);
    return !had_err;
}

typedef struct {
    FILE       *fp;
    uint8_t    *buffer;
    size_t      pos;
    size_t      block_count;
    uint64_t    total_in;
    ThreadPool *pool;
} ArchiveWriter;

static int get_cpu_cores(void) {
    #ifdef _WIN32
    SYSTEM_INFO sysinfo;
    GetSystemInfo(&sysinfo);
    return sysinfo.dwNumberOfProcessors > 0 ? (int)sysinfo.dwNumberOfProcessors : 4;
    #else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 4;
    #endif
}

static ArchiveWriter *arc_writer_open(const char *path) {
    FILE *fp = fopen(path, "wb");
    if (!fp) return NULL;

    uint8_t hdr[8];
    write_u32_le(hdr, VARC_MAGIC);
    write_u32_le(hdr + 4, VARC_VERSION);
    if (fwrite(hdr, 1, 8, fp) != 8) {
        fclose(fp);
        return NULL;
    }

    ArchiveWriter *aw = calloc(1, sizeof(ArchiveWriter));
    if (!aw) {
        fclose(fp);
        return NULL;
    }
    aw->fp = fp;
    aw->buffer = malloc(VARC_BLOCK_SIZE);
    if (!aw->buffer) {
        free(aw);
        fclose(fp);
        return NULL;
    }

    int num_threads = g_cfg.jobs > 0 ? g_cfg.jobs : get_cpu_cores();
    if (num_threads < 1) num_threads = 1;
    aw->pool = thread_pool_create(num_threads, fp);
    if (!aw->pool) {
        free(aw->buffer);
        free(aw);
        fclose(fp);
        return NULL;
    }

    return aw;
}

static void arc_writer_flush_block(ArchiveWriter *aw) {
    if (aw->pos == 0) return;

    uint8_t *next_buf = malloc(VARC_BLOCK_SIZE);
    if (!next_buf) {
        fprintf(stderr, "[x] out of memory allocating next block buffer\n");
        aw->pool->write_error = true;
        return;
    }

    thread_pool_submit(aw->pool, aw->buffer, aw->pos, aw->block_count++);
    aw->total_in += aw->pos;

    aw->buffer = next_buf;
    aw->pos = 0;
}

static void arc_writer_append(ArchiveWriter *aw, const void *data, size_t size) {
    const uint8_t *p = (const uint8_t *)data;
    while (size > 0) {
        size_t space = VARC_BLOCK_SIZE - aw->pos;
        size_t take = (size < space) ? size : space;
        memcpy(&aw->buffer[aw->pos], p, take);
        aw->pos += take;
        p += take;
        size -= take;
        if (aw->pos == VARC_BLOCK_SIZE) {
            arc_writer_flush_block(aw);
        }
    }
}

static bool arc_writer_close(ArchiveWriter *aw) {
    arc_writer_flush_block(aw);
    free(aw->buffer);

    bool ok = thread_pool_destroy(aw->pool);

    uint8_t eof_hdr[13] = {0};
    if (fwrite(eof_hdr, 1, 13, aw->fp) != 13) {
        fprintf(stderr, "[x] failed writing EOF marker to archive: %s\n", strerror(errno));
        ok = false;
    }
    if (fclose(aw->fp) != 0) {
        ok = false;
    }
    free(aw);
    return ok;
}

static void sanitize_path(char *path) {
    for (char *c = path; *c; c++) {
        if (*c == '\\') *c = '/';
    }
    if (((path[0] >= 'a' && path[0] <= 'z') || (path[0] >= 'A' && path[0] <= 'Z')) && path[1] == ':') {
        memmove(path, path + 2, strlen(path + 2) + 1);
    }

    char copy[4096];
    strncpy(copy, path, sizeof(copy) - 1);
    copy[sizeof(copy) - 1] = '\0';

    const char *parts[256];
    int nparts = 0;
    char *p = copy;

    while (*p) {
        while (*p == '/') p++;
        if (*p == '\0') break;

        char *start = p;
        while (*p && *p != '/') p++;
        if (*p == '/') *p++ = '\0';

        if (strcmp(start, ".") == 0) {
            continue;
        } else if (strcmp(start, "..") == 0) {
            if (nparts > 0) nparts--;
        } else if (nparts < 256) {
            parts[nparts++] = start;
        }
    }

    size_t out_pos = 0;
    for (int i = 0; i < nparts; i++) {
        size_t len = strlen(parts[i]);
        size_t need = (i > 0 ? 1 : 0) + len;
        if (out_pos + need >= 4096) break;
        if (i > 0) path[out_pos++] = '/';
        memcpy(path + out_pos, parts[i], len);
        out_pos += len;
    }
    path[out_pos] = '\0';
}

static void write_entry_header(ArchiveWriter *aw, uint8_t type, mode_t mode, uid_t uid, gid_t gid, uint64_t mtime, dev_t rdev, const char *path, const char *link_target, uint64_t fsize) {
    uint16_t path_len = (uint16_t)strlen(path);
    uint16_t link_len = link_target ? (uint16_t)strlen(link_target) : 0;

    uint8_t meta[50];
    meta[0] = 0xAA;
    meta[1] = type;
    write_u32_le(meta + 2, (uint32_t)mode);
    write_u32_le(meta + 6, (uint32_t)uid);
    write_u32_le(meta + 10, (uint32_t)gid);
    write_u64_le(meta + 14, mtime);
    write_u64_le(meta + 22, (uint64_t)major(rdev));
    write_u64_le(meta + 30, (uint64_t)minor(rdev));
    write_u16_le(meta + 38, path_len);
    write_u16_le(meta + 40, link_len);
    write_u64_le(meta + 42, fsize);

    arc_writer_append(aw, meta, 50);
    arc_writer_append(aw, path, path_len);
    if (link_len > 0) arc_writer_append(aw, link_target, link_len);
}

static void pack_path_recursive(ArchiveWriter *aw, const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (!g_cfg.quiet) fprintf(stderr, "[w] cannot lstat %s\n", path);
        return;
    }

    uint8_t type = 0;
    char link_target[4096] = {0};

    if (S_ISREG(st.st_mode))       type = VARC_TYPE_REG;
    else if (S_ISDIR(st.st_mode))  type = VARC_TYPE_DIR;
    else if (S_ISLNK(st.st_mode))  type = VARC_TYPE_LNK;
    else if (S_ISFIFO(st.st_mode)) type = VARC_TYPE_FIFO;
    else if (S_ISCHR(st.st_mode))  type = VARC_TYPE_CHR;
    else if (S_ISBLK(st.st_mode))  type = VARC_TYPE_BLK;

    if (type == VARC_TYPE_LNK) {
        #ifndef _WIN32
        ssize_t len = readlink(path, link_target, sizeof(link_target) - 1);
        if (len >= 0) link_target[len] = '\0';
        #endif
    }

    uint64_t fsize = (type == VARC_TYPE_REG) ? (uint64_t)st.st_size : 0;

    if (g_cfg.verbose && !g_cfg.quiet) {
        printf("[i] add %-4s %04o %u:%u %10llu  %s%s%s\n",
               type == VARC_TYPE_DIR ? "dir " :
               type == VARC_TYPE_LNK ? "link" :
               type == VARC_TYPE_CHR ? "char" :
               type == VARC_TYPE_BLK ? "blk " :
               type == VARC_TYPE_FIFO ? "fifo" : "file",
               st.st_mode & 07777, (unsigned)st.st_uid, (unsigned)st.st_gid,
               (unsigned long long)fsize, path,
               link_target[0] ? " -> " : "", link_target);
    }

    if (type == VARC_TYPE_REG) {
        FILE *in = fopen(path, "rb");
        if (!in) {
            if (!g_cfg.quiet) {
                fprintf(stderr, "[w] cannot open file %s: %s\n", path, strerror(errno));
            }
            return;
        }

        write_entry_header(aw, type, st.st_mode, st.st_uid, st.st_gid,
                           (uint64_t)st.st_mtime, st.st_rdev, path, link_target, fsize);

        uint8_t chunk[65536];
        size_t n;
        while ((n = fread(chunk, 1, sizeof(chunk), in)) > 0) {
            arc_writer_append(aw, chunk, n);
        }
        fclose(in);
    } else {
        write_entry_header(aw, type, st.st_mode, st.st_uid, st.st_gid,
                           (uint64_t)st.st_mtime, st.st_rdev, path, link_target, fsize);
    }

    if (type == VARC_TYPE_DIR) {
        #ifdef _WIN32
        char search_path[4096];
        snprintf(search_path, sizeof(search_path), "%s/*", path);
        WIN32_FIND_DATAA fd;
        HANDLE hFind = FindFirstFileA(search_path, &fd);
        if (hFind != INVALID_HANDLE_VALUE) {
            do {
                if (strcmp(fd.cFileName, ".") == 0 || strcmp(fd.cFileName, "..") == 0) continue;
                char subpath[4096];
                snprintf(subpath, sizeof(subpath), "%s/%s", path, fd.cFileName);
                pack_path_recursive(aw, subpath);
            } while (FindNextFileA(hFind, &fd));
            FindClose(hFind);
        }
        #else
        DIR *d = opendir(path);
        if (d) {
            struct dirent *de;
            char subpath[4096];
            while ((de = readdir(d)) != NULL) {
                if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
                snprintf(subpath, sizeof(subpath), "%s/%s", path, de->d_name);
                pack_path_recursive(aw, subpath);
            }
            closedir(d);
        }
        #endif
    }
}

typedef struct DecompJob {
    size_t   block_id;
    uint8_t *raw_buf;
    uint32_t comp_size;
    uint32_t orig_size;
    uint32_t stored_crc;
    uint8_t  is_comp;
    uint8_t *out_buf;
    bool     done;
    bool     ok;
    struct DecompJob *next;
} DecompJob;

typedef struct {
    FILE            *fp;
    pthread_t       *workers;
    int              num_threads;
    DecompJob       *queue_head;
    DecompJob       *queue_tail;
    pthread_mutex_t  lock;
    pthread_cond_t   cond_work;
    pthread_cond_t   cond_done;
    bool             shutdown;
    bool             eof_submitted;
    bool             read_error;
    size_t           next_submit_id;
    size_t           next_consume_id;
    size_t           in_flight;
    size_t           max_in_flight;
    DecompJob      **ring;
    size_t           ring_cap;
    uint8_t         *cur_buf;
    size_t           cur_size;
    size_t           cur_pos;
} DecompPool;

static void *decomp_worker_func(void *arg) {
    DecompPool *dp = (DecompPool *)arg;
    while (1) {
        pthread_mutex_lock(&dp->lock);
        while (!dp->queue_head && !dp->shutdown) {
            pthread_cond_wait(&dp->cond_work, &dp->lock);
        }
        if (dp->shutdown && !dp->queue_head) {
            pthread_mutex_unlock(&dp->lock);
            break;
        }
        DecompJob *job = dp->queue_head;
        dp->queue_head = job->next;
        if (!dp->queue_head) dp->queue_tail = NULL;
        pthread_mutex_unlock(&dp->lock);

        bool ok = false;
        job->out_buf = malloc((size_t)job->orig_size + 64);
        if (job->out_buf) {
            if (job->is_comp) {
                ok = varc_decompress_block(job->raw_buf, job->comp_size, job->out_buf, job->orig_size);
            } else {
                memcpy(job->out_buf, job->raw_buf, job->orig_size);
                ok = true;
            }
            if (ok) {
                uint32_t calc_crc = update_crc32(0, job->out_buf, job->orig_size);
                if (calc_crc != job->stored_crc) {
                    fprintf(stderr, "[x] block CRC32 mismatch detected!\n");
                    ok = false;
                }
            }
        } else {
            fprintf(stderr, "[x] out of memory allocating decompression block buffer\n");
        }
        free(job->raw_buf);
        job->raw_buf = NULL;

        pthread_mutex_lock(&dp->lock);
        job->ok = ok;
        job->done = true;
        pthread_cond_broadcast(&dp->cond_done);
        pthread_mutex_unlock(&dp->lock);
    }
    return NULL;
}

static void decomp_pool_prefill(DecompPool *dp) {
    while (!dp->eof_submitted && !dp->read_error && dp->in_flight < dp->max_in_flight) {
        uint8_t blk_hdr[13];
        if (fread(blk_hdr, 1, 13, dp->fp) != 13) {
            dp->eof_submitted = true;
            break;
        }
        uint32_t comp_size = read_u32_le(blk_hdr);
        uint32_t orig_size = read_u32_le(blk_hdr + 4);
        uint32_t stored_crc = read_u32_le(blk_hdr + 8);
        uint8_t is_comp = blk_hdr[12];

        if (orig_size == 0) {
            dp->eof_submitted = true;
            break;
        }
        if (orig_size > VARC_BLOCK_SIZE) {
            fprintf(stderr, "[x] invalid block size: %u\n", orig_size);
            dp->read_error = true;
            break;
        }

        uint8_t *raw_buf = malloc(comp_size);
        if (!raw_buf) {
            fprintf(stderr, "[x] cannot allocate memory for raw buffer, out of memory\n");
            dp->read_error = true;
            break;
        }
        if (fread(raw_buf, 1, comp_size, dp->fp) != comp_size) {
            free(raw_buf);
            dp->read_error = true;
            break;
        }

        DecompJob *job = calloc(1, sizeof(DecompJob));
        if (!job) {
            free(raw_buf);
            dp->read_error = true;
            break;
        }
        job->block_id = dp->next_submit_id++;
        job->raw_buf = raw_buf;
        job->comp_size = comp_size;
        job->orig_size = orig_size;
        job->stored_crc = stored_crc;
        job->is_comp = is_comp;

        pthread_mutex_lock(&dp->lock);
        dp->ring[job->block_id % dp->ring_cap] = job;
        dp->in_flight++;
        if (!dp->queue_tail) {
            dp->queue_head = dp->queue_tail = job;
        } else {
            dp->queue_tail->next = job;
            dp->queue_tail = job;
        }
        pthread_cond_signal(&dp->cond_work);
        pthread_mutex_unlock(&dp->lock);
    }
}

static DecompPool *decomp_pool_create(FILE *fp, int num_threads) {
    DecompPool *dp = calloc(1, sizeof(DecompPool));
    if (!dp) return NULL;
    dp->fp = fp;
    dp->num_threads = num_threads > 0 ? num_threads : 1;
    dp->max_in_flight = (size_t)dp->num_threads * 2 + 2;
    dp->ring_cap = dp->max_in_flight * 2;
    dp->ring = calloc(dp->ring_cap, sizeof(DecompJob *));
    dp->workers = malloc((size_t)dp->num_threads * sizeof(pthread_t));
    if (!dp->ring || !dp->workers) {
        free(dp->ring);
        free(dp->workers);
        free(dp);
        return NULL;
    }

    pthread_mutex_init(&dp->lock, NULL);
    pthread_cond_init(&dp->cond_work, NULL);
    pthread_cond_init(&dp->cond_done, NULL);

    int started = 0;
    for (int i = 0; i < dp->num_threads; i++) {
        if (pthread_create(&dp->workers[started], NULL, decomp_worker_func, dp) != 0) break;
        started++;
    }
    dp->num_threads = started;
    decomp_pool_prefill(dp);
    return dp;
}

static bool decomp_pool_read_bytes(DecompPool *dp, void *dst, size_t size) {
    uint8_t *p = (uint8_t *)dst;
    while (size > 0) {
        if (dp->cur_pos >= dp->cur_size) {
            if (dp->cur_buf) {
                free(dp->cur_buf);
                dp->cur_buf = NULL;
                dp->cur_size = 0;
                dp->cur_pos = 0;
            }
            decomp_pool_prefill(dp);

            pthread_mutex_lock(&dp->lock);
            DecompJob *job = dp->ring[dp->next_consume_id % dp->ring_cap];
            if (!job || job->block_id != dp->next_consume_id) {
                pthread_mutex_unlock(&dp->lock);
                return false;
            }
            while (!job->done) {
                pthread_cond_wait(&dp->cond_done, &dp->lock);
            }
            dp->ring[dp->next_consume_id % dp->ring_cap] = NULL;
            dp->next_consume_id++;
            dp->in_flight--;
            pthread_mutex_unlock(&dp->lock);

            bool ok = job->ok;
            dp->cur_buf = job->out_buf;
            dp->cur_size = job->orig_size;
            dp->cur_pos = 0;
            free(job);
            if (!ok || !dp->cur_buf) return false;

            decomp_pool_prefill(dp);
        }

        size_t avail = dp->cur_size - dp->cur_pos;
        size_t take = (size < avail) ? size : avail;
        memcpy(p, &dp->cur_buf[dp->cur_pos], take);
        dp->cur_pos += take;
        p += take;
        size -= take;
    }
    return true;
}

static void decomp_pool_destroy(DecompPool *dp) {
    if (!dp) return;
    pthread_mutex_lock(&dp->lock);
    dp->shutdown = true;
    pthread_cond_broadcast(&dp->cond_work);
    pthread_mutex_unlock(&dp->lock);

    for (int i = 0; i < dp->num_threads; i++) {
        pthread_join(dp->workers[i], NULL);
    }
    for (size_t i = 0; i < dp->ring_cap; i++) {
        if (dp->ring[i]) {
            free(dp->ring[i]->raw_buf);
            free(dp->ring[i]->out_buf);
            free(dp->ring[i]);
        }
    }
    free(dp->cur_buf);
    free(dp->ring);
    free(dp->workers);
    pthread_mutex_destroy(&dp->lock);
    pthread_cond_destroy(&dp->cond_work);
    pthread_cond_destroy(&dp->cond_done);
    free(dp);
}

static void make_parent_dirs(const char *path) {
    char tmp[4096];
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') {
            char c = *p;
            *p = '\0';
            mkdir(tmp, 0755);
            *p = c;
        }
    }
}

static void extract_archive(const char *archive_path, bool test_only) {
    FILE *fp = fopen(archive_path, "rb");
    if (!fp) {
        fprintf(stderr, "[x] error opening archive: %s\n", archive_path);
        return;
    }

    uint8_t hdr[8];
    if (fread(hdr, 1, 8, fp) != 8 || read_u32_le(hdr) != VARC_MAGIC) {
        fprintf(stderr, "[x] invalid VARC archive format.\n");
        fclose(fp);
        return;
    }
    uint32_t version = read_u32_le(hdr + 4);
    if (version != VARC_VERSION) {
        fprintf(stderr, "[x] unsupported VARC archive version: %u (expected %u)\n", version, VARC_VERSION);
        fclose(fp);
        return;
    }

    int num_threads = g_cfg.jobs > 0 ? g_cfg.jobs : get_cpu_cores();
    DecompPool *dp = decomp_pool_create(fp, num_threads);
    if (!dp) {
        fprintf(stderr, "[x] out of memory initializing decompression pool\n");
        fclose(fp);
        return;
    }

    uint8_t meta[50];
    size_t file_count = 0;
    struct timespec ts0, ts1;
    clock_gettime(CLOCK_MONOTONIC, &ts0);

    while (decomp_pool_read_bytes(dp, meta, 50)) {
        if (meta[0] != 0xAA) {
            fprintf(stderr, "[x] invalid entry header magic: 0x%02X (expected 0xAA)\n", meta[0]);
            break;
        }

        uint8_t type       = meta[1];
        mode_t mode        = (mode_t)read_u32_le(meta + 2);
        uid_t uid          = (uid_t)read_u32_le(meta + 6);
        gid_t gid          = (gid_t)read_u32_le(meta + 10);
        uint64_t mtime     = read_u64_le(meta + 14);
        uint64_t maj       = read_u64_le(meta + 22);
        uint64_t min       = read_u64_le(meta + 30);
        uint16_t path_len  = read_u16_le(meta + 38);
        uint16_t link_len  = read_u16_le(meta + 40);
        uint64_t fsize     = read_u64_le(meta + 42);

        char raw_path[4096] = {0};
        char full_path[4096] = {0};
        char link_target[4096] = {0};

        if (path_len >= sizeof(raw_path) || link_len >= sizeof(link_target)) {
            fprintf(stderr, "[x] entry path or link length exceeds maximum buffer limit\n");
            break;
        }

        if (!decomp_pool_read_bytes(dp, raw_path, path_len)) break;
        raw_path[path_len] = '\0';
        if (link_len > 0) {
            if (!decomp_pool_read_bytes(dp, link_target, link_len)) break;
            link_target[link_len] = '\0';
        }

        sanitize_path(raw_path);
        if (raw_path[0] == '\0') {
            if (!g_cfg.quiet) fprintf(stderr, "[w] skipping empty or unsafe entry path\n");
            if (type == VARC_TYPE_REG && fsize > 0) {
                uint8_t discard[65536];
                uint64_t rem = fsize;
                while (rem > 0) {
                    size_t take = rem < sizeof(discard) ? (size_t)rem : sizeof(discard);
                    if (!decomp_pool_read_bytes(dp, discard, take)) break;
                    rem -= take;
                }
            }
            continue;
        }

        if (g_cfg.target_dir) {
            int n = snprintf(full_path, sizeof(full_path), "%s/%s", g_cfg.target_dir, raw_path);
            if (n < 0 || (size_t)n >= sizeof(full_path)) {
                fprintf(stderr, "[x] resolved path exceeds buffer limit: %s\n", raw_path);
                break;
            }
        } else {
            strncpy(full_path, raw_path, sizeof(full_path) - 1);
            full_path[sizeof(full_path) - 1] = '\0';
        }

        file_count++;

        if (test_only) {
            if (!g_cfg.quiet) {
                printf("[i] %s %-10llu %s\n",
                       type == VARC_TYPE_DIR ? "dir " :
                       type == VARC_TYPE_LNK ? "link" :
                       type == VARC_TYPE_FIFO ? "fifo" :
                       type == VARC_TYPE_CHR ? "char" :
                       type == VARC_TYPE_BLK ? "blk " : "file",
                       (unsigned long long)fsize, raw_path);
            }
            if (type == VARC_TYPE_REG && fsize > 0) {
                uint8_t discard[65536];
                uint64_t rem = fsize;
                while (rem > 0) {
                    size_t take = rem < sizeof(discard) ? (size_t)rem : sizeof(discard);
                    if (!decomp_pool_read_bytes(dp, discard, take)) break;
                    rem -= take;
                }
            }
            continue;
        }

        if (g_cfg.verbose && !g_cfg.quiet) {
            printf("[i] ext %-4s %04o  %s\n",
                    type == VARC_TYPE_DIR ? "dir " :
                    type == VARC_TYPE_LNK ? "link" :
                    type == VARC_TYPE_CHR ? "char" :
                    type == VARC_TYPE_BLK ? "blk " :
                    type == VARC_TYPE_FIFO ? "fifo" : "file",
                    mode & 07777, full_path);
        }

        make_parent_dirs(full_path);
        if (type == VARC_TYPE_DIR) {
            mkdir(full_path, mode ? mode : 0755);
        } else if (type == VARC_TYPE_LNK) {
            #ifndef _WIN32
            if (link_target[0] == '/' || strstr(link_target, "../") != NULL) {
                fprintf(stderr, "[w] refusing to create unsafe symlink: %s -> %s\n", full_path, link_target);
            } else {
                unlink(full_path);
                if (symlink(link_target, full_path) != 0 && !g_cfg.quiet) {
                    fprintf(stderr, "[w] cannot create symlink %s: %s\n", full_path, strerror(errno));
                }
            }
            #endif
        } else if (type == VARC_TYPE_FIFO) {
            #ifndef _WIN32
            unlink(full_path);
            mkfifo(full_path, mode);
            #endif
        } else if (type == VARC_TYPE_CHR || type == VARC_TYPE_BLK) {
            #ifndef _WIN32
            unlink(full_path);
            mknod(full_path, mode, makedev(maj, min));
            #endif
        } else if (type == VARC_TYPE_REG) {
            FILE *out = fopen(full_path, "wb");
            uint8_t copy_buf[65536];
            uint64_t rem = fsize;
            while (rem > 0) {
                size_t take = rem < sizeof(copy_buf) ? (size_t)rem : sizeof(copy_buf);
                if (!decomp_pool_read_bytes(dp, copy_buf, take)) break;
                if (out && fwrite(copy_buf, 1, take, out) != take) break;
                rem -= take;
            }
            if (out) fclose(out);
        }
        #ifndef _WIN32
        if (type != VARC_TYPE_LNK) {
            chmod(full_path, mode);
            if (lchown(full_path, uid, gid) != 0 && errno != EPERM && !g_cfg.quiet) {
                fprintf(stderr, "[w] cannot set owner on %s: %s\n", full_path, strerror(errno));
            }
            struct utimbuf ut;
            ut.actime = (time_t)mtime;
            ut.modtime = (time_t)mtime;
            utime(full_path, &ut);
        }
        #endif
    }

    clock_gettime(CLOCK_MONOTONIC, &ts1);
    double sec = (ts1.tv_sec - ts0.tv_sec) + (ts1.tv_nsec - ts0.tv_nsec) / 1e9;
    if (!g_cfg.quiet) {
        printf("[s] decompression completed.\n");
        printf("[i] %zu items processed in %.3f seconds.\n", file_count, sec);
    }

    decomp_pool_destroy(dp);
    fclose(fp);
}

static void print_usage(void) {
    printf("+-------------------------+\n");
    printf("| VARC: Vacuum Archive v%d |\n", VARC_VERSION);
    printf("| (c) 2026 Subhrajit Sain |\n");
    printf("+-------------------------+\n");
    printf("VARC file compression engine.\n\n");
    printf("Usage:\n");
    printf("  Create:     varc -c -f <archive.varc> [options] <path1> [path2 ...]\n");
    printf("  Extract:    varc -x -f <archive.varc> [options]\n");
    printf("  Test:       varc -t -f <archive.varc> [options]\n");
    printf("\nOptions:\n");
    printf("  -j <N>            Number of worker threads for compress/decompress (default: all CPU cores)\n");
    printf("  -f                Input/output file (required)\n");
    printf("  -v, --verbose     Enable verbose file logging\n");
    printf("  -q, --quiet       Quiet mode; suppress stats\n");
    printf("  -C <dir>          Target extraction directory\n");
    printf("  -1 .. -9          Compression level (1=fastest, 9=maximum ratio, default=9)\n");
}

int main(int argc, char **argv) {
    init_crc32();
    init_codec_tables();

    if (argc < 3) {
        print_usage();
        return 1;
    }

    const char *action = NULL;
    const char *archive_path = NULL;
    int src_start = -1;

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-c") == 0 || strcmp(argv[i], "-x") == 0 || strcmp(argv[i], "-t") == 0) {
            action = argv[i];
        } else if (strcmp(argv[i], "-f") == 0 && i + 1 < argc) {
            archive_path = argv[++i];
        } else if (strcmp(argv[i], "-C") == 0 && i + 1 < argc) {
            g_cfg.target_dir = argv[++i];
        } else if (strcmp(argv[i], "-j") == 0 && i + 1 < argc) {
            g_cfg.jobs = atoi(argv[++i]);
        } else if (strncmp(argv[i], "-j", 2) == 0 && argv[i][2] != '\0') {
            g_cfg.jobs = atoi(&argv[i][2]);
        } else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--verbose") == 0) {
            g_cfg.verbose = true;
        } else if (strcmp(argv[i], "-q") == 0 || strcmp(argv[i], "--quiet") == 0) {
            g_cfg.quiet = true;
        } else if (argv[i][0] == '-' && argv[i][1] >= '1' && argv[i][1] <= '9' && argv[i][2] == '\0') {
            g_cfg.level = argv[i][1] - '0';
            if (g_cfg.level <= 3)      g_cfg.max_chain = 24;
            else if (g_cfg.level <= 6) g_cfg.max_chain = 64;
            else if (g_cfg.level == 7) g_cfg.max_chain = 256;
            else if (g_cfg.level == 8) g_cfg.max_chain = 512;
            else                       g_cfg.max_chain = 1024;
        } else if (argv[i][0] != '-') {
            src_start = i;
            break;
        }
    }

    if (!action || !archive_path) {
        print_usage();
        return 1;
    }

    if (strcmp(action, "-c") == 0) {
        if (src_start == -1) {
            fprintf(stderr, "[x] no files or directories specified to pack.\n");
            return 1;
        }
        struct timespec ts0, ts1;
        clock_gettime(CLOCK_MONOTONIC, &ts0);

        ArchiveWriter *aw = arc_writer_open(archive_path);
        if (!aw) {
            fprintf(stderr, "[x] cannot create archive: %s\n", archive_path);
            return 1;
        }
        for (int i = src_start; i < argc; i++) {
            pack_path_recursive(aw, argv[i]);
        }
        uint64_t raw = aw->total_in + aw->pos;
        bool write_ok = arc_writer_close(aw);

        clock_gettime(CLOCK_MONOTONIC, &ts1);
        double sec = (ts1.tv_sec - ts0.tv_sec) + (ts1.tv_nsec - ts0.tv_nsec) / 1e9;

        struct stat st;
        if (!write_ok || stat(archive_path, &st) != 0) {
            fprintf(stderr, "[x] archive creation encountered errors.\n");
            return 1;
        }
        if (!g_cfg.quiet) {
            printf("[s] VARC archive created successfully.\n");
            printf("[i] original data:    %llu bytes\n", (unsigned long long)raw);
            printf("[i] compressed data:  %llu bytes\n", (unsigned long long)st.st_size);
            printf("[i] comp:init ratio:  %.2f%%\n", (double)st.st_size * 100.0 / (raw ? raw : 1));
            printf("[i] compression time: %.2f seconds\n", sec);
        }
    } else if (strcmp(action, "-x") == 0) {
        extract_archive(archive_path, false);
    } else if (strcmp(action, "-t") == 0) {
        extract_archive(archive_path, true);
    }

    return 0;
}