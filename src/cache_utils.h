#ifndef CACHE_UTILS_H
#define CACHE_UTILS_H

#define _GNU_SOURCE

#include <errno.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <x86intrin.h>

#if defined(__GNUC__)
#define CACHE_UTIL_UNUSED __attribute__((unused))
#else
#define CACHE_UTIL_UNUSED
#endif

#define CACHE_LINE_SIZE 64
#define PROBE_VALUES 256
#define PROBE_STRIDE 4096

static volatile uint8_t cache_sink;

static inline void serialize_cpu(void) {
    _mm_mfence();
    _mm_lfence();
}

static inline uint64_t read_ticks(void) {
    unsigned int aux = 0;
    _mm_lfence();
    uint64_t ticks = __rdtscp(&aux);
    _mm_lfence();
    return ticks;
}

static inline uint64_t time_load(volatile uint8_t *addr) {
    unsigned int aux = 0;
    _mm_lfence();
    uint64_t start = __rdtscp(&aux);
    cache_sink ^= *addr;
    _mm_lfence();
    uint64_t end = __rdtscp(&aux);
    _mm_lfence();
    return end - start;
}

static inline void flush_line(volatile void *addr) {
    _mm_clflush((const void *)addr);
}

static inline uint64_t time_clflush(volatile void *addr) {
    unsigned int aux = 0;
    _mm_mfence();
    _mm_lfence();
    uint64_t start = __rdtscp(&aux);
    _mm_clflush((const void *)addr);
    _mm_mfence();
    _mm_lfence();
    uint64_t end = __rdtscp(&aux);
    _mm_lfence();
    return end - start;
}

static inline int mix_index(int i) {
    return ((i * 167) + 13) & 255;
}

static CACHE_UTIL_UNUSED int compare_u64(const void *lhs, const void *rhs) {
    uint64_t a = *(const uint64_t *)lhs;
    uint64_t b = *(const uint64_t *)rhs;
    return (a > b) - (a < b);
}

static CACHE_UTIL_UNUSED uint64_t median_u64(uint64_t *values, size_t count) {
    qsort(values, count, sizeof(values[0]), compare_u64);
    return values[count / 2];
}

static CACHE_UTIL_UNUSED int pin_to_cpu0(void) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    return sched_setaffinity(0, sizeof(set), &set);
}

static CACHE_UTIL_UNUSED uint8_t *alloc_aligned_buffer(size_t alignment, size_t size) {
    void *buffer = NULL;
    int rc = posix_memalign(&buffer, alignment, size);
    if (rc != 0) {
        fprintf(stderr, "posix_memalign(%zu, %zu): %s\n", alignment, size, strerror(rc));
        exit(1);
    }
    memset(buffer, 1, size);
    return (uint8_t *)buffer;
}

static CACHE_UTIL_UNUSED uint8_t *alloc_probe_array(void) {
    uint8_t *probe = alloc_aligned_buffer(PROBE_STRIDE, PROBE_VALUES * PROBE_STRIDE);
    for (int i = 0; i < PROBE_VALUES; i++) {
        cache_sink ^= probe[i * PROBE_STRIDE];
    }
    serialize_cpu();
    return probe;
}

static CACHE_UTIL_UNUSED void flush_probe_array(uint8_t *probe) {
    for (int i = 0; i < PROBE_VALUES; i++) {
        flush_line(&probe[i * PROBE_STRIDE]);
    }
    serialize_cpu();
}

struct load_calibration {
    uint64_t cached_median;
    uint64_t missed_median;
    uint64_t threshold;
};

struct byte_recovery {
    uint8_t best;
    uint8_t second;
    int best_score;
    int second_score;
};

static CACHE_UTIL_UNUSED struct byte_recovery rank_byte_scores(const int scores[PROBE_VALUES]) {
    int best = 0;
    int second = 1;

    if (scores[second] > scores[best]) {
        best = 1;
        second = 0;
    }

    for (int i = 2; i < PROBE_VALUES; i++) {
        if (scores[i] > scores[best]) {
            second = best;
            best = i;
        } else if (scores[i] > scores[second]) {
            second = i;
        }
    }

    struct byte_recovery result;
    result.best = (uint8_t)best;
    result.second = (uint8_t)second;
    result.best_score = scores[best];
    result.second_score = scores[second];
    return result;
}

static CACHE_UTIL_UNUSED int parse_attempts(int argc, char **argv, int default_attempts) {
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

static CACHE_UTIL_UNUSED double percent(size_t numerator, size_t denominator) {
    if (denominator == 0) {
        return 0.0;
    }
    return ((double)numerator * 100.0) / (double)denominator;
}

static CACHE_UTIL_UNUSED struct load_calibration calibrate_load_timing(void) {
    enum { SAMPLES = 2000 };
    uint8_t *line = alloc_aligned_buffer(CACHE_LINE_SIZE, CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t missed[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        cache_sink ^= line[0];
        cached[i] = time_load(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        flush_line(line);
        serialize_cpu();
        missed[i] = time_load(line);
    }

    struct load_calibration cal;
    cal.cached_median = median_u64(cached, SAMPLES);
    cal.missed_median = median_u64(missed, SAMPLES);
    cal.threshold = (cal.cached_median + cal.missed_median) / 2;
    free(line);
    return cal;
}

struct flush_calibration {
    uint64_t cached_median;
    uint64_t uncached_median;
    uint64_t threshold;
    int cached_is_slow;
};

static CACHE_UTIL_UNUSED struct flush_calibration calibrate_flush_timing(void) {
    enum { SAMPLES = 3000 };
    uint8_t *line = alloc_aligned_buffer(CACHE_LINE_SIZE, CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t uncached[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        cache_sink ^= line[0];
        cached[i] = time_clflush(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        flush_line(line);
        serialize_cpu();
        uncached[i] = time_clflush(line);
    }

    struct flush_calibration cal;
    cal.cached_median = median_u64(cached, SAMPLES);
    cal.uncached_median = median_u64(uncached, SAMPLES);
    cal.threshold = (cal.cached_median + cal.uncached_median) / 2;
    cal.cached_is_slow = cal.cached_median > cal.uncached_median;
    free(line);
    return cal;
}

static CACHE_UTIL_UNUSED void print_pin_status(void) {
    if (pin_to_cpu0() == 0) {
        printf("[+] pinned to CPU 0\n");
    } else {
        printf("[!] CPU pinning failed: %s; continuing anyway\n", strerror(errno));
    }
}

static CACHE_UTIL_UNUSED char printable_byte(uint8_t value) {
    return (value >= 32 && value <= 126) ? (char)value : '.';
}

#endif
