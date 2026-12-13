// SPDX-License-Identifier: GPL-2.0-only
/* Waveshare UPS HAT (E), read-only I2C power supply telemetry. */
#include <linux/bitops.h>
#include <linux/i2c.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/pm.h>
#include <linux/power_supply.h>
#include <linux/version.h>
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 12, 0)
#include <asm/unaligned.h>
#else
#include <linux/unaligned.h>
#endif
#include <linux/workqueue.h>

#define UPS_NAME "ups_hat_battery"
#define UPS_START_MS 10000
#define UPS_POLL_MS 2000
#define UPS_RETRY_MS 5000
#define VBUS_PRESENT BIT(5)
#define CHARGING BIT(7)
#define FULL_STATE 5

/* Four cells are in series; pack capacity equals one cell's capacity. */
static uint design_capacity_mah = 5000;
module_param(design_capacity_mah, uint, 0444);
MODULE_PARM_DESC(design_capacity_mah, "4S pack capacity in mAh");

struct ups_sample {
	int status, online, capacity, voltage_uv, current_ua, charge_uah;
	int vbus_uv, vbus_ua, vbus_uw, cell_uv[4];
	u16 tte_min, ttf_min;
};

struct ups_data {
	struct i2c_client *client;
	struct power_supply *battery, *mains;
	struct delayed_work work;
	struct mutex lock;
	struct ups_sample sample;
	bool valid, ever_valid;
	u32 design_uah;
};

static int ups_block(struct i2c_client *client, u8 reg, u8 *buf, u8 len)
{
	int ret = i2c_smbus_read_i2c_block_data(client, reg, len, buf);

	return ret == len ? 0 : ret < 0 ? ret : -EIO;
}

static int ups_read(struct ups_data *d, struct ups_sample *s)
{
	struct i2c_client *client = d->client;
	u8 vbus[6], battery[12], cells[8];
	int id, status, ret, i;

	id = i2c_smbus_read_byte_data(client, 0x00);
	if (id < 0)
		return id;
	if (id != 0x0a)
		return -ENODEV;
	status = i2c_smbus_read_byte_data(client, 0x02);
	if (status < 0)
		return status;
	ret = ups_block(client, 0x10, vbus, sizeof(vbus));
	if (ret)
		return ret;
	ret = ups_block(client, 0x20, battery, sizeof(battery));
	if (ret)
		return ret;
	ret = ups_block(client, 0x30, cells, sizeof(cells));
	if (ret)
		return ret;

	s->vbus_uv = get_unaligned_le16(vbus) * 1000;
	s->vbus_ua = (s16)get_unaligned_le16(vbus + 2) * 1000;
	/* The Type-C port is bidirectional; allow small zero-current noise. */
	s->online = !!(status & VBUS_PRESENT) && s->vbus_ua > -50000;
	s->vbus_uw = div_s64((s64)s->vbus_uv * s->vbus_ua, 1000000);
	s->voltage_uv = get_unaligned_le16(battery) * 1000;
	s->current_ua = (s16)get_unaligned_le16(battery + 2) * 1000;
	s->capacity = get_unaligned_le16(battery + 4);
	s->charge_uah = get_unaligned_le16(battery + 6) * 1000;
	/* Some gauges report zero remaining mAh before calibration. */
	if (!s->charge_uah && s->capacity && s->capacity <= 100)
		s->charge_uah = (s64)d->design_uah * s->capacity / 100;
	s->tte_min = get_unaligned_le16(battery + 8);
	s->ttf_min = get_unaligned_le16(battery + 10);
	for (i = 0; i < 4; i++)
		s->cell_uv[i] = get_unaligned_le16(cells + i * 2) * 1000;
	if (s->voltage_uv < 8000000 || s->voltage_uv > 20000000 ||
	    s->capacity > 100)
		return -ERANGE;
	for (i = 0; i < 4; i++)
		if (s->cell_uv[i] < 2000000 || s->cell_uv[i] > 5000000)
			return -ERANGE;

	if (s->online && ((status & 7) == FULL_STATE || s->capacity == 100))
		s->status = POWER_SUPPLY_STATUS_FULL;
	else if (s->current_ua < 0)
		s->status = POWER_SUPPLY_STATUS_DISCHARGING;
	else if (s->current_ua > 0 || (status & CHARGING))
		s->status = POWER_SUPPLY_STATUS_CHARGING;
	else
		s->status = POWER_SUPPLY_STATUS_NOT_CHARGING;
	return 0;
}

static void ups_refresh(struct work_struct *work)
{
	struct ups_data *d = container_of(to_delayed_work(work), struct ups_data, work);
	struct ups_sample next = {};
	bool battery_changed, mains_changed, was_valid;
	int ret = ups_read(d, &next);

	mutex_lock(&d->lock);
	was_valid = d->valid;
	d->valid = !ret;
	if (!ret) {
		battery_changed = !was_valid ||
			memcmp(&d->sample, &next, sizeof(next));
		mains_changed = !d->ever_valid ||
			d->sample.online != next.online;
		d->sample = next;
		d->ever_valid = true;
	} else {
		battery_changed = was_valid;
		mains_changed = false;
	}
	mutex_unlock(&d->lock);
	if (ret)
		dev_warn_ratelimited(&d->client->dev, "telemetry unavailable: %d\n", ret);
	if (battery_changed)
		power_supply_changed(d->battery);
	if (mains_changed)
		power_supply_changed(d->mains);
	mod_delayed_work(system_freezable_wq, &d->work,
			 msecs_to_jiffies(ret ? UPS_RETRY_MS : UPS_POLL_MS));
}

static enum power_supply_property battery_props[] = {
	POWER_SUPPLY_PROP_STATUS, POWER_SUPPLY_PROP_PRESENT,
	POWER_SUPPLY_PROP_CAPACITY, POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW, POWER_SUPPLY_PROP_POWER_NOW,
	POWER_SUPPLY_PROP_CHARGE_NOW, POWER_SUPPLY_PROP_CHARGE_FULL,
	POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN, POWER_SUPPLY_PROP_ENERGY_NOW,
	POWER_SUPPLY_PROP_ENERGY_FULL, POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN,
	POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW, POWER_SUPPLY_PROP_TIME_TO_FULL_NOW,
	POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN, POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN,
	POWER_SUPPLY_PROP_TECHNOLOGY, POWER_SUPPLY_PROP_MANUFACTURER,
	POWER_SUPPLY_PROP_MODEL_NAME,
};

static int ups_battery_property(struct power_supply *psy,
		enum power_supply_property prop, union power_supply_propval *val)
{
	struct ups_data *d = power_supply_get_drvdata(psy);
	struct ups_sample *s = &d->sample;
	int ret = 0;

	mutex_lock(&d->lock);
	if (!d->valid && prop != POWER_SUPPLY_PROP_MANUFACTURER &&
	    prop != POWER_SUPPLY_PROP_MODEL_NAME &&
	    prop != POWER_SUPPLY_PROP_TECHNOLOGY &&
	    prop != POWER_SUPPLY_PROP_PRESENT &&
	    prop != POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN &&
	    prop != POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN &&
	    prop != POWER_SUPPLY_PROP_CHARGE_FULL &&
	    prop != POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN &&
	    prop != POWER_SUPPLY_PROP_ENERGY_FULL &&
	    prop != POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN) {
		ret = -ENODATA;
		goto out;
	}
	switch (prop) {
	case POWER_SUPPLY_PROP_STATUS: val->intval = s->status; break;
	case POWER_SUPPLY_PROP_PRESENT: val->intval = 1; break;
	case POWER_SUPPLY_PROP_CAPACITY: val->intval = s->capacity; break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW: val->intval = s->voltage_uv; break;
	case POWER_SUPPLY_PROP_CURRENT_NOW: val->intval = s->current_ua; break;
	case POWER_SUPPLY_PROP_POWER_NOW:
		val->intval = div_s64((s64)s->voltage_uv * s->current_ua, 1000000);
		break;
	case POWER_SUPPLY_PROP_CHARGE_NOW: val->intval = s->charge_uah; break;
	case POWER_SUPPLY_PROP_CHARGE_FULL:
	case POWER_SUPPLY_PROP_CHARGE_FULL_DESIGN:
		val->intval = d->design_uah; break;
	case POWER_SUPPLY_PROP_ENERGY_NOW:
		val->intval = div_s64((s64)s->charge_uah * 14800000, 1000000);
		break;
	case POWER_SUPPLY_PROP_ENERGY_FULL:
	case POWER_SUPPLY_PROP_ENERGY_FULL_DESIGN:
		val->intval = div_s64((s64)d->design_uah * 14800000, 1000000);
		break;
	case POWER_SUPPLY_PROP_TIME_TO_EMPTY_NOW:
		if (s->status != POWER_SUPPLY_STATUS_DISCHARGING)
			ret = -ENODATA;
		else if (s->tte_min && s->tte_min != 0xffff)
			val->intval = s->tte_min * 60;
		else if (s->current_ua < -10000 && s->charge_uah)
			val->intval = min_t(s64, INT_MAX,
				div_s64((s64)s->charge_uah * 3600, -s->current_ua));
		else
			ret = -ENODATA;
		break;
	case POWER_SUPPLY_PROP_TIME_TO_FULL_NOW:
		if (s->status != POWER_SUPPLY_STATUS_CHARGING)
			ret = -ENODATA;
		else if (s->ttf_min && s->ttf_min != 0xffff)
			val->intval = s->ttf_min * 60;
		else if (s->current_ua > 10000 &&
			 d->design_uah > s->charge_uah)
			val->intval = min_t(s64, INT_MAX,
				div_s64((s64)(d->design_uah - s->charge_uah) * 3600,
					s->current_ua));
		else
			ret = -ENODATA;
		break;
	case POWER_SUPPLY_PROP_VOLTAGE_MIN_DESIGN: val->intval = 12000000; break;
	case POWER_SUPPLY_PROP_VOLTAGE_MAX_DESIGN: val->intval = 16800000; break;
	case POWER_SUPPLY_PROP_TECHNOLOGY: val->intval = POWER_SUPPLY_TECHNOLOGY_LION; break;
	case POWER_SUPPLY_PROP_MANUFACTURER: val->strval = "Waveshare"; break;
	case POWER_SUPPLY_PROP_MODEL_NAME: val->strval = "UPS HAT (E)"; break;
	default: ret = -EINVAL;
	}
out:
	mutex_unlock(&d->lock);
	return ret;
}

static enum power_supply_property mains_props[] = {
	POWER_SUPPLY_PROP_ONLINE, POWER_SUPPLY_PROP_VOLTAGE_NOW,
	POWER_SUPPLY_PROP_CURRENT_NOW, POWER_SUPPLY_PROP_POWER_NOW,
};

static int ups_mains_property(struct power_supply *psy,
		enum power_supply_property prop, union power_supply_propval *val)
{
	struct ups_data *d = power_supply_get_drvdata(psy);
	int ret = 0;

	mutex_lock(&d->lock);
	if (!d->valid && (prop != POWER_SUPPLY_PROP_ONLINE ||
			  !d->ever_valid)) {
		ret = -ENODATA;
		goto out;
	}
	switch (prop) {
	case POWER_SUPPLY_PROP_ONLINE: val->intval = d->sample.online; break;
	case POWER_SUPPLY_PROP_VOLTAGE_NOW: val->intval = d->sample.vbus_uv; break;
	case POWER_SUPPLY_PROP_CURRENT_NOW: val->intval = d->sample.vbus_ua; break;
	case POWER_SUPPLY_PROP_POWER_NOW: val->intval = d->sample.vbus_uw; break;
	default: ret = -EINVAL;
	}
out:
	mutex_unlock(&d->lock);
	return ret;
}

static const struct power_supply_desc battery_desc = {
	.name = "ups_battery", .type = POWER_SUPPLY_TYPE_BATTERY,
	.properties = battery_props, .num_properties = ARRAY_SIZE(battery_props),
	.get_property = ups_battery_property,
};
static const struct power_supply_desc mains_desc = {
	.name = "ups_ac", .type = POWER_SUPPLY_TYPE_MAINS,
	.properties = mains_props, .num_properties = ARRAY_SIZE(mains_props),
	.get_property = ups_mains_property,
};
static char *ups_supplied_to[] = { "ups_battery" };

/* Auxiliary cell voltages in microvolts. */
#define CELL_ATTR(n) \
static ssize_t cell_voltage_##n##_show(struct device *dev, \
	struct device_attribute *attr, char *buf) \
{ \
	struct power_supply *psy = container_of(dev, struct power_supply, dev); \
	struct ups_data *d = power_supply_get_drvdata(psy); \
	int value; \
	mutex_lock(&d->lock); \
	if (!d->valid) { mutex_unlock(&d->lock); return -ENODATA; } \
	value = d->sample.cell_uv[(n) - 1]; \
	mutex_unlock(&d->lock); \
	return sysfs_emit(buf, "%d\n", value); \
} \
static DEVICE_ATTR_RO(cell_voltage_##n)
CELL_ATTR(1); CELL_ATTR(2); CELL_ATTR(3); CELL_ATTR(4);

static struct attribute *battery_attrs[] = {
	&dev_attr_cell_voltage_1.attr, &dev_attr_cell_voltage_2.attr,
	&dev_attr_cell_voltage_3.attr, &dev_attr_cell_voltage_4.attr, NULL,
};
ATTRIBUTE_GROUPS(battery);

static int ups_probe(struct i2c_client *client)
{
	struct ups_data *d;
	struct power_supply_config cfg = {};
	u32 mah = design_capacity_mah;

	if (!i2c_check_functionality(client->adapter, I2C_FUNC_SMBUS_READ_BYTE_DATA |
					     I2C_FUNC_SMBUS_READ_I2C_BLOCK))
		return -EOPNOTSUPP;
	if (client->dev.of_node)
		of_property_read_u32(client->dev.of_node,
			"charge-full-design-milliamp-hours", &mah);
	if (!mah || mah > 100000)
		return -EINVAL;
	d = devm_kzalloc(&client->dev, sizeof(*d), GFP_KERNEL);
	if (!d)
		return -ENOMEM;
	d->client = client;
	d->design_uah = mah * 1000;
	mutex_init(&d->lock);
	INIT_DELAYED_WORK(&d->work, ups_refresh);
	i2c_set_clientdata(client, d);
	cfg.drv_data = d;
	cfg.attr_grp = battery_groups;
	d->battery = devm_power_supply_register(&client->dev, &battery_desc, &cfg);
	if (IS_ERR(d->battery))
		return PTR_ERR(d->battery);
	cfg.attr_grp = NULL;
	cfg.supplied_to = ups_supplied_to;
	cfg.num_supplicants = ARRAY_SIZE(ups_supplied_to);
	d->mains = devm_power_supply_register(&client->dev, &mains_desc, &cfg);
	if (IS_ERR(d->mains))
		return PTR_ERR(d->mains);
	mod_delayed_work(system_freezable_wq, &d->work, msecs_to_jiffies(UPS_START_MS));
	dev_info(&client->dev, "UPS HAT (E) registered; pack design %u mAh\n", mah);
	return 0;
}

static void ups_stop(struct i2c_client *client)
{
	struct ups_data *d = i2c_get_clientdata(client);

	cancel_delayed_work_sync(&d->work);
}
static void ups_remove(struct i2c_client *client) { ups_stop(client); }
static void ups_shutdown(struct i2c_client *client) { ups_stop(client); }

static int ups_suspend(struct device *dev)
{
	ups_stop(to_i2c_client(dev));
	return 0;
}

static int ups_resume(struct device *dev)
{
	struct ups_data *d = i2c_get_clientdata(to_i2c_client(dev));

	mod_delayed_work(system_freezable_wq, &d->work, 0);
	return 0;
}

static const struct dev_pm_ops ups_pm_ops = {
	.suspend = ups_suspend, .resume = ups_resume,
};

static const struct of_device_id ups_of_match[] = {
	{ .compatible = "waveshare,ups-hat-e" },
	{ .compatible = "ups-hat,battery" }, {}
};
MODULE_DEVICE_TABLE(of, ups_of_match);
static const struct i2c_device_id ups_id[] = {
	{ "ups_hat_e" }, { "ups-hat,battery" }, {}
};
MODULE_DEVICE_TABLE(i2c, ups_id);
static struct i2c_driver ups_driver = {
	.driver = { .name = UPS_NAME, .of_match_table = ups_of_match,
		    .pm = &ups_pm_ops },
#if LINUX_VERSION_CODE < KERNEL_VERSION(6, 3, 0)
	.probe_new = ups_probe,
#else
	.probe = ups_probe,
#endif
	.remove = ups_remove, .shutdown = ups_shutdown,
	.id_table = ups_id,
};
module_i2c_driver(ups_driver);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("Waveshare UPS HAT (E) battery and AC driver");
MODULE_VERSION("2.0");
