/*
 * wmt_launcher: brings up the MT6768 CONNAC1 connectivity block (WMT/STP over BTIF)
 * in place of MediaTek's wmt_loader + wmt_launcher, which are Android 11 blobs.
 *
 *  1. /dev/wmtdetect: tell the kernel the SoC chip id and run the WMT module init,
 *     which creates /dev/stpwmt, /dev/wmtWifi and /dev/stpbt.
 *  2. /dev/stpwmt: select STP over BTIF, then serve the firmware lookups the kernel
 *     makes while powering the chip on ("srh_rom_patch", "srh_patch").
 *
 * After that "echo 1 > /dev/wmtWifi" (libhardware_legacy does it) creates wlan0.
 *
 * Firmware header (struct wmt_rom_patch): "ALPS" at 16, u2HwVer at 20, u4PatchAddr at
 * 24, patch type in the last byte at 31. The low byte of u4PatchAddr is a flag, not
 * address bits, and must be cleared or the chip loads the patch and stops answering.
 */

#define LOG_TAG "wmt_launcher"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <stdarg.h>
static void logmsg(const char *lvl, const char *fmt, ...)
{
	va_list ap;
	fprintf(stderr, "[wmt-%s] ", lvl);
	va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
	fputc('\n', stderr);
}
#define ALOGE(...) logmsg("E", __VA_ARGS__)
#define ALOGI(...) logmsg("I", __VA_ARGS__)
#define ALOGD(...) logmsg("D", __VA_ARGS__)

#define FW_DIR "/vendor/firmware"
#define DETECT_DEV "/dev/wmtdetect"
#define WMT_DEV "/dev/stpwmt"

/* drivers/misc/mediatek/connectivity/common/common_detect/wmt_detect.h */
#define WMT_DETECT_IOC_MAGIC 'w'
#define COMBO_IOCTL_GET_CHIP_ID _IOR(WMT_DETECT_IOC_MAGIC, 0, int)
#define COMBO_IOCTL_SET_CHIP_ID _IOW(WMT_DETECT_IOC_MAGIC, 1, int)
#define COMBO_IOCTL_GET_SOC_CHIP_ID _IOR(WMT_DETECT_IOC_MAGIC, 3, int)
#define COMBO_IOCTL_DO_MODULE_INIT _IOR(WMT_DETECT_IOC_MAGIC, 4, int)

/* drivers/misc/mediatek/connectivity/common/common_main/linux/wmt_dev.c */
#define WMT_IOC_MAGIC 0xa0
#define WMT_IOCTL_SET_STP_MODE _IOW(WMT_IOC_MAGIC, 5, int)
#define WMT_IOCTL_SET_LAUNCHER_KILL _IOW(WMT_IOC_MAGIC, 13, int)
#define WMT_IOCTL_SET_PATCH_NUM _IOW(WMT_IOC_MAGIC, 14, int)
#define WMT_IOCTL_SET_PATCH_INFO _IOW(WMT_IOC_MAGIC, 15, char *)
#define WMT_IOCTL_SET_ROM_PATCH_INFO _IOW(WMT_IOC_MAGIC, 31, char *)

/* STP over BTIF, FM over the common interface: wmt_lib_set_hif() bits [3:0] / [7:4]. */
#define STP_BTIF_FULL 0x3
#define WMT_FM_COMM 0x2
#define HIF_CONF (STP_BTIF_FULL | (WMT_FM_COMM << 4))

#define DEFAULT_CHIP_ID 0x6768

/* ENUM_WMTDRV_TYPE_T values that have ROM patches. */
enum { TYPE_BT = 0, TYPE_WIFI = 3, TYPE_WMT = 4 };

struct wmt_patch_info {
	uint32_t seq_or_type;
	uint8_t addr[4];
	uint8_t name[256];
};

struct rom_patch {
	int type;
	char name[256];
	uint32_t emi_offset;
};

static char g_prefix[32];
static struct rom_patch g_rom[8];
static int g_rom_count;
static char g_mcu_patch[256];
static uint32_t g_mcu_addr;

static int wait_for(const char *path, int seconds)
{
	for (int i = 0; i < seconds * 10; i++) {
		if (access(path, F_OK) == 0)
			return 0;
		usleep(100000);
	}
	return -1;
}

static int read_header(const char *name, uint8_t hdr[32])
{
	char path[512];
	snprintf(path, sizeof(path), "%s/%s", FW_DIR, name);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return -1;
	int n = read(fd, hdr, 32);
	close(fd);
	return (n == 32 && !memcmp(hdr + 16, "ALPS", 4)) ? 0 : -1;
}

/* The chip family comes from the WiFi RAM code name, e.g. WIFI_RAM_CODE_soc1_0_1a_1.bin. */
static void scan_firmware(void)
{
	DIR *d = opendir(FW_DIR);
	struct dirent *e;

	if (!d) {
		ALOGE("cannot open %s: %s", FW_DIR, strerror(errno));
		return;
	}
	while ((e = readdir(d))) {
		if (!strncmp(e->d_name, "WIFI_RAM_CODE_soc", 17)) {
			const char *p = e->d_name + 14;
			const char *end = strchr(p + 3, '_');
			if (end && (end = strchr(end + 1, '_')) && (size_t)(end - p) < sizeof(g_prefix)) {
				memcpy(g_prefix, p, end - p);
				g_prefix[end - p] = 0;
			}
		}
	}

	rewinddir(d);
	size_t plen = strlen(g_prefix);
	while (plen && (e = readdir(d))) {
		uint8_t hdr[32];
		if (strncmp(e->d_name, g_prefix, plen) || e->d_name[plen] != '_')
			continue;
		if (!strstr(e->d_name, "_hdr.bin") || read_header(e->d_name, hdr))
			continue;

		uint32_t addr = hdr[24] | hdr[25] << 8 | hdr[26] << 16 | (uint32_t)hdr[27] << 24;
		addr &= 0xffffff00;
		int type = hdr[31];

		if (strstr(e->d_name, "_patch_mcu")) {
			snprintf(g_mcu_patch, sizeof(g_mcu_patch), "%s", e->d_name);
			g_mcu_addr = addr;
		} else if ((type == TYPE_BT || type == TYPE_WIFI || type == TYPE_WMT) &&
			   g_rom_count < (int)(sizeof(g_rom) / sizeof(g_rom[0]))) {
			struct rom_patch *r = &g_rom[g_rom_count++];
			r->type = type;
			snprintf(r->name, sizeof(r->name), "%s", e->d_name);
			r->emi_offset = addr & 0x00ffffff;
		}
	}
	closedir(d);

	ALOGI("chip family %s, %d ROM patches, MCU patch %s @0x%08x", g_prefix, g_rom_count,
	      g_mcu_patch[0] ? g_mcu_patch : "(none)", g_mcu_addr);
	for (int i = 0; i < g_rom_count; i++)
		ALOGI("  type %d: %s @ EMI +0x%06x", g_rom[i].type, g_rom[i].name, g_rom[i].emi_offset);
}

static int detect_chip(void)
{
	if (wait_for(DETECT_DEV, 10)) {
		ALOGE("%s did not appear", DETECT_DEV);
		return -1;
	}
	int fd = open(DETECT_DEV, O_RDWR | O_CLOEXEC);
	if (fd < 0) {
		ALOGE("open %s: %s", DETECT_DEV, strerror(errno));
		return -1;
	}

	int chip = ioctl(fd, COMBO_IOCTL_GET_CHIP_ID, 0);
	if (chip <= 0)
		chip = ioctl(fd, COMBO_IOCTL_GET_SOC_CHIP_ID, 0);
	if (chip <= 0)
		chip = DEFAULT_CHIP_ID;
	ALOGI("chip id 0x%x", chip);

	ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, chip);
	int ret = ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, chip);
	ALOGI("module init: %d", ret);
	close(fd);
	return 0;
}

static void set_addr(uint8_t out[4], uint32_t v)
{
	out[0] = v;
	out[1] = v >> 8;
	out[2] = v >> 16;
	out[3] = v >> 24;
}

static int serve_rom_patch(int fd)
{
	if (!g_rom_count)
		return -1;
	for (int i = 0; i < g_rom_count; i++) {
		struct wmt_patch_info info;
		memset(&info, 0, sizeof(info));
		info.seq_or_type = g_rom[i].type;
		set_addr(info.addr, g_rom[i].emi_offset);
		snprintf((char *)info.name, sizeof(info.name), "%s", g_rom[i].name);
		if (ioctl(fd, WMT_IOCTL_SET_ROM_PATCH_INFO, &info) < 0)
			ALOGE("SET_ROM_PATCH_INFO %s: %s", g_rom[i].name, strerror(errno));
	}
	return 0;
}

static int serve_patch(int fd)
{
	if (!g_mcu_patch[0])
		return -1;
	struct wmt_patch_info info;
	memset(&info, 0, sizeof(info));
	info.seq_or_type = 1;
	set_addr(info.addr, g_mcu_addr);
	snprintf((char *)info.name, sizeof(info.name), "%s", g_mcu_patch);
	ioctl(fd, WMT_IOCTL_SET_PATCH_NUM, 1);
	if (ioctl(fd, WMT_IOCTL_SET_PATCH_INFO, &info) < 0) {
		ALOGE("SET_PATCH_INFO: %s", strerror(errno));
		return -1;
	}
	return 0;
}

int main(void)
{
	scan_firmware();
	if (detect_chip())
		return 1;

	if (wait_for(WMT_DEV, 10)) {
		ALOGE("%s did not appear", WMT_DEV);
		return 1;
	}
	int fd = open(WMT_DEV, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (fd < 0) {
		ALOGE("open %s: %s", WMT_DEV, strerror(errno));
		return 1;
	}

	/* The kernel needs the SOC cfg name (clock/BTIF, co_clock_flag=1) and an
	 * explicit chip id before power-on, or the BTIF transport never comes up. */
	{
		char cfg[256];
		memset(cfg, 0, sizeof(cfg));
		snprintf(cfg, sizeof(cfg), "WMT_SOC.cfg");
		if (ioctl(fd, WMT_IOCTL_WMT_CFG_NAME, cfg) < 0)
			ALOGE("WMT_CFG_NAME: %s", strerror(errno));
		else
			ALOGI("WMT cfg file set: WMT_SOC.cfg");
		if (ioctl(fd, WMT_IOCTL_WMT_TELL_CHIPID, chip) < 0)
			ALOGE("TELL_CHIPID: %s", strerror(errno));
		else
			ALOGI("told kernel chip id 0x%x", chip);
	}
	if (ioctl(fd, WMT_IOCTL_SET_STP_MODE, HIF_CONF) < 0)
		ALOGE("SET_STP_MODE: %s", strerror(errno));
	ioctl(fd, WMT_IOCTL_SET_LAUNCHER_KILL, 0);
	ALOGI("serving %s", WMT_DEV);

	for (;;) {
		struct pollfd p = { fd, POLLIN, 0 };
		if (poll(&p, 1, -1) < 0) {
			if (errno == EINTR)
				continue;
			ALOGE("poll: %s", strerror(errno));
			usleep(100000);
			continue;
		}

		char cmd[256];
		int n = read(fd, cmd, sizeof(cmd) - 1);
		if (n <= 0) {
			usleep(20000);
			continue;
		}
		cmd[n] = 0;
		ALOGI("kernel asks: %s", cmd);

		int ret = 0;
		if (!strncmp(cmd, "srh_rom_patch", 13))
			ret = serve_rom_patch(fd);
		else if (!strncmp(cmd, "srh_patch", 9))
			ret = serve_patch(fd);

		const char *reply = ret ? "fail" : "ok";
		if (write(fd, reply, strlen(reply)) < 0)
			ALOGE("write reply: %s", strerror(errno));
	}
	return 0;
}
