#include "cache_utils.h"

enum {
    ROUNDS_PER_BYTE = 250,
    DEFAULT_ATTEMPTS = 10
};

static uint8_t *probe_array;
static const uint8_t secret[] = "Flush+Reload OK";

__attribute__((noinline)) static void victim_access(uint8_t secret_byte) {
    volatile uint8_t *addr = &probe_array[secret_byte * PROBE_STRIDE];
    cache_sink ^= *addr;
}

static struct byte_recovery recover_byte(uint8_t secret_byte, uint64_t threshold) {
    int scores[PROBE_VALUES] = {0};

    for (int round = 0; round < ROUNDS_PER_BYTE; round++) {
        flush_probe_array(probe_array);
        victim_access(secret_byte);

        for (int i = 0; i < PROBE_VALUES; i++) {
            int candidate = mix_index(i);
            uint64_t ticks = time_load(&probe_array[candidate * PROBE_STRIDE]);
            if (ticks <= threshold) {
                scores[candidate]++;
            }
        }
    }

    return rank_byte_scores(scores);
}

int main(int argc, char **argv) {
    int attempts = parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)pin_to_cpu0();
    probe_array = alloc_probe_array();

    struct load_calibration cal = calibrate_load_timing();
    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            struct byte_recovery result = recover_byte(secret[i], cal.threshold);
            aggregate_scores[result.best]++;
        }

        struct byte_recovery final = rank_byte_scores(aggregate_scores);
        recovered[i] = printable_byte(final.best);
        final_correct += final.best == secret[i];

        printf("recover[%02zu]: target='%c' recovered='%c' current=\"%s\"\n",
               i,
               printable_byte(secret[i]),
               printable_byte(final.best),
               recovered);
    }

    double success_rate = percent(final_correct, secret_len);
    printf("recovered: \"%s\"\n", recovered);

    free(probe_array);
    return success_rate >= 90.0 ? 0 : 1;
}
