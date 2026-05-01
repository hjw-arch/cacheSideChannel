#ifndef ARM_CACHE_UTILS_H
#define ARM_CACHE_UTILS_H

#define _GNU_SOURCE

#if !defined(__aarch64__)
#error "The ARM cache side-channel POCs target AArch64 Linux. Build on an ARM64 board or use an AArch64 cross compiler."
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
#define ARM_CACHE_UTIL_UNUSED __attribute__((unused))
#else
#define ARM_CACHE_UTIL_UNUSED
#endif

#ifndef ARM_CACHE_LINE_SIZE
#define ARM_CACHE_LINE_SIZE 64
#endif

#define ARM_PROBE_VALUES 256
#define ARM_PROBE_STRIDE 4096

static volatile uint8_t arm_cache_sink;

static inline void arm_serialize_cpu(void) {
    __asm__ volatile("dsb sy\n\tisb" ::: "memory");
}

static inline uint64_t arm_read_ticks(void) {
    uint64_t ticks = 0;
    __asm__ volatile("isb\n\tmrs %0, cntvct_el0\n\tisb" : "=r"(ticks) :: "memory");
    return ticks;
}

static inline uint64_t arm_time_load(volatile uint8_t *addr) {
    arm_serialize_cpu();
    uint64_t start = arm_read_ticks();
    arm_cache_sink ^= *addr;
    arm_serialize_cpu();
    uint64_t end = arm_read_ticks();
    return end - start;
}

static inline void arm_flush_line_raw(volatile void *addr) {
    uintptr_t line = (uintptr_t)addr;
    __asm__ volatile("dc civac, %0" :: "r"(line) : "memory");
    arm_serialize_cpu();
}

static inline void arm_flush_line(volatile void *addr) {
    arm_flush_line_raw(addr);
}

static inline uint64_t arm_time_flush(volatile void *addr) {
    arm_serialize_cpu();
    uint64_t start = arm_read_ticks();
    arm_flush_line_raw(addr);
    uint64_t end = arm_read_ticks();
    return end - start;
}

static inline int arm_mix_index(int i) {
    return ((i * 167) + 13) & 255;
}

static ARM_CACHE_UTIL_UNUSED int arm_compare_u64(const void *lhs, const void *rhs) {
    uint64_t a = *(const uint64_t *)lhs;
    uint64_t b = *(const uint64_t *)rhs;
    return (a > b) - (a < b);
}

static ARM_CACHE_UTIL_UNUSED uint64_t arm_median_u64(uint64_t *values, size_t count) {
    qsort(values, count, sizeof(values[0]), arm_compare_u64);
    return values[count / 2];
}

static ARM_CACHE_UTIL_UNUSED int arm_pin_to_cpu0(void) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(0, &set);
    return sched_setaffinity(0, sizeof(set), &set);
}

static ARM_CACHE_UTIL_UNUSED uint8_t *arm_alloc_aligned_buffer(size_t alignment, size_t size) {
    void *buffer = NULL;
    int rc = posix_memalign(&buffer, alignment, size);
    if (rc != 0) {
        fprintf(stderr, "posix_memalign(%zu, %zu): %s\n", alignment, size, strerror(rc));
        exit(1);
    }
    memset(buffer, 1, size);
    return (uint8_t *)buffer;
}

static ARM_CACHE_UTIL_UNUSED uint8_t *arm_alloc_probe_array(void) {
    uint8_t *probe = arm_alloc_aligned_buffer(ARM_PROBE_STRIDE, ARM_PROBE_VALUES * ARM_PROBE_STRIDE);
    for (int i = 0; i < ARM_PROBE_VALUES; i++) {
        arm_cache_sink ^= probe[i * ARM_PROBE_STRIDE];
    }
    arm_serialize_cpu();
    return probe;
}

static ARM_CACHE_UTIL_UNUSED void arm_flush_probe_array(uint8_t *probe) {
    for (int i = 0; i < ARM_PROBE_VALUES; i++) {
        arm_flush_line(&probe[i * ARM_PROBE_STRIDE]);
    }
    arm_serialize_cpu();
}

struct arm_load_calibration {
    uint64_t cached_median;
    uint64_t missed_median;
    uint64_t threshold;
};

struct arm_flush_calibration {
    uint64_t cached_median;
    uint64_t uncached_median;
    uint64_t threshold;
    int cached_is_slow;
};

struct arm_byte_recovery {
    uint8_t best;
    uint8_t second;
    int best_score;
    int second_score;
};

static ARM_CACHE_UTIL_UNUSED struct arm_byte_recovery arm_rank_byte_scores(const int scores[ARM_PROBE_VALUES]) {
    int best = 0;
    int second = 1;

    if (scores[second] > scores[best]) {
        best = 1;
        second = 0;
    }

    for (int i = 2; i < ARM_PROBE_VALUES; i++) {
        if (scores[i] > scores[best]) {
            second = best;
            best = i;
        } else if (scores[i] > scores[second]) {
            second = i;
        }
    }

    struct arm_byte_recovery result;
    result.best = (uint8_t)best;
    result.second = (uint8_t)second;
    result.best_score = scores[best];
    result.second_score = scores[second];
    return result;
}

static sigjmp_buf arm_cache_signal_jmp;

static void arm_cache_signal_handler(int signo) {
    (void)signo;
    siglongjmp(arm_cache_signal_jmp, 1);
}

static ARM_CACHE_UTIL_UNUSED int arm_probe_flush_instruction(void) {
    struct sigaction action;
    struct sigaction old_ill;
    struct sigaction old_segv;
    memset(&action, 0, sizeof(action));
    action.sa_handler = arm_cache_signal_handler;
    sigemptyset(&action.sa_mask);

    if (sigaction(SIGILL, &action, &old_ill) != 0) {
        return 0;
    }
    if (sigaction(SIGSEGV, &action, &old_segv) != 0) {
        (void)sigaction(SIGILL, &old_ill, NULL);
        return 0;
    }

    int ok = 0;
    uint8_t *line = arm_alloc_aligned_buffer(ARM_CACHE_LINE_SIZE, ARM_CACHE_LINE_SIZE);
    if (sigsetjmp(arm_cache_signal_jmp, 1) == 0) {
        arm_flush_line_raw(line);
        ok = 1;
    }
    free(line);

    (void)sigaction(SIGILL, &old_ill, NULL);
    (void)sigaction(SIGSEGV, &old_segv, NULL);
    return ok;
}

static ARM_CACHE_UTIL_UNUSED struct arm_load_calibration arm_calibrate_load_timing(void) {
    enum { SAMPLES = 2000 };
    uint8_t *line = arm_alloc_aligned_buffer(ARM_CACHE_LINE_SIZE, ARM_CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t missed[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        arm_cache_sink ^= line[0];
        cached[i] = arm_time_load(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        arm_flush_line(line);
        arm_serialize_cpu();
        missed[i] = arm_time_load(line);
    }

    struct arm_load_calibration cal;
    cal.cached_median = arm_median_u64(cached, SAMPLES);
    cal.missed_median = arm_median_u64(missed, SAMPLES);
    cal.threshold = (cal.cached_median + cal.missed_median) / 2;
    free(line);
    return cal;
}

static ARM_CACHE_UTIL_UNUSED struct arm_flush_calibration arm_calibrate_flush_timing(void) {
    enum { SAMPLES = 3000 };
    uint8_t *line = arm_alloc_aligned_buffer(ARM_CACHE_LINE_SIZE, ARM_CACHE_LINE_SIZE);
    uint64_t cached[SAMPLES];
    uint64_t uncached[SAMPLES];

    for (int i = 0; i < SAMPLES; i++) {
        arm_cache_sink ^= line[0];
        cached[i] = arm_time_flush(line);
    }

    for (int i = 0; i < SAMPLES; i++) {
        arm_flush_line(line);
        arm_serialize_cpu();
        uncached[i] = arm_time_flush(line);
    }

    struct arm_flush_calibration cal;
    cal.cached_median = arm_median_u64(cached, SAMPLES);
    cal.uncached_median = arm_median_u64(uncached, SAMPLES);
    cal.threshold = (cal.cached_median + cal.uncached_median) / 2;
    cal.cached_is_slow = cal.cached_median > cal.uncached_median;
    free(line);
    return cal;
}

static ARM_CACHE_UTIL_UNUSED int arm_parse_attempts(int argc, char **argv, int default_attempts) {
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

static ARM_CACHE_UTIL_UNUSED double arm_percent(size_t numerator, size_t denominator) {
    if (denominator == 0) {
        return 0.0;
    }
    return ((double)numerator * 100.0) / (double)denominator;
}

static ARM_CACHE_UTIL_UNUSED char arm_printable_byte(uint8_t value) {
    return (value >= 32 && value <= 126) ? (char)value : '.';
}

#endif
