// SPDX-License-Identifier: BSD-2-Clause-Patent
/*
 * ufs-raw-bench: bare-metal storage benchmark using incompressible xorshift64*
 * buffers and F_NOCACHE (bypassing page cache & zero-page compression).
 *
 * Build on macOS / arm64e target:
 *   clang -arch arm64e -O2 -Wall -Wextra -o tools/bench/out/ufs-raw-bench tools/bench/ufs-raw-bench.c
 *   codesign --force --sign - --pagesize 4096 tools/bench/out/ufs-raw-bench
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define PAGE_ALIGN 16384UL
#define RAND_BLOCK_BYTES 4096UL

typedef struct {
    const char *path;
    uint64_t size_mb;
    uint64_t block_kb;
    uint64_t rand_ops;
    uint64_t max_sec;
    uint64_t seed;
    int nocache;
    int fullfsync;
    int keep;
    int json_only;
    const char *json_out;
} config_t;

typedef struct {
    uint64_t bytes;
    uint64_t ops;
    double elapsed_s;
    double mb_s;
    double iops;
    double lat_avg_us;
    double lat_p50_us;
    double lat_p95_us;
    int timed_out;
} phase_result_t;

static uint64_t xorshift64star(uint64_t *state) {
    uint64_t x = *state;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    *state = x;
    return x * 0x2545F4914F6CDD1DULL;
}

static void fill_incompressible(uint8_t *buf, size_t len, uint64_t *state) {
    size_t words = len / sizeof(uint64_t);
    uint64_t *p = (uint64_t *)buf;
    for (size_t i = 0; i < words; i++) {
        p[i] = xorshift64star(state);
    }
    for (size_t i = words * sizeof(uint64_t); i < len; i++) {
        buf[i] = (uint8_t)(xorshift64star(state) & 0xFFU);
    }
}

static uint64_t now_ns(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC_RAW, &ts) != 0) {
        clock_gettime(CLOCK_MONOTONIC, &ts);
    }
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t va = *(const uint64_t *)a;
    uint64_t vb = *(const uint64_t *)b;
    return (va > vb) - (va < vb);
}

static void compute_lat_stats(uint64_t *lats, uint64_t count, phase_result_t *res) {
    if (count == 0) {
        res->lat_avg_us = 0.0;
        res->lat_p50_us = 0.0;
        res->lat_p95_us = 0.0;
        return;
    }
    uint64_t sum = 0;
    for (uint64_t i = 0; i < count; i++) {
        sum += lats[i];
    }
    qsort(lats, (size_t)count, sizeof(uint64_t), cmp_u64);
    uint64_t p50_idx = (count * 50ULL) / 100ULL;
    uint64_t p95_idx = (count * 95ULL) / 100ULL;
    if (p50_idx >= count) p50_idx = count - 1;
    if (p95_idx >= count) p95_idx = count - 1;
    res->lat_avg_us = ((double)sum / (double)count) / 1000.0;
    res->lat_p50_us = (double)lats[p50_idx] / 1000.0;
    res->lat_p95_us = (double)lats[p95_idx] / 1000.0;
}

static int sync_fd(int fd, int fullfsync) {
#ifdef F_FULLFSYNC
    if (fullfsync) {
        if (fcntl(fd, F_FULLFSYNC) == 0) {
            return 0;
        }
    }
#else
    (void)fullfsync;
#endif
    return fsync(fd);
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = write(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static int read_all(int fd, uint8_t *buf, size_t len) {
    size_t done = 0;
    while (done < len) {
        ssize_t n = read(fd, buf + done, len - done);
        if (n < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (n == 0) {
            errno = EIO;
            return -1;
        }
        done += (size_t)n;
    }
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr,
        "Usage: %s [options]\n"
        "  --path PATH        Directory or target file path (default: /tmp)\n"
        "  --size-mb N        Sequential R/W size & rand extent in MiB (default: 256)\n"
        "  --block-kb N       Sequential I/O block size in KiB, multiple of 4 (default: 1024)\n"
        "  --rand-ops N       Random 4 KiB ops per R/W phase (default: 4096)\n"
        "  --max-sec S        Max seconds per random phase, 0=unlimited (default: 60)\n"
        "  --seed HEX_OR_DEC  xorshift64* PRNG seed\n"
        "  --nocache          Use F_NOCACHE to bypass page cache (default)\n"
        "  --cache            Allow page cache\n"
        "  --fullfsync        Use F_FULLFSYNC instead of fsync\n"
        "  --keep             Do not unlink test file on exit\n"
        "  --json             Print JSON only to stdout\n"
        "  --json-out FILE    Write JSON report to FILE\n"
        "  --help, -h         Show this help\n",
        prog);
}

static int parse_u64(const char *s, uint64_t *out) {
    if (!s || !*s) return -1;
    errno = 0;
    char *end = NULL;
    unsigned long long v = strtoull(s, &end, 0);
    if (errno != 0 || end == s || *end != '\0') return -1;
    *out = (uint64_t)v;
    return 0;
}

static int parse_args(int argc, char **argv, config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->path = "/tmp";
    cfg->size_mb = 256;
    cfg->block_kb = 1024;
    cfg->rand_ops = 4096;
    cfg->max_sec = 60;
    cfg->seed = 0x9E3779B97F4A7C15ULL;
    cfg->nocache = 1;
    cfg->fullfsync = 0;
    cfg->keep = 0;
    cfg->json_only = 0;
    cfg->json_out = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (strcmp(arg, "--help") == 0 || strcmp(arg, "-h") == 0) {
            print_usage(argv[0]);
            return 1;
        } else if (strcmp(arg, "--path") == 0 && i + 1 < argc) {
            cfg->path = argv[++i];
        } else if (strcmp(arg, "--size-mb") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &cfg->size_mb) != 0 || cfg->size_mb == 0) {
                fprintf(stderr, "ERROR: invalid --size-mb\n");
                return 2;
            }
        } else if (strcmp(arg, "--block-kb") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &cfg->block_kb) != 0 || cfg->block_kb < 4 || (cfg->block_kb % 4) != 0) {
                fprintf(stderr, "ERROR: invalid --block-kb (must be >= 4 and multiple of 4)\n");
                return 2;
            }
        } else if (strcmp(arg, "--rand-ops") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &cfg->rand_ops) != 0) {
                fprintf(stderr, "ERROR: invalid --rand-ops\n");
                return 2;
            }
        } else if (strcmp(arg, "--max-sec") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &cfg->max_sec) != 0) {
                fprintf(stderr, "ERROR: invalid --max-sec\n");
                return 2;
            }
        } else if (strcmp(arg, "--seed") == 0 && i + 1 < argc) {
            if (parse_u64(argv[++i], &cfg->seed) != 0 || cfg->seed == 0) {
                fprintf(stderr, "ERROR: invalid --seed (must be non-zero)\n");
                return 2;
            }
        } else if (strcmp(arg, "--nocache") == 0) {
            cfg->nocache = 1;
        } else if (strcmp(arg, "--cache") == 0) {
            cfg->nocache = 0;
        } else if (strcmp(arg, "--fullfsync") == 0) {
            cfg->fullfsync = 1;
        } else if (strcmp(arg, "--keep") == 0) {
            cfg->keep = 1;
        } else if (strcmp(arg, "--json") == 0) {
            cfg->json_only = 1;
        } else if (strcmp(arg, "--json-out") == 0 && i + 1 < argc) {
            cfg->json_out = argv[++i];
        } else {
            fprintf(stderr, "ERROR: unknown or incomplete option: %s\n", arg);
            print_usage(argv[0]);
            return 2;
        }
    }
    return 0;
}

static void emit_json(FILE *fp, const config_t *cfg, const char *target_file,
                      int nocache_active, uint64_t checksum,
                      const phase_result_t *seq_w, const phase_result_t *seq_r,
                      const phase_result_t *rnd_r, const phase_result_t *rnd_w) {
    fprintf(fp, "{\n");
    fprintf(fp, "  \"tool\": \"ufs-raw-bench\",\n");
    fprintf(fp, "  \"target_file\": \"%s\",\n", target_file);
    fprintf(fp, "  \"size_mb\": %" PRIu64 ",\n", cfg->size_mb);
    fprintf(fp, "  \"block_kb\": %" PRIu64 ",\n", cfg->block_kb);
    fprintf(fp, "  \"nocache_requested\": %s,\n", cfg->nocache ? "true" : "false");
    fprintf(fp, "  \"nocache_active\": %s,\n", nocache_active ? "true" : "false");
    fprintf(fp, "  \"fullfsync\": %s,\n", cfg->fullfsync ? "true" : "false");
    fprintf(fp, "  \"seed\": \"0x%016" PRIx64 "\",\n", cfg->seed);
    fprintf(fp, "  \"read_checksum\": \"0x%016" PRIx64 "\",\n", checksum);
    fprintf(fp, "  \"seq_write\": { \"bytes\": %" PRIu64 ", \"elapsed_s\": %.6f, \"mb_s\": %.2f },\n",
            seq_w->bytes, seq_w->elapsed_s, seq_w->mb_s);
    fprintf(fp, "  \"seq_read\": { \"bytes\": %" PRIu64 ", \"elapsed_s\": %.6f, \"mb_s\": %.2f },\n",
            seq_r->bytes, seq_r->elapsed_s, seq_r->mb_s);
    fprintf(fp, "  \"rand_read_4k\": { \"ops\": %" PRIu64 ", \"bytes\": %" PRIu64 ", \"elapsed_s\": %.6f, \"iops\": %.1f, \"mb_s\": %.2f, \"lat_avg_us\": %.2f, \"lat_p50_us\": %.2f, \"lat_p95_us\": %.2f, \"timed_out\": %s },\n",
            rnd_r->ops, rnd_r->bytes, rnd_r->elapsed_s, rnd_r->iops, rnd_r->mb_s,
            rnd_r->lat_avg_us, rnd_r->lat_p50_us, rnd_r->lat_p95_us,
            rnd_r->timed_out ? "true" : "false");
    fprintf(fp, "  \"rand_write_4k\": { \"ops\": %" PRIu64 ", \"bytes\": %" PRIu64 ", \"elapsed_s\": %.6f, \"iops\": %.1f, \"mb_s\": %.2f, \"lat_avg_us\": %.2f, \"lat_p50_us\": %.2f, \"lat_p95_us\": %.2f, \"timed_out\": %s }\n",
            rnd_w->ops, rnd_w->bytes, rnd_w->elapsed_s, rnd_w->iops, rnd_w->mb_s,
            rnd_w->lat_avg_us, rnd_w->lat_p50_us, rnd_w->lat_p95_us,
            rnd_w->timed_out ? "true" : "false");
    fprintf(fp, "}\n");
}

int main(int argc, char **argv) {
    config_t cfg;
    int parse_rc = parse_args(argc, argv, &cfg);
    if (parse_rc != 0) {
        return parse_rc == 1 ? 0 : parse_rc;
    }

    char target_file[PATH_MAX];
    struct stat st;
    if (stat(cfg.path, &st) == 0 && S_ISDIR(st.st_mode)) {
        int n = snprintf(target_file, sizeof(target_file), "%s/.ufs-raw-bench.%ld.bin",
                         cfg.path, (long)getpid());
        if (n <= 0 || (size_t)n >= sizeof(target_file)) {
            fprintf(stderr, "ERROR: path too long\n");
            return 2;
        }
    } else {
        int n = snprintf(target_file, sizeof(target_file), "%s", cfg.path);
        if (n <= 0 || (size_t)n >= sizeof(target_file)) {
            fprintf(stderr, "ERROR: path too long\n");
            return 2;
        }
    }

    if (cfg.size_mb > UINT64_MAX / (1024ULL * 1024ULL)) {
        fprintf(stderr, "ERROR: --size-mb overflows uint64\n");
        return 2;
    }
    if (cfg.block_kb > SIZE_MAX / 1024UL) {
        fprintf(stderr, "ERROR: --block-kb overflows size_t\n");
        return 2;
    }
    if (cfg.max_sec > UINT64_MAX / 1000000000ULL) {
        fprintf(stderr, "ERROR: --max-sec overflows uint64 nanoseconds\n");
        return 2;
    }
    const uint64_t total_bytes = cfg.size_mb * 1024ULL * 1024ULL;
    const size_t block_bytes = (size_t)(cfg.block_kb * 1024ULL);
    const uint64_t num_4k_blocks = total_bytes / RAND_BLOCK_BYTES;
    if (num_4k_blocks == 0) {
        fprintf(stderr, "ERROR: size too small\n");
        return 2;
    }

    void *raw_buf = NULL;
    if (posix_memalign(&raw_buf, PAGE_ALIGN, block_bytes) != 0 || !raw_buf) {
        fprintf(stderr, "ERROR: posix_memalign(%zu) failed\n", block_bytes);
        return 1;
    }
    uint8_t *buf = (uint8_t *)raw_buf;

    uint64_t prng = cfg.seed;
    fill_incompressible(buf, block_bytes, &prng);

    int fd = open(target_file, O_RDWR | O_CREAT | O_TRUNC, 0600);
    if (fd < 0) {
        fprintf(stderr, "ERROR: open(%s) failed: %s\n", target_file, strerror(errno));
        free(buf);
        return 1;
    }

    int nocache_active = 0;
#ifdef F_NOCACHE
    if (cfg.nocache) {
        if (fcntl(fd, F_NOCACHE, 1) == 0) {
            nocache_active = 1;
        } else {
            fprintf(stderr, "WARNING: fcntl(F_NOCACHE, 1) failed: %s\n", strerror(errno));
        }
    }
#endif

    int rc = 0;
    uint64_t checksum = 0;
    phase_result_t seq_w = {0}, seq_r = {0}, rnd_r = {0}, rnd_w = {0};
    uint64_t *lats = NULL;

    if (cfg.rand_ops > 0) {
        lats = (uint64_t *)calloc((size_t)cfg.rand_ops, sizeof(uint64_t));
        if (!lats) {
            fprintf(stderr, "ERROR: calloc latency array failed\n");
            rc = 1;
            goto cleanup;
        }
    }

    /* Phase 1: Sequential Write + fsync */
    {
        uint64_t t0 = now_ns();
        uint64_t written = 0;
        while (written < total_bytes) {
            size_t chunk = block_bytes;
            if (total_bytes - written < chunk) {
                chunk = (size_t)(total_bytes - written);
            }
            /* Perturb first 8 bytes per chunk to defeat simple block deduplication. */
            uint64_t *p64 = (uint64_t *)buf;
            p64[0] = xorshift64star(&prng) ^ written;
            if (chunk >= 16) {
                p64[1] = xorshift64star(&prng) + written;
            }
            if (write_all(fd, buf, chunk) != 0) {
                fprintf(stderr, "ERROR: seq write failed at %" PRIu64 ": %s\n",
                        written, strerror(errno));
                rc = 1;
                goto cleanup;
            }
            written += chunk;
        }
        if (sync_fd(fd, cfg.fullfsync) != 0) {
            fprintf(stderr, "ERROR: fsync after seq write failed: %s\n", strerror(errno));
            rc = 1;
            goto cleanup;
        }
        uint64_t t1 = now_ns();
        seq_w.bytes = written;
        seq_w.elapsed_s = (double)(t1 - t0) / 1e9;
        seq_w.mb_s = seq_w.elapsed_s > 0.0 ? ((double)written / (1024.0 * 1024.0)) / seq_w.elapsed_s : 0.0;
    }

    /* Phase 2: Sequential Read */
    {
        if (lseek(fd, 0, SEEK_SET) != 0) {
            fprintf(stderr, "ERROR: lseek(0) failed: %s\n", strerror(errno));
            rc = 1;
            goto cleanup;
        }
        uint64_t t0 = now_ns();
        uint64_t total_read = 0;
        while (total_read < total_bytes) {
            size_t chunk = block_bytes;
            if (total_bytes - total_read < chunk) {
                chunk = (size_t)(total_bytes - total_read);
            }
            if (read_all(fd, buf, chunk) != 0) {
                fprintf(stderr, "ERROR: seq read failed at %" PRIu64 ": %s\n",
                        total_read, strerror(errno));
                rc = 1;
                goto cleanup;
            }
            const uint64_t *p64 = (const uint64_t *)buf;
            checksum ^= p64[0];
            if (chunk >= RAND_BLOCK_BYTES) {
                checksum ^= p64[(chunk / sizeof(uint64_t)) - 1];
            }
            total_read += chunk;
        }
        uint64_t t1 = now_ns();
        seq_r.bytes = total_read;
        seq_r.elapsed_s = (double)(t1 - t0) / 1e9;
        seq_r.mb_s = seq_r.elapsed_s > 0.0 ? ((double)total_read / (1024.0 * 1024.0)) / seq_r.elapsed_s : 0.0;
    }

    /* Phase 3: Random 4 KiB Read IOPS */
    if (cfg.rand_ops > 0) {
        uint64_t max_ns = cfg.max_sec * 1000000000ULL;
        uint64_t t0 = now_ns();
        uint64_t done_ops = 0;
        for (uint64_t i = 0; i < cfg.rand_ops; i++) {
            uint64_t block_idx = xorshift64star(&prng) % num_4k_blocks;
            off_t off = (off_t)(block_idx * RAND_BLOCK_BYTES);
            uint64_t op0 = now_ns();
            ssize_t n = pread(fd, buf, RAND_BLOCK_BYTES, off);
            uint64_t op1 = now_ns();
            if (n != (ssize_t)RAND_BLOCK_BYTES) {
                fprintf(stderr, "ERROR: rand pread failed at off=%lld: %s\n",
                        (long long)off, n < 0 ? strerror(errno) : "short read");
                rc = 1;
                goto cleanup;
            }
            checksum ^= *(const uint64_t *)buf;
            lats[done_ops++] = op1 - op0;
            if (max_ns > 0 && (op1 - t0) >= max_ns) {
                rnd_r.timed_out = 1;
                break;
            }
        }
        uint64_t t1 = now_ns();
        rnd_r.ops = done_ops;
        rnd_r.bytes = done_ops * RAND_BLOCK_BYTES;
        rnd_r.elapsed_s = (double)(t1 - t0) / 1e9;
        rnd_r.iops = rnd_r.elapsed_s > 0.0 ? (double)done_ops / rnd_r.elapsed_s : 0.0;
        rnd_r.mb_s = rnd_r.elapsed_s > 0.0 ? ((double)rnd_r.bytes / (1024.0 * 1024.0)) / rnd_r.elapsed_s : 0.0;
        compute_lat_stats(lats, done_ops, &rnd_r);
    }

    /* Phase 4: Random 4 KiB Write IOPS + fsync */
    if (cfg.rand_ops > 0) {
        uint64_t max_ns = cfg.max_sec * 1000000000ULL;
        uint64_t t0 = now_ns();
        uint64_t done_ops = 0;
        for (uint64_t i = 0; i < cfg.rand_ops; i++) {
            uint64_t block_idx = xorshift64star(&prng) % num_4k_blocks;
            off_t off = (off_t)(block_idx * RAND_BLOCK_BYTES);
            /* Rotate incompressible slice and perturb header word */
            size_t slice_off = (block_bytes > RAND_BLOCK_BYTES)
                ? (size_t)((xorshift64star(&prng) % ((block_bytes / RAND_BLOCK_BYTES) - 1)) * RAND_BLOCK_BYTES)
                : 0;
            uint8_t *wptr = buf + slice_off;
            *(uint64_t *)wptr = xorshift64star(&prng) ^ i;

            uint64_t op0 = now_ns();
            ssize_t n = pwrite(fd, wptr, RAND_BLOCK_BYTES, off);
            uint64_t op1 = now_ns();
            if (n != (ssize_t)RAND_BLOCK_BYTES) {
                fprintf(stderr, "ERROR: rand pwrite failed at off=%lld: %s\n",
                        (long long)off, n < 0 ? strerror(errno) : "short write");
                rc = 1;
                goto cleanup;
            }
            lats[done_ops++] = op1 - op0;
            if (max_ns > 0 && (op1 - t0) >= max_ns) {
                rnd_w.timed_out = 1;
                break;
            }
        }
        if (sync_fd(fd, cfg.fullfsync) != 0) {
            fprintf(stderr, "ERROR: fsync after rand write failed: %s\n", strerror(errno));
            rc = 1;
            goto cleanup;
        }
        uint64_t t1 = now_ns();
        rnd_w.ops = done_ops;
        rnd_w.bytes = done_ops * RAND_BLOCK_BYTES;
        rnd_w.elapsed_s = (double)(t1 - t0) / 1e9;
        rnd_w.iops = rnd_w.elapsed_s > 0.0 ? (double)done_ops / rnd_w.elapsed_s : 0.0;
        rnd_w.mb_s = rnd_w.elapsed_s > 0.0 ? ((double)rnd_w.bytes / (1024.0 * 1024.0)) / rnd_w.elapsed_s : 0.0;
        compute_lat_stats(lats, done_ops, &rnd_w);
    }

    if (cfg.json_out) {
        FILE *jf = fopen(cfg.json_out, "w");
        if (!jf) {
            fprintf(stderr, "ERROR: fopen(%s) failed: %s\n", cfg.json_out, strerror(errno));
            rc = 1;
            goto cleanup;
        }
        emit_json(jf, &cfg, target_file, nocache_active, checksum, &seq_w, &seq_r, &rnd_r, &rnd_w);
        fclose(jf);
    }

    if (cfg.json_only) {
        emit_json(stdout, &cfg, target_file, nocache_active, checksum, &seq_w, &seq_r, &rnd_r, &rnd_w);
    } else {
        printf("=== ufs-raw-bench ===\n");
        printf("file: %s (size=%" PRIu64 " MiB, block=%" PRIu64 " KiB, nocache=%d, fullfsync=%d)\n",
               target_file, cfg.size_mb, cfg.block_kb, nocache_active, cfg.fullfsync);
        printf("seq_write:     %8.2f MB/s  (%.3f s, %" PRIu64 " bytes)\n",
               seq_w.mb_s, seq_w.elapsed_s, seq_w.bytes);
        printf("seq_read:      %8.2f MB/s  (%.3f s, %" PRIu64 " bytes, csum=0x%016" PRIx64 ")\n",
               seq_r.mb_s, seq_r.elapsed_s, seq_r.bytes, checksum);
        printf("rand_read_4k:  %8.1f IOPS  (%6.2f MB/s, ops=%" PRIu64 "%s, avg=%.1f us, p50=%.1f us, p95=%.1f us)\n",
               rnd_r.iops, rnd_r.mb_s, rnd_r.ops, rnd_r.timed_out ? " TIMEOUT" : "",
               rnd_r.lat_avg_us, rnd_r.lat_p50_us, rnd_r.lat_p95_us);
        printf("rand_write_4k: %8.1f IOPS  (%6.2f MB/s, ops=%" PRIu64 "%s, avg=%.1f us, p50=%.1f us, p95=%.1f us)\n",
               rnd_w.iops, rnd_w.mb_s, rnd_w.ops, rnd_w.timed_out ? " TIMEOUT" : "",
               rnd_w.lat_avg_us, rnd_w.lat_p50_us, rnd_w.lat_p95_us);
        printf("--- JSON ---\n");
        emit_json(stdout, &cfg, target_file, nocache_active, checksum, &seq_w, &seq_r, &rnd_r, &rnd_w);
    }

cleanup:
    free(lats);
    close(fd);
    if (!cfg.keep) {
        unlink(target_file);
    }
    free(buf);
    return rc;
}
