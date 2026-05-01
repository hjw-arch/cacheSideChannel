#include "cache_utils.h"

enum {
    ROUNDS_PER_BYTE = 700,
    DEFAULT_ATTEMPTS = 25,
    CANDIDATES_PER_ROUND = 16
};

static uint8_t *probe_array;
static const uint8_t secret[] = "Flush+Flush OK";

__attribute__((noinline)) static void victim_access(uint8_t secret_byte) {
    volatile uint8_t *addr = &probe_array[secret_byte * PROBE_STRIDE];
    cache_sink ^= *addr;
}

static struct byte_recovery recover_byte(uint8_t secret_byte, const struct flush_calibration *cal) {
    int slow_scores[PROBE_VALUES] = {0};
    int fast_scores[PROBE_VALUES] = {0};

    for (int round = 0; round < ROUNDS_PER_BYTE; round++) {
        flush_probe_array(probe_array);
        victim_access(secret_byte);

        uint64_t ticks_by_candidate[PROBE_VALUES];
        int selected_slow[PROBE_VALUES] = {0};
        int selected_fast[PROBE_VALUES] = {0};

        for (int i = 0; i < PROBE_VALUES; i++) {
            int candidate = mix_index(i);
            uint64_t ticks = time_clflush(&probe_array[candidate * PROBE_STRIDE]);
            ticks_by_candidate[candidate] = ticks;
        }

        for (int pick = 0; pick < CANDIDATES_PER_ROUND; pick++) {
            uint64_t slowest_ticks = 0;
            uint64_t fastest_ticks = UINT64_MAX;
            int slowest_candidate = 0;
            int fastest_candidate = 0;

            for (int candidate = 0; candidate < PROBE_VALUES; candidate++) {
                uint64_t ticks = ticks_by_candidate[candidate];
                if (!selected_slow[candidate] && ticks > slowest_ticks) {
                    slowest_ticks = ticks;
                    slowest_candidate = candidate;
                }
                if (!selected_fast[candidate] && ticks < fastest_ticks) {
                    fastest_ticks = ticks;
                    fastest_candidate = candidate;
                }
            }
            selected_slow[slowest_candidate] = 1;
            selected_fast[fastest_candidate] = 1;
            slow_scores[slowest_candidate]++;
            fast_scores[fastest_candidate]++;
        }
    }

    struct byte_recovery slow = rank_byte_scores(slow_scores);
    struct byte_recovery fast = rank_byte_scores(fast_scores);
    int slow_margin = slow.best_score - slow.second_score;
    int fast_margin = fast.best_score - fast.second_score;

    if (slow_margin == fast_margin) {
        return cal->cached_is_slow ? slow : fast;
    }
    return slow_margin > fast_margin ? slow : fast;
}

int main(int argc, char **argv) {
    int attempts = parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)pin_to_cpu0();
    probe_array = alloc_probe_array();

    struct flush_calibration cal = calibrate_flush_timing();
    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            struct byte_recovery result = recover_byte(secret[i], &cal);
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
