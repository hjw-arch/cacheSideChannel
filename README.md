# Cache Side-Channel POC

这个目录放的是本地、受控的缓存侧信道 POC。所有 demo 都只攻击同一个进程里的玩具 victim 函数，用来观察缓存 timing channel 的基本现象，不读取真实进程、内核或系统里的秘密。

当前平台探测结果：

- OS: WSL2 Linux 6.6
- CPU: x86_64 AMD Ryzen 9 7950X
- 可用指令特性：`rdtscp`、`clflush`
- 备注：WSL2/虚拟化环境会带来调度和计时抖动，所以 demo 都会先做 timing 校准，并尽量 pin 到 CPU 0。

## 已实现方法

### Flush+Reload

攻击者先用 `clflush` 把候选 probe line 刷出缓存，victim 根据 secret 访问其中一条 line。攻击者随后 reload 每个候选 line，访问最快的候选通常就是 victim 访问过的 secret index。

特点：

- 信号强，最容易复现。
- 通常需要共享 cache line，且平台允许执行 `clflush`。
- 本 demo：`./flush_reload`，恢复一个本地玩具字符串。

### Flush+Flush

攻击者不读取候选 line，而是直接测量 `clflush` 指令本身的耗时。目标 line 是否在缓存中，会让 `clflush` 的延迟分布出现差异。

特点：

- 仍依赖 `clflush`。
- 不执行 reload load，某些平台上更安静，但也更依赖微架构，噪声可能比 Flush+Reload 大。
- 本 demo：`./flush_flush`，恢复一个本地玩具字符串。

### Prime+Probe

攻击者先访问一个接近 L1D 容量的 buffer 来 prime cache。victim 若按 secret bit 扫另一个 buffer，会挤掉攻击者刚 prime 的数据。攻击者再 probe 自己的 buffer，总耗时上升时说明 victim 在这个窗口里使用了 cache。

特点：

- 不要求共享内存，也不要求 `clflush`。
- 精确 set-level Prime+Probe 需要构造 eviction set，平台相关性更强；本 POC 用粗粒度 capacity channel 展示同一类 prime/probe 思路。
- 使用 pointer-chasing 访问顺序，减少硬件预取器对 timing 差异的干扰。
- 本 demo：`./prime_probe`，按 bit 逐字符恢复一个本地玩具字符串。

### Evict+Reload

攻击者不用 `clflush`，而是扫一个大 eviction buffer，把 probe array 从 cache 中挤出去。victim 访问 secret line 后，攻击者 reload 候选 line。

特点：

- 不依赖 `clflush`。
- 更慢，且比 Flush+Reload 更容易受 LLC 大小、预取器、调度和虚拟化影响；本 demo 每轮给最快候选投票，而不是只靠固定阈值。
- 本 demo：`./evict_reload`，逐字符恢复一个本地玩具字符串。

## 构建和运行

```sh
make
./flush_reload
./flush_flush
./prime_probe
./evict_reload
```

也可以直接跑验收：

```sh
make check
```

每个 demo 默认会重复恢复多次并统计成功率，成功率低于 `90%` 时程序返回非 0，`make check` 会失败。可以用第一个命令行参数指定重复次数，例如：

```sh
./flush_reload 20
./evict_reload 30
```

如果某个 demo 噪声较大，可以在系统负载较低时重跑。`Flush+Reload` 应该最稳定；`Prime+Probe` 和 `Evict+Reload` 在 WSL2 中可能需要多跑几次观察。

## ARM / AArch64 版本

ARM 版本放在 `src_arm/`，目标平台是 AArch64 Linux。它保持和 x86 版本一样的输出格式：先打印完整目标内容，再逐字符展示恢复进度，最后打印完整恢复结果。

在 ARM64 板子上构建：

```sh
make arm
```

逐个运行：

```sh
./arm_flush_reload
./arm_flush_flush
./arm_prime_probe
./arm_evict_reload
```

或统一验收：

```sh
make arm-check
```

如果是在 x86 主机上交叉编译，可以指定交叉编译器：

```sh
make arm ARM_CC=aarch64-linux-gnu-gcc
```

ARM 版本的几个注意点：

- `arm_flush_reload` 和 `arm_flush_flush` 使用 AArch64 的 `dc civac` 作为 flush 原语。有些内核会禁止 EL0 用户态执行该指令，这两个程序会在启动时探测；如果不可用，会报错退出。
- `arm_prime_probe` 和 `arm_evict_reload` 不依赖 `dc civac`，更适合没有用户态 cache maintenance 权限的平台。
- 计时使用 `cntvct_el0`。大多数 AArch64 Linux 允许用户态读取该计时器，但具体分辨率由平台决定。
- 默认 cache line 按 64B 处理。如果你的 ARM 平台不是 64B cache line，可以编译时覆盖：

```sh
make arm ARM_CFLAGS="-O2 -Wall -Wextra -std=c11 -DARM_CACHE_LINE_SIZE=128"
```

## RISC-V / RV64 版本

RISC-V 版本放在 `src_riscv/`，目标平台是 RV64 Linux。它也保持相同输出格式：完整目标、逐字符恢复进度、完整恢复结果。

在 RV64 板子上构建：

```sh
make riscv
```

逐个运行：

```sh
./riscv_flush_reload
./riscv_flush_flush
./riscv_prime_probe
./riscv_evict_reload
```

或统一验收：

```sh
make riscv-check
```

如果是在 x86 主机上交叉编译，可以指定交叉编译器：

```sh
make riscv RISCV_CC=riscv64-linux-gnu-gcc
```

RISC-V 版本的几个注意点：

- 计时使用 `cycle` CSR。大多数 Linux 用户态能读，但有些平台可能通过内核配置或运行环境禁用；程序会启动时探测。
- `riscv_flush_reload` 和 `riscv_flush_flush` 使用 Zicbom 的 `cbo.flush` 作为 flush 原语。有些 RISC-V 核没有 Zicbom，或者内核没有允许用户态使用 cache block operation；这两个程序会启动时探测，不可用就报错退出。
- `riscv_prime_probe` 和 `riscv_evict_reload` 不依赖 `cbo.flush`，更适合通用 RV64 Linux 平台。
- 默认 cache line 按 64B 处理。如果你的平台不是 64B cache line，可以编译时覆盖：

```sh
make riscv RISCV_CFLAGS="-O2 -Wall -Wextra -std=c11 -DRISCV_CACHE_LINE_SIZE=128"
```

## 输出怎么看

每个程序正常运行时会先打印完整目标内容，然后逐字符打印恢复进度，最后打印完整恢复内容：

```text
target: "Flush+Reload OK"
recover[00]: target='F' recovered='F' current="F??????????????"
recover[01]: target='l' recovered='l' current="Fl?????????????"
...
recovered: "Flush+Reload OK"
```

程序内部仍会对每个字符重复恢复并统计成功率，只是不再打印校准、投票和每轮细节。成功率低于 `90%` 时程序返回非 0，`make check` 会失败。

## 文件

- `src/cache_utils.h`：`rdtscp` timing、`clflush`、校准、CPU pinning、probe array 工具。
- `src/flush_reload.c`：Flush+Reload POC。
- `src/flush_flush.c`：Flush+Flush POC。
- `src/prime_probe.c`：L1 Prime+Probe POC。
- `src/evict_reload.c`：Evict+Reload POC。
- `src_arm/`：AArch64 Linux 版本 POC。
- `src_riscv/`：RV64 Linux 版本 POC。
- `Makefile`：构建所有 demo。
