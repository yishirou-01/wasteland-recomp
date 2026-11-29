/*
 * Exact Okumura LZSS encoder/decoder matching THAW Xbox 360 (sub_82080600).
 * Parameters verified against thaw_recomp.13.cpp:5-140:
 *   N = 4096, F = 18, THRESHOLD = 2, initial ring cursor r = 4078 (0xFEE),
 *   initial ring buffer fill = 0x20 across all 4096 bytes.
 *   Flag byte: LSB-first (bit=1 literal, bit=0 match).
 *   Match pair (lo, hi):
 *     offset = ((hi & 0xF0) << 4) | lo
 *     length = (hi & 0x0F) + 3   (encoded nibble = length - 3, range 3..18)
 */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define N 4096
#define N_MASK (N - 1)
#define F 18
#define THRESHOLD 2
#define INIT_R (N - F) /* 4078 = 0xFEE */

#define HASH_BITS 15
#define HASH_SIZE (1 << HASH_BITS)
#define HASH_MASK (HASH_SIZE - 1)
#define MAX_CHAIN 64

static inline uint32_t hash3(uint8_t a, uint8_t b, uint8_t c) {
    return (((uint32_t)a << 10) ^ ((uint32_t)b << 5) ^ (uint32_t)c) & HASH_MASK;
}

/*
 * Decode LZSS stream.
 * Returns decoded byte count, or -1 on buffer overflow.
 * If out == NULL, only computes decoded length (out_cap ignored).
 */
int64_t thaw_lzss_decode(const uint8_t *src, size_t src_len,
                         uint8_t *out, size_t out_cap) {
    uint8_t ring[N];
    memset(ring, 0x20, N);
    int r = INIT_R;
    uint32_t flags = 0;
    size_t sp = 0;
    size_t dp = 0;

    while (sp < src_len) {
        flags >>= 1;
        if ((flags & 0x100) == 0) {
            if (sp >= src_len) break;
            flags = (uint32_t)src[sp++] | 0xFF00u;
        }
        if (flags & 1u) {
            if (sp >= src_len) break;
            uint8_t c = src[sp++];
            if (out) {
                if (dp >= out_cap) return -1;
                out[dp] = c;
            }
            dp++;
            ring[r] = c;
            r = (r + 1) & N_MASK;
        } else {
            if (sp + 1 >= src_len) break;
            uint8_t lo = src[sp++];
            uint8_t hi = src[sp++];
            int pos = ((hi & 0xF0) << 4) | lo;
            int len = (hi & 0x0F) + THRESHOLD + 1;
            for (int k = 0; k < len; k++) {
                uint8_t c = ring[(pos + k) & N_MASK];
                if (out) {
                    if (dp >= out_cap) return -1;
                    out[dp] = c;
                }
                dp++;
                ring[r] = c;
                r = (r + 1) & N_MASK;
            }
        }
    }
    return (int64_t)dp;
}

/*
 * Encode raw buffer into THAW Xbox 360 LZSS stream.
 * out_cap should be at least src_len + (src_len / 8) + 64.
 * Returns compressed byte count, or -1 on error / overflow.
 */
int64_t thaw_lzss_encode(const uint8_t *src, size_t src_len,
                         uint8_t *out, size_t out_cap) {
    if (!out || out_cap < src_len + (src_len / 8) + 64) {
        return -1;
    }
    if (src_len == 0) {
        return 0;
    }

    /*
     * Virtual stream layout:
     *   indices [0 .. N-1] = virtual pre-fill of 0x20 (mapping to ring slots
     *   ending at INIT_R-1 so that virtual index i maps to ring slot
     *   (INIT_R + (i - N)) & N_MASK, i.e., src[0] is at virtual index N -> ring INIT_R!).
     *   Wait: let's check! If virtual index v = N + ip:
     *     ring_pos(v) = (INIT_R + v - N) & N_MASK = (INIT_R + ip) & N_MASK.
     *   For v in [0 .. N-1], bytes are all 0x20, covering ring slots
     *   (INIT_R - N) .. (INIT_R - 1) mod N = all 4096 ring slots initialized to 0x20!
     *   Specifically, at ip=0, valid history in ring is all 4096 bytes of 0x20
     *   at offsets (INIT_R - 4096) .. (INIT_R - 1), EXCEPT we must not read
     *   from ring[r]..ring[r+len-1] if self-overlap would differ, wait:
     *   in Okumura LZSS decoder:
     *     for k in 0..len-1: c = ring[(pos+k)&4095]; ring[r] = c; r = (r+1)&4095;
     *   So if pos == r - d with 1 <= d < len, the decoder DOES read what it just wrote
     *   (RLE self-overlap is valid!). And we must NEVER match distance > N - F (or >= N)
     *   Wait: can distance be up to N-1? Let's check:
     *   At step k=0, ring[r] is about to be overwritten, and ring[pos] is read BEFORE
     *   ring[r] is written! If pos == r (distance == N), at k=0 ring[r] has the old
     *   byte from N steps ago (which is valid BEFORE overwriting ring[r]), wait:
     *   at k=1, ring[r+1] has the old byte from N steps ago too!
     *   To be 100% safe and match standard Okumura (where window is N - F = 4078 bytes
     *   before current position, avoiding any edge case with F-byte lookahead buffer
     *   overwriting ring[r..r+F-1]), we restrict match distance to [1 .. N - F]!
     */
    const int MAX_DIST = N - F; /* 4078 */

    int32_t *head = (int32_t *)malloc(HASH_SIZE * sizeof(int32_t));
    int32_t *prev = (int32_t *)malloc(N * sizeof(int32_t));
    if (!head || !prev) {
        free(head);
        free(prev);
        return -1;
    }
    for (int i = 0; i < HASH_SIZE; i++) head[i] = -1;
    for (int i = 0; i < N; i++) prev[i] = -1;

    /* Helper to read byte at virtual index v (0 <= v < N + src_len) */
    #define VBYTE(v) ((v) < (int64_t)N ? (uint8_t)0x20 : src[(size_t)((v) - N)])

    /* Seed hash table with the pre-filled 0x20 window (only need last F bytes of 0x20,
       plus 1 entry at N - F so runs of 0x20 at start of file still compress!) */
    {
        uint32_t h20 = hash3(0x20, 0x20, 0x20);
        int64_t seed_v = (int64_t)N - F;
        prev[seed_v & N_MASK] = head[h20];
        head[h20] = (int32_t)seed_v;
    }

    size_t op = 0;
    uint8_t code_buf[17];
    int code_buf_ptr = 1;
    uint8_t mask = 1;
    code_buf[0] = 0;

    int64_t v_end = (int64_t)N + (int64_t)src_len;
    int64_t v = (int64_t)N;

    while (v < v_end) {
        int max_len = (int)(v_end - v);
        if (max_len > F) max_len = F;

        int best_len = 0;
        int best_v = 0;

        if (max_len >= 3) {
            uint8_t b0 = VBYTE(v);
            uint8_t b1 = VBYTE(v + 1);
            uint8_t b2 = VBYTE(v + 2);
            uint32_t h = hash3(b0, b1, b2);
            int32_t cand = head[h];
            int chain = 0;
            int64_t min_v = v - MAX_DIST;
            if (min_v < 0) min_v = 0;

            while (cand >= min_v && chain < MAX_CHAIN) {
                /* Verify match (supporting self-overlap RLE as decoder does!) */
                if (VBYTE(cand + best_len) == VBYTE(v + best_len) &&
                    VBYTE(cand) == b0 && VBYTE(cand + 1) == b1 && VBYTE(cand + 2) == b2) {
                    int mlen = 3;
                    while (mlen < max_len && VBYTE(cand + mlen) == VBYTE(v + mlen)) {
                        mlen++;
                    }
                    if (mlen > best_len) {
                        best_len = mlen;
                        best_v = cand;
                        if (best_len == max_len) break;
                    }
                }
                int32_t nxt = prev[cand & N_MASK];
                if (nxt >= cand) break; /* safety against wrap cycles */
                cand = nxt;
                chain++;
            }
        }

        int step;
        if (best_len > THRESHOLD) {
            int ring_pos = (int)((INIT_R + (best_v - (int64_t)N)) & N_MASK);
            code_buf[code_buf_ptr++] = (uint8_t)(ring_pos & 0xFF);
            code_buf[code_buf_ptr++] = (uint8_t)(((ring_pos >> 4) & 0xF0) | ((best_len - THRESHOLD - 1) & 0x0F));
            step = best_len;
        } else {
            code_buf[0] |= mask;
            code_buf[code_buf_ptr++] = VBYTE(v);
            step = 1;
        }

        /* Insert all advanced positions into hash table */
        for (int s = 0; s < step; s++) {
            int64_t cur = v + s;
            if (cur + 2 < v_end) {
                uint32_t h = hash3(VBYTE(cur), VBYTE(cur + 1), VBYTE(cur + 2));
                prev[cur & N_MASK] = head[h];
                head[h] = (int32_t)cur;
            }
        }
        v += step;

        mask <<= 1;
        if (mask == 0) {
            if (op + (size_t)code_buf_ptr > out_cap) {
                free(head);
                free(prev);
                return -1;
            }
            memcpy(out + op, code_buf, (size_t)code_buf_ptr);
            op += (size_t)code_buf_ptr;
            code_buf[0] = 0;
            code_buf_ptr = 1;
            mask = 1;
        }
    }

    if (code_buf_ptr > 1) {
        if (op + (size_t)code_buf_ptr > out_cap) {
            free(head);
            free(prev);
            return -1;
        }
        memcpy(out + op, code_buf, (size_t)code_buf_ptr);
        op += (size_t)code_buf_ptr;
    }

    #undef VBYTE
    free(head);
    free(prev);
    return (int64_t)op;
}
