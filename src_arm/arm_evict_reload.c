#include "arm_cache_utils.h"

enum {
    EVICT_SIZE = 64 * 1024 * 1024,
    ROUNDS_PER_BYTE = 75,
    DEFAULT_ATTEMPTS = 7
};

static uint8_t *probe_array;
static uint8_t *eviction_buffer;
static const uint8_t secret[] = "ARM Evict+Reload OK";

__attribute__((noinline)) static void evict_cache(void) {
    for (size_t i = 0; i < EVICT_SIZE; i += ARM_CACHE_LINE_SIZE) {
        arm_cache_sink ^= eviction_buffer[i];
    }
    arm_serialize_cpu();
}

__attribute__((noinline)) static void victim_access(uint8_t secret_byte) {
    volatile uint8_t *addr = &probe_array[secret_byte * ARM_PROBE_STRIDE];
    arm_cache_sink ^= *addr;
}

static struct arm_byte_recovery recover_byte(uint8_t secret_byte) {
    int scores[ARM_PROBE_VALUES] = {0};

    for (int round = 0; round < ROUNDS_PER_BYTE; round++) {
        evict_cache();
        victim_access(secret_byte);

        uint64_t best_ticks = UINT64_MAX;
        int fastest_candidate = 0;
        for (int i = 0; i < ARM_PROBE_VALUES; i++) {
            int candidate = (arm_mix_index(i) + (round * 31)) & 255;
            uint64_t ticks = arm_time_load(&probe_array[candidate * ARM_PROBE_STRIDE]);
            if (ticks < best_ticks) {
                best_ticks = ticks;
                fastest_candidate = candidate;
            }
        }
        scores[fastest_candidate]++;
    }

    return arm_rank_byte_scores(scores);
}

int main(int argc, char **argv) {
    int attempts = arm_parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)arm_pin_to_cpu0();
    probe_array = arm_alloc_probe_array();
    eviction_buffer = arm_alloc_aligned_buffer(ARM_CACHE_LINE_SIZE, EVICT_SIZE);

    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[ARM_PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            struct arm_byte_recovery result = recover_byte(secret[i]);
            aggregate_scores[result.best]++;
        }

        struct arm_byte_recovery final = arm_rank_byte_scores(aggregate_scores);
        recovered[i] = arm_printable_byte(final.best);
        final_correct += final.best == secret[i];

        printf("recover[%02zu]: target='%c' recovered='%c' current=\"%s\"\n",
               i,
               arm_printable_byte(secret[i]),
               arm_printable_byte(final.best),
               recovered);
    }

    double success_rate = arm_percent(final_correct, secret_len);
    printf("recovered: \"%s\"\n", recovered);

    free(eviction_buffer);
    free(probe_array);
    return success_rate >= 90.0 ? 0 : 1;
}
