#include "riscv_cache_utils.h"

enum {
    PRIME_SIZE = 24 * 1024,
    VICTIM_SIZE = 512 * 1024,
    PRIME_LINES = PRIME_SIZE / RISCV_CACHE_LINE_SIZE,
    VICTIM_LINES = VICTIM_SIZE / RISCV_CACHE_LINE_SIZE,
    PP_CALIBRATION_SAMPLES = 700,
    PP_TRIALS_PER_BIT = 101,
    DEFAULT_ATTEMPTS = 5
};

static uint8_t *prime_buffer;
static uint8_t *victim_buffer;
static uint8_t *quiet_buffer;
static const uint8_t secret[] = "RV Prime+Probe OK";

static void init_pointer_chase(uint8_t *buffer, size_t lines, size_t step) {
    for (size_t i = 0; i < lines; i++) {
        size_t current = (i * step) % lines;
        size_t next = ((i + 1) * step) % lines;
        *(size_t *)&buffer[current * RISCV_CACHE_LINE_SIZE] = next;
    }
}

__attribute__((noinline)) static size_t chase_buffer(volatile uint8_t *buffer, size_t lines) {
    size_t index = 0;
    for (size_t i = 0; i < lines; i++) {
        volatile size_t *next = (volatile size_t *)&buffer[index * RISCV_CACHE_LINE_SIZE];
        index = *next;
    }
    riscv_cache_sink ^= (uint8_t)index;
    return index;
}

static uint64_t timed_probe(void) {
    uint64_t start = riscv_read_ticks();
    chase_buffer(prime_buffer, PRIME_LINES);
    uint64_t end = riscv_read_ticks();
    return end - start;
}

static uint64_t sample_prime_probe(int victim_bit) {
    chase_buffer(prime_buffer, PRIME_LINES);
    riscv_serialize_cpu();

    if (victim_bit) {
        chase_buffer(victim_buffer, VICTIM_LINES);
    } else {
        riscv_cache_sink ^= quiet_buffer[0];
    }
    riscv_serialize_cpu();

    return timed_probe();
}

static uint8_t recover_secret_byte(uint8_t secret_byte, uint64_t threshold, int one_is_slower) {
    uint8_t recovered = 0;

    for (int bit = 7; bit >= 0; bit--) {
        int expected = (secret_byte >> bit) & 1;
        int votes_for_one = 0;

        for (int trial = 0; trial < PP_TRIALS_PER_BIT; trial++) {
            uint64_t ticks = sample_prime_probe(expected);
            int looks_like_one = one_is_slower ? (ticks > threshold) : (ticks < threshold);
            votes_for_one += looks_like_one;
        }

        int bit_value = votes_for_one > (PP_TRIALS_PER_BIT / 2);
        recovered = (uint8_t)((recovered << 1) | bit_value);
    }

    return recovered;
}

int main(int argc, char **argv) {
    int attempts = riscv_parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)riscv_pin_to_cpu0();

    if (!riscv_probe_cycle_counter()) {
        fprintf(stderr, "riscv_prime_probe requires user-mode access to the cycle CSR.\n");
        return 2;
    }

    prime_buffer = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, PRIME_SIZE);
    victim_buffer = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, VICTIM_SIZE);
    quiet_buffer = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, RISCV_CACHE_LINE_SIZE);
    init_pointer_chase(prime_buffer, PRIME_LINES, 167);
    init_pointer_chase(victim_buffer, VICTIM_LINES, 1031);

    uint64_t zero_samples[PP_CALIBRATION_SAMPLES];
    uint64_t one_samples[PP_CALIBRATION_SAMPLES];

    for (int i = 0; i < PP_CALIBRATION_SAMPLES; i++) {
        zero_samples[i] = sample_prime_probe(0);
        one_samples[i] = sample_prime_probe(1);
    }

    uint64_t zero_median = riscv_median_u64(zero_samples, PP_CALIBRATION_SAMPLES);
    uint64_t one_median = riscv_median_u64(one_samples, PP_CALIBRATION_SAMPLES);
    uint64_t zero_p90 = zero_samples[(PP_CALIBRATION_SAMPLES * 90) / 100];
    uint64_t one_p10 = one_samples[(PP_CALIBRATION_SAMPLES * 10) / 100];
    uint64_t threshold = (zero_median + one_median) / 2;
    int one_is_slower = one_median > zero_median;

    if (one_is_slower && zero_p90 < one_p10) {
        threshold = (zero_p90 + one_p10) / 2;
    }

    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[RISCV_PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            uint8_t attempt_byte = recover_secret_byte(secret[i], threshold, one_is_slower);
            aggregate_scores[attempt_byte]++;
        }

        struct riscv_byte_recovery final = riscv_rank_byte_scores(aggregate_scores);
        recovered[i] = riscv_printable_byte(final.best);
        final_correct += final.best == secret[i];

        printf("recover[%02zu]: target='%c' recovered='%c' current=\"%s\"\n",
               i,
               riscv_printable_byte(secret[i]),
               riscv_printable_byte(final.best),
               recovered);
    }

    double success_rate = riscv_percent(final_correct, secret_len);
    printf("recovered: \"%s\"\n", recovered);

    free(quiet_buffer);
    free(victim_buffer);
    free(prime_buffer);
    return success_rate >= 90.0 ? 0 : 1;
}
