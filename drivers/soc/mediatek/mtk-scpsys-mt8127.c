/*
 * Copyright (c) 2015 Mediatek, Shunli Wang <shunli.wang@mediatek.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */
#include <linux/clk.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of_device.h>
#include <linux/platform_device.h>
#include <linux/regmap.h>
#include <linux/pm_domain.h>
#include <linux/delay.h>
#include <linux/jiffies.h>
#include <linux/spinlock.h>
#include <linux/soc/mediatek/infracfg.h>
#include <linux/soc/mediatek/mtk-scpsys.h>
#include <dt-bindings/power/mt8127-power.h>
#include <linux/mfd/syscon.h>

#define SPM_VDE_PWR_CON			0x0210
#define SPM_MFG_PWR_CON			0x0214
#define SPM_ISP_PWR_CON			0x0238
#define SPM_DIS_PWR_CON			0x023C
#define SPM_CONN_PWR_CON		0x0280
#define SPM_VDI_PWR_CON		0x0224
#define SPM_PWR_STATUS			0x060c
#define SPM_PWR_STATUS_2ND		0x0610

#define PWR_RST_B_BIT			BIT(0)
#define PWR_ISO_BIT			BIT(1)
#define PWR_ON_BIT			BIT(2)
#define PWR_ON_2ND_BIT			BIT(3)
#define PWR_CLK_DIS_BIT			BIT(4)

#define CONN_PWR_STA_MASK		BIT(1)
#define DIS_PWR_STA_MASK		BIT(3)
#define MFG_PWR_STA_MASK		BIT(4)
#define ISP_PWR_STA_MASK		BIT(5)
#define VDE_PWR_STA_MASK		BIT(7)
#define VDI_PWR_STA_MASK		BIT(14)

#define MT8127_TOP_AXI_PROT_EN_CONN	0x0104
#define MT8127_TOP_AXI_PROT_EN_DISP	0x0002
#define INFRA_TOPAXI_PROTECTSTA1	0x0228
#define AC8227L_DISP_CTL_ACTIVE	(PWR_RST_B_BIT | PWR_ON_BIT | PWR_ON_2ND_BIT)
#define AC8227L_DISP_CTL_INACTIVE	(PWR_ISO_BIT | PWR_CLK_DIS_BIT | GENMASK(11, 8))
#define AC8227L_DISP_BUS_PROT	MT8127_TOP_AXI_PROT_EN_DISP

struct scp_domain_data {
	const char *name;
	u32 sta_mask;
	int ctl_offs;
	u32 sram_pdn_bits;
	u32 sram_pdn_ack_bits;
	u32 bus_prot_mask;
	int id;
	const char *clk_name;
	bool active_wakeup;
};

static const struct scp_domain_data scp_domain_data[] = {
	{
		.id = MT8127_POWER_DOMAIN_CONN,
		.name = "conn",
		.sta_mask = CONN_PWR_STA_MASK,
		.ctl_offs = SPM_CONN_PWR_CON,
		.bus_prot_mask = MT8127_TOP_AXI_PROT_EN_CONN,
		.active_wakeup = true,
	}, {
		.id = MT8127_POWER_DOMAIN_DISP,
		.name = "disp",
		.sta_mask = DIS_PWR_STA_MASK,
		.ctl_offs = SPM_DIS_PWR_CON,
		.sram_pdn_bits = GENMASK(11, 8),
		.clk_name = "mm",
		.bus_prot_mask = MT8127_TOP_AXI_PROT_EN_DISP,
		.active_wakeup = true,
	}, {
		.id = MT8127_POWER_DOMAIN_MFG,
		.name = "mfg",
		.sta_mask = MFG_PWR_STA_MASK,
		.ctl_offs = SPM_MFG_PWR_CON,
		.sram_pdn_bits = GENMASK(11, 8),
		.sram_pdn_ack_bits = GENMASK(12, 12),
		.active_wakeup = true,
	}, {
		.id = MT8127_POWER_DOMAIN_VDI,
		.name = "vdi",
		.sta_mask = VDI_PWR_STA_MASK,
		.ctl_offs = SPM_VDI_PWR_CON,
		.sram_pdn_bits = GENMASK(11, 8),
		.sram_pdn_ack_bits = BIT(12),
		.active_wakeup = true,
	}, {
		.id = MT8127_POWER_DOMAIN_VDEC,
		.name = "vdec",
		.sta_mask = VDE_PWR_STA_MASK,
		.ctl_offs = SPM_VDE_PWR_CON,
		.sram_pdn_bits = GENMASK(11, 8),
		.clk_name = "mm",
		.active_wakeup = true,
	}, {
		.id = MT8127_POWER_DOMAIN_ISP,
		.name = "isp",
		.sta_mask = ISP_PWR_STA_MASK,
		.ctl_offs = SPM_ISP_PWR_CON,
		.sram_pdn_bits = GENMASK(11, 8),
		.sram_pdn_ack_bits = GENMASK(13, 12),
		.active_wakeup = true,
	},
};

#define NUM_DOMAINS	ARRAY_SIZE(scp_domain_data)

struct scp;

struct scp_domain {
	struct generic_pm_domain pmd;
	const struct scp_domain_data *data;
	struct scp *scp;
	struct clk *clk;
};

struct scp {
	struct scp_domain domains[NUM_DOMAINS];
	struct genpd_onecell_data pd_data;
	struct device *dev;
	void __iomem *base;
	struct regmap *infracfg;
};

/* Keep a value copy: the provider's devm mapping may disappear on unbind. */
static DEFINE_SPINLOCK(disp_ack_lock);
static struct mtk_scpsys_disp_ack last_disp_ack;

static enum mtk_scpsys_disp_ack_state
scpsys_disp_ack_classify(bool valid, bool safe, u32 status1, u32 status2)
{
	status1 &= MTK_SCPSYS_DISP_ACK_MASK;
	status2 &= MTK_SCPSYS_DISP_ACK_MASK;
	if (!valid || !safe || status1 != status2)
		return MTK_SCPSYS_DISP_ACK_UNKNOWN;
	if (status1 == MTK_SCPSYS_DISP_ACK_MASK)
		return MTK_SCPSYS_DISP_ACK_ON;
	if (status1 == 0)
		return MTK_SCPSYS_DISP_ACK_OFF;
	return MTK_SCPSYS_DISP_ACK_UNKNOWN;
}

static void scpsys_disp_ack_store(bool valid, bool safe, u32 status1,
				  u32 status2,
				  enum mtk_scpsys_disp_ack_stage stage)
{
	struct mtk_scpsys_disp_ack sample;
	unsigned long flags;

	sample.status1 = status1 & MTK_SCPSYS_DISP_ACK_MASK;
	sample.status2 = status2 & MTK_SCPSYS_DISP_ACK_MASK;
	sample.observed_jiffies = jiffies;
	sample.stage = stage;
	sample.valid = valid;
	sample.safe = safe;
	sample.state = scpsys_disp_ack_classify(valid, safe,
						       sample.status1,
						       sample.status2);
	spin_lock_irqsave(&disp_ack_lock, flags);
	last_disp_ack = sample;
	spin_unlock_irqrestore(&disp_ack_lock, flags);
}

int mtk_scpsys_get_last_disp_ack(struct mtk_scpsys_disp_ack *ack)
{
	unsigned long flags;

	if (!ack)
		return -EINVAL;
	spin_lock_irqsave(&disp_ack_lock, flags);
	*ack = last_disp_ack;
	spin_unlock_irqrestore(&disp_ack_lock, flags);
	return ack->valid ? 0 : -ENODATA;
}
EXPORT_SYMBOL_GPL(mtk_scpsys_get_last_disp_ack);

static int scpsys_power_on(struct generic_pm_domain *genpd)
{
	struct scp_domain *scpd = container_of(genpd, struct scp_domain, pmd);
	struct scp *scp = scpd->scp;
	const struct scp_domain_data *data = scpd->data;
	unsigned long expired;
	void __iomem *ctl_addr = scpd->scp->base + data->ctl_offs;
	u32 sram_pdn_ack = data->sram_pdn_ack_bits;
	u32 val;
	int ret;

	dev_info(scp->dev, "H6 power_on begin domain=%s status=%08x/%08x ctl=%08x\n",
		data->name, readl(scp->base + SPM_PWR_STATUS),
		readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr));
	if (scpd->clk) {
		ret = clk_prepare_enable(scpd->clk);
		if (ret) {
			dev_err(scp->dev, "H6 power_on clock failure domain=%s ret=%d\n", data->name, ret);
			return ret;
		}
	}

	val = readl(ctl_addr);
	val |= PWR_ON_BIT;
	writel(val, ctl_addr);
	val |= PWR_ON_2ND_BIT;
	writel(val, ctl_addr);

	/* wait until PWR_ACK = 1 */
	expired = jiffies + HZ;
	while (!(readl(scp->base + SPM_PWR_STATUS) & data->sta_mask) ||
				!(readl(scp->base + SPM_PWR_STATUS_2ND) &
					data->sta_mask)) {
		cpu_relax();
		if (time_after(jiffies, expired)) {
			ret = -EIO;
			goto out;
		}
	}

	val &= ~PWR_CLK_DIS_BIT;
	writel(val, ctl_addr);

	val &= ~PWR_ISO_BIT;
	writel(val, ctl_addr);

	val |= PWR_RST_B_BIT;
	writel(val, ctl_addr);

	val &= ~data->sram_pdn_bits;
	writel(val, ctl_addr);

	/* wait until SRAM_PDN_ACK all 0 */
	expired = jiffies + HZ;
	while (sram_pdn_ack && (readl(ctl_addr) & sram_pdn_ack)) {
		cpu_relax();
		if (time_after(jiffies, expired)) {
			ret = -EIO;
			goto out;
		}
	}

	if (data->bus_prot_mask) {
		ret = mtk_infracfg_clear_bus_protection(scp->infracfg,
					data->bus_prot_mask);
		if (ret) {
			dev_err(scp->dev, "H6 power_on bus-protection failure domain=%s ret=%d\n", data->name, ret);
			return ret;
		}
	}

	dev_info(scp->dev, "H6 power_on done domain=%s result=0 status=%08x/%08x ctl=%08x\n",
		data->name, readl(scp->base + SPM_PWR_STATUS),
		readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr));
	return 0;

out:
	dev_err(scp->dev, "H6 power_on timeout domain=%s status=%08x/%08x ctl=%08x ret=%d\n", scpd->data->name, readl(scp->base + SPM_PWR_STATUS), readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr), ret);

	return ret;
}

static int scpsys_power_off(struct generic_pm_domain *genpd)
{
	struct scp_domain *scpd = container_of(genpd, struct scp_domain, pmd);
	struct scp *scp = scpd->scp;
	const struct scp_domain_data *data = scpd->data;
	unsigned long expired;
	void __iomem *ctl_addr = scpd->scp->base + data->ctl_offs;
	u32 sram_pdn_ack = data->sram_pdn_ack_bits;
	u32 val;
	int ret;

	dev_info(scp->dev, "H6 power_off begin domain=%s status=%08x/%08x ctl=%08x\n",
		data->name, readl(scp->base + SPM_PWR_STATUS),
		readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr));
	if (data->bus_prot_mask) {
		ret = mtk_infracfg_set_bus_protection(scp->infracfg,
					data->bus_prot_mask);
		if (ret) {
			dev_err(scp->dev, "H6 power_off bus-protection failure domain=%s ret=%d\n", data->name, ret);
			return ret;
		}
	}

	val = readl(ctl_addr);
	val |= data->sram_pdn_bits;
	writel(val, ctl_addr);

	/* wait until SRAM_PDN_ACK all 1 */
	expired = jiffies + HZ;
	while ((readl(ctl_addr) & sram_pdn_ack) != sram_pdn_ack) {
		cpu_relax();
		if (time_after(jiffies, expired)) {
			ret = -EIO;
			goto out;
		}
	}

	val |= PWR_ISO_BIT;
	writel(val, ctl_addr);

	val &= ~PWR_RST_B_BIT;
	writel(val, ctl_addr);

	val |= PWR_CLK_DIS_BIT;
	writel(val, ctl_addr);

	val &= ~PWR_ON_BIT;
	writel(val, ctl_addr);

	val &= ~PWR_ON_2ND_BIT;
	writel(val, ctl_addr);

	/* wait until PWR_ACK = 0 */
	expired = jiffies + HZ;
	while ((readl(scp->base + SPM_PWR_STATUS) & data->sta_mask) ||
				(readl(scp->base + SPM_PWR_STATUS_2ND) &
				 data->sta_mask)) {
		cpu_relax();
		if (time_after(jiffies, expired)) {
			ret = -EIO;
			goto out;
		}
	}

	if (scpd->clk)
		clk_disable_unprepare(scpd->clk);

	dev_info(scp->dev, "H6 power_off done domain=%s result=0 status=%08x/%08x ctl=%08x\n",
		data->name, readl(scp->base + SPM_PWR_STATUS),
		readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr));
	return 0;

out:
	dev_err(scp->dev, "H6 power_off timeout domain=%s status=%08x/%08x ctl=%08x ret=%d\n", scpd->data->name, readl(scp->base + SPM_PWR_STATUS), readl(scp->base + SPM_PWR_STATUS_2ND), readl(ctl_addr), ret);

	return ret;
}

static int scpsys_attach_dev(struct generic_pm_domain *genpd, struct device *dev)
{
	struct scp_domain *scpd = container_of(genpd, struct scp_domain, pmd);

	dev_info(scpd->scp->dev, "H6 consumer attach domain=%s dev=%s\n", scpd->data->name, dev_name(dev));
	return 0;
}

static void scpsys_detach_dev(struct generic_pm_domain *genpd, struct device *dev)
{
	struct scp_domain *scpd = container_of(genpd, struct scp_domain, pmd);

	dev_info(scpd->scp->dev, "H6 consumer detach domain=%s dev=%s\n", scpd->data->name, dev_name(dev));
}

static bool scpsys_active_wakeup(struct device *dev)
{
	struct generic_pm_domain *genpd;
	struct scp_domain *scpd;

	genpd = pd_to_genpd(dev->pm_domain);
	scpd = container_of(genpd, struct scp_domain, pmd);

	return scpd->data->active_wakeup;
}

/* Read the handoff state twice before exposing AC8227L DISP genpd.  This
 * path never performs the power transition used by the normal MT8127
 * provider; the bootloader must already have left the domain usable.
 */
static int scpsys_ac8227l_disp_snapshot(struct scp *scp, u32 *status1,
					u32 *status2, u32 *ctl, u32 *bus_prot)
{
	int ret;

	*status1 = readl(scp->base + SPM_PWR_STATUS);
	*status2 = readl(scp->base + SPM_PWR_STATUS_2ND);
	*ctl = readl(scp->base + SPM_DIS_PWR_CON);
	ret = regmap_read(scp->infracfg, INFRA_TOPAXI_PROTECTSTA1, bus_prot);
	return ret;
}

static int scpsys_probe_ac8227l_disp(struct platform_device *pdev,
				     struct scp *scp,
				     struct genpd_onecell_data *pd_data)
{
	struct scp_domain *scpd = &scp->domains[MT8127_POWER_DOMAIN_DISP];
	struct generic_pm_domain *pmd = &scpd->pmd;
	u32 status1_a = 0, status2_a = 0, ctl_a = 0, bus_a = 0;
	u32 status1_b = 0, status2_b = 0, ctl_b = 0, bus_b = 0;
	bool stable, active, inactive, safe;
	int ret;

	scpsys_disp_ack_store(false, false, 0, 0,
			      MTK_SCPSYS_DISP_ACK_STAGE_PROBE_START);

	if (!IS_ENABLED(CONFIG_PM) || !IS_ENABLED(CONFIG_PM_RUNTIME)) {
		dev_err(&pdev->dev,
			"H7_DISP_PD_GATE withheld: PM runtime governor unavailable\n");
		return 0;
	}

	ret = scpsys_ac8227l_disp_snapshot(scp, &status1_a, &status2_a,
					   &ctl_a, &bus_a);
	if (!ret)
		ret = scpsys_ac8227l_disp_snapshot(scp, &status1_b, &status2_b,
						   &ctl_b, &bus_b);
	if (ret) {
		scpsys_disp_ack_store(false, false, status1_b, status2_b,
				      MTK_SCPSYS_DISP_ACK_STAGE_PROBE_READ_ERROR);
		dev_err(&pdev->dev,
			"H7_DISP_PD_GATE withheld: read error=%d first=%08x/%08x ctl=%08x bus=%08x\n",
			ret, status1_a, status2_a, ctl_a, bus_a);
		return 0;
	}

	stable = !(((status1_a ^ status1_b) & DIS_PWR_STA_MASK) ||
		   ((status2_a ^ status2_b) & DIS_PWR_STA_MASK) ||
		   ((ctl_a ^ ctl_b) & (AC8227L_DISP_CTL_ACTIVE |
				       AC8227L_DISP_CTL_INACTIVE)) ||
		   ((bus_a ^ bus_b) & AC8227L_DISP_BUS_PROT));
	active = (status1_b & DIS_PWR_STA_MASK) &&
		 (status2_b & DIS_PWR_STA_MASK) &&
		 ((ctl_b & AC8227L_DISP_CTL_ACTIVE) ==
		  AC8227L_DISP_CTL_ACTIVE) &&
		 !(ctl_b & AC8227L_DISP_CTL_INACTIVE) &&
		 !(bus_b & AC8227L_DISP_BUS_PROT);
	inactive = !(status1_b & DIS_PWR_STA_MASK) &&
		   !(status2_b & DIS_PWR_STA_MASK) &&
		   !(ctl_b & AC8227L_DISP_CTL_ACTIVE) &&
		   (ctl_b & AC8227L_DISP_CTL_INACTIVE) ==
			AC8227L_DISP_CTL_INACTIVE &&
		   (bus_b & AC8227L_DISP_BUS_PROT) ==
			AC8227L_DISP_BUS_PROT;
	safe = stable && (active || inactive);
	scpsys_disp_ack_store(true, safe, status1_b, status2_b,
			      MTK_SCPSYS_DISP_ACK_STAGE_PROBE_SNAPSHOT);

	dev_info(&pdev->dev,
		 "H7_DISP_PD_GATE status=%08x/%08x ctl=%08x infra_prot=%08x stable=%u active=%u decision=%s\n",
		 status1_b, status2_b, ctl_b, bus_b, stable, active,
		 stable && active ? "publish-disp-only" : "withhold-provider");
	if (!stable || !active)
		return 0;

	scpd->clk = devm_clk_get(&pdev->dev,
				 scp_domain_data[MT8127_POWER_DOMAIN_DISP].clk_name);
	if (IS_ERR(scpd->clk)) {
		ret = PTR_ERR(scpd->clk);
		dev_err(&pdev->dev,
			"H7_DISP_PD_GATE provider withheld: mm clock lookup=%d\n", ret);
		return ret;
	}

	scpd->data = &scp_domain_data[MT8127_POWER_DOMAIN_DISP];
	scpd->scp = scp;
	pd_data->num_domains = NUM_DOMAINS;
	pd_data->domains[MT8127_POWER_DOMAIN_DISP] = pmd;
	pmd->name = scpd->data->name;
	pmd->power_off = scpsys_power_off;
	pmd->power_on = scpsys_power_on;
	pmd->power_off_latency_ns = 20000;
	pmd->power_on_latency_ns = 20000;
	pmd->dev_ops.active_wakeup = scpsys_active_wakeup;
	pmd->attach_dev = scpsys_attach_dev;
	pmd->detach_dev = scpsys_detach_dev;

	/* Keep genpd powerdown blocked during late unused cleanup and runtime
	 * poweroff.  Consumer runtime stop may occur; the physical domain was
	 * verified active above and stays bootloader-on.
	 */
	pm_genpd_init(pmd, &pm_domain_always_on_gov, false);
	ret = of_genpd_add_provider_onecell(pdev->dev.of_node, pd_data);
	if (ret) {
		dev_err(&pdev->dev,
			"H7_DISP_PD_GATE provider registration failed=%d\n", ret);
		return ret;
	}
	dev_info(&pdev->dev,
		 "H7_DISP_PD_PROVIDER registered domains=1 id=%d state=active governor=always_on\n",
		 MT8127_POWER_DOMAIN_DISP);
	return 0;
}

static int scpsys_probe(struct platform_device *pdev)
{
	struct genpd_onecell_data *pd_data;
	struct resource *res;
	int i;
	struct scp *scp;

	scp = devm_kzalloc(&pdev->dev, sizeof(*scp), GFP_KERNEL);
	if (!scp)
		return -ENOMEM;

	scp->dev = &pdev->dev;

	res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
	scp->base = devm_ioremap_resource(&pdev->dev, res);
	if (IS_ERR(scp->base))
		return PTR_ERR(scp->base);

	pd_data = &scp->pd_data;

	pd_data->domains = devm_kzalloc(&pdev->dev,
		sizeof(*pd_data->domains) * NUM_DOMAINS, GFP_KERNEL);
	if (!pd_data->domains)
		return -ENOMEM;

	scp->infracfg = syscon_regmap_lookup_by_phandle(pdev->dev.of_node,
				"infracfg");
	if (IS_ERR(scp->infracfg)) {
		dev_err(&pdev->dev, "Cannot find infracfg controller: %ld\n",
					PTR_ERR(scp->infracfg));
		return PTR_ERR(scp->infracfg);
	}

	if (of_device_is_compatible(pdev->dev.of_node,
					    "mediatek,ac8227l-scpsys"))
		return scpsys_probe_ac8227l_disp(pdev, scp, pd_data);

	{
		u32 status1 = readl(scp->base + SPM_PWR_STATUS);
		u32 status2 = readl(scp->base + SPM_PWR_STATUS_2ND);

		dev_info(&pdev->dev, "H6 scpsys status=%08x/%08x domains=%u\n", status1, status2, NUM_DOMAINS);
		for (i = 0; i < NUM_DOMAINS; i++) {
			u32 a = status1 & scp_domain_data[i].sta_mask;
			u32 b = status2 & scp_domain_data[i].sta_mask;

			dev_info(&pdev->dev, "H6 domain id=%d name=%s mask=%08x ctl=%04x status=%u/%u ctlval=%08x sram_ack=%08x bus=%08x clk=%s\n", scp_domain_data[i].id, scp_domain_data[i].name, scp_domain_data[i].sta_mask, scp_domain_data[i].ctl_offs, !!a, !!b, readl(scp->base + scp_domain_data[i].ctl_offs), scp_domain_data[i].sram_pdn_ack_bits, scp_domain_data[i].bus_prot_mask, scp_domain_data[i].clk_name ? scp_domain_data[i].clk_name : "-");
			if (!!a != !!b) {
				dev_err(&pdev->dev, "H6 refusing provider: inconsistent initial status id=%d name=%s\n", scp_domain_data[i].id, scp_domain_data[i].name);
				return -EIO;
			}
		}
	}

	pd_data->num_domains = NUM_DOMAINS;

	for (i = 0; i < NUM_DOMAINS; i++) {
		struct scp_domain *scpd = &scp->domains[i];
		struct generic_pm_domain *pmd = &scpd->pmd;

		if (scp_domain_data[i].clk_name) {
			const char *name = scp_domain_data[i].clk_name;

			scpd->clk = devm_clk_get(&pdev->dev, name);
			if (IS_ERR(scpd->clk)) {
				dev_err(&pdev->dev, "Failed to get %s clk: %ld\n",
					name, PTR_ERR(scpd->clk));
				return PTR_ERR(scpd->clk);
			}
		}

		pd_data->domains[scp_domain_data[i].id] = pmd;
		scpd->data = &scp_domain_data[i];
		scpd->scp = scp;

		pmd->name = scp_domain_data[i].name;
		pmd->power_off = scpsys_power_off;
		pmd->power_on = scpsys_power_on;
		pmd->power_off_latency_ns = 20000;
		pmd->power_on_latency_ns = 20000;
		pmd->dev_ops.active_wakeup = scpsys_active_wakeup;
		pmd->attach_dev = scpsys_attach_dev;
		pmd->detach_dev = scpsys_detach_dev;

		pm_genpd_init(pmd, NULL, !(readl(scp->base + SPM_PWR_STATUS) & scpd->data->sta_mask));

		/*
		 * If PM is disabled turn on all domains by default so that
		 * consumers can work.
		 */
		if (!IS_ENABLED(CONFIG_PM))
			pmd->power_on(pmd);
	}

	return of_genpd_add_provider_onecell(pdev->dev.of_node, pd_data);
}

static const struct of_device_id of_scpsys_match_tbl[] = {
	{
		.compatible = "mediatek,mt8127-scpsys",
	}, {
		.compatible = "mediatek,ac8227l-scpsys",
	}, {
		/* H6.3 isolation: unmatched in older diagnostic variants. */
	}, {
		/* sentinel */
	}
};
MODULE_DEVICE_TABLE(of, of_scpsys_match_tbl);

static struct platform_driver scpsys_drv = {
	.driver = {
		.name = "mtk-scpsys",
		.owner = THIS_MODULE,
		.of_match_table = of_match_ptr(of_scpsys_match_tbl),
	},
	.probe = scpsys_probe,
};

module_platform_driver(scpsys_drv);

MODULE_DESCRIPTION("MediaTek MT8127 scpsys driver");
MODULE_LICENSE("GPL v2");
