/*
 * wmt-init: what Android's wmt_loader does, minus the daemon.
 *
 *   ioctl(/dev/wmtdetect, COMBO_IOCTL_SET_CHIP_ID, 0x6768)
 *   ioctl(/dev/wmtdetect, COMBO_IOCTL_DO_MODULE_INIT, 0x6768)
 *
 * The first sets WMT_CHIP_TYPE_SOC, the second runs do_common_drv_init()
 * which registers the consys platform driver and powers the block.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

#define COMBO_IOCTL_SET_CHIP_ID    _IOW('w', 1, int)
#define COMBO_IOCTL_DO_MODULE_INIT _IOR('w', 4, int)

int main(int argc, char **argv)
{
	int chip = (argc > 1) ? (int)strtol(argv[1], NULL, 0) : 0x6768;
	int fd = open("/dev/wmtdetect", O_RDWR);

	if (fd < 0) {
		fprintf(stderr, "open /dev/wmtdetect: %s\n", strerror(errno));
		return 1;
	}
	if (ioctl(fd, COMBO_IOCTL_SET_CHIP_ID, (unsigned long)chip) < 0)
		fprintf(stderr, "SET_CHIP_ID(0x%x): %s\n", chip, strerror(errno));
	else
		fprintf(stderr, "chip id 0x%x set\n", chip);

	if (ioctl(fd, COMBO_IOCTL_DO_MODULE_INIT, (unsigned long)chip) < 0)
		fprintf(stderr, "DO_MODULE_INIT: %s\n", strerror(errno));
	else
		fprintf(stderr, "module init returned ok\n");

	close(fd);
	return 0;
}
