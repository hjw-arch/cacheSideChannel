#include "riscv_cache_utils.h"

enum {
    EVICT_SIZE = 64 * 1024 * 1024,
    ROUNDS_PER_BYTE = 75,
    DEFAULT_ATTEMPTS = 7
};

static uint8_t *probe_array;
static uint8_t *eviction_buffer;
static const uint8_t secret[] = "RV Evict+Reload OK";

__attribute__((noinline)) static void evict_cache(void) {
    for (size_t i = 0; i < EVICT_SIZE; i += RISCV_CACHE_LINE_SIZE) {
        riscv_cache_sink ^= eviction_buffer[i];
    }
    riscv_serialize_cpu();
}

__attribute__((noinline)) static void victim_access(uint8_t secret_byte) {
    volatile uint8_t *addr = &probe_array[secret_byte * RISCV_PROBE_STRIDE];
    riscv_cache_sink ^= *addr;
}

static struct riscv_byte_recovery recover_byte(uint8_t secret_byte) {
    int scores[RISCV_PROBE_VALUES] = {0};

    for (int round = 0; round < ROUNDS_PER_BYTE; round++) {
        evict_cache();
        victim_access(secret_byte);

        uint64_t best_ticks = UINT64_MAX;
        int fastest_candidate = 0;
        for (int i = 0; i < RISCV_PROBE_VALUES; i++) {
            int candidate = (riscv_mix_index(i) + (round * 31)) & 255;
            uint64_t ticks = riscv_time_load(&probe_array[candidate * RISCV_PROBE_STRIDE]);
            if (ticks < best_ticks) {
                best_ticks = ticks;
                fastest_candidate = candidate;
            }
        }
        scores[fastest_candidate]++;
    }

    return riscv_rank_byte_scores(scores);
}

int main(int argc, char **argv) {
    int attempts = riscv_parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)riscv_pin_to_cpu0();

    if (!riscv_probe_cycle_counter()) {
        fprintf(stderr, "riscv_evict_reload requires user-mode access to the cycle CSR.\n");
        return 2;
    }

    probe_array = riscv_alloc_probe_array();
    eviction_buffer = riscv_alloc_aligned_buffer(RISCV_CACHE_LINE_SIZE, EVICT_SIZE);

    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[RISCV_PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            struct riscv_byte_recovery result = recover_byte(secret[i]);
            aggregate_scores[result.best]++;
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

    free(eviction_buffer);
    free(probe_array);
    return success_rate >= 90.0 ? 0 : 1;
}
