/*
 * Copyright (C) 2015 MediaTek Inc.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 */

#include <linux/init.h>
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/irq.h>
#include <linux/interrupt.h>
#include <linux/proc_fs.h>
#include <linux/syscore_ops.h>
#include <linux/irqreturn.h>
#include <linux/jiffies.h>
#include <linux/completion.h>
#include <linux/atomic.h>
#include <linux/clockchips.h>
#include <linux/clocksource.h>

#include <linux/io.h>
#include <linux/uaccess.h>

#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/of_irq.h>
#include <linux/clk.h>
#include <linux/delay.h>

#include <linux/slab.h>
#include <linux/sched_clock.h>
#include <clocksource/arm_arch_timer.h>

#include <mt-plat/mt_gpt.h>
/*#include <mach/mt_cpuxgpt.h>*/
#include <mt-plat/sync_write.h>

#define GPT_CLKEVT_ID (GPT1)
#define GPT_CLKSRC_ID (GPT2)
#define GPT_SYSCNT_ID (GPT6)

#define AP_XGPT_BASE		xgpt_timers.tmr_regs
#define GPT_IRQEN           (AP_XGPT_BASE + 0x00)
#define GPT_IRQSTA          (AP_XGPT_BASE + 0x04)
#define GPT_IRQACK          (AP_XGPT_BASE + 0x08)
#define GPT1_BASE           (AP_XGPT_BASE + 0x10)

#define GPT_CON             (0x00)
#define GPT_CLK             (0x04)
#define GPT_CNT             (0x08)
#define GPT_CMP             (0x0C)
#define GPT_CNTH            (0x18)
#define GPT_CMPH            (0x1C)

#define GPT_CON_ENABLE      (0x1 << 0)
#define GPT_CON_CLRCNT      (0x1 << 1)
#define GPT_CLRCNT_TIMEOUT_US 100
#define GPT_CON_OPMODE      (0x3 << 4)

#define GPT_OPMODE_MASK     (0x3)
#define GPT_CLKDIV_MASK     (0xf)
#define GPT_CLKSRC_MASK     (0x1)

#define GPT_OPMODE_OFFSET   (4)
#define GPT_CLKSRC_OFFSET   (4)

#define GPT_FEAT_64_BIT     (0x0001)
#define GPT_ISR             (0x0010)
#define GPT_IN_USE          (0x0100)

/************define this for 32/64 compatible**************/
#define GPT_BIT_MASK_L 0x00000000FFFFFFFF
#define GPT_BIT_MASK_H 0xFFFFFFFF00000000

struct mt_xgpt_timers {
	int tmr_irq;
	void __iomem *tmr_regs;
};

struct gpt_device {
	unsigned int id;
	unsigned int mode;
	unsigned int clksrc;
	unsigned int clkdiv;
	unsigned int cmp[2];
	void (*func)(unsigned long);
	int flags;
	int features;
	void __iomem *base_addr;
};

static struct mt_xgpt_timers xgpt_timers;
static struct gpt_device gpt_devs[NR_GPTS];
static atomic_t h4_gpt_irq_total = ATOMIC_INIT(0);
static atomic_t h4_gpt_irq_by_id[NR_GPTS];
static struct completion h4_gpt_completion;
static atomic_t h4_gpt_callback_count = ATOMIC_INIT(0);
static bool gpt_initialized;

/***return GPT4 count(before init clear) to record kernel start time between LK and kernel***/
#define GPT4_1MS_TICK       ((u32)13000)	/* 1000000 / 76.92ns = 13000.520 */
#define GPT4_BASE           (AP_XGPT_BASE + 0x0040)
static unsigned int boot_time_value;

#define mt_gpt_set_reg(val, addr)       mt_reg_sync_writel(__raw_readl(addr)|(val), addr)
#define mt_gpt_clr_reg(val, addr)       mt_reg_sync_writel(__raw_readl(addr)&~(val), addr)

static unsigned int xgpt_boot_up_time(void)
{
	unsigned int tick;

	tick = __raw_readl(GPT4_BASE + GPT_CNT);
	return ((tick + (GPT4_1MS_TICK - 1)) / GPT4_1MS_TICK);
}

/********************************************************************************/

static struct gpt_device *id_to_dev(unsigned int id)
{
	if (id == GPT3)	/* chip with MD32 will use GPT3 */
		return NULL;
	return id < NR_GPTS ? gpt_devs + id : NULL;
}

static DEFINE_SPINLOCK(gpt_lock);

#define gpt_update_lock(flags)		spin_lock_irqsave(&gpt_lock, flags)
#define gpt_update_unlock(flags)	spin_unlock_irqrestore(&gpt_lock, flags)

static inline void noop(unsigned long data)
{
}

static void (*handlers[]) (unsigned long) = {
noop, noop, noop, noop, noop, noop, noop,};

static irqreturn_t gpt_handler(int irq, void *dev_id);
static cycle_t mt_gpt_read(struct clocksource *cs);
static int mt_gpt_set_next_event(unsigned long cycles, struct clock_event_device *evt);
static void mt_gpt_set_mode(enum clock_event_mode mode, struct clock_event_device *evt);

static struct clocksource gpt_clocksource = {
	.name = "mtk-gpt",
	.rating = 300,
	.read = mt_gpt_read,
	.mask = CLOCKSOURCE_MASK(32),
	.shift = 25,
	.flags = CLOCK_SOURCE_IS_CONTINUOUS,
};

static struct clock_event_device gpt_clockevent = {
	.name = "mtk-gpt",
	.features = CLOCK_EVT_FEAT_ONESHOT,
	.shift = 32,
	.rating = 300,
	.set_next_event = mt_gpt_set_next_event,
	.set_mode = mt_gpt_set_mode
};

static struct irqaction gpt_irq = {
	.name = "mtk-gpt",
	.flags = IRQF_DISABLED | IRQF_TIMER | IRQF_IRQPOLL | IRQF_TRIGGER_LOW,
	.handler = gpt_handler,
	.dev_id = &gpt_clockevent,
};

static struct tasklet_struct task[NR_GPTS];
static void task_sched(unsigned long data)
{
	unsigned int id = (unsigned int)data;

	tasklet_schedule(&task[id]);
}

static void __gpt_set_handler(struct gpt_device *dev, void (*func) (unsigned long))
{
	if (func) {
		if (dev->flags & GPT_ISR)
			handlers[dev->id] = func;
		else {
			tasklet_init(&task[dev->id], func, 0);
			handlers[dev->id] = task_sched;
		}
	}
	dev->func = func;
}

static inline unsigned int gpt_get_and_ack_irq(void)
{
	unsigned int id;
	unsigned int mask;
	unsigned int status = __raw_readl(GPT_IRQSTA);

	for (id = GPT1; id < NR_GPTS; id++) {
		mask = 0x1 << id;
		if (status & mask) {
			mt_reg_sync_writel(mask, GPT_IRQACK);
			break;
		}
	}

	return id;
}

static irqreturn_t gpt_handler(int irq, void *dev_id)
{
	unsigned int id = gpt_get_and_ack_irq();
	struct gpt_device *dev = id_to_dev(id);

	atomic_inc(&h4_gpt_irq_total);
	if (id < NR_GPTS)
		atomic_inc(&h4_gpt_irq_by_id[id]);

	if (likely(dev)) {
		if (!(dev->flags & GPT_ISR))
			handlers[id] (id);
		else
			handlers[id] ((unsigned long)dev_id);
	} else
		pr_err("GPT id is %d\n", id);

	return IRQ_HANDLED;
}

static void __gpt_enable_irq(struct gpt_device *dev)
{
	mt_gpt_set_reg(0x1 << (dev->id), GPT_IRQEN);
}

static void __gpt_disable_irq(struct gpt_device *dev)
{
	mt_gpt_clr_reg(0x1 << (dev->id), GPT_IRQEN);
}

static void __gpt_ack_irq(struct gpt_device *dev)
{
	mt_reg_sync_writel(0x1 << (dev->id), GPT_IRQACK);
}

static void __gpt_reset(struct gpt_device *dev)
{

	mt_reg_sync_writel(0x0, dev->base_addr + GPT_CON);
	__gpt_disable_irq(dev);
	__gpt_ack_irq(dev);
	mt_reg_sync_writel(0x0, dev->base_addr + GPT_CLK);
	mt_reg_sync_writel(0x2, dev->base_addr + GPT_CON);
	mt_reg_sync_writel(0x0, dev->base_addr + GPT_CMP);
	if (dev->features & GPT_FEAT_64_BIT)
		mt_reg_sync_writel(0, dev->base_addr + GPT_CMPH);
}

static int __gpt_clrcnt(struct gpt_device *dev)
{
	unsigned int timeout = GPT_CLRCNT_TIMEOUT_US;

	mt_gpt_set_reg(GPT_CON_CLRCNT, dev->base_addr + GPT_CON);
	while (timeout--) {
		if (!__raw_readl(dev->base_addr + GPT_CNT))
			return 0;
		udelay(1);
	}

	if (__raw_readl(dev->base_addr + GPT_CNT)) {
		pr_err("%s: GPT%u counter clear timed out\n",
		       __func__, dev->id + 1);
		return -ETIMEDOUT;
	}

	return 0;
}

static void __gpt_start(struct gpt_device *dev)
{
	mt_gpt_set_reg(GPT_CON_ENABLE, dev->base_addr + GPT_CON);
}

static int __gpt_start_from_zero(struct gpt_device *dev)
{
	int ret;

	/* DRV_SetReg32(dev->base_addr + GPT_CON, GPT_CON_ENABLE | GPT_CON_CLRCNT); */
	ret = __gpt_clrcnt(dev);
	if (ret)
		return ret;
	__gpt_start(dev);
	return 0;
}

static void __gpt_stop(struct gpt_device *dev)
{
	mt_gpt_clr_reg(GPT_CON_ENABLE, dev->base_addr + GPT_CON);
}

static void __gpt_set_mode(struct gpt_device *dev, unsigned int mode)
{
	unsigned int ctl = __raw_readl(dev->base_addr + GPT_CON);

	mode <<= GPT_OPMODE_OFFSET;

	ctl &= ~GPT_CON_OPMODE;
	ctl |= mode;

	mt_reg_sync_writel(ctl, dev->base_addr + GPT_CON);

	dev->mode = mode;
}

static void __gpt_set_clk(struct gpt_device *dev, unsigned int clksrc, unsigned int clkdiv)
{
	unsigned int clk = (clksrc << GPT_CLKSRC_OFFSET) | clkdiv;

	mt_reg_sync_writel(clk, dev->base_addr + GPT_CLK);

	dev->clksrc = clksrc;
	dev->clkdiv = clkdiv;
}

static void __gpt_set_cmp(struct gpt_device *dev, unsigned int cmpl, unsigned int cmph)
{
	mt_reg_sync_writel(cmpl, dev->base_addr + GPT_CMP);
	dev->cmp[0] = cmpl;

	if (dev->features & GPT_FEAT_64_BIT) {
		mt_reg_sync_writel(cmph, dev->base_addr + GPT_CMPH);
		dev->cmp[1] = cmpl;
	}
}

static void __gpt_get_cmp(struct gpt_device *dev, unsigned int *ptr)
{
	*ptr = __raw_readl(dev->base_addr + GPT_CMP);
	if (dev->features & GPT_FEAT_64_BIT)
		*(++ptr) = __raw_readl(dev->base_addr + GPT_CMPH);
}

static void __gpt_get_cnt(struct gpt_device *dev, unsigned int *ptr)
{
	*ptr = __raw_readl(dev->base_addr + GPT_CNT);
	if (dev->features & GPT_FEAT_64_BIT)
		*(++ptr) = __raw_readl(dev->base_addr + GPT_CNTH);
}

static void __gpt_set_flags(struct gpt_device *dev, unsigned int flags)
{
	dev->flags |= flags;
}

static void gpt_devs_init(void)
{
	int i;

	for (i = 0; i < NR_GPTS; i++) {
		gpt_devs[i].id = i;
		gpt_devs[i].base_addr = GPT1_BASE + 0x10 * i;
	}

	gpt_devs[GPT6].features |= GPT_FEAT_64_BIT;
}

static int setup_gpt_dev_locked(struct gpt_device *dev, unsigned int mode,
				 unsigned int clksrc, unsigned int clkdiv, unsigned int cmp,
				 void (*func)(unsigned long), unsigned int flags)
{
	int ret;

	ret = __gpt_clrcnt(dev);
	if (ret)
		return ret;

	__gpt_set_flags(dev, flags | GPT_IN_USE);

	__gpt_set_mode(dev, mode & GPT_OPMODE_MASK);
	__gpt_set_clk(dev, clksrc & GPT_CLKSRC_MASK, clkdiv & GPT_CLKDIV_MASK);

	if (func)
		__gpt_set_handler(dev, func);

	if (dev->mode != GPT_FREE_RUN) {
		__gpt_set_cmp(dev, cmp, 0);
		if (!(dev->flags & GPT_NOIRQEN))
			__gpt_enable_irq(dev);
	}

	if (!(dev->flags & GPT_NOAUTOEN))
		__gpt_start(dev);
	return 0;
}

static int mt_gpt_set_next_event(unsigned long cycles,
		struct clock_event_device *evt)
{
	struct gpt_device *dev = id_to_dev(GPT_CLKEVT_ID);

	__gpt_stop(dev);
	__gpt_set_cmp(dev, cycles, 0);
	return __gpt_start_from_zero(dev);
}

static void mt_gpt_set_mode(enum clock_event_mode mode,
				struct clock_event_device *evt)
{
	int ret;
	struct gpt_device *dev = id_to_dev(GPT_CLKEVT_ID);

	switch (mode) {
	case CLOCK_EVT_MODE_PERIODIC:
		__gpt_stop(dev);
		__gpt_set_mode(dev, GPT_REPEAT);
		__gpt_enable_irq(dev);
		ret = __gpt_start_from_zero(dev);
		if (ret) {
			__gpt_stop(dev);
			__gpt_disable_irq(dev);
			__gpt_ack_irq(dev);
			pr_err("%s: GPT%u failed to start after counter clear: %d\n",
			       __func__, dev->id + 1, ret);
		}
		break;

	case CLOCK_EVT_MODE_ONESHOT:
		__gpt_stop(dev);
		__gpt_set_mode(dev, GPT_ONE_SHOT);
		__gpt_enable_irq(dev);
		ret = __gpt_start_from_zero(dev);
		if (ret) {
			__gpt_stop(dev);
			__gpt_disable_irq(dev);
			__gpt_ack_irq(dev);
			pr_err("%s: GPT%u failed to start after counter clear: %d\n",
			       __func__, dev->id + 1, ret);
		}
		break;

	case CLOCK_EVT_MODE_UNUSED:
	case CLOCK_EVT_MODE_SHUTDOWN:
		__gpt_stop(dev);
		__gpt_disable_irq(dev);
		__gpt_ack_irq(dev);
		break;

	case CLOCK_EVT_MODE_RESUME:
	default:
		break;
	}
}

static cycle_t mt_gpt_read(struct clocksource *cs)
{
	cycle_t cycles;
	unsigned int cnt[2] = { 0, 0 };
	struct gpt_device *dev = id_to_dev(GPT_CLKSRC_ID);

	__gpt_get_cnt(dev, cnt);

	if (GPT_CLKSRC_ID != GPT6) {
		/*
		* force do mask for high 32-bit to avoid unpredicted alignment
		*/
		cycles = (GPT_BIT_MASK_L & (cycle_t)(cnt[0]));
	} else {
		cycles = (GPT_BIT_MASK_H & (((cycle_t) (cnt[1])) << 32)) | (GPT_BIT_MASK_L&((cycle_t) (cnt[0])));
	}

	return cycles;
}

static u64 notrace mt_read_sched_clock(void)
{
	return mt_gpt_read(NULL);
}

static void clkevt_handler(unsigned long data)
{
	struct clock_event_device *evt = (struct clock_event_device *)data;

	evt->event_handler(evt);
}

static inline int setup_clkevt(u32 freq)
{
	unsigned int cmp[2];
	unsigned long save_flags;
	int ret;
	struct clock_event_device *evt = &gpt_clockevent;
	struct gpt_device *dev = id_to_dev(GPT_CLKEVT_ID);

	evt->mult = div_sc(freq, NSEC_PER_SEC, evt->shift);
	evt->max_delta_ns = clockevent_delta2ns(0xffffffff, evt);
	evt->min_delta_ns = clockevent_delta2ns(3, evt);
	evt->cpumask = cpumask_of(0);

	gpt_update_lock(save_flags);
	ret = setup_gpt_dev_locked(dev, GPT_REPEAT, GPT_CLK_SRC_SYS, GPT_CLK_DIV_1,
			     freq / HZ, clkevt_handler,
			     GPT_ISR | GPT_NOIRQEN | GPT_NOAUTOEN);
	if (!ret)
		__gpt_get_cmp(dev, cmp);
	gpt_update_unlock(save_flags);
	if (ret)
		return ret;
	pr_debug("GPT1_CMP = %d, HZ = %d\n", cmp[0], HZ);

	return 0;
}

static cycle_t mt_read_sched_clock_cc(const struct cyclecounter *cc)
{
	return mt_gpt_read(NULL);
}

static struct cyclecounter mt_cyclecounter = {
	.read	= mt_read_sched_clock_cc,
	.mask	= CLOCKSOURCE_MASK(32),
};

static inline int setup_clksrc(u32 freq)
{
	unsigned long save_flags;
	struct clocksource *cs = &gpt_clocksource;
	struct gpt_device *dev = id_to_dev(GPT_CLKSRC_ID);
	int ret;

	cs->mult = clocksource_hz2mult(freq, cs->shift);
	gpt_update_lock(save_flags);
	ret = setup_gpt_dev_locked(dev, GPT_FREE_RUN, GPT_CLK_SRC_SYS,
				   GPT_CLK_DIV_1, 0, NULL, 0);
	gpt_update_unlock(save_flags);
	if (ret)
		return ret;

	mt_cyclecounter.mult = cs->mult;
	mt_cyclecounter.shift = cs->shift;
	return 0;
}

static void register_clksrc(u32 freq)
{
	struct clocksource *cs = &gpt_clocksource;
	struct timecounter *mt_timecounter;
	u64 start_count;

	sched_clock_register(mt_read_sched_clock, 32, freq);
	clocksource_register(cs);

	start_count = mt_read_sched_clock();
	mt_timecounter = arch_timer_get_timecounter();
	timecounter_init(mt_timecounter, &mt_cyclecounter, start_count);
	pr_alert("setup_clksrc1: mt_cyclecounter.mult=0x%x mt_cyclecounter.shift=0x%x\n",
		mt_cyclecounter.mult, mt_cyclecounter.shift);
}

static int setup_syscnt(void)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(GPT_SYSCNT_ID);
	int ret;

	gpt_update_lock(save_flags);
	ret = setup_gpt_dev_locked(dev, GPT_FREE_RUN, GPT_CLK_SRC_SYS,
				   GPT_CLK_DIV_1, 0, NULL, 0);
	gpt_update_unlock(save_flags);
	if (ret)
		return ret;

		/* set cpuxgpt using 13M hz to free run,cpuxgpt always free run & oneshot no need to set */
		/*set_cpuxgpt_clk(CLK_DIV2);*/
		/* enable cpuxgpt */
		/*enable_cpuxgpt();*/
	return 0;
}

static ssize_t gpt_stat_read(struct file *file, char __user *buf, size_t size, loff_t *ppos)
{
	char *p = NULL;
	char *page = NULL;
	int len = 0;
	int copy_len = 0;
	int i = 0;
	int in_use;
	int is_counting;
	int err = 0;

	if (!buf)
		return -EFAULT;

	page = kmalloc(PAGE_SIZE, GFP_KERNEL);
	if (!page) {
		kfree(page);
		return -ENOMEM;
	}
	p = page;
	p += sprintf(p, "\n(HW Timer) GPT Status :\n");
	p += sprintf(p, "=========================================\n");

	for (i = 0; i < NR_GPTS; i++) {
		in_use = gpt_devs[i].flags & GPT_IN_USE;
		is_counting = gpt_is_counting(i);
		p += sprintf(p, "[GPT%d]in_use:%s, is_counting:%s\n", i + 1,
			     in_use ? "Y" : "N", is_counting ? "Y" : "N");
	}
	len = p - page;
	copy_len = size;

	if (*ppos >= len) {
		kfree(page);
		return 0;
	}

	if ((size + *ppos) > len)
		copy_len = len - *ppos;

	err = copy_to_user(buf, page + *ppos, copy_len);
	if (err) {
		kfree(page);
		return -EFAULT;
	}

	*ppos += copy_len;
	kfree(page);
	return copy_len;
}

static const struct file_operations xgpt_cmd_proc_fops = {
	.read = gpt_stat_read,
};

static int __init gpt_mod_init(void)
{
	struct proc_dir_entry *xgpt_dir = NULL;

	xgpt_dir = proc_mkdir("mt_xgpt", NULL);
	proc_create("gpt_stat", S_IRUGO, xgpt_dir, &xgpt_cmd_proc_fops);

	return 0;
}

static void __init mt_gpt_init(struct device_node *node)
{
	int i;
	int ret;
	u32 freq;
	struct clk *clk_bus, *clk_13m;
	unsigned long save_flags;
	bool bus_enabled = false;

	/* Setup IO addresses */
	xgpt_timers.tmr_regs = of_iomap(node, 0);
	if (!xgpt_timers.tmr_regs) {
		pr_err("mt_gpt_init: failed to map timer registers\n");
		return;
	}

	/* Setup IRQ numbers */
	xgpt_timers.tmr_irq = irq_of_parse_and_map(node, 0);
	if (!xgpt_timers.tmr_irq) {
		pr_err("mt_gpt_init: failed to map timer IRQ\n");
		goto err_map;
	}

	clk_bus = of_clk_get_by_name(node, "bus");
	if (!IS_ERR(clk_bus)) {
		ret = clk_prepare_enable(clk_bus);
		if (ret)
			pr_warn("mt_gpt_init: failed to enable optional bus clock: %d\n", ret);
		else
			bus_enabled = true;
	}

	clk_13m = of_clk_get_by_name(node, "clk13m");
	if (IS_ERR(clk_13m)) {
		pr_err("mt_gpt_init Can't get clk_13m\n");
		goto err_bus;
	}

	freq = clk_get_rate(clk_13m);
	clk_put(clk_13m);
	if (!freq) {
		pr_err("mt_gpt_init: clk13m has zero rate\n");
		goto err_bus;
	}
#ifdef CONFIG_MTK_FPGA
	freq = (freq / 13 * 6);	/* 13M would be 6M on FPGA */
#endif

	boot_time_value = xgpt_boot_up_time();	/*record the time when init GPT */

	{
		struct resource res;
		if (of_address_to_resource(node, 0, &res)) {
			res.start = 0;
			res.end = 0;
		}
		pr_alert("H4_GPT_MAP phys=0x%llx size=0x%llx virt=%p irq=%d freq=%u\n",
			 (unsigned long long)res.start,
			 (unsigned long long)resource_size(&res), xgpt_timers.tmr_regs,
			 xgpt_timers.tmr_irq, freq);
	}

	/* Clear any LK-pending GPT status before installing the shared handler. */
	gpt_update_lock(save_flags);
	gpt_devs_init();

	for (i = 0; i < NR_GPTS; i++)
		__gpt_reset(&gpt_devs[i]);
	gpt_update_unlock(save_flags);

	ret = setup_irq(xgpt_timers.tmr_irq, &gpt_irq);
	pr_alert("H4_GPT_IRQ_SETUP irq=%d ret=%d\n", xgpt_timers.tmr_irq, ret);
	if (ret) {
		pr_err("mt_gpt_init: setup_irq failed: %d\n", ret);
		goto err_bus;
	}

	ret = setup_clksrc(freq);
	if (ret)
		goto err_timer_setup;
	ret = setup_clkevt(freq);
	if (ret)
		goto err_timer_setup;
	ret = setup_syscnt();
	if (ret)
		goto err_timer_setup;

	/* All counter clears succeeded; now publish the timer callbacks. */
	gpt_initialized = true;
	register_clksrc(freq);
	clockevents_register_device(&gpt_clockevent);
	if (!IS_ERR(clk_bus))
		clk_put(clk_bus);

	return;

err_timer_setup:
	pr_err("mt_gpt_init: timer setup failed: %d\n", ret);
	gpt_initialized = false;
	gpt_update_lock(save_flags);
	for (i = 0; i < NR_GPTS; i++)
		__gpt_reset(&gpt_devs[i]);
	gpt_update_unlock(save_flags);
	free_irq(xgpt_timers.tmr_irq, &gpt_clockevent);
err_bus:
	if (!IS_ERR(clk_bus)) {
		if (bus_enabled)
			clk_disable_unprepare(clk_bus);
		clk_put(clk_bus);
	}
	irq_dispose_mapping(xgpt_timers.tmr_irq);
err_map:
	iounmap(xgpt_timers.tmr_regs);
	xgpt_timers.tmr_regs = NULL;
	xgpt_timers.tmr_irq = 0;
}

static void release_gpt_dev_locked(struct gpt_device *dev)
{
	__gpt_reset(dev);

	handlers[dev->id] = noop;
	dev->func = NULL;

	dev->flags = 0;
}

/* gpt is counting or not */
static int __gpt_get_status(struct gpt_device *dev)
{
	return !!(__raw_readl(dev->base_addr + GPT_CON) & GPT_CON_ENABLE);
}

/**********************	export area *********************/
int request_gpt(unsigned int id, unsigned int mode, unsigned int clksrc,
		unsigned int clkdiv, unsigned int cmp,
		void (*func)(unsigned long), unsigned int flags)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);
	int ret;

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (dev->flags & GPT_IN_USE) {
		pr_err("%s: GPT%d is in use!\n", __func__, (id + 1));
		return -EBUSY;
	}

	gpt_update_lock(save_flags);
	ret = setup_gpt_dev_locked(dev, mode, clksrc, clkdiv, cmp, func, flags);
	gpt_update_unlock(save_flags);

	return ret;
}
EXPORT_SYMBOL(request_gpt);

int free_gpt(unsigned int id)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (!(dev->flags & GPT_IN_USE))
		return 0;

	gpt_update_lock(save_flags);
	release_gpt_dev_locked(dev);
	gpt_update_unlock(save_flags);

	return 0;
}
EXPORT_SYMBOL(free_gpt);

int start_gpt(unsigned int id)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);
	int ret;

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (!(dev->flags & GPT_IN_USE)) {
		pr_err("%s: GPT%d is not in use!\n", __func__, id);
		return -EBUSY;
	}

	gpt_update_lock(save_flags);
	ret = __gpt_clrcnt(dev);
	if (!ret)
		__gpt_start(dev);
	gpt_update_unlock(save_flags);

	return ret;
}
EXPORT_SYMBOL(start_gpt);

int stop_gpt(unsigned int id)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (!(dev->flags & GPT_IN_USE)) {
		pr_err("%s: GPT%d is not in use!\n", __func__, id);
		return -EBUSY;
	}

	gpt_update_lock(save_flags);
	__gpt_stop(dev);
	gpt_update_unlock(save_flags);

	return 0;
}
EXPORT_SYMBOL(stop_gpt);

static void h4_gpt_test_callback(unsigned long data)
{
	atomic_inc(&h4_gpt_callback_count);
	complete(&h4_gpt_completion);
}

static int __init h4_gpt_irq_selftest(void)
{
	const unsigned int id = GPT5;
	unsigned int before = 0, after = 0;
	int irq_before, irq_after, channel_before, channel_after, ret, completed;

	init_completion(&h4_gpt_completion);
	atomic_set(&h4_gpt_callback_count, 0);
	ret = gpt_get_cnt(id, &before);
	if (ret) {
		pr_alert("H4_GPT_TEST state=skip reason=counter-read ret=%d\n", ret);
		return 0;
	}
	irq_before = atomic_read(&h4_gpt_irq_total);
	channel_before = atomic_read(&h4_gpt_irq_by_id[id]);
	ret = request_gpt(id, GPT_ONE_SHOT, GPT_CLK_SRC_SYS, GPT_CLK_DIV_1,
			 13000, h4_gpt_test_callback, GPT_ISR);
	if (ret) {
		pr_alert("H4_GPT_TEST state=skip channel=GPT5 request_ret=%d\n", ret);
		return 0;
	}
	/* request_gpt auto-starts unless GPT_NOAUTOEN is requested. */
	completed = wait_for_completion_timeout(&h4_gpt_completion, msecs_to_jiffies(100));
	gpt_get_cnt(id, &after);
	irq_after = atomic_read(&h4_gpt_irq_total);
	channel_after = atomic_read(&h4_gpt_irq_by_id[id]);
	stop_gpt(id);
	free_gpt(id);
	pr_alert("H4_GPT_TEST state=%s channel=GPT5 request_ret=0 cmp=13000 count_before=%u count_after=%u irq_total_before=%d irq_total_after=%d irq_total_delta=%d gpt5_irq_before=%d gpt5_irq_after=%d gpt5_irq_delta=%d callback_count=%d timeout_ms=100\n",
		 completed ? "fired" : "timeout", before, after, irq_before,
		 irq_after, irq_after - irq_before, channel_before, channel_after,
		 channel_after - channel_before, atomic_read(&h4_gpt_callback_count));
	return 0;
}
late_initcall(h4_gpt_irq_selftest);

int restart_gpt(unsigned int id)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (!(dev->flags & GPT_IN_USE)) {
		pr_err("%s: GPT%d is not in use!\n", __func__, id);
		return -EBUSY;
	}

	gpt_update_lock(save_flags);
	__gpt_start(dev);
	gpt_update_unlock(save_flags);

	return 0;
}
EXPORT_SYMBOL(restart_gpt);


int gpt_is_counting(unsigned int id)
{
	unsigned long save_flags;
	int is_counting;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (!(dev->flags & GPT_IN_USE)) {
		pr_err("%s: GPT%d is not in use!\n", __func__, id);
		return -EBUSY;
	}

	gpt_update_lock(save_flags);
	is_counting = __gpt_get_status(dev);
	gpt_update_unlock(save_flags);

	return is_counting;
}
EXPORT_SYMBOL(gpt_is_counting);


int gpt_set_cmp(unsigned int id, unsigned int val)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev)
		return -EINVAL;

	if (dev->mode == GPT_FREE_RUN)
		return -EINVAL;

	gpt_update_lock(save_flags);
	__gpt_set_cmp(dev, val, 0);
	gpt_update_unlock(save_flags);

	return 0;
}
EXPORT_SYMBOL(gpt_set_cmp);

int gpt_get_cmp(unsigned int id, unsigned int *ptr)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev || !ptr)
		return -EINVAL;

	gpt_update_lock(save_flags);
	__gpt_get_cmp(dev, ptr);
	gpt_update_unlock(save_flags);

	return 0;
}
EXPORT_SYMBOL(gpt_get_cmp);

int gpt_get_cnt(unsigned int id, unsigned int *ptr)
{
	unsigned long save_flags;
	struct gpt_device *dev = id_to_dev(id);

	if (!gpt_initialized)
		return -ENODEV;

	if (!dev || !ptr)
		return -EINVAL;

	if (!(dev->features & GPT_FEAT_64_BIT)) {
		__gpt_get_cnt(dev, ptr);
	} else {
		gpt_update_lock(save_flags);
		__gpt_get_cnt(dev, ptr);
		gpt_update_unlock(save_flags);
	}

	return 0;
}
EXPORT_SYMBOL(gpt_get_cnt);

int gpt_check_irq(unsigned int id)
{
	unsigned int mask;
	unsigned int status;

	if (!gpt_initialized)
		return -ENODEV;
	if (id >= NR_GPTS)
		return -EINVAL;

	mask = 0x1 << id;
	status = __raw_readl(GPT_IRQSTA);

	return (status & mask) ? 1 : 0;
}
EXPORT_SYMBOL(gpt_check_irq);


int gpt_check_and_ack_irq(unsigned int id)
{
	unsigned int mask;
	unsigned int status;

	if (!gpt_initialized)
		return -ENODEV;
	if (id >= NR_GPTS)
		return -EINVAL;

	mask = 0x1 << id;
	status = __raw_readl(GPT_IRQSTA);

	if (status & mask) {
		mt_reg_sync_writel(mask, GPT_IRQACK);
		return 1;
	} else {
		return 0;
	}
}
EXPORT_SYMBOL(gpt_check_and_ack_irq);

unsigned int gpt_boot_time(void)
{
	return boot_time_value;
}
EXPORT_SYMBOL(gpt_boot_time);

module_init(gpt_mod_init);
CLOCKSOURCE_OF_DECLARE(mt2701_apxgpt, "mediatek,mt2701-apxgpt", mt_gpt_init);
CLOCKSOURCE_OF_DECLARE(mt8163_apxgpt, "mediatek,mt8163-apxgpt", mt_gpt_init);
CLOCKSOURCE_OF_DECLARE(mt8173_apxgpt, "mediatek,mt8173-apxgpt", mt_gpt_init);
CLOCKSOURCE_OF_DECLARE(mt8127_apxgpt, "mediatek,mt8127-apxgpt", mt_gpt_init);
CLOCKSOURCE_OF_DECLARE(ac8227l_apxgpt, "mediatek,ac8227l-apxgpt", mt_gpt_init);
MODULE_LICENSE("GPL");
