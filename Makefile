CC ?= gcc
CFLAGS ?= -O2 -Wall -Wextra -std=c11 -march=native
ARM_CC ?= $(CC)
ARM_CFLAGS ?= -O2 -Wall -Wextra -std=c11
RISCV_CC ?= $(CC)
RISCV_CFLAGS ?= -O2 -Wall -Wextra -std=c11

TARGETS := flush_reload flush_flush prime_probe evict_reload
ARM_TARGETS := arm_flush_reload arm_flush_flush arm_prime_probe arm_evict_reload
RISCV_TARGETS := riscv_flush_reload riscv_flush_flush riscv_prime_probe riscv_evict_reload

.PHONY: all check arm arm-check riscv riscv-check clean

all: $(TARGETS)

arm: $(ARM_TARGETS)

riscv: $(RISCV_TARGETS)

check: all
	@./flush_reload
	@./flush_flush
	@./prime_probe
	@./evict_reload

arm-check: arm
	@./arm_flush_reload
	@./arm_flush_flush
	@./arm_prime_probe
	@./arm_evict_reload

riscv-check: riscv
	@./riscv_flush_reload
	@./riscv_flush_flush
	@./riscv_prime_probe
	@./riscv_evict_reload

flush_reload: src/flush_reload.c src/cache_utils.h
	$(CC) $(CFLAGS) -o $@ src/flush_reload.c

flush_flush: src/flush_flush.c src/cache_utils.h
	$(CC) $(CFLAGS) -o $@ src/flush_flush.c

prime_probe: src/prime_probe.c src/cache_utils.h
	$(CC) $(CFLAGS) -o $@ src/prime_probe.c

evict_reload: src/evict_reload.c src/cache_utils.h
	$(CC) $(CFLAGS) -o $@ src/evict_reload.c

arm_flush_reload: src_arm/arm_flush_reload.c src_arm/arm_cache_utils.h
	$(ARM_CC) $(ARM_CFLAGS) -o $@ src_arm/arm_flush_reload.c

arm_flush_flush: src_arm/arm_flush_flush.c src_arm/arm_cache_utils.h
	$(ARM_CC) $(ARM_CFLAGS) -o $@ src_arm/arm_flush_flush.c

arm_prime_probe: src_arm/arm_prime_probe.c src_arm/arm_cache_utils.h
	$(ARM_CC) $(ARM_CFLAGS) -o $@ src_arm/arm_prime_probe.c

arm_evict_reload: src_arm/arm_evict_reload.c src_arm/arm_cache_utils.h
	$(ARM_CC) $(ARM_CFLAGS) -o $@ src_arm/arm_evict_reload.c

riscv_flush_reload: src_riscv/riscv_flush_reload.c src_riscv/riscv_cache_utils.h
	$(RISCV_CC) $(RISCV_CFLAGS) -o $@ src_riscv/riscv_flush_reload.c

riscv_flush_flush: src_riscv/riscv_flush_flush.c src_riscv/riscv_cache_utils.h
	$(RISCV_CC) $(RISCV_CFLAGS) -o $@ src_riscv/riscv_flush_flush.c

riscv_prime_probe: src_riscv/riscv_prime_probe.c src_riscv/riscv_cache_utils.h
	$(RISCV_CC) $(RISCV_CFLAGS) -o $@ src_riscv/riscv_prime_probe.c

riscv_evict_reload: src_riscv/riscv_evict_reload.c src_riscv/riscv_cache_utils.h
	$(RISCV_CC) $(RISCV_CFLAGS) -o $@ src_riscv/riscv_evict_reload.c

clean:
	rm -f $(TARGETS) $(ARM_TARGETS) $(RISCV_TARGETS)
