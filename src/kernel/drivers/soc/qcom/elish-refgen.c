// SPDX-License-Identifier: GPL-2.0-only
#include <linux/init.h>
#include <linux/of.h>

extern const u8 __dtbo_elish_refgen_legacy_begin[];
extern const u8 __dtbo_elish_refgen_legacy_end[];
extern const u8 __dtbo_elish_icp_legacy_begin[];
extern const u8 __dtbo_elish_icp_legacy_end[];
extern const u8 __dtbo_elish_depth_legacy_begin[];
extern const u8 __dtbo_elish_depth_legacy_end[];
extern const u8 __dtbo_elish_display_legacy_begin[];
extern const u8 __dtbo_elish_display_legacy_end[];
extern const u8 __dtbo_elish_pen_legacy_begin[];
extern const u8 __dtbo_elish_pen_legacy_end[];

static void __init elish_apply_overlay(const char *tag, const u8 *begin, const u8 *end)
{
	int id = 0, ret;

	ret = of_overlay_fdt_apply(begin, end - begin, &id, NULL);
	if (ret)
		pr_err("elish: legacy %s overlay failed: %d\n", tag, ret);
	else
		pr_info("elish: applied runtime %s overlay (id=%d)\n", tag, id);
}

/*
 * fastboot boot 仅更换内核和 ramdisk，仍会加载设备原有 vendor_boot 的 DTB。
 * 在平台设备与 I2C 驱动枚举前（arch_initcall），按需逐项为旧 DTB 补齐新增板级节点；
 * 若当前 DTB 已内含对应节点或属性，则直接跳过，不重复叠加。
 */
static int __init elish_refgen_init(void)
{
	struct device_node *np;

	if (!of_machine_is_compatible("xiaomi,elish"))
		return 0;

	np = of_find_compatible_node(NULL, NULL, "qcom,sm8250-refgen-regulator");
	if (np)
		of_node_put(np);
	else
		elish_apply_overlay("DSI REFGEN",
				    __dtbo_elish_refgen_legacy_begin,
				    __dtbo_elish_refgen_legacy_end);

	np = of_find_compatible_node(NULL, NULL, "qcom,sm8250-camss-icp");
	if (np)
		of_node_put(np);
	else
		elish_apply_overlay("Spectra 480 ICP/BPS/IPE",
				    __dtbo_elish_icp_legacy_begin,
				    __dtbo_elish_icp_legacy_end);

	np = of_find_compatible_node(NULL, NULL, "hynix,hi556");
	if (np)
		of_node_put(np);
	else
		elish_apply_overlay("HI556 depth camera",
				    __dtbo_elish_depth_legacy_begin,
				    __dtbo_elish_depth_legacy_end);

	np = of_find_compatible_node(NULL, NULL, "qcom,sm8250-dpu");
	if (np) {
		bool has_lut = of_property_match_string(np, "clock-names", "lut") >= 0;

		of_node_put(np);
		if (!has_lut)
			elish_apply_overlay("DPU6 MDP LUT clock",
					    __dtbo_elish_display_legacy_begin,
					    __dtbo_elish_display_legacy_end);
	}

	np = of_find_compatible_node(NULL, NULL, "idt,p9418");
	if (np) {
		bool has_tx = of_property_read_bool(np, "reverse-enable-gpios");

		of_node_put(np);
		if (!has_tx)
			elish_apply_overlay("IDTP9418 reverse TX GPIOs",
					    __dtbo_elish_pen_legacy_begin,
					    __dtbo_elish_pen_legacy_end);
	}

	return 0;
}
arch_initcall(elish_refgen_init);
