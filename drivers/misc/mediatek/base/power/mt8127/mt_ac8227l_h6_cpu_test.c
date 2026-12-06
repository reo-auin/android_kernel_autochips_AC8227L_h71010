/* AC8227L H6: short, explicit CPU execution probe; never onlines a CPU. */
#include <linux/capability.h>
#include <linux/cpu.h>
#include <linux/init.h>
#include <linux/jiffies.h>
#include <linux/kernel.h>
#include <linux/mutex.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/smp.h>
#include <linux/uaccess.h>
#include <linux/workqueue.h>

#define H6_WORK_ITERS 16384

struct h6_cpu_work {
	unsigned int requested_cpu;
	unsigned int actual_cpu;
	u32 checksum;
	unsigned int iterations;
};

static DEFINE_MUTEX(h6_cpu_test_lock);
static char h6_last_result[160] = "not-run; write an online CPU number to request one bounded work probe";
static unsigned long h6_last_run_jiffies;

static long h6_cpu_work_fn(void *arg)
{
	struct h6_cpu_work *work = arg;
	volatile u32 value = 0x8227;
	unsigned int i;

	work->actual_cpu = smp_processor_id();
	for (i = 0; i < H6_WORK_ITERS; i++)
		value = value * 1664525U + 1013904223U + i;
	work->checksum = value;
	work->iterations = H6_WORK_ITERS;
	return work->actual_cpu == work->requested_cpu ? 0 : -EXDEV;
}

static int h6_cpu_test_show(struct seq_file *m, void *v)
{
	mutex_lock(&h6_cpu_test_lock);
	seq_printf(m, "contract=one fixed %u-iteration work_on_cpu probe; no cpu-up/offline; no frequency/voltage writes\n", H6_WORK_ITERS);
	seq_printf(m, "possible=%*pbl online=%*pbl last=%s\n", cpumask_pr_args(cpu_possible_mask), cpumask_pr_args(cpu_online_mask), h6_last_result);
	mutex_unlock(&h6_cpu_test_lock);
	return 0;
}

static int h6_cpu_test_open(struct inode *inode, struct file *file)
{
	return single_open(file, h6_cpu_test_show, NULL);
}

static ssize_t h6_cpu_test_write(struct file *file, const char __user *buffer,
				 size_t count, loff_t *pos)
{
	struct h6_cpu_work work = { .requested_cpu = NR_CPUS };
	unsigned int cpu;
	long ret;

	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	if (!count || count > 16)
		return -EINVAL;
	ret = kstrtouint_from_user(buffer, count, 0, &cpu);
	if (ret)
		return ret;
	if (cpu == 0 || cpu >= nr_cpu_ids || !cpu_possible(cpu))
		return -EINVAL;

	mutex_lock(&h6_cpu_test_lock);
	get_online_cpus();
	if (!cpu_online(cpu)) {
		ret = -ENODEV;
		snprintf(h6_last_result, sizeof(h6_last_result), "cpu=%u offline; probe not run", cpu);
	} else if (h6_last_run_jiffies &&
		   time_before(jiffies, h6_last_run_jiffies + msecs_to_jiffies(10000))) {
		ret = -EAGAIN;
		snprintf(h6_last_result, sizeof(h6_last_result), "rate-limited; wait ten seconds between probes");
	} else {
		h6_last_run_jiffies = jiffies;
		work.requested_cpu = cpu;
		ret = work_on_cpu(cpu, h6_cpu_work_fn, &work);
		snprintf(h6_last_result, sizeof(h6_last_result),
			 "requested=%u actual=%u iterations=%u checksum=%08x result=%ld",
			 work.requested_cpu, work.actual_cpu, work.iterations,
			 work.checksum, ret);
		pr_info("H6 CPU work requested=%u actual=%u iterations=%u checksum=%08x result=%ld\n",
			work.requested_cpu, work.actual_cpu, work.iterations,
			work.checksum, ret);
	}
	put_online_cpus();
	mutex_unlock(&h6_cpu_test_lock);
	return ret ? ret : count;
}

static const struct file_operations h6_cpu_test_fops = {
	.owner = THIS_MODULE,
	.open = h6_cpu_test_open,
	.read = seq_read,
	.write = h6_cpu_test_write,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init h6_cpu_test_init(void)
{
	if (!proc_create("ac8227l_h6_cpu_test", 0600, NULL, &h6_cpu_test_fops)) {
		pr_err("H6 CPU work diagnostic proc creation failed\n");
		return -ENOMEM;
	}
	pr_info("H6 CPU work diagnostic ready; no CPU hotplug is initiated\n");
	return 0;
}
late_initcall(h6_cpu_test_init);
