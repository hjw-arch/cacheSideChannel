#ifndef RISCV_CACHE_UTILS_H
#define RISCV_CACHE_UTILS_H

#define _GNU_SOURCE

#if !defined(__riscv) || !defined(__riscv_xlen) || (__riscv_xlen != 64)
#error "The RISC-V cache side-channel POCs target RV64 Linux. Build on a 64-bit RISC-V board or use an RV64 cross compiler."
#endif

#include <errno.h>
#include <sched.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if defined(__GNUC__)
#define RISCV_CACHE_UTIL_UNUSED __attribute__((unused))
#else
#define RISCV_CACHE_UTIL_UNUSED
#endif

#ifndef RISCV_CACHE_LINE_SIZE
#define RISCV_CACHE_LINE_SIZE 64
#endif

#define RISCV_PROBE_VALUES 256
#define RISCV_PROBE_STRIDE 4096

static volatile uint8_t riscv_cache_sink;

static inline void riscv_serialize_cpu(void) {
    __asm__ volatile("fence rw, rw" ::: "memory");
}

static inline uint64_t riscv_read_ticks(void) {
    uint64_t ticks = 0;
    __asm__ volatile("fence rw, rw\n\tcsrr %0, cycle\n\tfence rw, rw" : "=r"(ticks) :: "memory");
    return ticks;
}

static inline uint64_t riscv_time_load(volatile uint8_t *addr) {
    riscv_serialize_cpu();
    uint64_t start = riscv_read_ticks();
    riscv_cache_sink ^= *addr;
    riscv_serialize_cpu();
    uint64_t end = riscv_read_ticks();
    return end - start;
}

static inline void riscv_flush_line_raw(volatile void *addr) {
    uintptr_t line = (uintptr_t)addr;
    __asm__ volatile(".insn i 0x0f, 0x2, x0, %0, 0x2" :: "r"(line) : "memory");
    riscv_serialize_cpu();
}

static inline void riscv_flush_line(volatile void *addr) {
    riscv_flush_line_raw(addr);
}

static inline uint64_t riscv_time_flush(volatile void *addr) {
    riscv_serialize_cpu();
    uint64_t start = riscv_read_ticks();
    riscv_flush_line_raw(addr);
    uint64_t end = riscv_read_ticks();
    return end - start;
}

static inline int riscv_mix_index(int i) {
    return ((i * 167) + 13) & 255;
}

static RISCV_CACHE_UTIL_UNUSED int riscv_compare_u64(const void *lhs, const void *rhs) {
    uint64_t a = *(const uint64_t *)lhs;
    uint64_t b = *(const uint64_t *)rhs;
    return (a > b) - (a < b);
}

static RISCV_CACHE_UTIL_UNUSED uint64_t riscv_median_u64(uint64_t *values, size_t count) {
    qsort(values, count, sizeof(values[0]), riscv_compare_u64);
    return values[count / 2];
}

static RISCV_CACHE_UTIL_UNUSED int riscv_pin_to_cpu0(void) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    return sched_setaffinity(0, sizeof(set), &set);
}

static RISCV_CACHE_UTIL_UNUSED uint8_t *riscv_alloc_aligned_buffer(size_t alignment, size_t size) {
    void *buffer = NULL;
    int rc = posix_memalign(&buffer, alignment, size);
    if (rc != 0) {
        fprintf(stderr, "posix_memalign(%zu, %zu): %s\n", alignment, size, strerror(rc));
        exit(1);
    }
    memset(buffer, 1, size);
    return (uint8_t *)buffer;
}

static RISCV_CACHE_UTIL_UNUSED uint8_t *riscv_alloc_probe_array(void) {
    uint8_t *probe = riscv_alloc_aligned_buffer(RISCV_PROBE_STRIDE, RISCV_PROBE_VALUES * RISCV_PROBE_STRIDE);
    for (int i = 0; i < RISCV_PROBE_VALUES; i++) {
        riscv_cache_sink ^= probe[i * RISCV_PROBE_STRIDE];
    }
    riscv_serialize_cpu();
    return probe;
}

static RISCV_CACHE_UTIL_UNUSED void riscv_flush_probe_array(uint8_t *probe) {
    for (int i = 0; i < RISCV_PROBE_VALUES; i++) {
        riscv_flush_line(&probe[i * RISCV_PROBE_STRIDE]);
    }
    riscv_serialize_cpu();
}

struct riscv_load_calibration {
    uint64_t cached_median;
    uint64_t missed_median;
    uint64_t threshold;
};

struct riscv_flush_calibration {
    uint64_t cached_median;
    uint64_t uncached_median;
    uint64_t threshold;
    int cached_is_slow;
};

struct riscv_byte_recovery {
    uint8_t best;
    uint8_t second;
    int best_score;
    int second_score;
};

static RISCV_CACHE_UTIL_UNUSED struct riscv_byte_recovery riscv_rank_byte_scores(const int scores[RISCV_PROBE_VALUES]) {
    int best = 0;
    int second = 1;

    if (scores[second] > scores[best]) {
        best = 1;
        second = 0;
    }

    for (int i = 2; i < RISCV_PROBE_VALUES; i++) {
        if (scores[i] > scores[best]) {
            second = best;
            best = i;
        } else if (scores[i] > scores[second]) {
            second = i;
        }
    }

    struct riscv_byte_recovery result;
    result.best = (uint8_t)best;
    result.second = (uint8_t)second;
    result.best_score = scores[best];
    result.second_score = scores[second];
    return result;
}

static sigjmp_buf riscv_cache_signal_jmp;

static void riscv_cache_signal_handler(int signo) {
    (void)signo;
    siglongjmp(riscv_cache_signal_jmp, 1);
}

static RISCV_CACHE_UTIL_UNUSED int riscv_probe_cycle_counter(void) {
    struct sigaction action;
    struct sigaction old_ill;
    memset(&action, 0, sizeof(action));
    action.sa_handler = riscv_cache_signal_handler;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGILL, &action, &old_ill) != 0) {
        return 0;
    }

    int ok = 0;
    if (sigsetjmp(riscv_cache_signal_jmp, 1) == 0) {
        (void)riscv_read_ticks();
        ok = 1;
    }

    (void)sigaction(SIGILL, &old_ill, NULL);
    return ok;
}

static RISCV_CACHE_UTIL_UNUSED int riscv_probe_flush_instruction(void) {
    struct sigaction action;
    struct sigaction old_ill;
    struct sigaction old_segv;
    memset(&action, 0, sizeof(action));
    action.sa_handler = riscv_cache_signal_handler;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGILL, &action, &old_ill) != 0) {
        return 0;
    }
    if (sigaction(SIGSEGV, &action, &old_segv) != 0) {
        (void)sigaction(SIGILL, &old_ill, NULL);
        return 0;
    }

    int ok = 0;
    uint8_t *line = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, RISCV_CACHE_LINE_SIZE);
    if (sigsetjmp(riscv_cache_signal_jmp, 1) == 0) {
        riscv_flush_line_raw(line);
        ok = 1;
    }
    free(line);

    (void)sigaction(SIGILL, &old_ill, NULL);
    (void)sigaction(SIGSEGV, &old_segv, NULL);
    return ok;
}

static RISCV_CACHE_UTIL_UNUSED struct riscv_load_calibration riscv_calibrate_load_timing(void) {
    enum { SAMPLES = 2000 };
    uint8_t *line = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, RISCV_CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t missed[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        riscv_cache_sink ^= line[0];
        cached[i] = riscv_time_load(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        riscv_flush_line(line);
        riscv_serialize_cpu();
        missed[i] = riscv_time_load(line);
    }

    struct riscv_load_calibration cal;
    cal.cached_median = riscv_median_u64(cached, SAMPLES);
    cal.missed_median = riscv_median_u64(missed, SAMPLES);
    cal.threshold = (cal.cached_median + cal.missed_median) / 2;
    free(line);
    return cal;
}

static RISCV_CACHE_UTIL_UNUSED struct riscv_flush_calibration riscv_calibrate_flush_timing(void) {
    enum { SAMPLES = 3000 };
    uint8_t *line = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, RISCV_CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t uncached[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        riscv_cache_sink ^= line[0];
        cached[i] = riscv_time_flush(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        riscv_flush_line(line);
        riscv_serialize_cpu();
        uncached[i] = riscv_time_flush(line);
    }

    struct riscv_flush_calibration cal;
    cal.cached_median = riscv_median_u64(cached, SAMPLES);
    cal.uncached_median = riscv_median_u64(uncached, SAMPLES);
    cal.threshold = (cal.cached_median + cal.uncached_median) / 2;
    cal.cached_is_slow = cal.cached_median > cal.uncached_median;
    free(line);
    return cal;
}

static RISCV_CACHE_UTIL_UNUSED int riscv_parse_attempts(int argc, char **argv, int default_attempts) {
    if (argc < 2) {
        return default_attempts;
    }

    char *end = NULL;
    errno = 0;
    long parsed = strtol(argv[1], &end, 10);
    if (errno != 0 || end == argv[1] || *end != '\0' || parsed <= 0 || parsed > 100000) {
        fprintf(stderr, "usage: %s [positive_attempt_count]\n", argv[0]);
        exit(2);
    }

    return (int)parsed;
}

static RISCV_CACHE_UTIL_UNUSED double riscv_percent(size_t numerator, size_t denominator) {
    if (denominator == 0) {
        return 0.0;
    }
    return ((double)numerator * 100.0) / (double)denominator;
}

static RISCV_CACHE_UTIL_UNUSED char riscv_printable_byte(uint8_t value) {
    return (value >= 32 && value <= 126) ? (char)value : '.';
}

#endif
