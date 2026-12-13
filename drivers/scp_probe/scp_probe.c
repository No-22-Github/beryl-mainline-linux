// SPDX-License-Identifier: GPL-2.0
/*
 * Read-only SCP state probe for beryl (MT6855).
 *
 * This is a diagnostic module, not a sensor driver.  It maps the vendor SCP
 * DT node, prints the core/CFG/SRAM/mbox state, and exits.  It never writes a
 * register, never requests an IRQ, never resets the SCP and never touches the
 * secure regions (0xbf100000 / 0x1c7a5000 / mboxN_init).
 *
 * Manual use only:
 *   insmod /root/scp_probe.ko read_share=0
 *   dmesg | tail -100
 *   rmmod scp_probe
 *
 * Keep this .ko outside /lib/modules and rootfs: build_debian.sh copies every
 * module file under /modules into userdata.
 */
#include <linux/delay.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_address.h>
#include <linux/types.h>

#define SCP_SHARE_BASE		0x8f000000UL
#define SCP_SHARE_SIZE		0x7a0000UL
#define SCP_RING_TRANS_OFF	0x0ca700UL
#define SCP_RING_LIST_OFF	0x57d700UL

struct scp_probe_regs {
	struct device_node *np;
	void __iomem *cfgreg;
	void __iomem *core0;
	void __iomem *core1;
	void __iomem *clkreg;
	void __iomem *sram;
	void __iomem *mbox[4];
	void __iomem *mbox_set[4];
	void __iomem *mbox_clr[4];
};

static bool read_share;
module_param(read_share, bool, 0444);
MODULE_PARM_DESC(read_share, "Read the scp_share DRAM window (default off; try only after the core probe survives)");

static uint dram_off;
module_param(dram_off, uint, 0444);
MODULE_PARM_DESC(dram_off, "Offset into the SCP-reserved window to dump");

static uint dram_words = 16;
module_param(dram_words, uint, 0444);
MODULE_PARM_DESC(dram_words, "Number of 32-bit words to dump (0 = none)");

static uint pc_samples = 16;
module_param(pc_samples, uint, 0444);
MODULE_PARM_DESC(pc_samples, "Number of core0 PC samples to print (0 = none)");

static uint write_off;
module_param(write_off, uint, 0444);
MODULE_PARM_DESC(write_off, "One-shot 32-bit SRAM write offset");

static uint write_val;
module_param(write_val, uint, 0444);
MODULE_PARM_DESC(write_val, "One-shot 32-bit SRAM write value");

static bool write_enable;
module_param(write_enable, bool, 0444);
MODULE_PARM_DESC(write_enable, "Actually perform the one-shot SRAM write");

static uint sram_off;
module_param(sram_off, uint, 0444);
MODULE_PARM_DESC(sram_off, "Offset into SCP SRAM to dump");

static uint sram_words;
module_param(sram_words, uint, 0444);
MODULE_PARM_DESC(sram_words, "Number of 32-bit SRAM words to dump (0 = none)");

static void __iomem *map_named(struct device_node *np, const char *name,
			       resource_size_t *out_size)
{
	struct resource res;
	int idx;

	idx = of_property_match_string(np, "reg-names", name);
	if (idx < 0) {
		pr_info("scp_probe: no reg-name '%s'\n", name);
		return NULL;
	}
	if (of_address_to_resource(np, idx, &res)) {
		pr_info("scp_probe: cannot translate '%s'\n", name);
		return NULL;
	}
	if (out_size)
		*out_size = resource_size(&res);

	pr_info("scp_probe: map %-20s phys=%pa size=0x%llx\n", name, &res.start,
		(unsigned long long)resource_size(&res));
	return ioremap(res.start, resource_size(&res));
}

static u32 rd(void __iomem *base, u32 off)
{
	if (!base)
		return 0xffffffff;
	return readl(base + off);
}

static void dump_words(const char *tag, void __iomem *base, u32 start, u32 len)
{
	u32 i;

	if (!base)
		return;

	pr_info("scp_probe: %s\n", tag);
	for (i = 0; i < len; i += 16) {
		pr_info("scp_probe:   +0x%03x: %08x %08x %08x %08x\n",
			start + i,
			rd(base, start + i + 0x0),
			rd(base, start + i + 0x4),
			rd(base, start + i + 0x8),
			rd(base, start + i + 0xc));
	}
}

static void dump_reserved_memory(void)
{
	struct device_node *rm, *child;
	struct resource res;

	rm = of_find_node_by_path("/reserved-memory");
	if (!rm) {
		pr_info("scp_probe: no /reserved-memory node\n");
		return;
	}

	for_each_child_of_node(rm, child) {
		if (!of_device_is_compatible(child, "mediatek,reserve-memory-scp_share") &&
		    !of_device_is_compatible(child, "mediatek,SCP-reserved"))
			continue;
		if (of_address_to_resource(child, 0, &res)) {
			pr_info("scp_probe: %pOF: no reg\n", child);
			continue;
		}
		pr_info("scp_probe: %pOF compatible=%s phys=%pa size=0x%llx\n",
			child,
			of_device_is_compatible(child, "mediatek,SCP-reserved") ?
			"mediatek,SCP-reserved" :
			"mediatek,reserve-memory-scp_share",
			&res.start, (unsigned long long)resource_size(&res));
	}
	of_node_put(rm);
}

static void dump_reserved_window(void)
{
	struct device_node *np;
	struct resource res;
	void __iomem *base;
	u32 len;

	if (!dram_words)
		return;

	np = of_find_compatible_node(NULL, NULL, "mediatek,SCP-reserved");
	if (!np) {
		pr_info("scp_probe: no SCP-reserved node\n");
		return;
	}
	if (of_address_to_resource(np, 0, &res)) {
		pr_info("scp_probe: SCP-reserved has no reg\n");
		of_node_put(np);
		return;
	}
	if (dram_off >= resource_size(&res)) {
		pr_info("scp_probe: dram_off 0x%x beyond window 0x%llx\n",
			dram_off, (unsigned long long)resource_size(&res));
		of_node_put(np);
		return;
	}

	len = dram_words * 4;
	if (len > resource_size(&res) - dram_off)
		len = resource_size(&res) - dram_off;
	base = ioremap(res.start + dram_off, len);
	if (!base) {
		pr_info("scp_probe: cannot map SCP-reserved+0x%x\n", dram_off);
		of_node_put(np);
		return;
	}
	dump_words("SCP-reserved window", base, 0, len);
	pr_info("scp_probe: dumped SCP-reserved phys=%pa +0x%x len=0x%x\n",
		&res.start, dram_off, len);
	iounmap(base);
	of_node_put(np);
}

static void dump_share_window(void)
{
	void __iomem *share, *trans, *list;
	u32 i, v;

	share = ioremap(SCP_SHARE_BASE, 0x1000);
	if (!share) {
		pr_info("scp_probe: cannot map scp_share base\n");
		return;
	}
	pr_info("scp_probe: scp_share base 0x%08lx (read-only)\n",
		(unsigned long)SCP_SHARE_BASE);
	dump_words("scp_share[0x000..0x03f]", share, 0, 0x40);

	for (i = 0; i < 0x1000 / 4; i++) {
		v = rd(share, i * 4);
		if (v == 0xdeadbeef) {
			pr_info("scp_probe: found 0xdeadbeef at scp_share+0x%x\n",
				i * 4);
			break;
		}
	}
	iounmap(share);

	trans = ioremap(SCP_SHARE_BASE + (SCP_RING_TRANS_OFF & ~0xfffUL), 0x1000);
	if (trans) {
		dump_words("trans_r ring header (inferred +0xca700)",
			   trans, SCP_RING_TRANS_OFF & 0xfff, 0x10);
		iounmap(trans);
	}

	list = ioremap(SCP_SHARE_BASE + (SCP_RING_LIST_OFF & ~0xfffUL), 0x1000);
	if (list) {
		dump_words("sensor_list_r ring header (inferred +0x57d700)",
			   list, SCP_RING_LIST_OFF & 0xfff, 0x10);
		iounmap(list);
	}
}

static int __init scp_probe_init(void)
{
	struct scp_probe_regs *r;
	struct device_node *np;
	u32 pc1, pc2, lr1, sp1;
	u32 sram_size = 0, dram_size = 0, mbox_count = 0;
	int send_cells, recv_cells;
	int i, ret = 0;

	r = kzalloc(sizeof(*r), GFP_KERNEL);
	if (!r)
		return -ENOMEM;

	np = of_find_compatible_node(NULL, NULL, "mediatek,scp");
	if (!np)
		np = of_find_node_by_name(NULL, "scp");
	if (!np) {
		pr_err("scp_probe: no mediatek,scp node found\n");
		kfree(r);
		return -ENODEV;
	}
	r->np = np;
	pr_info("scp_probe: node %pOF\n", np);

	of_property_read_u32(np, "scp-sram-size", &sram_size);
	of_property_read_u32(np, "scp-dram-size", &dram_size);
	of_property_read_u32(np, "mbox-count", &mbox_count);
	send_cells = of_property_count_u32_elems(np, "send-table");
	recv_cells = of_property_count_u32_elems(np, "recv-table");
	pr_info("scp_probe: scp-sram-size=0x%x scp-dram-size=0x%x mbox-count=%u send-cells=%d recv-cells=%d\n",
		sram_size, dram_size, mbox_count, send_cells, recv_cells);

	r->cfgreg = map_named(np, "scp_cfgreg", NULL);
	r->core0 = map_named(np, "scp_cfgreg_core0", NULL);
	r->core1 = map_named(np, "scp_cfgreg_core1", NULL);
	r->clkreg = map_named(np, "scp_clkreg", NULL);
	r->sram = map_named(np, "scp_sram_base", NULL);
	for (i = 0; i < 4; i++) {
		char name[16];

		snprintf(name, sizeof(name), "mbox%d_base", i);
		r->mbox[i] = map_named(np, name, NULL);
		snprintf(name, sizeof(name), "mbox%d_set", i);
		r->mbox_set[i] = map_named(np, name, NULL);
		snprintf(name, sizeof(name), "mbox%d_clr", i);
		r->mbox_clr[i] = map_named(np, name, NULL);
	}

	pr_info("scp_probe: core0 SW_RSTN_CLR(+0x00)=0x%08x status(+0x70)=0x%08x\n",
		rd(r->core0, 0x00), rd(r->core0, 0x70));
	pc1 = rd(r->core0, 0x80);
	lr1 = rd(r->core0, 0x84);
	sp1 = rd(r->core0, 0x88);
	mdelay(20);
	pc2 = rd(r->core0, 0x80);
	pr_info("scp_probe: core0 PC/LR/SP=%08x/%08x/%08x, PC after 20ms=%08x\n",
		pc1, lr1, sp1, pc2);
	for (i = 0; i < pc_samples; i++) {
		pr_info("scp_probe: PC sample %u: %08x\n", i,
			rd(r->core0, 0x80));
		udelay(500);
	}
	dump_words("core0 TBUF data", r->core0, 0xe0, 0x20);
	pr_info("scp_probe: core1 SW_RSTN_CLR(+0x00)=0x%08x status(+0x70)=0x%08x PC(+0x80)=0x%08x\n",
		rd(r->core1, 0x00), rd(r->core1, 0x70), rd(r->core1, 0x80));

	pr_info("scp_probe: core0 SW_RSTN_SET(+0x04)=0x%08x WDT_IRQ/CFG(+0x30/+0x34)=0x%08x/0x%08x\n",
		rd(r->core0, 0x04), rd(r->core0, 0x30), rd(r->core0, 0x34));
	pr_info("scp_probe: core0 GPR0..5(+0x40..0x54)=%08x %08x %08x %08x %08x %08x\n",
		rd(r->core0, 0x40), rd(r->core0, 0x44), rd(r->core0, 0x48),
		rd(r->core0, 0x4c), rd(r->core0, 0x50), rd(r->core0, 0x54));
	pr_info("scp_probe: core0 DRAM_RESV addr(+0x44)=0x%08x size(+0x48)=0x%08x\n",
		rd(r->core0, 0x44), rd(r->core0, 0x48));
	pr_info("scp_probe: cfgreg sem(+0x18)=0x%08x gipc_set(+0x98)=0x%08x gipc_clr(+0x9c)=0x%08x\n",
		rd(r->cfgreg, 0x18), rd(r->cfgreg, 0x98), rd(r->cfgreg, 0x9c));
	pr_info("scp_probe: clkreg power(+0x124)=0x%08x slp_pwr(+0x128)=0x%08x\n",
		rd(r->clkreg, 0x124), rd(r->clkreg, 0x128));
	dump_words("scp_clkreg[0x00..0x0f]", r->clkreg, 0, 0x10);
	dump_words("scp_clkreg[0x120..0x12f]", r->clkreg, 0x120, 0x10);

	pr_info("scp_probe: SRAM magic(+0x000)=0x%08x insn(+0x200)=0x%08x\n",
		rd(r->sram, 0x00), rd(r->sram, 0x200));
	if (write_enable && write_off < 0x100000) {
		pr_info("scp_probe: WRITE SRAM[0x%x]=0x%08x\n",
			write_off, write_val);
		writel(write_val, r->sram + write_off);
		wmb();
	}
	dump_words("SRAM[0x000..0x03f]", r->sram, 0, 0x40);
	dump_words("SRAM[0x200..0x21f]", r->sram, 0x200, 0x20);
	if (sram_words)
		dump_words("SRAM window", r->sram, sram_off, sram_words * 4);

	for (i = 0; i < 4; i++) {
		char tag[48];

		snprintf(tag, sizeof(tag), "mbox%d set=0x%08x clr=0x%08x",
			 i, rd(r->mbox_set[i], 0), rd(r->mbox_clr[i], 0));
		dump_words(tag, r->mbox[i], 0, 0x20);
	}

	dump_reserved_memory();
	dump_reserved_window();

	if (read_share)
		dump_share_window();
	else
		pr_info("scp_probe: shared-memory window skipped (read_share=0)\n");

	pr_info("scp_probe: done (read-only; no writes, no IRQ, no reset)\n");

	if (r->sram)
		iounmap(r->sram);
	if (r->clkreg)
		iounmap(r->clkreg);
	if (r->core1)
		iounmap(r->core1);
	if (r->core0)
		iounmap(r->core0);
	if (r->cfgreg)
		iounmap(r->cfgreg);
	for (i = 0; i < 4; i++) {
		if (r->mbox[i])
			iounmap(r->mbox[i]);
		if (r->mbox_set[i])
			iounmap(r->mbox_set[i]);
		if (r->mbox_clr[i])
			iounmap(r->mbox_clr[i]);
	}
	of_node_put(np);
	kfree(r);
	return ret;
}

static void __exit scp_probe_exit(void)
{
	pr_info("scp_probe: unloaded\n");
}

module_init(scp_probe_init);
module_exit(scp_probe_exit);

MODULE_DESCRIPTION("Read-only MT6855 SCP state probe (beryl)");
MODULE_AUTHOR("beryl mainline port");
MODULE_LICENSE("GPL");
