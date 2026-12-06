/*
 * Read-only AC8227L CPU clock snapshot for diagnostic recovery images.
 * This driver deliberately does not register the cpufreq driver or change
 * any clock, PLL, PMIC, or regulator state.
 */

#include <linux/init.h>
#include <linux/err.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/platform_device.h>
#include <linux/proc_fs.h>
#include <linux/regulator/consumer.h>
#include <linux/seq_file.h>
#include <linux/slab.h>

#include <mt-plat/mt_devinfo.h>

struct ac8227l_clock_snapshot {
	void __iomem *infracfg;
	void __iomem *apmixedsys;
	struct regulator *vproc;
	int vproc_get_error;
};

static struct proc_dir_entry *ac8227l_clock_snapshot_proc;

static int ac8227l_clock_snapshot_show(struct seq_file *m, void *unused)
{
	struct ac8227l_clock_snapshot *snapshot = m->private;
	int voltage = -ENODEV;
	int enabled = -ENODEV;
	u32 muxsel = readl(snapshot->infracfg + 0x0000);
	u32 divreg = readl(snapshot->infracfg + 0x0008);
	u32 pllcon1 = readl(snapshot->apmixedsys + 0x0204);
	u32 mux = (muxsel >> 2) & 0x3;
	u32 divcode = divreg & 0x1f;
	u32 postdiv = (pllcon1 >> 24) & 0x7;
	u32 pcw = pllcon1 & 0x1fffff;
	u64 armpll_hz = 0;
	u64 armpll_khz = 0;

	if (snapshot->vproc) {
		voltage = regulator_get_voltage(snapshot->vproc);
		enabled = regulator_is_enabled(snapshot->vproc);
	}

	seq_puts(m, "snapshot=read_only\n");
	seq_puts(m, "infracfg=DT:mediatek,ac8227l-infracfg\n");
	seq_printf(m, "topckmuxsel_raw=0x%08x\n", muxsel);
	seq_printf(m, "topckdiv1_raw=0x%08x\n", divreg);
	seq_puts(m, "apmixedsys=DT:mediatek,ac8227l-apmixedsys\n");
	seq_printf(m, "armpll_con0_raw=0x%08x\n",
		   readl(snapshot->apmixedsys + 0x0200));
	seq_printf(m, "armpll_con1_raw=0x%08x\n", pllcon1);
	seq_printf(m, "cpu_mux_parent_index=%u\n", mux);
	if (mux == 1 && divcode == 0 && postdiv == 0 && pcw) {
		/* clk-mt8127 CCF: armpll parent=26MHz, PCW=21 bits, 7 integer bits;
		 * infra CKDIV1 raw code 0 is divide-by-one. This is register math,
		 * not an independent clock measurement.
		 */
		armpll_hz = (26000000ULL * pcw) >> 14;
		armpll_khz = (26000ULL * pcw) >> 14;
		seq_printf(m, "armpll_ccf_derived_hz=%llu\n",
			   (unsigned long long)armpll_hz);
		seq_printf(m, "cpu_register_derived_khz=%llu\n",
			   (unsigned long long)armpll_khz);
	} else {
		seq_puts(m, "armpll_ccf_derived_hz=unavailable_for_registers\n");
		seq_puts(m, "cpu_register_derived_khz=unavailable_for_registers\n");
	}

	if (devinfo_ready() && devinfo_get_size() > 3) {
		seq_printf(m, "devinfo_word3_raw=0x%08x\n",
			   get_devinfo_with_index(3));
	} else {
		seq_printf(m, "devinfo_word3=unavailable ready=%u size=%u\n",
			   devinfo_ready(), devinfo_get_size());
	}

	if (snapshot->vproc) {
		seq_printf(m, "vproc_microvolts=%d\n", voltage);
		seq_printf(m, "vproc_enabled=%d\n", enabled);
	} else {
		seq_printf(m, "vproc=unavailable error=%d\n",
			   snapshot->vproc_get_error);
	}

	seq_puts(m, "cpufreq_driver=not_registered_by_snapshot\n");
	seq_puts(m, "cpufreq_cached_frequency=unavailable_driver_suppressed\n");
	seq_puts(m, "frequency_decode=CCF register arithmetic only; not independent measurement\n");
	return 0;
}

static int ac8227l_clock_snapshot_open(struct inode *inode, struct file *file)
{
	return single_open(file, ac8227l_clock_snapshot_show, PDE_DATA(inode));
}

static const struct file_operations ac8227l_clock_snapshot_fops = {
	.owner = THIS_MODULE,
	.open = ac8227l_clock_snapshot_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static void __iomem *ac8227l_clock_snapshot_map(const char *compatible)
{
	struct device_node *node;
	void __iomem *base = NULL;

	node = of_find_compatible_node(NULL, NULL, compatible);
	if (!node)
		return NULL;

	base = of_iomap(node, 0);
	of_node_put(node);
	return base;
}

static int ac8227l_clock_snapshot_probe(struct platform_device *pdev)
{
	struct ac8227l_clock_snapshot *snapshot;
	int ret;

	snapshot = devm_kzalloc(&pdev->dev, sizeof(*snapshot), GFP_KERNEL);
	if (!snapshot)
		return -ENOMEM;

	snapshot->infracfg = ac8227l_clock_snapshot_map(
		"mediatek,ac8227l-infracfg");
	snapshot->apmixedsys = ac8227l_clock_snapshot_map(
		"mediatek,ac8227l-apmixedsys");
	if (!snapshot->infracfg || !snapshot->apmixedsys) {
		dev_err(&pdev->dev, "AC8227L read-only clock snapshot DT mapping failed\n");
		ret = -ENODEV;
		goto err_unmap;
	}

	snapshot->vproc = devm_regulator_get(&pdev->dev, "reg-vproc");
	if (IS_ERR(snapshot->vproc)) {
		snapshot->vproc_get_error = PTR_ERR(snapshot->vproc);
		snapshot->vproc = NULL;
		if (snapshot->vproc_get_error == -EPROBE_DEFER) {
			ret = -EPROBE_DEFER;
			goto err_unmap;
		}
		dev_info(&pdev->dev,
			 "VPROC read-only query unavailable: %d; continuing raw clock snapshot\n",
			 snapshot->vproc_get_error);
	}

	platform_set_drvdata(pdev, snapshot);
	ac8227l_clock_snapshot_proc = proc_create_data(
		"ac8227l_clock_snapshot", 0444, NULL,
		&ac8227l_clock_snapshot_fops, snapshot);
	if (!ac8227l_clock_snapshot_proc) {
		ret = -ENOMEM;
		goto err_unmap;
	}

	dev_info(&pdev->dev, "read-only snapshot at /proc/ac8227l_clock_snapshot\n");
	dev_info(&pdev->dev,
		 "raw topckmuxsel=%08x topckdiv1=%08x armpll_con0=%08x armpll_con1=%08x\n",
		 readl(snapshot->infracfg + 0x0000),
		 readl(snapshot->infracfg + 0x0008),
		 readl(snapshot->apmixedsys + 0x0200),
		 readl(snapshot->apmixedsys + 0x0204));
	if (devinfo_ready() && devinfo_get_size() > 3)
		dev_info(&pdev->dev, "devinfo word3 raw=%08x\n",
			 get_devinfo_with_index(3));
	if (snapshot->vproc)
		dev_info(&pdev->dev, "VPROC read-only microvolts=%d enabled=%d\n",
			 regulator_get_voltage(snapshot->vproc),
			 regulator_is_enabled(snapshot->vproc));
	return 0;

err_unmap:
	if (snapshot->apmixedsys)
		iounmap(snapshot->apmixedsys);
	if (snapshot->infracfg)
		iounmap(snapshot->infracfg);
	return ret;
}

static int ac8227l_clock_snapshot_remove(struct platform_device *pdev)
{
	struct ac8227l_clock_snapshot *snapshot = platform_get_drvdata(pdev);

	if (ac8227l_clock_snapshot_proc) {
		remove_proc_entry("ac8227l_clock_snapshot", NULL);
		ac8227l_clock_snapshot_proc = NULL;
	}
	if (snapshot->apmixedsys)
		iounmap(snapshot->apmixedsys);
	if (snapshot->infracfg)
		iounmap(snapshot->infracfg);
	return 0;
}

static const struct of_device_id ac8227l_clock_snapshot_of_match[] = {
	{ .compatible = "mediatek,ac8227l-cpufreq" },
	{ }
};

static struct platform_driver ac8227l_clock_snapshot_driver = {
	.probe = ac8227l_clock_snapshot_probe,
	.remove = ac8227l_clock_snapshot_remove,
	.driver = {
		.name = "ac8227l-clock-snapshot",
		.owner = THIS_MODULE,
		.of_match_table = ac8227l_clock_snapshot_of_match,
	},
};

static int __init ac8227l_clock_snapshot_init(void)
{
	return platform_driver_register(&ac8227l_clock_snapshot_driver);
}
late_initcall(ac8227l_clock_snapshot_init);

static void __exit ac8227l_clock_snapshot_exit(void)
{
	platform_driver_unregister(&ac8227l_clock_snapshot_driver);
}
module_exit(ac8227l_clock_snapshot_exit);

MODULE_DESCRIPTION("Read-only AC8227L CPU clock diagnostic snapshot");
MODULE_LICENSE("GPL");
