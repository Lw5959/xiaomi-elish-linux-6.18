// SPDX-License-Identifier: GPL-2.0-only
/*
 * elish_idtp9418_mon.c — 小米平板 5 Pro (elish) 灵感笔侧边磁吸无线反充驱动 (IDT P9418)
 *
 * 在兼容原有 pen-wpc-p9418 power_supply 与双霍尔事件通知的基础上，补全无线反充 TX 状态机：
 *   - 上电顺序严格遵循原厂：先拉高 reverse-boost (TLMM 22)，再拉高 reverse-enable (TLMM 47)；
 *     关断按逆序：先关 TX_DIS + 拉低 reverse-enable，再拉低 reverse-boost；
 *   - 硬件安全边界：仅在双霍尔任一检测到吸笔时允许开启发射；离笔、EPT 故障、芯片温度 >=55℃、
 *     连续 3 次 I2C 失败、握手超时（80s）或笔电量连续 3 次满电（100%）时立即断电关闭升压；
 *   - 未吸笔闲置态两路输出 GPIO 恒低、不访问 I2C，零待机耗电；remove/shutdown 强制断电。
 */

#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/interrupt.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/power_supply.h>
#include <linux/workqueue.h>

/* IDT P9418 16-bit 寄存器定义（核对自 Xiaomi elish-r-oss idtp9418.h） */
#define P9418_REG_CHIP_ID_L		0x0000
#define P9418_REG_SYS_INT_CLR		0x0028
#define P9418_REG_SYS_INT		0x0030
#define P9418_REG_CHG_STATUS		0x003A
#define P9418_REG_WPC_MODE		0x004D
#define P9418_REG_REVERSE_IIN_LOW	0x006E
#define P9418_REG_REVERSE_VIN_LOW	0x0070
#define P9418_REG_EPT_TYPE		0x0074
#define P9418_REG_TX_CMD		0x0076
#define P9418_REG_TX_DATA		0x0078
#define P9418_REG_REVERSE_TEMP		0x007A
#define P9418_REG_FOD_LOW		0x0092
#define P9418_REG_FOD_HIGH		0x0093
#define P9418_REG_MAC_ADDR		0x00BE

/* REG_TX_CMD 命令位 */
#define P9418_TX_EN			BIT(0)
#define P9418_TX_CLRINT			BIT(1)
#define P9418_TX_DIS			BIT(2)
#define P9418_TX_FOD_EN			BIT(5)

/* REG_SYS_INT TX 中断位 */
#define P9418_INT_EPT_TYPE		BIT(0)
#define P9418_INT_START_DPING		BIT(1)
#define P9418_INT_GET_SS		BIT(2)
#define P9418_INT_GET_ID		BIT(3)
#define P9418_INT_GET_CFG		BIT(4)
#define P9418_INT_GET_PPP		BIT(5)
#define P9418_INT_GET_DPING		BIT(6)
#define P9418_INT_INIT_TX		BIT(7)
#define P9418_INT_GET_BLE_ADDR		BIT(8)

/* REG_EPT_TYPE 保护关断位 */
#define P9418_EPT_FAULT_MASK		(BIT(0) | BIT(10) | BIT(11) | BIT(12) | \
					 BIT(13) | BIT(14) | BIT(15))

#define P9418_REVERSE_FOD_MW		500
#define P9418_MAX_DIE_TEMP_C		55
#define P9418_SOC_FULL_CONSECUTIVE	3
#define P9418_I2C_FAIL_LIMIT		3
#define P9418_POLL_INTERVAL_MS		2000
#define P9418_HANDSHAKE_TIMEOUT_MS	80000
#define P9418_HALL_DEBOUNCE_MS		300
#define P9418_BLE_MAC_LEN		6

enum p9418_tx_state {
	P9418_TX_IDLE = 0,
	P9418_TX_PINGING = 1,
	P9418_TX_CHARGING = 2,
	P9418_TX_FULL = 3,
	P9418_TX_FAULT = 4,
};

static bool auto_tx = true;
module_param(auto_tx, bool, 0644);
MODULE_PARM_DESC(auto_tx, "Automatically start reverse wireless TX when stylus attaches (default true)");

struct elish_p9418_mon {
	struct i2c_client *client;
	struct gpio_desc *hall3_gpio;
	struct gpio_desc *hall4_gpio;
	struct gpio_desc *wpc_det_gpio;
	struct gpio_desc *idt_irq_gpio;
	struct gpio_desc *rev_en_gpio;
	struct gpio_desc *rev_boost_gpio;
	struct power_supply_desc psy_desc;
	struct power_supply *psy;

	struct mutex lock;
	struct delayed_work hall_work;
	struct delayed_work poll_work;
	struct delayed_work handshake_work;

	enum p9418_tx_state tx_state;
	bool tx_hw_on;
	bool i2c_alive;
	u16 chip_id;
	u16 last_ept;
	u8 pen_mac[P9418_BLE_MAC_LEN];
	bool pen_mac_valid;

	int rev_vout_mv;
	int rev_iin_ma;
	int rev_temp_c;
	int rev_soc;
	int soc_full_count;
	int i2c_err_count;
};

static int p9418_read_buf(struct i2c_client *client, u16 reg, u8 *buf, u16 len)
{
	u8 reg_buf[2] = { reg >> 8, reg & 0xff };
	struct i2c_msg msgs[2] = {
		{ .addr = client->addr, .flags = 0, .len = 2, .buf = reg_buf },
		{ .addr = client->addr, .flags = I2C_M_RD, .len = len, .buf = buf },
	};
	int ret = i2c_transfer(client->adapter, msgs, 2);

	if (ret != 2)
		return ret < 0 ? ret : -EIO;
	return 0;
}

static int p9418_write_buf(struct i2c_client *client, u16 reg, const u8 *buf, u16 len)
{
	u8 tmp[18];
	struct i2c_msg msg;
	int ret;

	if (len > sizeof(tmp) - 2)
		return -EINVAL;

	tmp[0] = reg >> 8;
	tmp[1] = reg & 0xff;
	memcpy(&tmp[2], buf, len);

	msg.addr = client->addr;
	msg.flags = 0;
	msg.len = len + 2;
	msg.buf = tmp;

	ret = i2c_transfer(client->adapter, &msg, 1);
	if (ret != 1)
		return ret < 0 ? ret : -EIO;
	return 0;
}

static int p9418_read_u8(struct i2c_client *client, u16 reg, u8 *val)
{
	return p9418_read_buf(client, reg, val, 1);
}

static int p9418_write_u8(struct i2c_client *client, u16 reg, u8 val)
{
	return p9418_write_buf(client, reg, &val, 1);
}

static int p9418_read_u16(struct i2c_client *client, u16 reg, u16 *val)
{
	u8 buf[2] = {};
	int ret = p9418_read_buf(client, reg, buf, 2);

	if (ret)
		return ret;
	*val = (u16)(buf[0] | (buf[1] << 8));
	return 0;
}

static int p9418_is_pen_attached(struct elish_p9418_mon *p)
{
	int h3 = p->hall3_gpio ? gpiod_get_value_cansleep(p->hall3_gpio) : 0;
	int h4 = p->hall4_gpio ? gpiod_get_value_cansleep(p->hall4_gpio) : 0;

	return (h3 > 0 || h4 > 0) ? 1 : 0;
}

static void p9418_clear_tx_int_locked(struct elish_p9418_mon *p, const u8 int_buf[4])
{
	p9418_write_buf(p->client, P9418_REG_SYS_INT_CLR, int_buf, 4);
	p9418_write_u8(p->client, P9418_REG_TX_CMD, P9418_TX_FOD_EN | P9418_TX_CLRINT);
}

static void p9418_stop_tx_locked(struct elish_p9418_mon *p, enum p9418_tx_state next_state,
				 const char *reason)
{
	bool was_on = p->tx_hw_on;

	cancel_delayed_work(&p->poll_work);
	cancel_delayed_work(&p->handshake_work);

	if (was_on) {
		/* 先发软关断，再按原厂逆序关闭 reverse-enable 和 5V boost */
		p9418_write_u8(p->client, P9418_REG_TX_CMD, P9418_TX_DIS);
		if (p->rev_en_gpio)
			gpiod_set_value_cansleep(p->rev_en_gpio, 0);
		if (p->rev_boost_gpio)
			gpiod_set_value_cansleep(p->rev_boost_gpio, 0);
		p->tx_hw_on = false;
	}

	p->tx_state = next_state;
	p->rev_vout_mv = 0;
	p->rev_iin_ma = 0;
	p->rev_temp_c = 0;
	p->soc_full_count = 0;
	p->i2c_err_count = 0;
	if (!p9418_is_pen_attached(p))
		p->rev_soc = 255;

	if (was_on) {
		dev_info(&p->client->dev, "pen reverse TX stopped (state=%d reason=%s)\n",
			 next_state, reason);
		if (p->psy)
			power_supply_changed(p->psy);
	}
}

static int p9418_start_tx_locked(struct elish_p9418_mon *p)
{
	u8 mode = 0;
	u8 fod_buf[2] = {
		P9418_REVERSE_FOD_MW & 0xff,
		(P9418_REVERSE_FOD_MW >> 8) & 0xff,
	};
	int i, ret;

	if (!p->rev_en_gpio || !p->rev_boost_gpio)
		return -EOPNOTSUPP;

	/* 硬件安全约束：无笔吸附时绝不拉高 5V 升压或反充使能 */
	if (!p9418_is_pen_attached(p))
		return -ENODEV;

	if (p->tx_hw_on)
		return 0;

	p->last_ept = 0;
	p->soc_full_count = 0;
	p->i2c_err_count = 0;
	p->rev_soc = 255;

	/* 原厂上电顺序：先开 5V boost，再拉高 reverse-enable，等待 P9418 固件启动 */
	gpiod_set_value_cansleep(p->rev_boost_gpio, 1);
	gpiod_set_value_cansleep(p->rev_en_gpio, 1);
	p->tx_hw_on = true;
	msleep(100);

	ret = p9418_read_u8(p->client, P9418_REG_WPC_MODE, &mode);
	if (ret) {
		dev_err(&p->client->dev, "pen TX probe WPC_MODE failed: %d\n", ret);
		p9418_stop_tx_locked(p, P9418_TX_FAULT, "i2c_probe_failed");
		return ret;
	}
	if (mode & BIT(0)) {
		dev_warn(&p->client->dev, "P9418 in RX mode (0x%02x), refusing TX\n", mode);
		p9418_stop_tx_locked(p, P9418_TX_FAULT, "rx_mode_conflict");
		return -EBUSY;
	}

	if (p9418_read_u16(p->client, P9418_REG_CHIP_ID_L, &p->chip_id) == 0)
		p->i2c_alive = true;

	ret = p9418_write_buf(p->client, P9418_REG_FOD_LOW, fod_buf, 2);
	if (ret)
		dev_warn(&p->client->dev, "set reverse FOD failed: %d\n", ret);

	for (i = 0; i < 3; i++) {
		ret = p9418_write_u8(p->client, P9418_REG_TX_CMD,
				     P9418_TX_EN | P9418_TX_FOD_EN);
		if (ret)
			continue;
		msleep(50);
		if (p9418_read_u8(p->client, P9418_REG_TX_DATA, &mode) == 0 &&
		    (mode & BIT(0))) {
			p->tx_state = P9418_TX_PINGING;
			schedule_delayed_work(&p->handshake_work,
					      msecs_to_jiffies(P9418_HANDSHAKE_TIMEOUT_MS));
			schedule_delayed_work(&p->poll_work,
					      msecs_to_jiffies(P9418_POLL_INTERVAL_MS));
			dev_info(&p->client->dev,
				 "pen reverse TX started (chip_id=0x%04x tx_data=0x%02x)\n",
				 p->chip_id, mode);
			if (p->psy)
				power_supply_changed(p->psy);
			return 0;
		}
	}

	dev_err(&p->client->dev, "pen reverse TX failed to enter TX mode\n");
	p9418_stop_tx_locked(p, P9418_TX_FAULT, "tx_enable_timeout");
	return -EIO;
}

static void p9418_handshake_timeout_work(struct work_struct *work)
{
	struct elish_p9418_mon *p =
		container_of(work, struct elish_p9418_mon, handshake_work.work);

	mutex_lock(&p->lock);
	if (p->tx_hw_on && p->tx_state == P9418_TX_PINGING)
		p9418_stop_tx_locked(p, P9418_TX_IDLE, "handshake_timeout");
	mutex_unlock(&p->lock);
}

static void p9418_poll_work(struct work_struct *work)
{
	struct elish_p9418_mon *p =
		container_of(work, struct elish_p9418_mon, poll_work.work);
	u16 vin = 0, iin = 0;
	u8 temp = 0, soc = 0xff;
	int ret;

	mutex_lock(&p->lock);
	if (!p->tx_hw_on)
		goto unlock;

	if (!p9418_is_pen_attached(p)) {
		p9418_stop_tx_locked(p, P9418_TX_IDLE, "pen_detached");
		goto unlock;
	}

	ret = p9418_read_u16(p->client, P9418_REG_REVERSE_VIN_LOW, &vin);
	ret |= p9418_read_u16(p->client, P9418_REG_REVERSE_IIN_LOW, &iin);
	ret |= p9418_read_u8(p->client, P9418_REG_REVERSE_TEMP, &temp);
	ret |= p9418_read_u8(p->client, P9418_REG_CHG_STATUS, &soc);

	if (ret) {
		p->i2c_err_count++;
		if (p->i2c_err_count >= P9418_I2C_FAIL_LIMIT) {
			p9418_stop_tx_locked(p, P9418_TX_FAULT, "i2c_poll_error");
			goto unlock;
		}
	} else {
		p->i2c_err_count = 0;
		p->rev_vout_mv = vin;
		p->rev_iin_ma = iin;
		p->rev_temp_c = temp;
		if (soc <= 100 || soc == 0xff)
			p->rev_soc = soc;

		if (p->rev_temp_c >= P9418_MAX_DIE_TEMP_C) {
			dev_warn(&p->client->dev, "pen TX die overtemp %dC >= %dC\n",
				 p->rev_temp_c, P9418_MAX_DIE_TEMP_C);
			p9418_stop_tx_locked(p, P9418_TX_FAULT, "die_overtemp");
			goto unlock;
		}

		if (p->rev_soc == 100) {
			p->soc_full_count++;
			if (p->soc_full_count >= P9418_SOC_FULL_CONSECUTIVE) {
				p9418_stop_tx_locked(p, P9418_TX_FULL, "pen_soc_100");
				goto unlock;
			}
		} else {
			p->soc_full_count = 0;
		}
	}

	schedule_delayed_work(&p->poll_work, msecs_to_jiffies(P9418_POLL_INTERVAL_MS));

unlock:
	mutex_unlock(&p->lock);
}

static void p9418_hall_work(struct work_struct *work)
{
	struct elish_p9418_mon *p =
		container_of(work, struct elish_p9418_mon, hall_work.work);
	int attached;

	mutex_lock(&p->lock);
	attached = p9418_is_pen_attached(p);
	if (!attached) {
		p9418_stop_tx_locked(p, P9418_TX_IDLE, "hall_detach");
	} else if (auto_tx && !p->tx_hw_on && p->tx_state != P9418_TX_FULL) {
		p9418_start_tx_locked(p);
	}
	mutex_unlock(&p->lock);
}

static irqreturn_t p9418_hall_irq(int irq, void *data)
{
	struct elish_p9418_mon *p = data;
	int attached = p9418_is_pen_attached(p);

	if (p->psy)
		power_supply_changed(p->psy);

	/* 离笔立即关断，吸笔防抖 300ms 后再按需启动反充 */
	mod_delayed_work(system_wq, &p->hall_work,
			 attached ? msecs_to_jiffies(P9418_HALL_DEBOUNCE_MS) : 0);
	return IRQ_HANDLED;
}

static irqreturn_t p9418_idt_irq(int irq, void *data)
{
	struct elish_p9418_mon *p = data;
	u8 int_buf[4] = {};
	u8 clr_all[4] = { 0xff, 0xff, 0xff, 0xff };
	u32 int_val;
	u16 ept_val = 0;
	int ret;

	mutex_lock(&p->lock);
	if (!p->tx_hw_on)
		goto unlock;

	/* idt-irq-gpios 为 ACTIVE_LOW，gpiod_get_value_cansleep()==0 表示已释放 */
	if (p->idt_irq_gpio && gpiod_get_value_cansleep(p->idt_irq_gpio) == 0)
		goto unlock;

	ret = p9418_read_buf(p->client, P9418_REG_SYS_INT, int_buf, 4);
	if (ret) {
		dev_err(&p->client->dev, "read TX SYS_INT failed: %d\n", ret);
		goto unlock;
	}

	p9418_clear_tx_int_locked(p, int_buf);
	int_val = int_buf[0] | (int_buf[1] << 8) | (int_buf[2] << 16) | (int_buf[3] << 24);
	msleep(5);
	if (p->idt_irq_gpio && gpiod_get_value_cansleep(p->idt_irq_gpio) > 0)
		p9418_clear_tx_int_locked(p, clr_all);

	if (int_val & P9418_INT_EPT_TYPE) {
		if (p9418_read_u16(p->client, P9418_REG_EPT_TYPE, &ept_val) == 0) {
			p->last_ept = ept_val;
			dev_warn(&p->client->dev, "pen TX EPT event: 0x%04x\n", ept_val);
			if (ept_val & P9418_EPT_FAULT_MASK) {
				p9418_stop_tx_locked(p, P9418_TX_FAULT, "ept_fault");
				goto unlock;
			}
		}
	}

	if (int_val & P9418_INT_GET_DPING) {
		p9418_stop_tx_locked(p, P9418_TX_IDLE, "tx_get_dping");
		goto unlock;
	}

	if (int_val & P9418_INT_GET_CFG) {
		cancel_delayed_work(&p->handshake_work);
		p9418_write_u8(p->client, P9418_REG_TX_CMD, P9418_TX_EN);
		p->tx_state = P9418_TX_CHARGING;
		mod_delayed_work(system_wq, &p->poll_work, msecs_to_jiffies(200));
		dev_info(&p->client->dev, "pen TX handshake complete (charging)\n");
		if (p->psy)
			power_supply_changed(p->psy);
	}

	if (int_val & P9418_INT_GET_BLE_ADDR) {
		u8 mac[P9418_BLE_MAC_LEN] = {};

		if (p9418_read_buf(p->client, P9418_REG_MAC_ADDR, mac, sizeof(mac)) == 0) {
			memcpy(p->pen_mac, mac, sizeof(mac));
			p->pen_mac_valid = true;
			dev_info(&p->client->dev, "pen BLE MAC: %pM\n", p->pen_mac);
			if (p->psy)
				power_supply_changed(p->psy);
		}
	}

unlock:
	mutex_unlock(&p->lock);
	return IRQ_HANDLED;
}

/* sysfs 控制与遥测节点（位于 /sys/bus/i2c/devices/8-003b/） */
static ssize_t reverse_enable_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);
	int on;

	mutex_lock(&p->lock);
	on = p->tx_hw_on ? 1 : 0;
	mutex_unlock(&p->lock);
	return sysfs_emit(buf, "%d\n", on);
}

static ssize_t reverse_enable_store(struct device *dev,
				    struct device_attribute *attr,
				    const char *buf, size_t count)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);
	bool en;
	int ret;

	ret = kstrtobool(buf, &en);
	if (ret)
		return ret;

	mutex_lock(&p->lock);
	if (en) {
		ret = p9418_start_tx_locked(p);
	} else {
		p9418_stop_tx_locked(p, P9418_TX_IDLE, "sysfs_disable");
		ret = 0;
	}
	mutex_unlock(&p->lock);
	return ret ? ret : count;
}
static DEVICE_ATTR_RW(reverse_enable);

static ssize_t tx_state_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);
	int st;

	mutex_lock(&p->lock);
	st = p->tx_state;
	mutex_unlock(&p->lock);
	return sysfs_emit(buf, "%d\n", st);
}
static DEVICE_ATTR_RO(tx_state);

static ssize_t pen_attached_show(struct device *dev,
				 struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", p9418_is_pen_attached(p));
}
static DEVICE_ATTR_RO(pen_attached);

static ssize_t pen_ble_mac_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);
	u8 mac[P9418_BLE_MAC_LEN] = {};

	mutex_lock(&p->lock);
	if (p->pen_mac_valid)
		memcpy(mac, p->pen_mac, sizeof(mac));
	mutex_unlock(&p->lock);
	return sysfs_emit(buf, "%pM\n", mac);
}
static DEVICE_ATTR_RO(pen_ble_mac);

static ssize_t reverse_vout_mv_show(struct device *dev,
				    struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->rev_vout_mv));
}
static DEVICE_ATTR_RO(reverse_vout_mv);

static ssize_t reverse_iin_ma_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->rev_iin_ma));
}
static DEVICE_ATTR_RO(reverse_iin_ma);

static ssize_t reverse_temp_c_show(struct device *dev,
				   struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->rev_temp_c));
}
static DEVICE_ATTR_RO(reverse_temp_c);

static ssize_t reverse_soc_show(struct device *dev,
				struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "%d\n", READ_ONCE(p->rev_soc));
}
static DEVICE_ATTR_RO(reverse_soc);

static ssize_t last_ept_show(struct device *dev,
			     struct device_attribute *attr, char *buf)
{
	struct elish_p9418_mon *p = dev_get_drvdata(dev);

	return sysfs_emit(buf, "0x%04x\n", READ_ONCE(p->last_ept));
}
static DEVICE_ATTR_RO(last_ept);

static struct attribute *elish_p9418_attrs[] = {
	&dev_attr_reverse_enable.attr,
	&dev_attr_tx_state.attr,
	&dev_attr_pen_attached.attr,
	&dev_attr_pen_ble_mac.attr,
	&dev_attr_reverse_vout_mv.attr,
	&dev_attr_reverse_iin_ma.attr,
	&dev_attr_reverse_temp_c.attr,
	&dev_attr_reverse_soc.attr,
	&dev_attr_last_ept.attr,
	NULL,
};
ATTRIBUTE_GROUPS(elish_p9418);

static enum power_supply_property p9418_props[] = {
	POWER_SUPPLY_PROP_SCOPE,
	POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_ONLINE,
	POWER_SUPPLY_PROP_STATUS,
	POWER_SUPPLY_PROP_CAPACITY,
	POWER_SUPPLY_PROP_MODEL_NAME,
	POWER_SUPPLY_PROP_MANUFACTURER,
};

static int p9418_get_prop(struct power_supply *psy,
			  enum power_supply_property psp,
			  union power_supply_propval *val)
{
	struct elish_p9418_mon *p = power_supply_get_drvdata(psy);

	switch (psp) {
	case POWER_SUPPLY_PROP_SCOPE:
		/* 标记为设备级电源，避免 Android healthd 将手写笔反充电量混入主电池 */
		val->intval = POWER_SUPPLY_SCOPE_DEVICE;
		return 0;
	case POWER_SUPPLY_PROP_PRESENT:
		val->intval = p9418_is_pen_attached(p);
		return 0;
	case POWER_SUPPLY_PROP_ONLINE:
		/* 反向给手写笔供电的 TX 芯片，ONLINE 恒为 0，避免系统误判平板正在无线输入充电 */
		val->intval = 0;
		return 0;
	case POWER_SUPPLY_PROP_STATUS:
		switch (READ_ONCE(p->tx_state)) {
		case P9418_TX_CHARGING:
			val->intval = POWER_SUPPLY_STATUS_CHARGING;
			break;
		case P9418_TX_FULL:
			val->intval = POWER_SUPPLY_STATUS_FULL;
			break;
		default:
			val->intval = POWER_SUPPLY_STATUS_NOT_CHARGING;
			break;
		}
		return 0;
	case POWER_SUPPLY_PROP_CAPACITY: {
		int soc = READ_ONCE(p->rev_soc);

		if (soc < 0 || soc > 100)
			return -ENODATA;
		val->intval = soc;
		return 0;
	}
	case POWER_SUPPLY_PROP_MODEL_NAME:
		val->strval = "IDTP9418";
		return 0;
	case POWER_SUPPLY_PROP_MANUFACTURER:
		val->strval = "IDT/Renesas";
		return 0;
	default:
		return -EINVAL;
	}
}

static int p9418_watch_hall(struct elish_p9418_mon *p, struct gpio_desc *hall)
{
	int irq = gpiod_to_irq(hall);

	if (irq < 0)
		return irq;
	return devm_request_threaded_irq(&p->client->dev, irq, NULL,
					 p9418_hall_irq,
					 IRQF_ONESHOT | IRQF_TRIGGER_RISING |
					 IRQF_TRIGGER_FALLING,
					 "elish-pen-dock", p);
}

static int elish_p9418_probe(struct i2c_client *client)
{
	struct power_supply_config psy_cfg = {};
	struct elish_p9418_mon *p;
	int ret, idt_irq;

	p = devm_kzalloc(&client->dev, sizeof(*p), GFP_KERNEL);
	if (!p)
		return -ENOMEM;

	p->client = client;
	p->rev_soc = 255;
	mutex_init(&p->lock);
	INIT_DELAYED_WORK(&p->hall_work, p9418_hall_work);
	INIT_DELAYED_WORK(&p->poll_work, p9418_poll_work);
	INIT_DELAYED_WORK(&p->handshake_work, p9418_handshake_timeout_work);
	i2c_set_clientdata(client, p);

	p->hall3_gpio = devm_gpiod_get(&client->dev, "hall-int3", GPIOD_IN);
	if (IS_ERR(p->hall3_gpio))
		return PTR_ERR(p->hall3_gpio);
	p->hall4_gpio = devm_gpiod_get(&client->dev, "hall-int4", GPIOD_IN);
	if (IS_ERR(p->hall4_gpio))
		return PTR_ERR(p->hall4_gpio);
	p->wpc_det_gpio = devm_gpiod_get_optional(&client->dev, "wpc-det", GPIOD_IN);
	if (IS_ERR(p->wpc_det_gpio))
		p->wpc_det_gpio = NULL;

	/* 反充控制与中断引脚可选：缺省强制初始化为低电平关闭状态 */
	p->idt_irq_gpio = devm_gpiod_get_optional(&client->dev, "idt-irq", GPIOD_IN);
	if (IS_ERR(p->idt_irq_gpio))
		p->idt_irq_gpio = NULL;
	p->rev_en_gpio = devm_gpiod_get_optional(&client->dev, "reverse-enable", GPIOD_OUT_LOW);
	if (IS_ERR(p->rev_en_gpio))
		p->rev_en_gpio = NULL;
	p->rev_boost_gpio = devm_gpiod_get_optional(&client->dev, "reverse-boost", GPIOD_OUT_LOW);
	if (IS_ERR(p->rev_boost_gpio))
		p->rev_boost_gpio = NULL;

	/* 未吸笔休眠态 P9418 I2C 断电无响应，只读探测失败不阻断注册 */
	if (p9418_read_u16(client, P9418_REG_CHIP_ID_L, &p->chip_id) == 0)
		p->i2c_alive = true;

	p->psy_desc.name = "pen-wpc-p9418";
	p->psy_desc.type = POWER_SUPPLY_TYPE_UNKNOWN;
	p->psy_desc.properties = p9418_props;
	p->psy_desc.num_properties = ARRAY_SIZE(p9418_props);
	p->psy_desc.get_property = p9418_get_prop;

	psy_cfg.drv_data = p;
	psy_cfg.fwnode = dev_fwnode(&client->dev);

	p->psy = devm_power_supply_register(&client->dev, &p->psy_desc, &psy_cfg);
	if (IS_ERR(p->psy))
		return PTR_ERR(p->psy);

	ret = p9418_watch_hall(p, p->hall3_gpio);
	if (ret)
		return ret;
	ret = p9418_watch_hall(p, p->hall4_gpio);
	if (ret)
		return ret;

	if (p->idt_irq_gpio) {
		idt_irq = gpiod_to_irq(p->idt_irq_gpio);
		if (idt_irq > 0) {
			ret = devm_request_threaded_irq(&client->dev, idt_irq, NULL,
							p9418_idt_irq,
							IRQF_ONESHOT | IRQF_TRIGGER_FALLING,
							"elish-p9418-tx", p);
			if (ret)
				dev_warn(&client->dev, "idt irq request failed: %d\n", ret);
		}
	}

	/* 若开机时笔已磁吸在侧边且 auto_tx 开启，延时防抖后启动反充 */
	if (auto_tx && p9418_is_pen_attached(p))
		schedule_delayed_work(&p->hall_work,
				      msecs_to_jiffies(P9418_HALL_DEBOUNCE_MS));

	dev_info(&client->dev,
		 "IDTP9418 stylus WPC ready (tx_capable=%d auto_tx=%d i2c_alive=%d chip_id=0x%04x attached=%d)\n",
		 (p->rev_en_gpio && p->rev_boost_gpio) ? 1 : 0, auto_tx ? 1 : 0,
		 p->i2c_alive, p->chip_id, p9418_is_pen_attached(p));
	return 0;
}

static void elish_p9418_teardown(struct i2c_client *client)
{
	struct elish_p9418_mon *p = i2c_get_clientdata(client);

	if (!p)
		return;
	cancel_delayed_work_sync(&p->hall_work);
	mutex_lock(&p->lock);
	p9418_stop_tx_locked(p, P9418_TX_IDLE, "teardown");
	mutex_unlock(&p->lock);
	cancel_delayed_work_sync(&p->poll_work);
	cancel_delayed_work_sync(&p->handshake_work);
}

static void elish_p9418_remove(struct i2c_client *client)
{
	elish_p9418_teardown(client);
}

static void elish_p9418_shutdown(struct i2c_client *client)
{
	elish_p9418_teardown(client);
}

static const struct of_device_id elish_p9418_of_match[] = {
	{ .compatible = "idt,p9418" },
	{ }
};
MODULE_DEVICE_TABLE(of, elish_p9418_of_match);

static struct i2c_driver elish_p9418_driver = {
	.driver = {
		.name = "elish-idtp9418-mon",
		.of_match_table = elish_p9418_of_match,
		.dev_groups = elish_p9418_groups,
	},
	.probe = elish_p9418_probe,
	.remove = elish_p9418_remove,
	.shutdown = elish_p9418_shutdown,
};
module_i2c_driver(elish_p9418_driver);

MODULE_DESCRIPTION("Xiaomi Pad 5 Pro (elish) IDTP9418 Stylus Reverse Wireless Charger Driver");
MODULE_LICENSE("GPL");
