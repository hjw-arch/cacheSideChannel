#include "arm_cache_utils.h"

enum {
    ROUNDS_PER_BYTE = 350,
    DEFAULT_ATTEMPTS = 10
};

static uint8_t *probe_array;
static const uint8_t secret[] = "ARM Flush+Reload OK";

__attribute__((noinline)) static void victim_access(uint8_t secret_byte) {
    volatile uint8_t *addr = &probe_array[secret_byte * ARM_PROBE_STRIDE];
    arm_cache_sink ^= *addr;
}

static struct arm_byte_recovery recover_byte(uint8_t secret_byte, uint64_t threshold) {
    int scores[ARM_PROBE_VALUES] = {0};

    for (int round = 0; round < ROUNDS_PER_BYTE; round++) {
        arm_flush_probe_array(probe_array);
        victim_access(secret_byte);

        for (int i = 0; i < ARM_PROBE_VALUES; i++) {
            int candidate = arm_mix_index(i);
            uint64_t ticks = arm_time_load(&probe_array[candidate * ARM_PROBE_STRIDE]);
            if (ticks <= threshold) {
                scores[candidate]++;
            }
        }
    }

    return arm_rank_byte_scores(scores);
}

int main(int argc, char **argv) {
    int attempts = arm_parse_attempts(argc, argv, DEFAULT_ATTEMPTS);
    (void)arm_pin_to_cpu0();

    if (!arm_probe_flush_instruction()) {
        fprintf(stderr, "arm_flush_reload requires EL0 access to 'dc civac'; try arm_prime_probe or arm_evict_reload on this platform.\n");
        return 2;
    }

    probe_array = arm_alloc_probe_array();
    struct arm_load_calibration cal = arm_calibrate_load_timing();
    size_t secret_len = sizeof(secret) - 1;
    size_t final_correct = 0;
    char recovered[sizeof(secret)] = {0};
    memset(recovered, '?', secret_len);

    printf("target: \"%s\"\n", (const char *)secret);
    for (size_t i = 0; i < secret_len; i++) {
        int aggregate_scores[ARM_PROBE_VALUES] = {0};

        for (int attempt = 1; attempt <= attempts; attempt++) {
            struct arm_byte_recovery result = recover_byte(secret[i], cal.threshold);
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

    free(probe_array);
    return success_rate >= 90.0 ? 0 : 1;
}
