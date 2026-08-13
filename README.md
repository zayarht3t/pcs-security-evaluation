# PCS Security Evaluation: Metadata Placement Risks in the Linux SLUB Allocator

This repository contains the source code, kernel patches, and evaluation scripts supporting the research paper: **"Analyzing and Mitigating Per-CPU Sheaf Metadata Placement Risks in the Linux SLUB Allocator"**.

The paper analyzes the security implications of the Per-CPU Sheaves (PCS) mechanism in the Linux kernel SLUB allocator. It demonstrates how dynamically allocated PCS metadata (`struct slab_sheaf`) can overlap with vulnerable objects (e.g., Use-After-Free), and evaluates two placement defenses: a **Dedicated Cache** and a **Static Per-CPU Pool**.

## Repository Structure

The repository is organized into three main directories:

### 1. `slub_patches/`
Contains the modified kernel source files for the SLUB allocator based on Linux kernel `v7.0-rc3` (commit `1f318b96cc84d7c2ab792fcc0bfd42a7ca890681`).
* `slub_original.c`: The baseline SLUB implementation with PCS enabled.
* `slub_dedicated.c`: The implementation of the **Dedicated Cache** defense.
* `slub_static_pool.c`: The implementation of the **Static Per-CPU Pool** defense.

### 2. `benchmarks/`
Contains the workloads and scripts used for the macro-level and micro-level performance evaluations.
* `hackbench`: The scheduler and IPC stress workload binary.
* `performance_test_perf_hackbench.sh`: Automation script to run `hackbench` with `perf stat` across 30 iterations.
* `kmalloc_bench.c` & `kmalloc_bench.sh`: The allocation-intensive microbenchmark used to measure fast-path latency under heavy concurrency.

### 3. `instrumentation/`
Contains the custom `kretprobes` kernel modules used to trace PCS fast paths and measure micro-level execution latencies.
* `pcs_probe_test.c`: The source code for the kretprobes instrumentation module.
* `*-clean.ko` & `*-dirty.ko`: Compiled kernel objects for the probes and microbenchmarks to easily load into the QEMU environment.

## Reproducibility 

To reproduce the experiments described in the paper:
1. Compile the Linux kernel (`v7.0-rc3`) substituting `mm/slub.c` with the respective patch from the `slub_patches/` directory.
2. Boot the compiled kernel using QEMU (recommended: 4 vCPUs, 4GB RAM).
3. Load the instrumentation modules from `instrumentation/` using `insmod`.
4. Execute the performance tests in `benchmarks/` and observe the `dmesg` output and `perf` metrics.

## Responsible Disclosure

The findings regarding the PCS metadata placement risks and the evaluated mitigations have been responsibly disclosed to the PCS patch author and the Linux kernel memory management security team.
# pcs-security-evaluation
