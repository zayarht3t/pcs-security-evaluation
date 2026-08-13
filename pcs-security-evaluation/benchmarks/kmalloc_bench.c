// SPDX-License-Identifier: GPL-2.0
/*
 * kmalloc_bench - out-of-tree SLUB allocation/free microbenchmark.
 *
 * The module starts worker kthreads, optionally warms up their allocation
 * paths, then times repeated batched kmalloc()/kfree() cycles.
 */

#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/atomic.h>
#include <linux/completion.h>
#include <linux/cpumask.h>
#include <linux/gfp.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/time64.h>
#include <linux/types.h>
#include <linux/vmalloc.h>
#include <linux/wait.h>

#define KMALLOC_BENCH_MAX_THREADS 1024U
#define KMALLOC_BENCH_MAX_SIZE    (1024U * 1024U)

static unsigned int object_size = 256;
static unsigned int objects = 4096;
static unsigned int loops = 10000;
static unsigned int threads;
static unsigned int warmup_loops = 100;
static unsigned int resched_interval = 256;
static bool bind = true;
static bool touch;
static bool verbose;

module_param_named(size, object_size, uint, 0444);
MODULE_PARM_DESC(size, "kmalloc object size in bytes");
module_param(objects, uint, 0444);
MODULE_PARM_DESC(objects, "objects allocated per batch");
module_param(loops, uint, 0444);
MODULE_PARM_DESC(loops, "timed allocation/free batch loops");
module_param(threads, uint, 0444);
MODULE_PARM_DESC(threads, "worker threads; 0 means one per online CPU");
module_param(warmup_loops, uint, 0444);
MODULE_PARM_DESC(warmup_loops, "untimed warmup allocation/free batch loops");
module_param(resched_interval, uint, 0444);
MODULE_PARM_DESC(resched_interval, "call cond_resched() every N loops; 0 disables");
module_param(bind, bool, 0444);
MODULE_PARM_DESC(bind, "bind workers round-robin to online CPUs");
module_param(touch, bool, 0444);
MODULE_PARM_DESC(touch, "write first and last byte of each allocated object");
module_param(verbose, bool, 0444);
MODULE_PARM_DESC(verbose, "print per-worker result lines");

struct kmalloc_bench_worker {
	struct task_struct *task;
	struct completion done;
	unsigned int id;
	int cpu;
	int setup_error;
	u64 elapsed_ns;
	u64 pairs;
	u64 alloc_failures;
};

static struct kmalloc_bench_worker *workers;
static unsigned int worker_count;
static atomic_t ready_count;
static DECLARE_WAIT_QUEUE_HEAD(ready_wq);
static DECLARE_COMPLETION(start_gate);
static bool abort_bench;

static int kmalloc_bench_pick_cpu(unsigned int worker_id)
{
	unsigned int target;
	unsigned int seen = 0;
	int cpu;

	if (!num_online_cpus())
		return 0;

	target = worker_id % num_online_cpus();
	for_each_online_cpu(cpu) {
		if (seen == target)
			return cpu;
		seen++;
	}

	return 0;
}

static void kmalloc_bench_touch(void *ptr, unsigned int worker_id)
{
	u8 *bytes = ptr;

	if (!touch || !ptr)
		return;

	bytes[0] = (u8)worker_id;
	if (object_size > 1)
		bytes[object_size - 1] = (u8)(worker_id ^ 0xa5);
}

static void kmalloc_bench_run_cycles(struct kmalloc_bench_worker *worker,
				     void **ptrs, unsigned int nr_loops,
				     bool count_failures)
{
	unsigned int loop;
	unsigned int i;

	for (loop = 0; loop < nr_loops; loop++) {
		for (i = 0; i < objects; i++) {
			ptrs[i] = kmalloc(object_size, GFP_KERNEL);
			if (likely(ptrs[i])) {
				kmalloc_bench_touch(ptrs[i], worker->id);
			} else if (count_failures) {
				worker->alloc_failures++;
			}
		}

		for (i = 0; i < objects; i++) {
			kfree(ptrs[i]);
			ptrs[i] = NULL;
		}

		if (resched_interval &&
		    (loop + 1) % resched_interval == 0)
			cond_resched();
	}

	if (count_failures)
		worker->pairs += (u64)nr_loops * objects;
}

static int kmalloc_bench_thread(void *arg)
{
	struct kmalloc_bench_worker *worker = arg;
	u64 start_ns;
	u64 end_ns;
	void **ptrs;

	ptrs = kvcalloc(objects, sizeof(*ptrs), GFP_KERNEL);
	if (!ptrs)
		worker->setup_error = -ENOMEM;

	if (ptrs && warmup_loops)
		kmalloc_bench_run_cycles(worker, ptrs, warmup_loops, false);

	atomic_inc(&ready_count);
	wake_up(&ready_wq);
	wait_for_completion(&start_gate);

	if (!worker->setup_error && !READ_ONCE(abort_bench)) {
		start_ns = ktime_get_ns();
		kmalloc_bench_run_cycles(worker, ptrs, loops, true);
		end_ns = ktime_get_ns();
		worker->elapsed_ns = end_ns - start_ns;
	}

	kvfree(ptrs);
	complete(&worker->done);
	return 0;
}

static int kmalloc_bench_validate(unsigned int *target_threads)
{
	if (!object_size || object_size > KMALLOC_BENCH_MAX_SIZE) {
		pr_err("invalid size=%u, expected 1..%u\n",
		       object_size, KMALLOC_BENCH_MAX_SIZE);
		return -EINVAL;
	}

	if (!objects || !loops) {
		pr_err("objects and loops must be non-zero\n");
		return -EINVAL;
	}

	*target_threads = threads ? threads : num_online_cpus();
	if (!*target_threads)
		*target_threads = 1;

	if (*target_threads > KMALLOC_BENCH_MAX_THREADS) {
		pr_err("threads=%u exceeds max=%u\n",
		       *target_threads, KMALLOC_BENCH_MAX_THREADS);
		return -EINVAL;
	}

	return 0;
}

static void kmalloc_bench_report(u64 wall_ns)
{
	u64 total_pairs = 0;
	u64 total_failures = 0;
	u64 sum_worker_ns = 0;
	u64 max_worker_ns = 0;
	u64 pairs_per_sec = 0;
	u64 ns_per_pair_wall_x100 = 0;
	u64 ns_per_pair_worker_x100 = 0;
	unsigned int setup_errors = 0;
	unsigned int i;

	for (i = 0; i < worker_count; i++) {
		struct kmalloc_bench_worker *worker = &workers[i];

		total_pairs += worker->pairs;
		total_failures += worker->alloc_failures;
		sum_worker_ns += worker->elapsed_ns;
		max_worker_ns = max(max_worker_ns, worker->elapsed_ns);
		if (worker->setup_error)
			setup_errors++;

		if (verbose)
			pr_info("worker id=%u cpu=%d elapsed_ns=%llu pairs=%llu alloc_failures=%llu setup_error=%d\n",
				worker->id, worker->cpu,
				(unsigned long long)worker->elapsed_ns,
				(unsigned long long)worker->pairs,
				(unsigned long long)worker->alloc_failures,
				worker->setup_error);
	}

	if (total_pairs && wall_ns) {
		ns_per_pair_wall_x100 =
			div64_u64(wall_ns * 100ULL, total_pairs);
		pairs_per_sec =
			div64_u64(total_pairs * NSEC_PER_SEC, wall_ns);
	}

	if (total_pairs && sum_worker_ns)
		ns_per_pair_worker_x100 =
			div64_u64(sum_worker_ns * 100ULL, total_pairs);

	pr_info("result size=%u objects=%u loops=%u threads=%u warmup_loops=%u bind=%d touch=%d resched_interval=%u total_pairs=%llu wall_ns=%llu sum_worker_ns=%llu max_worker_ns=%llu ns_per_pair_wall_x100=%llu ns_per_pair_worker_x100=%llu pairs_per_sec=%llu alloc_failures=%llu setup_errors=%u\n",
		object_size, objects, loops, worker_count, warmup_loops,
		bind, touch, resched_interval,
		(unsigned long long)total_pairs,
		(unsigned long long)wall_ns,
		(unsigned long long)sum_worker_ns,
		(unsigned long long)max_worker_ns,
		(unsigned long long)ns_per_pair_wall_x100,
		(unsigned long long)ns_per_pair_worker_x100,
		(unsigned long long)pairs_per_sec,
		(unsigned long long)total_failures,
		setup_errors);
}

static int __init kmalloc_bench_init(void)
{
	unsigned int target_threads;
	u64 start_wall_ns;
	u64 end_wall_ns;
	unsigned int i;
	int ret;

	ret = kmalloc_bench_validate(&target_threads);
	if (ret)
		return ret;

	workers = kvcalloc(target_threads, sizeof(*workers), GFP_KERNEL);
	if (!workers)
		return -ENOMEM;

	worker_count = target_threads;
	abort_bench = false;
	atomic_set(&ready_count, 0);
	reinit_completion(&start_gate);

	pr_info("start size=%u objects=%u loops=%u threads=%u warmup_loops=%u bind=%d touch=%d resched_interval=%u\n",
		object_size, objects, loops, worker_count, warmup_loops,
		bind, touch, resched_interval);

	for (i = 0; i < worker_count; i++) {
		struct kmalloc_bench_worker *worker = &workers[i];

		worker->id = i;
		worker->cpu = bind ? kmalloc_bench_pick_cpu(i) : -1;
		init_completion(&worker->done);

		worker->task = kthread_create(kmalloc_bench_thread, worker,
					      "kmalloc_bench/%u", i);
		if (IS_ERR(worker->task)) {
			ret = PTR_ERR(worker->task);
			worker_count = i;
			pr_err("failed to create worker %u: %d\n", i, ret);
			WRITE_ONCE(abort_bench, true);
			wait_event(ready_wq,
				   atomic_read(&ready_count) >= worker_count);
			complete_all(&start_gate);
			while (i--)
				wait_for_completion(&workers[i].done);
			goto out_release_workers;
		}

		if (bind)
			kthread_bind(worker->task, worker->cpu);

		wake_up_process(worker->task);
	}

	wait_event(ready_wq, atomic_read(&ready_count) >= worker_count);

	start_wall_ns = ktime_get_ns();
	complete_all(&start_gate);

	for (i = 0; i < worker_count; i++)
		wait_for_completion(&workers[i].done);

	end_wall_ns = ktime_get_ns();
	kmalloc_bench_report(end_wall_ns - start_wall_ns);

out_release_workers:
	kvfree(workers);
	workers = NULL;
	worker_count = 0;
	return ret;
}

static void __exit kmalloc_bench_exit(void)
{
	pr_info("unloaded\n");
}

module_init(kmalloc_bench_init);
module_exit(kmalloc_bench_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Paper artifact");
MODULE_DESCRIPTION("Batched kmalloc/kfree microbenchmark for SLUB allocation testing");
