// SPDX-License-Identifier: GPL-2.0-only
/*
 * stpbt-bridge: give BlueZ an hci0 out of MediaTek's /dev/stpbt.
 *
 * The downstream MT6768 BT driver (bt/mt66xx/legacy/stp_chrdev_bt.c) only
 * exposes a char device that speaks raw H4 through the WMT/STP transport. That
 * is what Android's Bluedroid HAL talks to; BlueZ has no way to use it.
 *
 * This daemon sits in between:
 *
 *   kernel BT core  <->  pty (N_HCI line discipline, H4)  <->  this process
 *                                                              <->  /dev/stpbt
 *
 * Opening /dev/stpbt powers the BT half of the connsys chip on (WMT func_on)
 * and closing it powers it off again, so hci0 exists exactly as long as this
 * process runs. The kernel registers the controller with bus type UART, which
 * is how BlueZ has always driven serial dongles, so nothing in BlueZ needs to
 * know about MediaTek.
 *
 * Why not register an hci_dev inside the kernel driver? That would work too,
 * but every change to it costs a BROM flash. This way the kernel side is only
 * Kconfig and all the glue can be iterated over ssh.
 *
 * Options:
 *   -d <dev>       char device to bridge (default /dev/stpbt)
 *   -a <addr>      BD address to give the controller, e.g. 20:CD:6E:3E:A9:E0.
 *                  Out of the box the firmware answers with a placeholder
 *                  (00:00:46:76:63:01) that every MediaTek device shares.
 *                  Android's HAL writes the NVRAM address into the chip with a
 *                  vendor command; this does the same before the kernel ever
 *                  sees the controller, so the kernel, the radio and remote
 *                  devices all agree on the address. It does not survive a BT
 *                  power cycle, hence it is applied on every start.
 *   -t             trace: one line per HCI command and its reply
 *   -x             hex dump the first 64 packets in each direction
 *   -n             do not detach into the background
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/param.h>
#include <sys/time.h>
#include <termios.h>
#include <unistd.h>
#include <linux/tty.h>

#define HCIUARTSETPROTO		_IOW('U', 200, int)
#define HCI_UART_H4		0

/* BT_write() in the kernel driver refuses anything larger. */
#define STPBT_MAX_WRITE		2048
/* BT_read() never returns more than this either. */
#define STPBT_MAX_READ		2048

#define H4_CMD			0x01
#define H4_ACL			0x02
#define H4_SCO			0x03
#define H4_EVT			0x04

#define HCI_EVT_CMD_COMPLETE	0x0e
#define HCI_EVT_CMD_STATUS	0x0f
#define HCI_OP_READ_BD_ADDR	0x1009

#define RXBUF_SIZE		(64 * 1024 + 64)

static volatile sig_atomic_t stopping;

static struct timeval t0;

/* Seconds since start, for the trace: shows how long the chip was left scanning. */
static double now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return (tv.tv_sec - t0.tv_sec) + (tv.tv_usec - t0.tv_usec) / 1e6;
}

static void on_signal(int sig)
{
	(void)sig;
	stopping = 1;
}

static int parse_bdaddr(const char *s, unsigned char out[6])
{
	unsigned v[6];

	if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x", &v[0], &v[1], &v[2],
		   &v[3], &v[4], &v[5]) != 6)
		return -1;
	for (int i = 0; i < 6; i++)
		out[i] = v[i];
	return 0;
}

static void hexdump(const char *tag, const unsigned char *p, size_t n)
{
	char line[80];
	int off;

	for (size_t i = 0; i < n; i += 16) {
		off = snprintf(line, sizeof(line), "%s %04zx:", tag, i);
		for (size_t j = i; j < n && j < i + 16; j++)
			off += snprintf(line + off, sizeof(line) - off, " %02x", p[j]);
		fprintf(stderr, "%s\n", line);
	}
}

/*
 * Total length of an H4 packet including the type byte, 0 if the header is
 * not complete yet, -1 if the type is unknown. Same layout the kernel's
 * h4_recv_buf() parses (net/bluetooth/h4_recv.h). Byte indices, with the
 * type byte at 0:
 *
 *   command  01  opcode_lo  opcode_hi  plen      params[plen]   -> 4 + p[3]
 *   acl      02  handle_lo  handle_hi  dlen_lo   dlen_hi  data  -> 5 + le16(p[3])
 *   sco      03  handle_lo  handle_hi  dlen      data[dlen]    -> 4 + p[3]
 *   event    04  code       plen       params[plen]             -> 3 + p[2]
 */
static ssize_t h4_packet_len(const unsigned char *p, size_t n)
{
	size_t len;

	if (n < 1)
		return 0;
	switch (p[0]) {
	case H4_CMD:
	case H4_SCO:
		if (n < 4)
			return 0;
		len = 4 + p[3];
		break;
	case H4_ACL:
		if (n < 5)
			return 0;
		len = 5 + p[3] + (p[4] << 8);
		break;
	case H4_EVT:
		if (n < 3)
			return 0;
		len = 3 + p[2];
		break;
	default:
		return -1;
	}
	return (len <= n) ? (ssize_t)len : 0;
}

/*
 * Walk the buffered bytes from the controller. Complete packets are handed to
 * the patcher; whatever is left is a partial packet and stays in the buffer.
 * Returns the number of bytes ready to go to the kernel.
 */
static size_t h4_consume(unsigned char *buf, size_t len,
			 void (*fix)(unsigned char *, size_t, void *), void *arg)
{
	size_t done = 0;

	while (done < len) {
		ssize_t plen = h4_packet_len(buf + done, len - done);

		if (plen < 0) {
			/* Unknown type: drop one byte and resync. */
			fprintf(stderr, "stpbt-bridge: unknown H4 type 0x%02x, resyncing\n",
				buf[done]);
			done++;
			continue;
		}
		if (plen == 0)
			break;
		if (fix)
			fix(buf + done, plen, arg);
		done += plen;
	}

	if (done > 0 && done < len)
		memmove(buf, buf + done, len - done);
	return done;
}

struct bridge {
	int trace;			/* one line per command and reply */
	int hex;			/* hex dump the first packets */
	int have_addr;
	unsigned char addr[6];
	unsigned long from_chip;	/* packets seen from the controller */
	unsigned long to_chip;		/* packets seen from the kernel */
};

#define TRACE_LIMIT	4096
#define HEX_LIMIT	64

/*
 * The firmware advertises "Synchronization Train" in its feature bitmap but
 * does not implement HCI_Read_Sync_Train_Params (0x0c77): it answers "Unknown
 * HCI Command", and the kernel's init sequence gives up right there. The
 * kernel only sends that command because of this feature bit
 * (lmp_sync_train_capable() reads features[2][0] & 0x04, i.e. LMP features
 * page 2, byte 0, bit 2), and train/CSB is not something a phone uses, so
 * clear the bit in the page 2 reply.
 *
 * Read_Local_Extended_Features replies "status, page, max page, 8 bytes", the
 * page's byte 0 first. Page 0 is not touched: there bit 2 of byte 7 is LE
 * Coded PHY, an unrelated feature.
 */
#define LMP_SYNC_TRAIN		0x04
#define LMP_PAGE_2		2
#define HCI_OP_READ_LOCAL_EXT_FEATURES	0x1004

static void patch_features(unsigned char *p, size_t len)
{
	if (p[0] != H4_EVT || p[1] != HCI_EVT_CMD_COMPLETE || len < 17)
		return;
	if (p[6] != 0x00 || p[7] != LMP_PAGE_2)
		return;
	if (p[4] != (HCI_OP_READ_LOCAL_EXT_FEATURES & 0xff) ||
	    p[5] != (HCI_OP_READ_LOCAL_EXT_FEATURES >> 8))
		return;

	if (p[9] & LMP_SYNC_TRAIN) {
		p[9] &= ~LMP_SYNC_TRAIN;
		fprintf(stderr, "stpbt-bridge: cleared the Sync Train feature bit the firmware advertises without implementing\n");
	}
}

#define HCI_OP_READ_LOCAL_COMMANDS	0x1002
/* Start of the 64 command bitmap bytes in the Command Complete reply. */
#define CMD_BITMAP_OFF		7

/*
 * The firmware's list of supported commands leaves out LE Set Scan Enable,
 * LE Create Connection, LE Connection Update and LE Read Remote Used
 * Features, although all four work. The kernel trusts that list twice over:
 * it enables an LE event only when the matching command is advertised
 * (le_setup() in hci_core.c), so with the list as the firmware sends it, the
 * LE Advertising Report and LE Connection Complete events stay masked. The
 * controller then goes silent for LE the moment the kernel brings it up.
 * Set the four bits the kernel tests: commands[26] & 0x08, [26] & 0x10,
 * [27] & 0x04 and [27] & 0x20.
 */
static void patch_commands(unsigned char *p, size_t len)
{
	static const struct {
		unsigned char byte;
		unsigned char mask;
		const char *name;
	} missing[] = {
		{ 26, 0x08, "LE Set Scan Enable" },
		{ 26, 0x10, "LE Create Connection" },
		{ 27, 0x04, "LE Connection Update" },
		{ 27, 0x20, "LE Read Remote Used Features" },
	};
	size_t i;

	if (p[0] != H4_EVT || p[1] != HCI_EVT_CMD_COMPLETE || p[6] != 0x00)
		return;
	if (p[4] != (HCI_OP_READ_LOCAL_COMMANDS & 0xff) ||
	    p[5] != (HCI_OP_READ_LOCAL_COMMANDS >> 8))
		return;
	if (len < CMD_BITMAP_OFF + 64)
		return;

	for (i = 0; i < sizeof(missing) / sizeof(missing[0]); i++) {
		unsigned char *b = p + CMD_BITMAP_OFF + missing[i].byte;

		if (!(*b & missing[i].mask)) {
			*b |= missing[i].mask;
			fprintf(stderr, "stpbt-bridge: added %s to the controller's supported command list\n",
				missing[i].name);
		}
	}
}

/* Controller -> kernel. Trace, then fix up. */
static void on_packet_from_chip(unsigned char *p, size_t len, void *priv)
{
	struct bridge *b = priv;
	unsigned long seq = b->from_chip++;

	if (b->trace && seq < TRACE_LIMIT) {
		if (p[0] == H4_EVT && p[1] == HCI_EVT_CMD_COMPLETE && len >= 7)
			fprintf(stderr, "[%8.3f] chip> complete 0x%02x%02x status 0x%02x\n",
				now(), p[5], p[4], p[6]);
		else if (p[0] == H4_EVT && p[1] == HCI_EVT_CMD_STATUS && len >= 7)
			/* Command Status: status, num command packets, opcode */
			fprintf(stderr, "[%8.3f] chip> status   0x%02x%02x status 0x%02x\n",
				now(), p[6], p[5], p[3]);
		else if (p[0] == H4_EVT)
			fprintf(stderr, "[%8.3f] chip> event    0x%02x plen %u\n", now(), p[1], p[2]);
		else if (p[0] == H4_ACL)
			fprintf(stderr, "[%8.3f] chip> acl      len %u\n", now(), p[3] + (p[4] << 8));
		else
			fprintf(stderr, "[%8.3f] chip> type 0x%02x len %zu\n", now(), p[0], len);
	}
	if (b->hex && seq < HEX_LIMIT)
		hexdump("chip>", p, len);

	patch_features(p, len);
	patch_commands(p, len);
}

/* Kernel -> controller. */
static void on_packet_to_chip(unsigned char *p, size_t len, void *priv)
{
	struct bridge *b = priv;
	unsigned long seq = b->to_chip++;

	if (b->trace && seq < TRACE_LIMIT) {
		if (p[0] == H4_CMD)
			fprintf(stderr, "[%8.3f] cpu > command  0x%02x%02x plen %u\n", now(), p[2], p[1], p[3]);
		else if (p[0] == H4_ACL)
			fprintf(stderr, "[%8.3f] cpu > acl      handle 0x%04x len %u\n",
				now(), p[1] | ((p[2] & 0x0f) << 8), p[3] + (p[4] << 8));
		else
			fprintf(stderr, "[%8.3f] cpu > type 0x%02x len %zu\n", now(), p[0], len);
	}
	if (b->hex && seq < HEX_LIMIT)
		hexdump("cpu >", p, len);
}

static int write_all(int fd, const unsigned char *buf, size_t len);
static int write_stpbt(int fd, const unsigned char *buf, size_t len);

struct sink {
	int out;
	int to_chip;
	struct bridge *b;
	int err;
};

/* h4_consume() hands every complete packet to this: log it, write it out. */
static void sink_packet(unsigned char *p, size_t len, void *priv)
{
	struct sink *s = priv;
	int ret;

	if (s->to_chip) {
		on_packet_to_chip(p, len, s->b);
		ret = write_stpbt(s->out, p, len);
	} else {
		on_packet_from_chip(p, len, s->b);
		ret = write_all(s->out, p, len);
	}
	if (ret < 0)
		s->err = -1;
}

/*
 * Feed whatever is buffered on one side through the H4 reassembler. Complete
 * packets are logged, fixed up and written out one by one; a partial packet
 * stays behind in the buffer. Returns -1 on a write error.
 */
static int flush_side(unsigned char *buf, size_t *len, int out, int to_chip,
		      struct bridge *b)
{
	struct sink s = { .out = out, .to_chip = to_chip, .b = b, .err = 0 };
	size_t ready = h4_consume(buf, *len, sink_packet, &s);

	*len -= ready;
	return s.err;
}

static int write_all(int fd, const unsigned char *buf, size_t len)
{
	size_t off = 0;

	while (off < len) {
		ssize_t n = write(fd, buf + off, len - off);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				/* Never spin on a full pty. */
				usleep(5000);
				continue;
			}
			return -1;
		}
		off += n;
	}
	return 0;
}

/*
 * The STP TX queue can fill up; the driver then returns 0 from
 * mtk_wcn_stp_send_data(), which BT_write() turns into -EAGAIN. Its poll()
 * always reports writable, so a short sleep is the only backoff there is.
 */
static int write_stpbt(int fd, const unsigned char *buf, size_t len)
{
	size_t off = 0;
	int retries = 0;

	while (off < len) {
		size_t chunk = MIN(len - off, STPBT_MAX_WRITE);
		ssize_t n = write(fd, buf + off, chunk);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			if (errno == EAGAIN || errno == EWOULDBLOCK) {
				if (++retries > 400) {
					fprintf(stderr, "stpbt-bridge: STP TX queue stuck, dropping %zu bytes\n",
						len - off);
					return -1;
				}
				usleep(5000);
				continue;
			}
			return -1;
		}
		off += n;
	}
	return 0;
}

static int open_controller(const char *dev)
{
	/*
	 * This is the power-on: BT_open() runs the WMT func_on(BT) sequence and
	 * fails with EIO if connsys is not up (i.e. WiFi was never powered on).
	 */
	int fd = open(dev, O_RDWR | O_NONBLOCK | O_CLOEXEC);

	if (fd < 0) {
		fprintf(stderr, "stpbt-bridge: open %s: %s\n", dev, strerror(errno));
		if (errno == EIO)
			fprintf(stderr, "stpbt-bridge: the driver could not turn BT on; is connsys up (/dev/wmtWifi)?\n");
		return -1;
	}

	/* Drop anything the controller queued before we got here. */
	for (;;) {
		unsigned char junk[STPBT_MAX_READ];
		ssize_t n = read(fd, junk, sizeof(junk));

		if (n <= 0)
			break;
	}
	return fd;
}

#define MTK_OP_SET_BD_ADDR	0xfc1a

/*
 * Send one HCI command to the controller and wait for its Command Complete.
 * Only used at start-up, before the kernel is attached, so a plain search
 * for the matching event is enough. Returns the number of return parameter
 * bytes, or -1 if there is no reply or the command failed.
 */
static ssize_t hci_command(int fd, uint16_t opcode, const unsigned char *params,
			   size_t plen, unsigned char *status, unsigned char *resp,
			   size_t resp_size)
{
	unsigned char cmd[4 + 32], buf[512];
	struct pollfd pfd = { .events = POLLIN };
	size_t got = 0;
	int tries;

	if (plen > 32)
		return -1;
	cmd[0] = H4_CMD;
	cmd[1] = opcode & 0xff;
	cmd[2] = opcode >> 8;
	cmd[3] = plen;
	memcpy(cmd + 4, params, plen);
	if (write(fd, cmd, 4 + plen) != (ssize_t)(4 + plen)) {
		perror("stpbt-bridge: write hci command");
		return -1;
	}

	pfd.fd = fd;
	/* Up to two seconds; the controller normally answers in a few ms. */
	for (tries = 0; tries < 20; tries++) {
		size_t i = 0;

		while (i + 7 <= got) {
			size_t n;

			if (buf[i] != H4_EVT || buf[i + 1] != HCI_EVT_CMD_COMPLETE) {
				i++;
				continue;
			}
			n = 3 + buf[i + 2];
			if (i + n > got)
				break;
			if (buf[i + 4] == (opcode & 0xff) && buf[i + 5] == (opcode >> 8)) {
				*status = buf[i + 6];
				n -= 7;
				if (resp && n) {
					size_t copy = MIN(n, resp_size);

					memcpy(resp, buf + i + 7, copy);
					return copy;
				}
				return 0;
			}
			i += n;
		}

		if (poll(&pfd, 1, 100) <= 0)
			continue;
		{
			ssize_t n = read(fd, buf + got, sizeof(buf) - got);

			if (n > 0)
				got += n;
		}
	}
	fprintf(stderr, "stpbt-bridge: no reply to command 0x%04x\n", opcode);
	return -1;
}

/*
 * Give the controller its real BD address. Out of the box the firmware
 * answers HCI_Read_BD_ADDR with 00:00:46:76:63:01, a placeholder shared by
 * every MediaTek device. Android's HAL loads the address from NVRAM into the
 * chip with this vendor command; do the same before the kernel first sees
 * the controller, so the kernel, the radio and remote devices all agree.
 * The setting survives HCI Reset but not a BT power cycle, hence every start.
 *
 * 0xFC1A takes the six address octets least significant first plus one
 * trailing zero byte. Returns -1 unless the controller ends up with exactly
 * the requested address: the kernel must never be told one address while the
 * radio uses another.
 */
static int set_controller_address(int fd, const unsigned char addr[6])
{
	unsigned char params[7], status = 0xff, got[6] = { 0 };
	ssize_t n;

	for (int i = 0; i < 6; i++)
		params[i] = addr[5 - i];
	params[6] = 0x00;

	if (hci_command(fd, MTK_OP_SET_BD_ADDR, params, sizeof(params), &status,
			NULL, 0) < 0 || status != 0x00) {
		fprintf(stderr, "stpbt-bridge: setting the BD address failed (status 0x%02x)\n", status);
		return -1;
	}

	n = hci_command(fd, HCI_OP_READ_BD_ADDR, NULL, 0, &status, got, sizeof(got));
	if (n < 6 || status != 0x00 || memcmp(got, params, 6) != 0) {
		fprintf(stderr, "stpbt-bridge: the controller did not keep the BD address\n");
		return -1;
	}

	fprintf(stderr, "stpbt-bridge: controller BD address set to %02x:%02x:%02x:%02x:%02x:%02x\n",
		addr[0], addr[1], addr[2], addr[3], addr[4], addr[5]);
	return 0;
}

/*
 * Create the pty and hand the slave side to the kernel's HCI UART line
 * discipline with the H4 protocol. The kernel registers hci<idx> right away;
 * the controller itself is only initialised when something brings it up.
 */
static int make_hci_uart(int *master_out)
{
	char name[PATH_MAX];
	int m, s, ldisc, proto;

	m = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (m < 0) {
		perror("posix_openpt");
		return -1;
	}
	if (grantpt(m) || unlockpt(m)) {
		perror("grantpt/unlockpt");
		close(m);
		return -1;
	}
	if (ptsname_r(m, name, sizeof(name))) {
		perror("ptsname_r");
		close(m);
		return -1;
	}

	s = open(name, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (s < 0) {
		perror("open pty slave");
		close(m);
		return -1;
	}

	ldisc = N_HCI;
	if (ioctl(s, TIOCSETD, &ldisc) < 0) {
		perror("TIOCSETD N_HCI (is CONFIG_BT_HCIUART built in?)");
		close(s);
		close(m);
		return -1;
	}

	proto = HCI_UART_H4;
	if (ioctl(s, HCIUARTSETPROTO, proto) < 0) {
		perror("HCIUARTSETPROTO H4");
		ldisc = N_TTY;
		ioctl(s, TIOCSETD, &ldisc);
		close(s);
		close(m);
		return -1;
	}

	*master_out = m;
	return s;
}

static void drop_hci_uart(int s, int m)
{
	int ldisc = N_TTY;

	/* Switching the ldisc back runs hci_uart_tty_close(): hci0 goes away. */
	ioctl(s, TIOCSETD, &ldisc);
	close(s);
	close(m);
}

static void usage(const char *prog)
{
	fprintf(stderr,
		"usage: %s [-d <dev>] [-a <bdaddr>] [-t] [-x] [-n]\n"
		"  -d <dev>   char device to bridge (default /dev/stpbt)\n"
		"  -a <addr>  BD address to give the controller (default: leave it as is)\n"
		"  -t         trace: one line per HCI command and its reply\n"
		"  -x         hex dump the first 64 packets in each direction\n"
		"  -n         stay in the foreground\n",
		prog);
}

int main(int argc, char **argv)
{
	const char *dev = "/dev/stpbt";
	struct bridge b = {0};
	int foreground = 0, opt;
	int bt, m = -1, s = -1;
	unsigned char rxbuf[RXBUF_SIZE], txbuf[RXBUF_SIZE];
	size_t rxlen = 0, txlen = 0;

	while ((opt = getopt(argc, argv, "d:a:txn")) != -1) {
		switch (opt) {
		case 'd':
			dev = optarg;
			break;
		case 'a':
			if (parse_bdaddr(optarg, b.addr)) {
				fprintf(stderr, "%s: bad BD address '%s'\n", argv[0], optarg);
				return 2;
			}
			b.have_addr = 1;
			break;
		case 't':
			b.trace = 1;
			break;
		case 'x':
			b.hex = 1;
			break;
		case 'n':
			foreground = 1;
			break;
		default:
			usage(argv[0]);
			return 2;
		}
	}

	bt = open_controller(dev);
	if (bt < 0)
		return 1;

	/* Before the kernel reads the address: the radio has to own it. */
	if (b.have_addr && set_controller_address(bt, b.addr) < 0) {
		close(bt);
		return 1;
	}

	gettimeofday(&t0, NULL);
	s = make_hci_uart(&m);
	if (s < 0) {
		close(bt);
		return 1;
	}
	fprintf(stderr, "stpbt-bridge: %s bridged, BT powered on\n", dev);

	signal(SIGINT, on_signal);
	signal(SIGTERM, on_signal);
	signal(SIGPIPE, SIG_IGN);

	if (!foreground) {
		/* Keep stderr: that is where the log goes. */
		if (daemon(0, 1) < 0)
			perror("daemon");
	}

	while (!stopping) {
		struct pollfd pfd[2] = {
			{ .fd = bt, .events = POLLIN },
			{ .fd = m, .events = POLLIN },
		};
		int r = poll(pfd, 2, -1);

		if (r < 0) {
			if (errno == EINTR)
				continue;
			perror("poll");
			break;
		}

		if (pfd[0].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fprintf(stderr, "stpbt-bridge: %s hung up\n", dev);
			break;
		}
		if (pfd[1].revents & (POLLERR | POLLHUP | POLLNVAL)) {
			fprintf(stderr, "stpbt-bridge: pty hung up\n");
			break;
		}

		/* controller -> kernel */
		if (pfd[0].revents & POLLIN) {
			ssize_t n = read(bt, rxbuf + rxlen,
					 MIN(STPBT_MAX_READ, sizeof(rxbuf) - rxlen));

			if (n < 0 && errno != EAGAIN && errno != EINTR) {
				perror("read stpbt");
				break;
			}
			if (n > 0) {
				rxlen += n;
				if (flush_side(rxbuf, &rxlen, m, 0, &b) < 0) {
					perror("write pty");
					break;
				}
				if (rxlen == sizeof(rxbuf)) {
					/* Should be impossible; resync rather than wedge. */
					fprintf(stderr, "stpbt-bridge: RX overflow, flushing\n");
					rxlen = 0;
				}
			}
		}

		/* kernel -> controller */
		if (pfd[1].revents & POLLIN) {
			ssize_t n = read(m, txbuf + txlen,
					 MIN(STPBT_MAX_READ, sizeof(txbuf) - txlen));

			if (n < 0 && errno != EAGAIN && errno != EINTR) {
				perror("read pty");
				break;
			}
			if (n > 0) {
				txlen += n;
				if (flush_side(txbuf, &txlen, bt, 1, &b) < 0) {
					perror("write stpbt");
					break;
				}
				if (txlen == sizeof(txbuf)) {
					fprintf(stderr, "stpbt-bridge: TX overflow, flushing\n");
					txlen = 0;
				}
			}
		}
	}

	fprintf(stderr, "stpbt-bridge: stopping (%lu packets up, %lu down)\n",
		b.from_chip, b.to_chip);
	drop_hci_uart(s, m);
	/* BT_close() powers the controller off. */
	close(bt);
	return 0;
}
