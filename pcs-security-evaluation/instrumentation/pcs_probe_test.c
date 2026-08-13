#include <linux/atomic.h>
#include <linux/init.h>
#include <linux/kernel.h>
#include <linux/kprobes.h>
#include <linux/ktime.h>
#include <linux/module.h>

MODULE_LICENSE("GPL");
MODULE_AUTHOR("Zay Yar Htet");
MODULE_DESCRIPTION("Kretprobe latency sampler for PCS sheaf functions");

struct pcs_probe_data {
	u64 entry_ns;
};

struct pcs_probe_stat {
	atomic64_t calls;
	atomic64_t total_ns;
	atomic64_t max_ns;
};

struct pcs_probe {
	const char *name;
	struct kretprobe rp;
	struct pcs_probe_stat stat;
	bool registered;
};

static int maxactive = 128;
module_param(maxactive, int, 0444);
MODULE_PARM_DESC(maxactive, "Maximum active kretprobe instances per function");

static struct pcs_probe probes[] = {
	/* Sheaf container allocation. */
	{ .name = "__alloc_empty_sheaf" },

	/* Public or visible PCS allocation/refill paths. */
	{ .name = "kmem_cache_alloc_from_sheaf_noprof" },
	{ .name = "kmem_cache_refill_sheaf" },
	{ .name = "kmem_cache_prefill_sheaf" },
	{ .name = "kmem_cache_return_sheaf" },

	/* Internal replacement and flushing paths. */
	{ .name = "__pcs_replace_empty_main" },
	{ .name = "__pcs_replace_full_main" },
	{ .name = "__sheaf_flush_main_batch" },

	/* Barn exchange paths. */
	{ .name = "barn_get_empty_sheaf" },
	{ .name = "barn_put_empty_sheaf" },
	{ .name = "barn_put_full_sheaf" },
	{ .name = "barn_replace_empty_sheaf" },
	{ .name = "barn_replace_full_sheaf.part.0" },
};

static void pcs_update_max(atomic64_t *maxp, u64 value)
{
	s64 old;

	do {
		old = atomic64_read(maxp);
		if (value <= old)
			return;
	} while (atomic64_cmpxchg(maxp, old, value) != old);
}

static int pcs_entry_handler(struct kretprobe_instance *ri,
			     struct pt_regs *regs)
{
	struct pcs_probe_data *data = (struct pcs_probe_data *)ri->data;

	data->entry_ns = ktime_get_ns();
	return 0;
}

static int pcs_ret_handler(struct kretprobe_instance *ri,
			   struct pt_regs *regs)
{
	struct pcs_probe *probe = container_of(get_kretprobe(ri), struct pcs_probe, rp);
	struct pcs_probe_data *data = (struct pcs_probe_data *)ri->data;
	u64 delta_ns = ktime_get_ns() - data->entry_ns;

	atomic64_inc(&probe->stat.calls);
	atomic64_add(delta_ns, &probe->stat.total_ns);
	pcs_update_max(&probe->stat.max_ns, delta_ns);

	return 0;
}

static void pcs_print_stats(struct pcs_probe *probe)
{
	s64 calls = atomic64_read(&probe->stat.calls);
	s64 total_ns = atomic64_read(&probe->stat.total_ns);
	s64 max_ns = atomic64_read(&probe->stat.max_ns);
	u64 avg_ns = calls > 0 ? div64_s64(total_ns, calls) : 0;

	pr_info("PCS_PROBE func=%s calls=%lld avg_ns=%llu max_ns=%lld missed=%d\n",
		probe->name, calls, avg_ns, max_ns, probe->rp.nmissed);
}

static int __init pcs_probe_init(void)
{
	int i;
	int ret;
	int registered = 0;

	for (i = 0; i < ARRAY_SIZE(probes); i++) {
		struct pcs_probe *probe = &probes[i];

		atomic64_set(&probe->stat.calls, 0);
		atomic64_set(&probe->stat.total_ns, 0);
		atomic64_set(&probe->stat.max_ns, 0);

		probe->rp.kp.symbol_name = probe->name;
		probe->rp.handler = pcs_ret_handler;
		probe->rp.entry_handler = pcs_entry_handler;
		probe->rp.data_size = sizeof(struct pcs_probe_data);
		probe->rp.maxactive = maxactive;

		ret = register_kretprobe(&probe->rp);
		if (ret < 0) {
			pr_warn("PCS_PROBE failed func=%s ret=%d\n",
				probe->name, ret);
			continue;
		}

		probe->registered = true;
		registered++;
		pr_info("PCS_PROBE registered func=%s\n", probe->name);
	}

	if (!registered)
		return -ENOENT;

	return 0;
}

static void __exit pcs_probe_exit(void)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(probes); i++) {
		struct pcs_probe *probe = &probes[i];

		if (!probe->registered)
			continue;

		unregister_kretprobe(&probe->rp);
		pcs_print_stats(probe);
	}
}

module_init(pcs_probe_init);
module_exit(pcs_probe_exit);
