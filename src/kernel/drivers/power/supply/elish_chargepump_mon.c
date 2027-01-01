// SPDX-License-Identifier: GPL-2.0-only
/*
 * elish_chargepump_mon.c — 小米平板 5 Pro (elish) 双电荷泵 + USB-PD PPS 67W 快充驱动
 *
 * 硬件拓扑 (挂载于 i2c15)：
 *   - 主/从双 2:1 电荷泵并联分流：TI BQ25970 / 南芯 SC8551 (master@0x65, slave@0x66)
 *     或 LionSemi LN8000 (master@0x5b, slave@0x51，仅监测模式)
 *   - 并联双电芯电量计：bq27z561-0 + bq27z561-1
 *   - USB-PD 3.0 / PPS 控制器：tcpm-source-psy-c440000.spmi:pmic@2:typec@1500
 *
 * 安全保护策略：
 *   1. 对齐原厂 elish 硬件保护阈值：BAT_OVP=4550mV, BUS_OVP=12000mV,
 *      BUS_OCP=3800mA(master)/3500mA(slave), 硬件 5s 看门狗自动关断。
 *   2. 仅在充电头支持 USB-PD PPS 且双电芯电压(3.4V..4.42V)、温度(10C..43C)、
 *      芯片结温(<85C) 均满足安全区间时开启 2:1 直充，插电脑 5V USB 时完全静默。
 *   3. 满充(>=4.45V 或电流<700mA)、超温、硬件故障标志或拔线时立刻关断双电荷泵并回退普通 PD。
 */

#include <linux/device/class.h>
#include <linux/delay.h>
#include <linux/i2c.h>
#include <linux/math64.h>
#include <linux/module.h>
#include <linux/jiffies.h>
#include <linux/mutex.h>
#include <linux/pm.h>
#include <linux/usb/tcpm.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/regmap.h>
#include <linux/workqueue.h>

/* BQ25970 / SC8551 / SC8551A 寄存器定义（对齐小米 elish-r-oss bq25970_reg.h） */
#define BQ2597X_REG_BAT_OVP		0x00	/* 3475mV + (val & 0x3f)*25mV, bit7=disable */
#define BQ2597X_BAT_OVP_4550MV		0x2b	/* (4550 - 3475) / 25 = 43 */
#define BQ2597X_REG_BAT_OCP		0x02	/* bit7=BAT_OCP_DIS */
#define BQ2597X_REG_BAT_UCP		0x04	/* bit7=BAT_UCP_DIS */
#define BQ2597X_REG_BUS_OVP		0x06	/* 5950mV + (val & 0x7f)*50mV, bit7=disable */
#define BQ2597X_BUS_OVP_12000MV		0x79	/* (12000 - 5950) / 50 = 121 */
#define BQ2597X_REG_BUS_OCP		0x08	/* 1000mA + (val & 0x0f)*250mA, bit7=disable */
#define BQ2597X_BUS_OCP_MASK		0x8f	/* 保留 bit6:4 (IBUS_UCP_RISE_MASK/FALL_FLAG) */
#define BQ2597X_BUS_OCP_3750MA		0x0b	/* master: 1000 + 11*250 = 3750mA */
#define BQ2597X_BUS_OCP_3500MA		0x0a	/* slave:  1000 + 10*250 = 3500mA */
#define BQ2597X_REG_REG_CTRL		0x0b	/* bit7=REG_RST, bit2=WD_DIS, bit1:0=WD(00=0.5s,01=1s,10=5s,11=30s) */
#define BQ2597X_REG_CHG_CTRL		0x0c	/* bit7=CHG_EN, bit2=TSBUS_DIS, bit1=TSBAT_DIS, bit0=TDIE_DIS */
#define BQ2597X_CHG_EN_MASK		BIT(7)
#define BQ2597X_THERM_FLT_DIS_MASK	0x07
#define BQ2597X_REG_FLT_STAT		0x10
#define BQ2597X_REG_FLT_FLAG		0x11	/* OVP/OCP/TS/TDIE 故障标志 */
#define BQ2597X_REG_PART_INFO		0x13
/* 低四位无法区分 0x10 与 0x00，未知设备不得按已知型号写寄存器。 */
#define BQ2597X_PART_ID_BQ25970		0x10
#define BQ2597X_PART_ID_SC8551		0x00
#define BQ2597X_PART_ID_SC8551A		0x51
#define BQ2597X_REG_ADC_DISABLE		0x15
#define BQ2597X_REG_ADC_CTRL		0x14	/* bit7=ADC_EN */
#define BQ2597X_ADC_EN_MASK		BIT(7)
#define BQ2597X_REG_IBUS_ADC1		0x16	/* 1 mA/LSB */
#define BQ2597X_REG_VBUS_ADC1		0x18	/* 1 mV/LSB */
#define BQ2597X_REG_VBAT_ADC1		0x1e	/* 1 mV/LSB */
#define BQ2597X_REG_TDIE_ADC1		0x26	/* 0x24 是 TSBAT，TDIE 为 0.5°C/LSB */

/* LN8000 寄存器定义（对齐小米 elish-r-oss ln8000_charger.h/.c） */
#define LN8000_REG_DEVICE_ID		0x00
#define LN8000_DEVICE_ID_VAL		0x42
#define LN8000_REG_SYS_STS		0x03
#define LN8000_SYS_STS_SWITCHING_MASK	BIT(2)
#define LN8000_REG_SAFETY_STS		0x04
#define LN8000_MASK_TEMP_MAX_STS	BIT(6)
#define LN8000_REG_FAULT1_STS		0x05
#define LN8000_FAULT1_FATAL_MASK	(BIT(6) | BIT(3) | BIT(1)) /* VBAT_OV | VAC_OV | VIN_OV */
#define LN8000_REG_FAULT2_STS		0x06
#define LN8000_MASK_IIN_OC_DETECTED	BIT(7)
#define LN8000_REG_ADC01_STS		0x09	/* IIN */
#define LN8000_REG_ADC03_STS		0x0b	/* VIN */
#define LN8000_REG_ADC07_STS		0x0f	/* DIETEMP */
#define LN8000_REG_IIN_CTRL		0x1b	/* 50 mA/step */
#define LN8000_IIN_MASTER_REG		0x3e	/* (3800 - 700) / 50 = 62 -> 3.8A OCP */
#define LN8000_IIN_SLAVE_REG		0x38	/* (3500 - 700) / 50 = 56 -> 3.5A OCP */
#define LN8000_REG_REGULATION_CTRL	0x1c
#define LN8000_REG_SYS_CTRL		0x1e	/* bit7:4=FSW, bit3=STANDBY_EN, bit2=REV_IIN_DET, bit0=EN_1TO1 */
#define LN8000_SYS_CTRL_STANDBY_BIT	BIT(3)
#define LN8000_SYS_CTRL_EN_1TO1_BIT	BIT(0)
#define LN8000_REG_GLITCH_CTRL		0x20	/* bit3:2=VAC_OVP (2=12V) */
#define LN8000_REG_FAULT_CTRL		0x21
#define LN8000_REG_ADC_CTRL		0x23
#define LN8000_REG_ADC_CFG		0x24
#define LN8000_REG_RECOVERY_CTRL	0x25
#define LN8000_REG_TIMER_CTRL		0x26	/* bit7=WDT_EN, bit1=PAUSE_ADC_UPDATE */
#define LN8000_REG_THRESHOLD_CTRL	0x27
#define LN8000_REG_V_FLOAT_CTRL		0x28	/* 3725mV + val*5mV; 4460mV -> 4550mV OVP */
#define LN8000_VFLOAT_4460MV_REG	0x93
#define LN8000_REG_CHARGE_CTRL		0x29

/* PPS 闭环安全边界 */
#define ELISH_CP_VBAT_MIN_MV		3400
#define ELISH_CP_VBAT_START_MAX_MV	4380
#define ELISH_CP_CV_TARGET_MV		4425	/* 闭环恒压收尾目标，留 25mV 余量严守 <=4.45V */
#define ELISH_CP_VBAT_STOP_MV		4450
#define ELISH_CP_TBAT_MIN_DECIC		100	/* 10.0 C */
#define ELISH_CP_TBAT_MID_DECIC		370	/* 37.0 C 一档温控降流阈值 */
#define ELISH_CP_TBAT_COOL_DECIC	390	/* 39.0 C 二档温控降流阈值 */
#define ELISH_CP_TBAT_MAX_DECIC		430	/* 43.0 C */
#define ELISH_CP_TDIE_MAX_DECIC		850	/* 85.0 C */
#define ELISH_CP_PPS_MIN_MV		7600
#define ELISH_CP_PPS_MAX_MV		11000
#define ELISH_CP_PPS_INIT_MA		2000
#define ELISH_CP_PPS_STEP_MA		200
#define ELISH_CP_PPS_MAX_MA		6000	/* 11V * 6A ≈ 66W */
#define ELISH_CP_PPS_MID_MA		4500
#define ELISH_CP_PPS_WARM_MA		3500
#define ELISH_CP_PUMP_M_MAX_MA		3300	/* 主泵软限流（硬件 OCP=3750mA） */
#define ELISH_CP_PUMP_S_MAX_MA		3100	/* 从泵软限流（硬件 OCP=3500mA） */
#define ELISH_CP_SLAVE_ON_MA		2200
#define ELISH_CP_POLL_MS		500
#define ELISH_CP_IDLE_POLL_MS		3000
#define ELISH_CP_PPS_KEEPALIVE_MS	6000
#define ELISH_CP_LOG_INTERVAL_MS	10000

/*
 * PM8150B SMB5 主充寄存器与安全边界（严格对齐原厂 elish DTBO）：
 * - qcom,non-fcc-fv-max-uv = 4450000 (0x55)，绝不使用 FFC 4.50V 超规加压；
 * - qcom,auto-recharge-vbat-mv = 4400 (0x584e)，解决停充后跌到 4.20V 才复充的问题；
 * - enuma_batterydata JEITA 温区：<=-10C / >=58C 停充，48..58C 降压 4.10V，-10..0C 限流 800mA。
 */
#define ELISH_SMB5_CHGR_STATUS_1_REG	0x1006
#define ELISH_SMB5_CHGR_STATUS_MASK	0x07
#define ELISH_SMB5_CHGR_TERMINATE	5
#define ELISH_SMB5_CHGR_EN_CMD_REG	0x1042
#define ELISH_SMB5_CHGR_EN_BIT		BIT(0)
#define ELISH_SMB5_CHGR_FCC_CFG_REG	0x1061	/* 50 mA/step */
#define ELISH_SMB5_CHGR_FV_CFG_REG	0x1070	/* 3600 mV + val * 10 mV */
#define ELISH_SMB5_CHGR_RCHG_MSB_REG	0x107e	/* VBAT_TO_VRAW_ADC(mv) 大端 */
#define ELISH_SMB5_CHGR_RCHG_LSB_REG	0x107f
#define ELISH_SMB5_CMD_ICL_OVERRIDE_REG	0x1342
#define ELISH_SMB5_ICL_OVERRIDE_BIT	BIT(0)
#define ELISH_SMB5_USBIN_LOAD_CFG_REG	0x1365
#define ELISH_SMB5_ICL_AFTER_APSD_BIT	BIT(4)
#define ELISH_SMB5_USBIN_ICL_OPTIONS_REG 0x1366
#define ELISH_SMB5_USBIN_MODE_CHG_BIT	BIT(0)
#define ELISH_SMB5_USBIN_ICL_CFG_REG	0x1370	/* 50 mA/step, 0..3000 mA */
#define ELISH_SMB5_FV_4450MV_REG	0x55
#define ELISH_SMB5_FV_4100MV_REG	0x32
#define ELISH_SMB5_FCC_3000MA_REG	0x3c	/* 原厂 thermal-mitigation-pd-base = 3000mA */
#define ELISH_SMB5_FCC_1500MA_REG	0x1e
#define ELISH_SMB5_FCC_800MA_REG	0x10
#define ELISH_SMB5_FCC_500MA_REG	0x0a	/* 双泵直充时降主充电流避免争流发热 */
#define ELISH_SMB5_ICL_MAX_MA		2800	/* 原厂 thermal-mitigation-icl = 2800mA */
#define ELISH_SMB5_ICL_MIN_MA		500
#define ELISH_SMB5_ICL_PPS_REG		0x02	/* 100 mA, 与原厂 MAIN_ICL_MIN 一致 */
#define ELISH_SMB5_RCHG_4400MV_MSB	0x58	/* 4400 * 1e6 / 194637 = 22606 = 0x584e */
#define ELISH_SMB5_RCHG_4400MV_LSB	0x4e
#define ELISH_JEITA_TOO_COLD_DECIC	(-100)
#define ELISH_JEITA_COLD_DECIC		0
#define ELISH_JEITA_WARM_DECIC		480
#define ELISH_JEITA_TOO_HOT_DECIC	580
#define ELISH_JEITA_WARM_STOP_MV	4100
#define ELISH_JEITA_WARM_RESUME_MV	4050
#define ELISH_SMB5_RETRIG_MAX_MV	4410

static bool fast_charge_enable = true;
module_param(fast_charge_enable, bool, 0644);
MODULE_PARM_DESC(fast_charge_enable, "Enable dual SC8551/BQ25970 + USB-PD PPS 67W fast charging");

enum elish_cp_chip_type {
	CP_CHIP_BQ2597X_MASTER = 0,
	CP_CHIP_BQ2597X_SLAVE,
	CP_CHIP_LN8000_MASTER,
	CP_CHIP_LN8000_SLAVE,
};

struct elish_cp_chip_cfg {
	enum elish_cp_chip_type type;
	const char *psy_name;		/* 必须 < 20 字符满足 thermal_zone 名称限制 */
	const char *manufacturer;
	bool is_ln8000;
	bool is_master;
	u8 bus_ocp_reg;
};

struct elish_cp_mon {
	struct i2c_client *client;
	const struct elish_cp_chip_cfg *cfg;
	struct power_supply_desc psy_desc;
	struct power_supply *psy;
	struct power_supply_desc usb_psy_desc;
	struct power_supply *usb_psy;
	struct workqueue_struct *wq;
	struct delayed_work pps_work;
	struct work_struct qc_notify_work;
	struct notifier_block psy_nb;
	bool psy_nb_registered;
	struct mutex lock;
	const char *model_name;
	u8 chip_id;
	bool cp_active;
	bool pps_active;
	bool pps_probed;
	bool pps_awake;
	int detected_pps_w;
	bool mi_pd_auth;
	int pps_eagain_cnt;
	int last_qc_type;
	int last_qc_online;
	int last_vmax_uv;
	int last_cmax_ua;
	int req_mv;
	int req_ma;
	int low_curr_cnt;
	int low_vbus_cnt;
	unsigned long last_pps_req_jiffies;
	unsigned long last_log_jiffies;
	struct regmap *smb5_regmap;
	bool smb5_warm_paused;
	bool smb5_retrig_done;
};

static void elish_emit_qc_uevent(struct elish_cp_mon *cp);

static DEFINE_MUTEX(g_cp_list_lock);
/* 充电协商会间接查询列表，单独保护从泵生命周期，避免递归获取列表锁。 */
static DEFINE_MUTEX(elish_slave_lock);
static struct elish_cp_mon *g_bq_master;
static struct elish_cp_mon *g_bq_slave;

static bool elish_is_sc8551(const struct elish_cp_mon *cp)
{
	return cp->chip_id == BQ2597X_PART_ID_SC8551 ||
	       cp->chip_id == BQ2597X_PART_ID_SC8551A;
}

static int elish_ibus_ua(const struct elish_cp_mon *cp, s16 raw)
{
	/* SC8551 每格 1.5625 mA，先换算到 µA，避免浮点和逐格截断。 */
	if (elish_is_sc8551(cp))
		return raw * 3125 / 2;
	return raw * 1000;
}

static int elish_cp_read_be16(struct i2c_client *client, u8 reg, s16 *out)
{
	u8 buf[2];
	int ret = i2c_smbus_read_i2c_block_data(client, reg, sizeof(buf), buf);

	if (ret < 0)
		return ret;
	if (ret != sizeof(buf))
		return -EIO;
	*out = (s16)((buf[0] << 8) | buf[1]);
	return 0;
}

static int bq2597x_update_bits(struct i2c_client *client, u8 reg, u8 mask, u8 val)
{
	int ret = i2c_smbus_read_byte_data(client, reg);

	if (ret < 0)
		return ret;
	val = (u8)((ret & ~mask) | (val & mask));
	return i2c_smbus_write_byte_data(client, reg, val);
}

static int ln8000_read_adc_pair(struct elish_cp_mon *cp, u8 reg, u8 out[2])
{
	int ret;

	/* 暂停 ADC 刷新再连读高低字节，避免跨周期读到撕裂值（对齐 ln8000_charger.c） */
	ret = bq2597x_update_bits(cp->client, LN8000_REG_TIMER_CTRL, BIT(1), BIT(1));
	if (ret < 0)
		return ret;
	ret = i2c_smbus_read_i2c_block_data(cp->client, reg, 2, out);
	(void)bq2597x_update_bits(cp->client, LN8000_REG_TIMER_CTRL, BIT(1), 0);
	return ret == 2 ? 0 : (ret < 0 ? ret : -EIO);
}

static int ln8000_read_vin_uv(struct elish_cp_mon *cp, int *uv)
{
	u8 sts[2];
	int ret = ln8000_read_adc_pair(cp, LN8000_REG_ADC03_STS, sts);

	if (ret)
		return ret;
	*uv = (((sts[1] & 0x3f) << 4) | ((sts[0] & 0xf0) >> 4)) * 16000;
	return 0;
}

static int ln8000_read_iin_ua(struct elish_cp_mon *cp, int *ua)
{
	u8 sts[2];
	int ret = ln8000_read_adc_pair(cp, LN8000_REG_ADC01_STS, sts);

	if (ret)
		return ret;
	*ua = (((sts[1] & 0x03) << 8) | sts[0]) * 4890;
	return 0;
}

static int ln8000_read_tdie_decic(struct elish_cp_mon *cp, int *decic)
{
	u8 sts[2];
	int raw, ret = ln8000_read_adc_pair(cp, LN8000_REG_ADC07_STS, sts);

	if (ret)
		return ret;
	raw = ((sts[1] & 0x0f) << 6) | ((sts[0] & 0xfc) >> 2);
	*decic = clamp((935 - raw) * 4350 / 1000, -250, 1600);
	return 0;
}

static int ln8000_hw_init_safe(struct elish_cp_mon *cp)
{
	int ret;

	/* V_FLOAT = 4.46V -> 硬件 VBAT OVP = 4.55V；VAC OVP = 12V；IIN OCP = 3.8A/3.5A */
	ret = i2c_smbus_write_byte_data(cp->client, LN8000_REG_V_FLOAT_CTRL,
					LN8000_VFLOAT_4460MV_REG);
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, LN8000_REG_GLITCH_CTRL, 0x0c, 0x08);
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, LN8000_REG_IIN_CTRL, 0x7f,
				  cp->cfg->bus_ocp_reg);
	if (ret < 0)
		return ret;
	/* 使能 VBAT_OVP / VAC_OVP / IIN_OCP 与结温保护，关闭板载未接的 TSBUS/TSBAT NTC */
	ret = bq2597x_update_bits(cp->client, LN8000_REG_FAULT_CTRL,
				  BIT(6) | BIT(5) | BIT(4), 0);
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, LN8000_REG_REGULATION_CTRL,
				  BIT(2) | BIT(1), BIT(2) | BIT(1));
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, LN8000_REG_RECOVERY_CTRL,
				  0xf3, 0x00);
	if (ret < 0)
		return ret;
	/* 初始进入 STANDBY + 2:1 模式 + 490kHz 开关频率（对齐 ln8000_charger.c） */
	ret = bq2597x_update_bits(cp->client, LN8000_REG_SYS_CTRL,
				  0xf0 | LN8000_SYS_CTRL_STANDBY_BIT |
				  LN8000_SYS_CTRL_EN_1TO1_BIT,
				  (0x9 << 4) | LN8000_SYS_CTRL_STANDBY_BIT);
	if (ret < 0)
		return ret;
	/* 禁用内部 WDT（沿用原厂 ln8000_init_device，由 1.5s 闭环与硬件 OVP/OCP/OTP 守护） */
	ret = bq2597x_update_bits(cp->client, LN8000_REG_TIMER_CTRL, BIT(7), 0);
	if (ret < 0)
		return ret;
	/* 开启全通道 ADC 自动采样 */
	ret = bq2597x_update_bits(cp->client, LN8000_REG_ADC_CTRL, 0xf8, 0x18);
	if (ret < 0)
		return ret;
	ret = i2c_smbus_write_byte_data(cp->client, LN8000_REG_ADC_CFG, 0x3e);
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, LN8000_REG_CHARGE_CTRL, BIT(7), BIT(7));
	if (ret < 0)
		return ret;
	ret = i2c_smbus_write_byte_data(cp->client, LN8000_REG_THRESHOLD_CTRL, 0x0e);
	if (ret < 0)
		return ret;
	msleep(30);
	return 0;
}

static int bq2597x_hw_init_safe(struct elish_cp_mon *cp)
{
	int ret;

	if (cp->cfg->is_ln8000)
		return ln8000_hw_init_safe(cp);

	/* BAT_OVP = 4550mV (3475 + 0x2b*25), 使能保护(bit7=0) */
	ret = i2c_smbus_write_byte_data(cp->client, BQ2597X_REG_BAT_OVP,
					BQ2597X_BAT_OVP_4550MV);
	if (ret < 0)
		return ret;
	/* 对齐原厂 elish DTBO：关闭板载未接的 BAT_OCP / BAT_UCP 通道 */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_BAT_OCP, BIT(7), BIT(7));
	if (ret < 0)
		return ret;
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_BAT_UCP, BIT(7), BIT(7));
	if (ret < 0)
		return ret;
	/* BUS_OVP = 12000mV (5950 + 0x79*50), 使能保护(bit7=0) */
	ret = i2c_smbus_write_byte_data(cp->client, BQ2597X_REG_BUS_OVP,
					BQ2597X_BUS_OVP_12000MV);
	if (ret < 0)
		return ret;
	/* BUS_OCP = 3750mA(master)/3500mA(slave), 仅更新 bit7 与 bit3:0，保护 UCP 标志位 */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_BUS_OCP,
				  BQ2597X_BUS_OCP_MASK, cp->cfg->bus_ocp_reg);
	if (ret < 0)
		return ret;
	/* 使能 5s 硬件看门狗 (WD_DIS=0, WD=10b) */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_REG_CTRL, 0x07, 0x02);
	if (ret < 0)
		return ret;
	/* 初始关闭直充 CHG_EN=0，并按原厂 DTBO 关闭未接引脚的 TSBUS/TSBAT/TDIE 硬故障位（结温由软件+ADC 守卫） */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_CHG_CTRL,
				  BQ2597X_CHG_EN_MASK | BQ2597X_THERM_FLT_DIS_MASK,
				  BQ2597X_THERM_FLT_DIS_MASK);
	if (ret < 0)
		return ret;
	/* 使能 VBUS 和结温测量 */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_ADC_DISABLE, BIT(7) | BIT(0), 0);
	if (ret < 0)
		return ret;
	/* 连续采样，IBUS_ADC_DIS 必须为零。 */
	ret = bq2597x_update_bits(cp->client, BQ2597X_REG_ADC_CTRL,
				  BQ2597X_ADC_EN_MASK | BIT(6) | BIT(0), BQ2597X_ADC_EN_MASK);
	if (ret < 0)
		return ret;
	/* 清除上电遗留锁存故障标志并等待首个 ADC 周期就绪 */
	(void)i2c_smbus_read_byte_data(cp->client, BQ2597X_REG_FLT_FLAG);
	msleep(30);
	return 0;
}

static int bq2597x_set_chg_en(struct elish_cp_mon *cp, bool en)
{
	if (!cp)
		return 0;
	if (cp->cfg->is_ln8000)
		return bq2597x_update_bits(cp->client, LN8000_REG_SYS_CTRL,
					   LN8000_SYS_CTRL_STANDBY_BIT |
					   LN8000_SYS_CTRL_EN_1TO1_BIT,
					   en ? 0 : LN8000_SYS_CTRL_STANDBY_BIT);
	return bq2597x_update_bits(cp->client, BQ2597X_REG_CHG_CTRL,
				   BQ2597X_CHG_EN_MASK,
				   en ? BQ2597X_CHG_EN_MASK : 0);
}

static int bq2597x_kick_wd(struct elish_cp_mon *cp)
{
	if (!cp || cp->cfg->is_ln8000)
		return 0;
	/* 重写 WD=5s 刷新硬件看门狗计时器 */
	return bq2597x_update_bits(cp->client, BQ2597X_REG_REG_CTRL, 0x07, 0x02);
}

static int elish_cp_read_ibus_ua(struct elish_cp_mon *cp, int *ua)
{
	s16 raw;
	int ret;

	if (cp->cfg->is_ln8000)
		return ln8000_read_iin_ua(cp, ua);
	ret = elish_cp_read_be16(cp->client, BQ2597X_REG_IBUS_ADC1, &raw);
	if (ret)
		return ret;
	*ua = elish_ibus_ua(cp, raw);
	return 0;
}

static bool bq2597x_safe_for_pps(struct elish_cp_mon *cp)
{
	s16 die;

	if (cp->cfg->is_ln8000) {
		int safety, f1, f2, tdie = 0;

		safety = i2c_smbus_read_byte_data(cp->client, LN8000_REG_SAFETY_STS);
		f1 = i2c_smbus_read_byte_data(cp->client, LN8000_REG_FAULT1_STS);
		f2 = i2c_smbus_read_byte_data(cp->client, LN8000_REG_FAULT2_STS);
		if (safety < 0 || f1 < 0 || f2 < 0 ||
		    (safety & LN8000_MASK_TEMP_MAX_STS) ||
		    (f1 & LN8000_FAULT1_FATAL_MASK) ||
		    (f2 & LN8000_MASK_IIN_OC_DETECTED) ||
		    ln8000_read_tdie_decic(cp, &tdie))
			return false;
		return tdie > 0 && tdie < ELISH_CP_TDIE_MAX_DECIC;
	}

	/* 先看实时状态，再读锁存标志。bit7 是电池过压，读失败也不能继续。 */
	if (i2c_smbus_read_byte_data(cp->client, BQ2597X_REG_FLT_STAT) != 0 ||
	    i2c_smbus_read_byte_data(cp->client, BQ2597X_REG_FLT_FLAG) != 0 ||
	    elish_cp_read_be16(cp->client, BQ2597X_REG_TDIE_ADC1, &die))
		return false;

	/* ADC 未就绪时为零，不能把缺失的温度当成冷机。 */
	return die > 0 && die * 5 < ELISH_CP_TDIE_MAX_DECIC;
}

static struct power_supply *find_tcpm_psy(void)
{
	return power_supply_get_by_name("tcpm-source-psy-c440000.spmi:pmic@2:typec@1500");
}

static int read_dual_battery_raw(int *vbat_min_mv, int *vbat_max_mv,
				 int *tbat_min_decic, int *tbat_max_decic)
{
	static const char * const cells[] = { "bq27z561-0", "bq27z561-1" };
	int vmin = INT_MAX, vmax = 0;
	int tmin = INT_MAX, tmax = INT_MIN;
	unsigned int index;

	/* 两路温度均参与保护。不能把丢失的遥测当成 25°C 或只检查较热的一侧。 */
	for (index = 0; index < ARRAY_SIZE(cells); index++) {
		struct power_supply *cell = power_supply_get_by_name(cells[index]);
		union power_supply_propval voltage, temp;
		int ret, mv;

		if (!cell)
			return -ENODEV;
		ret = power_supply_get_property(cell, POWER_SUPPLY_PROP_VOLTAGE_NOW, &voltage);
		if (!ret)
			ret = power_supply_get_property(cell, POWER_SUPPLY_PROP_TEMP, &temp);
		power_supply_put(cell);
		if (ret)
			return ret;
		mv = voltage.intval / 1000;
		if (mv < 2500 || mv > 5000 || temp.intval < -400 || temp.intval > 1000)
			return -ERANGE;
		vmin = min(vmin, mv);
		vmax = max(vmax, mv);
		tmin = min(tmin, temp.intval);
		tmax = max(tmax, temp.intval);
	}
	*vbat_min_mv = vmin;
	*vbat_max_mv = vmax;
	*tbat_min_decic = tmin;
	*tbat_max_decic = tmax;
	return 0;
}

static int read_dual_battery_mv_and_temp(int *vbat_mv, int *tbat_decic)
{
	int vmin, vmax, tmin, tmax;
	int ret = read_dual_battery_raw(&vmin, &vmax, &tmin, &tmax);

	if (ret)
		return ret;
	if (tmin < ELISH_CP_TBAT_MIN_DECIC || vmin < ELISH_CP_VBAT_MIN_MV)
		return -ERANGE;
	*vbat_mv = vmax;
	*tbat_decic = tmax;
	return 0;
}

static int elish_smb5_update_reg(struct regmap *map, unsigned int reg,
				 unsigned int mask, unsigned int val, bool *changed)
{
	unsigned int cur = 0, next;
	int ret = regmap_read(map, reg, &cur);

	if (ret)
		return ret;
	next = (cur & ~mask) | (val & mask);
	if (next == cur)
		return 0;
	ret = regmap_write(map, reg, next);
	if (!ret && changed)
		*changed = true;
	return ret;
}

static void elish_smb5_sync_jeita(struct elish_cp_mon *cp, struct power_supply *tcpm,
				  bool usb_online, int vbat_max_mv,
				  int tbat_min, int tbat_max)
{
	unsigned int fv_reg, fcc_reg, icl_reg, st = 0;
	union power_supply_propval cmax = {};
	bool chg_en, changed = false;

	if (!cp->smb5_regmap && tcpm && tcpm->dev.parent && tcpm->dev.parent->parent)
		cp->smb5_regmap = dev_get_regmap(tcpm->dev.parent->parent, NULL);
	if (!cp->smb5_regmap)
		return;

	if (tbat_min <= ELISH_JEITA_TOO_COLD_DECIC ||
	    tbat_max >= ELISH_JEITA_TOO_HOT_DECIC) {
		fv_reg = ELISH_SMB5_FV_4100MV_REG;
		fcc_reg = ELISH_SMB5_FCC_800MA_REG;
		chg_en = false;
		cp->smb5_warm_paused = false;
	} else if (tbat_max > ELISH_JEITA_WARM_DECIC) {
		fv_reg = ELISH_SMB5_FV_4100MV_REG;
		fcc_reg = cp->pps_active ? ELISH_SMB5_FCC_500MA_REG : ELISH_SMB5_FCC_1500MA_REG;
		if (vbat_max_mv > ELISH_JEITA_WARM_STOP_MV)
			cp->smb5_warm_paused = true;
		else if (vbat_max_mv <= ELISH_JEITA_WARM_RESUME_MV)
			cp->smb5_warm_paused = false;
		chg_en = !cp->smb5_warm_paused;
	} else if (tbat_min <= ELISH_JEITA_COLD_DECIC) {
		fv_reg = ELISH_SMB5_FV_4450MV_REG;
		fcc_reg = cp->pps_active ? ELISH_SMB5_FCC_500MA_REG : ELISH_SMB5_FCC_800MA_REG;
		chg_en = true;
		cp->smb5_warm_paused = false;
	} else {
		fv_reg = ELISH_SMB5_FV_4450MV_REG;
		fcc_reg = cp->pps_active ? ELISH_SMB5_FCC_500MA_REG : ELISH_SMB5_FCC_3000MA_REG;
		chg_en = true;
		cp->smb5_warm_paused = false;
	}

	/*
	 * 同步 PM8150B USBIN 输入限流 (0x1370)：
	 * - 双电荷泵 PPS 活跃期间按原厂 pd_policy_manager 设为 100mA，由高效率 2:1 直充承担主力；
	 * - 普通 PD / Type-C 供电按 tcpm 协商的 CURRENT_MAX 限幅至 [500, 2800] mA，
	 *   解除上电默认 1500mA 锁死导致的 ~10W 慢充，同时保护电脑 500mA USB 口不过载。
	 */
	if (cp->pps_active) {
		icl_reg = ELISH_SMB5_ICL_PPS_REG;
	} else if (usb_online &&
		   power_supply_get_property(tcpm, POWER_SUPPLY_PROP_CURRENT_MAX, &cmax) == 0 &&
		   cmax.intval > 0) {
		int icl_ma = clamp(cmax.intval / 1000, ELISH_SMB5_ICL_MIN_MA,
				   ELISH_SMB5_ICL_MAX_MA);
		icl_reg = icl_ma / 50;
	} else {
		icl_reg = ELISH_SMB5_ICL_MIN_MA / 50;
	}

	/* 保留 PM8150B 硬件 JEITA (0x1090) 兜底，同步原厂浮充/复充/FCC/USBIN ICL/启停寄存器。 */
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CHGR_RCHG_MSB_REG,
				    0xff, ELISH_SMB5_RCHG_4400MV_MSB, &changed);
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CHGR_RCHG_LSB_REG,
				    0xff, ELISH_SMB5_RCHG_4400MV_LSB, &changed);
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CHGR_FV_CFG_REG,
				    0x7f, fv_reg, &changed);
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CHGR_FCC_CFG_REG,
				    0x7f, fcc_reg, &changed);
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_USBIN_ICL_CFG_REG,
				    0x7f, icl_reg, &changed);
	if (usb_online) {
		/* 对齐 smb5-lib.c SW_OVERRIDE_HC_MODE，确保 0x1370 高流设定在 APSD 后立即生效 */
		(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_USBIN_ICL_OPTIONS_REG,
					    ELISH_SMB5_USBIN_MODE_CHG_BIT,
					    ELISH_SMB5_USBIN_MODE_CHG_BIT, &changed);
		(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_USBIN_LOAD_CFG_REG,
					    ELISH_SMB5_ICL_AFTER_APSD_BIT,
					    ELISH_SMB5_ICL_AFTER_APSD_BIT, &changed);
		(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CMD_ICL_OVERRIDE_REG,
					    ELISH_SMB5_ICL_OVERRIDE_BIT, 0, &changed);
	}
	(void)elish_smb5_update_reg(cp->smb5_regmap, ELISH_SMB5_CHGR_EN_CMD_REG,
				    ELISH_SMB5_CHGR_EN_BIT,
				    chg_en ? ELISH_SMB5_CHGR_EN_BIT : 0, &changed);
	if (changed)
		dev_info(&cp->client->dev,
			 "SMB5 JEITA sync: fv=0x%02x fcc=0x%02x icl=0x%02x en=%d pps=%d vbat=%dmV t=[%d,%d]dC\n",
			 fv_reg, fcc_reg, icl_reg, chg_en, cp->pps_active,
			 vbat_max_mv, tbat_min, tbat_max);

	if (!usb_online || !chg_en || fv_reg != ELISH_SMB5_FV_4450MV_REG) {
		cp->smb5_retrig_done = false;
		return;
	}

	/* 若电芯已在 4.40V 提前进入 TERMINATE_CHARGE，抬高浮充后翻转一次使能位即可续充至满。 */
	if (!cp->smb5_retrig_done && vbat_max_mv < ELISH_SMB5_RETRIG_MAX_MV &&
	    regmap_read(cp->smb5_regmap, ELISH_SMB5_CHGR_STATUS_1_REG, &st) == 0 &&
	    (st & ELISH_SMB5_CHGR_STATUS_MASK) == ELISH_SMB5_CHGR_TERMINATE) {
		if (regmap_write(cp->smb5_regmap, ELISH_SMB5_CHGR_EN_CMD_REG, 0) == 0) {
			msleep(20);
			(void)regmap_write(cp->smb5_regmap, ELISH_SMB5_CHGR_EN_CMD_REG,
					   ELISH_SMB5_CHGR_EN_BIT);
			cp->smb5_retrig_done = true;
			dev_info(&cp->client->dev,
				 "SMB5 re-triggered charge after 4.45V FV raise (vbat=%dmV)\n",
				 vbat_max_mv);
		}
	}
}

static void elish_cp_set_pps_awake(struct elish_cp_mon *cp, bool awake)
{
	if (!cp || cp->pps_awake == awake)
		return;
	/* 仅 67W PPS 闭环活跃期间保活，避免 s2idle 破坏 10s PPS 合同与 5s 硬件看门狗。 */
	if (awake)
		pm_stay_awake(&cp->client->dev);
	else
		pm_relax(&cp->client->dev);
	cp->pps_awake = awake;
}

static void elish_cp_stop_pps(struct elish_cp_mon *master, struct power_supply *tcpm,
			      const char *reason)
{
	union power_supply_propval val = { .intval = 1 };

	bq2597x_set_chg_en(g_bq_slave, false);
	bq2597x_set_chg_en(master, false);
	if (master->pps_active && tcpm)
		power_supply_set_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &val);
	if (master->cp_active || master->pps_active)
		dev_info(&master->client->dev, "stopped 67W PPS charge pump (%s)\n", reason);
	master->cp_active = false;
	master->pps_active = false;
	master->req_mv = 0;
	master->req_ma = 0;
	master->low_curr_cnt = 0;
	master->low_vbus_cnt = 0;
	master->last_pps_req_jiffies = 0;
	master->last_log_jiffies = 0;
	elish_cp_set_pps_awake(master, false);
	if (tcpm) {
		union power_supply_propval st_on = {};
		int vmin_mv = 0, vmax_mv = 0, tmin = 250, tmax = 250;
		bool on = (power_supply_get_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &st_on) == 0 &&
			   st_on.intval > 0);
		if (read_dual_battery_raw(&vmin_mv, &vmax_mv, &tmin, &tmax) == 0)
			elish_smb5_sync_jeita(master, tcpm, on, vmax_mv, tmin, tmax);
	}
}

static void elish_cp_pps_work(struct work_struct *work)
{
	struct elish_cp_mon *cp = container_of(work, struct elish_cp_mon, pps_work.work);
	struct power_supply *tcpm = find_tcpm_psy();
	union power_supply_propval online = {}, vmax = {}, cmax = {}, setv = {};
	int vbat_mv = 0, tbat = 250, target_mv, target_ma, max_ma;
	int vbat_min_mv = 0, tbat_min = 250;
	int ibus_m_ua = 0, ibus_s_ua = 0, ibus_m = 0, ibus_s = 0;
	int total_ibus, v_min_mv, v_max_mv, step_mv = 0;
	unsigned long next_ms = ELISH_CP_IDLE_POLL_MS;

	mutex_lock(&cp->lock);
	mutex_lock(&elish_slave_lock);

	if (!tcpm) {
		if (cp->pps_active)
			elish_cp_stop_pps(cp, NULL, "lost TCPM");
		goto out_resched;
	}
	/* 读取失败要停止直充，但不是用户拔线，不能触发下一轮插入动画。 */
	if (power_supply_get_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &online) < 0) {
		elish_cp_stop_pps(cp, tcpm, "TCPM status unavailable");
		goto out_put;
	}

	/* 无论 5V USB 还是快充都持续同步 PM8150B 4.45V 浮充与 JEITA 温控，遥测异常绝不抬压。 */
	if (read_dual_battery_raw(&vbat_min_mv, &vbat_mv, &tbat_min, &tbat) == 0)
		elish_smb5_sync_jeita(cp, tcpm, !!online.intval, vbat_mv, tbat_min, tbat);

	if (cp->pps_active && !g_bq_slave) {
		elish_cp_stop_pps(cp, tcpm, "lost slave pump");
		goto out_put;
	}

	if (!fast_charge_enable) {
		elish_cp_stop_pps(cp, tcpm, "disabled");
		goto out_put;
	}
	if (!online.intval) {
		cp->pps_probed = false;
		cp->detected_pps_w = 0;
		cp->mi_pd_auth = false;
		cp->pps_eagain_cnt = 0;
		elish_cp_stop_pps(cp, tcpm, "usb offline");
		elish_emit_qc_uevent(cp);
		goto out_put;
	}

	if (read_dual_battery_mv_and_temp(&vbat_mv, &tbat) < 0) {
		elish_cp_stop_pps(cp, tcpm, "cell telemetry unavailable or out of range");
		goto out_put;
	}

	/* 若 tcpm 协商上限变化（如快速拔掉电脑线改插快充头），自动重置 pps_probed；
	 * 已探测到 67W APDO 后仅在物理拔线(online==0)时清零，避免高电量涓流退回固定档时掉标。
	 */
	if (power_supply_get_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_MAX, &vmax) == 0 &&
	    power_supply_get_property(tcpm, POWER_SUPPLY_PROP_CURRENT_MAX, &cmax) == 0) {
		if (vmax.intval != cp->last_vmax_uv || cmax.intval != cp->last_cmax_ua) {
			cp->last_vmax_uv = vmax.intval;
			cp->last_cmax_ua = cmax.intval;
			if (cp->detected_pps_w == 0)
				cp->pps_probed = false;
		}
	}

	/*
	 * 仅当充电头已协商出 >=9V（或 >=18W）PD 能力时，才探测一次 PPS APDO：
	 * 电脑 5V USB 口绝不调用 tcpm_pps_activate，避免开机早期干扰 USB-C/ADB。
	 * 不为显示图标而在涓流或温度不合适时切换供电合同。
	 */
	if (!cp->pps_active && !cp->pps_probed) {
		bool allow_cp = (vbat_mv >= ELISH_CP_VBAT_MIN_MV &&
				 vbat_mv <= ELISH_CP_VBAT_START_MAX_MV &&
				 tbat >= ELISH_CP_TBAT_MIN_DECIC &&
				 tbat <= ELISH_CP_TBAT_MAX_DECIC);
		int fixed_w = (cp->last_vmax_uv > 0 && cp->last_cmax_ua > 0)
			      ? (int)div64_u64((u64)cp->last_vmax_uv * (u64)cp->last_cmax_ua,
					       1000000000000ULL)
			      : 0;

		if (!g_bq_slave || !allow_cp || (cp->last_vmax_uv < 9000000 && fixed_w < 18)) {
			/* 5V 阶段可能仍在等待 PD Source_Capabilities，不锁死 pps_probed */
			elish_emit_qc_uevent(cp);
			goto out_put;
		}

		cp->pps_probed = true;
		setv.intval = 2; /* tcpm POWER_SUPPLY_ONLINE PPS mode */
		{
			int pps_ret = power_supply_set_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &setv);

			if (pps_ret == 0) {
				int pps_w = 0;

				if (power_supply_get_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_MAX, &vmax) == 0 &&
				    power_supply_get_property(tcpm, POWER_SUPPLY_PROP_CURRENT_MAX, &cmax) == 0 &&
				    vmax.intval > 0 && cmax.intval > 0) {
					pps_w = (int)div64_u64((u64)vmax.intval * (u64)cmax.intval,
							       1000000000000ULL);
				}
				cp->detected_pps_w = pps_w;
				dev_info(&cp->client->dev,
					 "PPS APDO detected (%dW, vmax=%duV imax=%duA, allow_cp=%d vbat=%dmV)\n",
					 cp->detected_pps_w, vmax.intval, cmax.intval, allow_cp, vbat_mv);
				cp->pps_active = true;
				elish_cp_set_pps_awake(cp, true);
				cp->req_mv = clamp((vbat_mv * 2) + 240, ELISH_CP_PPS_MIN_MV, ELISH_CP_PPS_MAX_MV);
				cp->req_mv = (cp->req_mv / 20) * 20;
				cp->req_ma = ELISH_CP_PPS_INIT_MA;
				cp->low_curr_cnt = 0;
				cp->last_pps_req_jiffies = jiffies;

				if (bq2597x_hw_init_safe(cp) ||
				    (g_bq_slave && bq2597x_hw_init_safe(g_bq_slave))) {
					elish_cp_stop_pps(cp, tcpm, "pump init failed");
					goto out_put;
				}
				/* 开启双电荷泵前立刻将 SMB5 主充降至 100mA/500mA，避免主充与 2:1 泵争流 */
				elish_smb5_sync_jeita(cp, tcpm, true, vbat_mv, tbat_min, tbat);
				elish_emit_qc_uevent(cp);
			} else if ((pps_ret == -EAGAIN ||
				    (cp->mi_pd_auth && pps_ret == -EOPNOTSUPP)) &&
				   cp->pps_eagain_cnt < 6) {
				/* 认证后等待 250ms 延迟发出的 Get_Source_Cap 与重协商完成，300ms 后自动重试 */
				cp->pps_probed = false;
				cp->pps_eagain_cnt++;
				next_ms = 300;
				dev_info(&cp->client->dev,
					 "PPS probe pending (%d #%d), retrying in 300ms\n",
					 pps_ret, cp->pps_eagain_cnt);
				goto out_put;
			} else {
				dev_info(&cp->client->dev,
					 "PPS probe returned %d (fixed vmax=%duV imax=%duA)\n",
					 pps_ret, cp->last_vmax_uv, cp->last_cmax_ua);
				elish_emit_qc_uevent(cp);
				goto out_put;
			}
		}
	}

	if (!cp->pps_active)
		goto out_put;

	if (vbat_mv < ELISH_CP_VBAT_MIN_MV || vbat_mv >= ELISH_CP_VBAT_STOP_MV ||
	    tbat < ELISH_CP_TBAT_MIN_DECIC || tbat > ELISH_CP_TBAT_MAX_DECIC) {
		elish_cp_stop_pps(cp, tcpm, "vbat/tbat out of range");
		goto out_put;
	}

	/* 检查硬件故障标志与芯片结温 */
	if (!bq2597x_safe_for_pps(cp) || !bq2597x_safe_for_pps(g_bq_slave)) {
		elish_cp_stop_pps(cp, tcpm, "hw fault or over-temp");
		goto out_put;
	}

	/* 查询充电头当前 PPS 上限并计算闭环目标电压与电流 */
	/* 合同丢失时不能以上次的电流或驱动最大值替代。 */
	if (power_supply_get_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &online) ||
	    online.intval != 2 ||
	    power_supply_get_property(tcpm, POWER_SUPPLY_PROP_CURRENT_MAX, &cmax) ||
	    power_supply_get_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_MAX, &vmax) ||
	    cmax.intval < 50000 || vmax.intval < ELISH_CP_PPS_MIN_MV * 1000) {
		elish_cp_stop_pps(cp, tcpm, "invalid PPS limits");
		goto out_put;
	}
	max_ma = min(ELISH_CP_PPS_MAX_MA, cmax.intval / 50000 * 50);
	if (tbat >= ELISH_CP_TBAT_COOL_DECIC)
		max_ma = min(max_ma, ELISH_CP_PPS_WARM_MA);
	else if (tbat >= ELISH_CP_TBAT_MID_DECIC)
		max_ma = min(max_ma, ELISH_CP_PPS_MID_MA);

	v_min_mv = max(ELISH_CP_PPS_MIN_MV, (vbat_mv * 2) + 100);
	v_max_mv = min(min(vmax.intval / 1000, ELISH_CP_PPS_MAX_MV), (vbat_mv * 2) + 2400);
	if (v_max_mv < v_min_mv)
		v_max_mv = v_min_mv;

	/*
	 * 2:1 电荷泵是定比直充，必须按实测 IBUS 与双电芯最大 VBAT 闭环步进调压，
	 * 才能克服线阻与芯片内阻压降推出真实高功率，同时在 4.425V 平滑 CV 限流严守 <=4.45V。
	 */
	if (!cp->cp_active) {
		target_mv = clamp((vbat_mv * 2) + 300, v_min_mv, v_max_mv);
		target_ma = max_ma;
	} else {
		if (elish_cp_read_ibus_ua(cp, &ibus_m_ua) ||
		    elish_cp_read_ibus_ua(g_bq_slave, &ibus_s_ua)) {
			elish_cp_stop_pps(cp, tcpm, "pump current unavailable");
			goto out_put;
		}
		ibus_m = max(ibus_m_ua, 0) / 1000;
		ibus_s = max(ibus_s_ua, 0) / 1000;
		total_ibus = ibus_m + ibus_s;

		if (vbat_mv >= 4440) {
			step_mv = -60;
		} else if (vbat_mv >= ELISH_CP_CV_TARGET_MV) {
			step_mv = -20;
		} else if (total_ibus > max_ma + 150 ||
			   ibus_m > ELISH_CP_PUMP_M_MAX_MA ||
			   ibus_s > ELISH_CP_PUMP_S_MAX_MA) {
			step_mv = -40;
		} else if (total_ibus > max_ma + 50 ||
			   ibus_m > ELISH_CP_PUMP_M_MAX_MA - 150 ||
			   ibus_s > ELISH_CP_PUMP_S_MAX_MA - 150) {
			step_mv = -20;
		} else if (total_ibus < max_ma - 200 && vbat_mv < 4415) {
			int deficit = max_ma - total_ibus;

			step_mv = (deficit >= 1500) ? 120 : ((deficit >= 600) ? 60 : 20);
		} else {
			step_mv = 0;
		}
		target_mv = clamp(cp->req_mv + step_mv, v_min_mv, v_max_mv);
		target_ma = max_ma;
	}
	target_mv = (target_mv / 20) * 20;

	/*
	 * USB-PD 3.0 要求 PPS 模式下每 <=10s 续发一次请求；
	 * 电压变化时立刻下发，稳态期间每 6s 续发一次电压请求以维持 PPS 合同。
	 */
	if (target_mv != cp->req_mv || !cp->cp_active ||
	    (cp->cp_active &&
	     time_after_eq(jiffies,
			   cp->last_pps_req_jiffies +
			   msecs_to_jiffies(ELISH_CP_PPS_KEEPALIVE_MS)))) {
		setv.intval = target_mv * 1000;
		if (power_supply_set_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_NOW, &setv) < 0) {
			elish_cp_stop_pps(cp, tcpm, "pps set voltage failed");
			goto out_put;
		}
		cp->req_mv = target_mv;
		cp->last_pps_req_jiffies = jiffies;
	}
	if (target_ma != cp->req_ma || !cp->cp_active) {
		setv.intval = target_ma * 1000;
		if (power_supply_set_property(tcpm, POWER_SUPPLY_PROP_CURRENT_NOW, &setv) < 0) {
			elish_cp_stop_pps(cp, tcpm, "pps set current failed");
			goto out_put;
		}
		cp->req_ma = target_ma;
		cp->last_pps_req_jiffies = jiffies;
	}

	/* 刷新双电荷泵 5s 看门狗并并联开启主/从双泵以减半内阻与发热 */
	if (bq2597x_kick_wd(cp) || bq2597x_kick_wd(g_bq_slave) ||
	    (!cp->cp_active && bq2597x_set_chg_en(cp, true)) ||
	    bq2597x_set_chg_en(g_bq_slave, target_ma >= ELISH_CP_SLAVE_ON_MA)) {
		elish_cp_stop_pps(cp, tcpm, "pump control failed");
		goto out_put;
	}
	if (!cp->cp_active) {
		cp->cp_active = true;
		cp->last_log_jiffies = 0;
		next_ms = ELISH_CP_POLL_MS;
		goto out_put;
	}

	/* 限频输出 10s 遥测便于核查真实功率与 CV 控压行为 */
	if (!cp->last_log_jiffies ||
	    time_after_eq(jiffies,
			  cp->last_log_jiffies + msecs_to_jiffies(ELISH_CP_LOG_INTERVAL_MS))) {
		dev_info(&cp->client->dev,
			 "PPS loop: req=%dmV/%dmA ibus=%d+%d=%dmA (~%dW) vbat=%dmV tbat=%ddC\n",
			 cp->req_mv, cp->req_ma, ibus_m, ibus_s, total_ibus,
			 (cp->req_mv * total_ibus) / 1000000, vbat_mv, tbat);
		cp->last_log_jiffies = jiffies;
	}

	/* 满充尾段电流过低或顶压仍无电流时自动退出直充并立刻恢复 SMB5 普通 PD 充电 */
	if (vbat_mv >= 4380 && total_ibus < 700) {
		if (++cp->low_curr_cnt >= 6) {
			elish_cp_stop_pps(cp, tcpm, "taper current reached");
			goto out_put;
		}
	} else {
		cp->low_curr_cnt = 0;
	}
	if (cp->req_mv >= v_max_mv - 40 && total_ibus < 500) {
		if (++cp->low_vbus_cnt >= 10) {
			elish_cp_stop_pps(cp, tcpm, "pump current too low");
			goto out_put;
		}
	} else {
		cp->low_vbus_cnt = 0;
	}

	next_ms = ELISH_CP_POLL_MS;

out_put:
	power_supply_put(tcpm);
out_resched:
	mutex_unlock(&elish_slave_lock);
	mutex_unlock(&cp->lock);
	if (cp->wq)
		queue_delayed_work(cp->wq, &cp->pps_work, msecs_to_jiffies(next_ms));
}

static enum power_supply_property elish_cp_props[] = {
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW,
	POWER_SUPPLY_PROP_TEMP,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
};

static int elish_cp_get_property(struct power_supply *psy,
				 enum power_supply_property psp,
				 union power_supply_propval *val)
{
	struct elish_cp_mon *cp = power_supply_get_drvdata(psy);
	s16 raw16;
	int ret;

	switch (psp) {
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = 1;
		return 0;

	case POWER_SUPPLY_PROP_ONLINE:
		if (cp->cfg->is_ln8000) {
			ret = i2c_smbus_read_byte_data(cp->client, LN8000_REG_SYS_STS);
			if (ret < 0)
				return ret;
			val->intval = !!(ret & LN8000_SYS_STS_SWITCHING_MASK);
		} else {
			ret = i2c_smbus_read_byte_data(cp->client, BQ2597X_REG_CHG_CTRL);
			if (ret < 0)
				return ret;
			val->intval = !!(ret & BQ2597X_CHG_EN_MASK);
		}
		return 0;

	case POWER_SUPPLY_PROP_VOLTAGE_NOW:
		if (cp->cfg->is_ln8000)
			return ln8000_read_vin_uv(cp, &val->intval);
		ret = elish_cp_read_be16(cp->client, BQ2597X_REG_VBUS_ADC1, &raw16);
		if (ret < 0)
			return ret;
		val->intval = raw16 * (elish_is_sc8551(cp) ? 3750 : 1000);
		return 0;

	case POWER_SUPPLY_PROP_CURRENT_NOW:
		if (cp->cfg->is_ln8000)
			return ln8000_read_iin_ua(cp, &val->intval);
		ret = elish_cp_read_be16(cp->client, BQ2597X_REG_IBUS_ADC1, &raw16);
		if (ret < 0)
			return ret;
		val->intval = elish_ibus_ua(cp, raw16);
		return 0;

	case POWER_SUPPLY_PROP_TEMP:
		if (cp->cfg->is_ln8000)
			return ln8000_read_tdie_decic(cp, &val->intval);
		ret = elish_cp_read_be16(cp->client, BQ2597X_REG_TDIE_ADC1, &raw16);
		if (ret < 0)
			return ret;
		val->intval = (int)raw16 * 5;
		return 0;

	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = cp->model_name;
		return 0;

	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = cp->cfg->manufacturer;
		return 0;

	default:
		return -EINVAL;
	}
}

/*
 * 小米 HyperOS 原生快充协议弹窗接口 (/sys/class/qcom-battery/)：
 * 原厂 vendor.xiaomi.hardware.micharge@1.0-service 通过读取此目录向
 * MiuiChargeManager / MiuiChargeController 上报快充协议与瓦数。
 * 直接根据 tcpm-source-psy 当前协商出的 USB-PD / PPS 能力计算，无论电量是否
 * 进入涓流区间均可秒级触发原生快充图标与弹窗。
 */
struct elish_qc_info {
	bool online_valid;
	int online;
	int usb_type;
	int power_w;
	int apdo_w;
	int quick_charge_type;
	int pd_verifed;
	int fastchg_mode;
	const char *real_type;
};

static void elish_query_qc_info(struct elish_qc_info *info)
{
	struct power_supply *tcpm;
	union power_supply_propval val;
	int vmax_uv = 0, imax_ua = 0, vnow_uv = 0;
	int max_w = 0, verified_apdo_w = 0;
	bool authenticated = false, pps_active = false;

	memset(info, 0, sizeof(*info));
	info->real_type = "Unknown";

	mutex_lock(&g_cp_list_lock);
	if (g_bq_master)
		authenticated = READ_ONCE(g_bq_master->mi_pd_auth);
	mutex_unlock(&g_cp_list_lock);

	tcpm = find_tcpm_psy();
	if (!tcpm)
		return;

	/* TCPM 的固定 PD (1) 与 PPS (2) 是同一条已连接电源线。 */
	if (!power_supply_get_property(tcpm, POWER_SUPPLY_PROP_ONLINE, &val)) {
		info->online_valid = true;
		info->online = !!val.intval;
		pps_active = val.intval == 2;
	}
	if (!power_supply_get_property(tcpm, POWER_SUPPLY_PROP_USB_TYPE, &val))
		info->usb_type = val.intval;
	if (!power_supply_get_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_MAX, &val))
		vmax_uv = val.intval;
	if (!power_supply_get_property(tcpm, POWER_SUPPLY_PROP_CURRENT_MAX, &val))
		imax_ua = val.intval;
	if (!power_supply_get_property(tcpm, POWER_SUPPLY_PROP_VOLTAGE_NOW, &val))
		vnow_uv = val.intval;
	if (authenticated)
		verified_apdo_w = tcpm_get_verified_apdo_max_watt(tcpm);
	power_supply_put(tcpm);

	if (!info->online)
		return;

	if (vmax_uv <= 0)
		vmax_uv = vnow_uv;
	if (vmax_uv > 0 && imax_ua > 0)
		max_w = (int)div64_u64((u64)vmax_uv * (u64)imax_ua, 1000000000000ULL);

	/* PD_PPS 表示电源支持 APDO，不代表已进入 PPS 或通过小米认证。 */
	if (info->usb_type != POWER_SUPPLY_USB_TYPE_PD &&
	    info->usb_type != POWER_SUPPLY_USB_TYPE_PD_PPS) {
		info->real_type = "USB";
		return;
	}
	info->real_type = "USB_PD";
	if (pps_active) {
		info->power_w = max_w;
		info->apdo_w = max_w;
	} else if (authenticated && verified_apdo_w > max_w) {
		/*
		 * 满电/高电压涓流或温控区间不切换 PD 合同、不开启电荷泵，
		 * 仅只读上报已通过小米认证并真实收到的 <=11V PPS APDO 能力以对齐原厂图标。
		 */
		info->power_w = verified_apdo_w;
		info->apdo_w = verified_apdo_w;
	} else {
		info->power_w = max_w;
		info->apdo_w = 0;
	}
	info->pd_verifed = authenticated;
	info->fastchg_mode = info->power_w >= 18;
	if (info->fastchg_mode)
		info->quick_charge_type = info->power_w >= 50 ? 4 : (info->power_w >= 27 ? 2 : 1);
}

static ssize_t quick_charge_type_show(const struct class *cls,
				      const struct class_attribute *attr,
				      char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.quick_charge_type);
}
static CLASS_ATTR_RO(quick_charge_type);

static ssize_t real_type_show(const struct class *cls,
			      const struct class_attribute *attr,
			      char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%s\n", info.real_type);
}
static CLASS_ATTR_RO(real_type);

static ssize_t power_max_show(const struct class *cls,
			      const struct class_attribute *attr,
			      char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.power_w);
}
static CLASS_ATTR_RO(power_max);

static ssize_t apdo_max_show(const struct class *cls,
			     const struct class_attribute *attr,
			     char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.apdo_w);
}
static CLASS_ATTR_RO(apdo_max);

static ssize_t pd_verifed_show(const struct class *cls,
			       const struct class_attribute *attr,
			       char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.pd_verifed);
}
static CLASS_ATTR_RO(pd_verifed);

static ssize_t fastchg_mode_show(const struct class *cls,
				 const struct class_attribute *attr,
				 char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.fastchg_mode);
}
static CLASS_ATTR_RO(fastchg_mode);

static ssize_t authentic_show(const struct class *cls,
			      const struct class_attribute *attr,
			      char *buf)
{
	return sysfs_emit(buf, "1\n");
}
static CLASS_ATTR_RO(authentic);

static ssize_t soc_decimal_show(const struct class *cls,
				const struct class_attribute *attr,
				char *buf)
{
	return sysfs_emit(buf, "0\n");
}
static CLASS_ATTR_RO(soc_decimal);

static ssize_t soc_decimal_rate_show(const struct class *cls,
				     const struct class_attribute *attr,
				     char *buf)
{
	return sysfs_emit(buf, "10\n");
}
static CLASS_ATTR_RO(soc_decimal_rate);

static ssize_t soh_show(const struct class *cls,
			const struct class_attribute *attr,
			char *buf)
{
	struct power_supply *bat;
	union power_supply_propval full, design;
	int soh = 100;

	bat = power_supply_get_by_name("battery");
	if (bat) {
		if (!power_supply_get_property(bat, POWER_SUPPLY_PROP_CHARGE_FULL, &full) &&
		    !power_supply_get_property(bat, POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN, &design) &&
		    design.intval > 0 && full.intval > 0) {
			soh = (int)div64_u64((u64)full.intval * 100ULL + (u64)design.intval / 2,
					     (u64)design.intval);
			soh = clamp(soh, 1, 100);
		}
		power_supply_put(bat);
	}
	return sysfs_emit(buf, "%d\n", soh);
}
static CLASS_ATTR_RO(soh);

static ssize_t reverse_pen_soc_show(const struct class *cls,
				    const struct class_attribute *attr,
				    char *buf)
{
	struct power_supply *pen;
	union power_supply_propval val;
	int soc = 255;

	pen = power_supply_get_by_name("pen-wpc-p9418");
	if (pen) {
		if (!power_supply_get_property(pen, POWER_SUPPLY_PROP_CAPACITY, &val))
			soc = val.intval;
		power_supply_put(pen);
	}
	return sysfs_emit(buf, "%d\n", soc);
}
static CLASS_ATTR_RO(reverse_pen_soc);

static ssize_t reverse_chg_mode_show(const struct class *cls,
				     const struct class_attribute *attr,
				     char *buf)
{
	struct power_supply *pen;
	union power_supply_propval val;
	int active = 0;

	pen = power_supply_get_by_name("pen-wpc-p9418");
	if (pen) {
		if (!power_supply_get_property(pen, POWER_SUPPLY_PROP_STATUS, &val) &&
		    val.intval == POWER_SUPPLY_STATUS_CHARGING)
			active = 1;
		power_supply_put(pen);
	}
	return sysfs_emit(buf, "%d\n", active);
}
static CLASS_ATTR_RO(reverse_chg_mode);

static struct attribute *qcom_battery_attrs[] = {
	&class_attr_quick_charge_type.attr,
	&class_attr_real_type.attr,
	&class_attr_power_max.attr,
	&class_attr_apdo_max.attr,
	&class_attr_pd_verifed.attr,
	&class_attr_fastchg_mode.attr,
	&class_attr_authentic.attr,
	&class_attr_soc_decimal.attr,
	&class_attr_soc_decimal_rate.attr,
	&class_attr_soh.attr,
	&class_attr_reverse_pen_soc.attr,
	&class_attr_reverse_chg_mode.attr,
	NULL,
};
ATTRIBUTE_GROUPS(qcom_battery);

static const struct class qcom_battery_class = {
	.name = "qcom-battery",
	.class_groups = qcom_battery_groups,
};
static bool qcom_battery_registered;

/*
 * 原厂 micharge@1.0-service 读取瓦数与认证状态时访问 /sys/class/power_supply/usb/
 * 下的 power_max / apdo_max / pd_authentication / real_type / quick_charge_type。
 * 此处注册只读辅助节点（online 恒为 0，不干扰 healthd 电源判定）。
 */
static ssize_t usb_power_max_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.power_w);
}
static DEVICE_ATTR(power_max, 0444, usb_power_max_show, NULL);

static ssize_t usb_apdo_max_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.apdo_w);
}
static DEVICE_ATTR(apdo_max, 0444, usb_apdo_max_show, NULL);

static ssize_t usb_pd_authentication_show(struct device *dev,
					  struct device_attribute *attr,
					  char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.pd_verifed);
}

static ssize_t usb_pd_authentication_store(struct device *dev,
					   struct device_attribute *attr,
					   const char *buf, size_t count)
{
	struct elish_cp_mon *cp = g_bq_master;
	int val = 0;

	if (kstrtoint(buf, 10, &val) < 0)
		return -EINVAL;
	if (cp) {
		mutex_lock(&cp->lock);
		cp->mi_pd_auth = !!val;
		if (cp->mi_pd_auth) {
			/* batterysecret 认证通过：重置 pps_probed，350ms 后立刻探测新解锁的 67W APDO */
			cp->pps_probed = false;
			cp->pps_eagain_cnt = 0;
			if (cp->wq)
				mod_delayed_work(cp->wq, &cp->pps_work, msecs_to_jiffies(350));
		}
		mutex_unlock(&cp->lock);
		dev_info(&cp->client->dev, "batterysecret pd_authentication=%d\n", val);
	}
	return count;
}
static DEVICE_ATTR(pd_authentication, 0664, usb_pd_authentication_show,
		   usb_pd_authentication_store);

static ssize_t usb_real_type_show(struct device *dev,
				  struct device_attribute *attr, char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%s\n", info.real_type);
}
static DEVICE_ATTR(real_type, 0444, usb_real_type_show, NULL);

static ssize_t usb_quick_charge_type_show(struct device *dev,
					  struct device_attribute *attr,
					  char *buf)
{
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	return sysfs_emit(buf, "%d\n", info.quick_charge_type);
}
static DEVICE_ATTR(quick_charge_type, 0444, usb_quick_charge_type_show, NULL);

static struct attribute *elish_usb_psy_attrs[] = {
	&dev_attr_power_max.attr,
	&dev_attr_apdo_max.attr,
	&dev_attr_pd_authentication.attr,
	&dev_attr_real_type.attr,
	&dev_attr_quick_charge_type.attr,
	NULL,
};
ATTRIBUTE_GROUPS(elish_usb_psy);

static enum power_supply_property elish_usb_psy_props[] = {
	POWER_SUPPLY_PROP_ONLINE,
};

static int elish_usb_psy_get_prop(struct power_supply *psy,
				  enum power_supply_property psp,
				  union power_supply_propval *val)
{
	if (psp == POWER_SUPPLY_PROP_ONLINE) {
		struct power_supply *tcpm = find_tcpm_psy();
		int ret;

		if (!tcpm)
			return -ENODEV;
		ret = power_supply_get_property(tcpm, POWER_SUPPLY_PROP_ONLINE, val);
		power_supply_put(tcpm);
		if (ret)
			return ret;
		val->intval = !!val->intval;
		return 0;
	}
	return -EINVAL;
}

/*
 * 向 MiuiBatteryServiceImpl 发送 POWER_SUPPLY_QUICK_CHARGE_TYPE uevent，
 * 触发系统立即广播 miui.intent.action.ACTION_QUICK_CHARGE_TYPE 显示原生快充弹窗。
 */
static void elish_emit_qc_uevent(struct elish_cp_mon *cp)
{
	struct elish_qc_info info;
	char qc_buf[48];
	char *envp[] = { qc_buf, "POWER_SUPPLY_SOC_DECIMAL=0",
			 "POWER_SUPPLY_SOC_DECIMAL_RATE=10", NULL };

	if (!cp || !cp->usb_psy)
		return;

	elish_query_qc_info(&info);
	if (!info.online_valid ||
	    (info.quick_charge_type == cp->last_qc_type &&
	     info.online == cp->last_qc_online))
		return;

	/* 电源核心会填充 NAME 和 ONLINE。泵没开启不代表 USB 断开。 */
	snprintf(qc_buf, sizeof(qc_buf), "POWER_SUPPLY_QUICK_CHARGE_TYPE=%d",
		 info.quick_charge_type);
	if (kobject_uevent_env(&cp->usb_psy->dev.kobj, KOBJ_CHANGE, envp))
		return;

	cp->last_qc_type = info.quick_charge_type;
	cp->last_qc_online = info.online;
	dev_info(&cp->client->dev,
		 "qc uevent: online=%d qc_type=%d power=%dW apdo=%dW real=%s\n",
		 info.online, info.quick_charge_type, info.power_w,
		 info.apdo_w, info.real_type);
}

static void elish_cp_qc_notify_work(struct work_struct *work)
{
	struct elish_cp_mon *cp = container_of(work, struct elish_cp_mon, qc_notify_work);
	struct elish_qc_info info;

	elish_query_qc_info(&info);
	if (!info.online_valid)
		return;
	if (!info.online) {
		mutex_lock(&cp->lock);
		cp->pps_probed = false;
		cp->detected_pps_w = 0;
		cp->mi_pd_auth = false;
		cp->pps_eagain_cnt = 0;
		mutex_unlock(&cp->lock);
	}
	elish_emit_qc_uevent(cp);
	/* 插入或 PD 协商变化时及时调度 pps_work 同步 SMB5 USBIN ICL（含 5V 3A 充电头） */
	if (cp->wq)
		mod_delayed_work(cp->wq, &cp->pps_work, msecs_to_jiffies(150));
}

static int elish_cp_psy_cb(struct notifier_block *nb,
			   unsigned long event, void *data)
{
	struct elish_cp_mon *cp = container_of(nb, struct elish_cp_mon, psy_nb);
	struct power_supply *psy = data;

	if (event == PSY_EVENT_PROP_CHANGED && psy &&
	    psy->desc && psy->desc->type == POWER_SUPPLY_TYPE_USB && cp->wq)
		queue_work(cp->wq, &cp->qc_notify_work);
	return NOTIFY_OK;
}

static int elish_cp_probe(struct i2c_client *client)
{
	const struct elish_cp_chip_cfg *cfg;
	struct power_supply_config psy_cfg = {};
	struct elish_cp_mon *cp;
	int id;

	cfg = of_device_get_match_data(&client->dev);
	if (!cfg)
		return -EINVAL;

	if (cfg->is_ln8000) {
		id = i2c_smbus_read_byte_data(client, LN8000_REG_DEVICE_ID);
		if (id < 0 || id != LN8000_DEVICE_ID_VAL)
			return -ENODEV;
	} else {
		id = i2c_smbus_read_byte_data(client, BQ2597X_REG_PART_INFO);
		if (id < 0)
			return -ENODEV;
		if (id != BQ2597X_PART_ID_BQ25970 &&
		    id != BQ2597X_PART_ID_SC8551 &&
		    id != BQ2597X_PART_ID_SC8551A)
			return -ENODEV;
	}

	cp = devm_kzalloc(&client->dev, sizeof(*cp), GFP_KERNEL);
	if (!cp)
		return -ENOMEM;

	mutex_init(&cp->lock);
	cp->client = client;
	cp->cfg = cfg;
	cp->chip_id = (u8)id;
	if (cfg->is_ln8000)
		cp->model_name = "LN8000";
	else if (id == BQ2597X_PART_ID_SC8551A)
		cp->model_name = "SC8551A";
	else if (id == BQ2597X_PART_ID_SC8551)
		cp->model_name = "SC8551";
	else
		cp->model_name = "BQ25970";

	bq2597x_hw_init_safe(cp);

	cp->psy_desc.name = cfg->psy_name;
	cp->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
	cp->psy_desc.properties = elish_cp_props;
	cp->psy_desc.num_properties = ARRAY_SIZE(elish_cp_props);
	cp->psy_desc.get_property = elish_cp_get_property;

	psy_cfg.drv_data = cp;
	psy_cfg.fwnode = dev_fwnode(&client->dev);

	cp->psy = devm_power_supply_register(&client->dev, &cp->psy_desc, &psy_cfg);
	if (IS_ERR(cp->psy))
		return PTR_ERR(cp->psy);

	i2c_set_clientdata(client, cp);
	INIT_DELAYED_WORK(&cp->pps_work, elish_cp_pps_work);
	INIT_WORK(&cp->qc_notify_work, elish_cp_qc_notify_work);
	cp->last_qc_type = -1;
	cp->last_qc_online = -1;

	if (cfg->is_master) {
		mutex_lock(&g_cp_list_lock);
		g_bq_master = cp;
		mutex_unlock(&g_cp_list_lock);
	} else {
		mutex_lock(&elish_slave_lock);
		g_bq_slave = cp;
		mutex_unlock(&elish_slave_lock);
	}

	if (cfg->is_master) {
		if (!qcom_battery_registered) {
			if (!class_register(&qcom_battery_class))
				qcom_battery_registered = true;
		}
		if (!cp->usb_psy) {
			struct power_supply_config usb_cfg = {
				.drv_data = cp,
				.attr_grp = elish_usb_psy_groups,
				.no_wakeup_source = true,
			};

			cp->usb_psy_desc.name = "usb";
			cp->usb_psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
			cp->usb_psy_desc.properties = elish_usb_psy_props;
			cp->usb_psy_desc.num_properties = ARRAY_SIZE(elish_usb_psy_props);
			cp->usb_psy_desc.get_property = elish_usb_psy_get_prop;
			cp->usb_psy = devm_power_supply_register(&client->dev,
								 &cp->usb_psy_desc,
								 &usb_cfg);
			if (IS_ERR(cp->usb_psy)) {
				dev_warn(&client->dev, "failed to register usb psy: %ld\n",
					 PTR_ERR(cp->usb_psy));
				cp->usb_psy = NULL;
			}
		}
		if (devm_device_init_wakeup(&client->dev))
			dev_warn(&client->dev, "failed to init PPS wakeup source\n");
		cp->wq = alloc_ordered_workqueue("elish_cp_pps", WQ_FREEZABLE);
		if (cp->wq) {
			cp->psy_nb.notifier_call = elish_cp_psy_cb;
			if (!power_supply_reg_notifier(&cp->psy_nb))
				cp->psy_nb_registered = true;
			queue_delayed_work(cp->wq, &cp->pps_work, msecs_to_jiffies(3000));
		}
	}

	dev_info(&client->dev,
		 "detected %s (%s) at 0x%02x (id=0x%02x, pps_67w=%d)\n",
		 cp->model_name, cfg->psy_name, client->addr, cp->chip_id,
		 (cfg->is_master && fast_charge_enable));
	return 0;
}

static void elish_cp_remove(struct i2c_client *client)
{
	struct elish_cp_mon *cp = i2c_get_clientdata(client);

	if (!cp)
		return;
	if (cp->cfg->is_master) {
		struct power_supply *tcpm = find_tcpm_psy();

		if (cp->psy_nb_registered) {
			power_supply_unreg_notifier(&cp->psy_nb);
			cp->psy_nb_registered = false;
		}
		cancel_work_sync(&cp->qc_notify_work);
		cancel_delayed_work_sync(&cp->pps_work);
		if (cp->wq) {
			destroy_workqueue(cp->wq);
			cp->wq = NULL;
		}
		mutex_lock(&cp->lock);
		mutex_lock(&elish_slave_lock);
		elish_cp_stop_pps(cp, tcpm, "driver remove");
		mutex_unlock(&elish_slave_lock);
		mutex_unlock(&cp->lock);
		if (tcpm)
			power_supply_put(tcpm);
		if (qcom_battery_registered) {
			class_unregister(&qcom_battery_class);
			qcom_battery_registered = false;
		}
	}
	mutex_lock(&g_cp_list_lock);
	if (g_bq_master == cp)
		g_bq_master = NULL;
	mutex_unlock(&g_cp_list_lock);
	mutex_lock(&elish_slave_lock);
	if (g_bq_slave == cp)
		g_bq_slave = NULL;
	mutex_unlock(&elish_slave_lock);
}

static int elish_cp_suspend(struct device *dev)
{
	struct elish_cp_mon *cp = dev_get_drvdata(dev);
	struct power_supply *tcpm;

	if (!cp || !cp->cfg->is_master)
		return 0;

	cancel_delayed_work_sync(&cp->pps_work);
	cancel_work_sync(&cp->qc_notify_work);

	tcpm = find_tcpm_psy();
	mutex_lock(&cp->lock);
	mutex_lock(&elish_slave_lock);
	if (cp->pps_active || cp->cp_active)
		elish_cp_stop_pps(cp, tcpm, "system suspend");
	mutex_unlock(&elish_slave_lock);
	mutex_unlock(&cp->lock);
	if (tcpm)
		power_supply_put(tcpm);
	return 0;
}

static int elish_cp_resume(struct device *dev)
{
	struct elish_cp_mon *cp = dev_get_drvdata(dev);

	if (!cp || !cp->cfg->is_master)
		return 0;

	if (cp->wq)
		queue_delayed_work(cp->wq, &cp->pps_work, msecs_to_jiffies(500));
	return 0;
}

static DEFINE_SIMPLE_DEV_PM_OPS(elish_cp_pm_ops, elish_cp_suspend, elish_cp_resume);

static const struct elish_cp_chip_cfg bq2597x_master_cfg = {
	.type = CP_CHIP_BQ2597X_MASTER,
	.psy_name = "cp-bq2597x-m",
	.manufacturer = "TI/Southchip",
	.is_ln8000 = false,
	.is_master = true,
	.bus_ocp_reg = BQ2597X_BUS_OCP_3750MA,
};

static const struct elish_cp_chip_cfg bq2597x_slave_cfg = {
	.type = CP_CHIP_BQ2597X_SLAVE,
	.psy_name = "cp-bq2597x-s",
	.manufacturer = "TI/Southchip",
	.is_ln8000 = false,
	.is_master = false,
	.bus_ocp_reg = BQ2597X_BUS_OCP_3500MA,
};

static const struct elish_cp_chip_cfg ln8000_master_cfg = {
	.type = CP_CHIP_LN8000_MASTER,
	.psy_name = "cp-ln8000-m",
	.manufacturer = "LionSemi",
	.is_ln8000 = true,
	.is_master = true,
	.bus_ocp_reg = LN8000_IIN_MASTER_REG,
};

static const struct elish_cp_chip_cfg ln8000_slave_cfg = {
	.type = CP_CHIP_LN8000_SLAVE,
	.psy_name = "cp-ln8000-s",
	.manufacturer = "LionSemi",
	.is_ln8000 = true,
	.is_master = false,
	.bus_ocp_reg = LN8000_IIN_SLAVE_REG,
};

static const struct of_device_id elish_cp_of_match[] = {
	{ .compatible = "ti,bq2597x-master", .data = &bq2597x_master_cfg },
	{ .compatible = "ti,bq2597x-slave", .data = &bq2597x_slave_cfg },
	{ .compatible = "lionsemi,ln8000-master", .data = &ln8000_master_cfg },
	{ .compatible = "lionsemi,ln8000-slave", .data = &ln8000_slave_cfg },
	{ }
};
MODULE_DEVICE_TABLE(of, elish_cp_of_match);

static struct i2c_driver elish_cp_driver = {
	.driver = {
		.name = "elish-chargepump-mon",
		.of_match_table = elish_cp_of_match,
		.pm = pm_sleep_ptr(&elish_cp_pm_ops),
	},
	.probe = elish_cp_probe,
	.remove = elish_cp_remove,
};
module_i2c_driver(elish_cp_driver);

MODULE_DESCRIPTION("Xiaomi Pad 5 Pro (elish) Dual SC8551/BQ25970 + PPS 67W Charger");
MODULE_LICENSE("GPL");
