/* Unit test for the H4 framing and reply fix-ups in stpbt-bridge.c.
 * The functions under test are copied verbatim out of the real source at
 * build time (see the Makefile below), so the test cannot drift from what
 * ships.
 *
 * Build and run:
 *   { sed -n '/^static ssize_t h4_packet_len/,/^}/p;\
 *     sed -n '/^static size_t h4_consume/,/^}/p;\
 *     sed -n '/^#define LMP_SYNC_TRAIN/,/^}/p;\
 *     sed -n '/^#define HCI_OP_READ_LOCAL_COMMANDS/,/^}/p' stpbt-bridge.c; } > frags.inc
 *   gcc -Wall -Wextra -I. -o h4test h4test.c && ./h4test
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/param.h>
#define H4_CMD 1
#define H4_ACL 2
#define H4_SCO 3
#define H4_EVT 4
#define HCI_EVT_CMD_COMPLETE 0x0e

#include "frags.inc"

static int calls;
static void count(unsigned char *p, size_t n, void *a)
{
	(void)p;
	(void)n;
	(void)a;
	calls++;
}

static int fails;

#define CHECK(cond, ...)                       \
	do {                                   \
		if (!(cond)) {                 \
			printf("FAIL: ");      \
			printf(__VA_ARGS__);    \
			printf("\n");           \
			fails++;                \
		}                              \
	} while (0)

int main(void)
{
	unsigned char b[64];
	size_t n, r;

	/* Command Complete for HCI_Reset: 3 + 4 bytes. Complete on its own. */
	memcpy(b, "\x04\x0e\x04\x01\x03\x0c\x00", 7);
	n = 7;
	calls = 0;
	r = h4_consume(b, n, count, NULL);
	CHECK(r == 7 && calls == 1, "event alone: r=%zu calls=%d", r, calls);

	/* Event followed by a partial command: only the event goes out. */
	memcpy(b, "\x04\x0e\x04\x01\x03\x0c\x00", 7);
	n = 7;
	memcpy(b + n, "\x01\x1a\x0c\x02\x00", 5); /* 2 params, 1 so far */
	n += 5;
	calls = 0;
	r = h4_consume(b, n, count, NULL);
	CHECK(r == 7 && calls == 1 && n - r == 5, "event+partial: r=%zu calls=%d", r, calls);
	CHECK(memcmp(b, "\x01\x1a\x0c\x02\x00", 5) == 0, "partial command not kept");

	/* Second half of the command arrives: now it is whole (6 bytes). */
	n = 5;
	b[n++] = 0x01;
	calls = 0;
	r = h4_consume(b, n, count, NULL);
	CHECK(r == 6 && calls == 1, "command tail: r=%zu calls=%d", r, calls);

	/* ACL with a 16 byte payload: 5 + 16. */
	memset(b, 0, sizeof(b));
	b[0] = H4_ACL;
	b[3] = 0x10;
	n = 21;
	calls = 0;
	r = h4_consume(b, n, count, NULL);
	CHECK(r == 21 && calls == 1, "acl: r=%zu", r);

	/* ACL split across two reads, length known after 5 bytes. */
	memcpy(b, "\x02\x40\x00\x10\x00", 5);
	memset(b + 5, 0x5a, 8);
	calls = 0;
	r = h4_consume(b, 13, count, NULL);
	CHECK(r == 0 && calls == 0, "split acl head consumed early: r=%zu", r);
	memset(b + 13, 0x5a, 8);
	calls = 0;
	r = h4_consume(b, 21, count, NULL);
	CHECK(r == 21 && calls == 1, "split acl complete: r=%zu calls=%d", r, calls);

	/* Two events back to back, second one has no parameters. */
	memcpy(b, "\x04\x0e\x04\x01\x03\x0c\x00", 7);
	memcpy(b + 7, "\x04\x12\x00", 3);
	n = 10;
	calls = 0;
	r = h4_consume(b, n, count, NULL);
	CHECK(r == 10 && calls == 2, "two events: r=%zu calls=%d", r, calls);

	/* Garbage byte in front: dropped, the event after it survives. */
	memcpy(b, "\xff\x04\x0e\x04\x01\x03\x0c\x00", 8);
	calls = 0;
	r = h4_consume(b, 8, count, NULL);
	CHECK(r == 8 && calls == 1, "resync: r=%zu calls=%d", r, calls);

	/* Headers that are not complete yet. */
	calls = 0;
	memcpy(b, "\x04", 1);
	r = h4_consume(b, 1, count, NULL);
	CHECK(r == 0 && calls == 0, "1 byte event: r=%zu", r);
	memcpy(b, "\x04\x0e", 2);
	r = h4_consume(b, 2, count, NULL);
	CHECK(r == 0 && calls == 0, "2 byte event: r=%zu", r);
	memcpy(b, "\x02\x40\x00\x10", 4);
	r = h4_consume(b, 4, count, NULL);
	CHECK(r == 0 && calls == 0, "4 byte acl: r=%zu", r);

	/* Event claiming 200 bytes of parameters with only 10 present. */
	memcpy(b, "\x04\xff\xc8", 3);
	memset(b + 3, 0xaa, 7);
	calls = 0;
	r = h4_consume(b, 10, count, NULL);
	CHECK(r == 0 && calls == 0, "truncated event consumed: r=%zu", r);

	/* Every length helper against hand-computed totals. A buffer shorter
	 * than the packet it announces must read as incomplete (0). */
	const unsigned char sco[] = "\x03\x40\x00\x1e";
	const unsigned char acl1[] = "\x02\x40\x00\x01\x00";
	const unsigned char acl256[] = "\x02\x40\x00\x00\x01";
	const unsigned char evt[] = "\x04\x0e\x04";

	CHECK(h4_packet_len((const unsigned char *)"\x01\x03\x0c\x00", 4) == 4, "cmd reset len");
	CHECK(h4_packet_len((const unsigned char *)"\x01\x05\x0c\x03\x01\x02", 6) == 0, "cmd partial");
	CHECK(h4_packet_len(sco, 4) == 0, "sco header only reads complete");
	CHECK(h4_packet_len(sco, 34) == 34, "sco len (4 + 30)");
	CHECK(h4_packet_len(acl1, 5) == 0, "acl header only reads complete");
	CHECK(h4_packet_len(acl1, 6) == 6, "acl len 1 (5 + 1)");
	CHECK(h4_packet_len(acl256, 260) == 0, "acl 256 one byte short");
	CHECK(h4_packet_len(acl256, 261) == 261, "acl len 256 (5 + 256)");
	CHECK(h4_packet_len(evt, 3) == 0, "evt header only reads complete");
	CHECK(h4_packet_len(evt, 7) == 7, "evt len (3 + 4)");
	CHECK(h4_packet_len((const unsigned char *)"\x07", 1) == -1, "unknown type");
	CHECK(h4_packet_len((const unsigned char *)"", 0) == 0, "empty");

	/* Feature fix-up. Sync Train is LMP features page 2, byte 0, bit 2
	 * (lmp_sync_train_capable() in hci_core.h). Extended-features reply:
	 * event, code, length 14, ncmd, opcode 0x1004, status, page, max page,
	 * then the eight feature bytes, byte 0 first. */
	unsigned char ext[17] = { 0x04, 0x0e, 0x0e, 0x01, 0x04, 0x10, 0x00, 0x02, 0x02,
				  0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	patch_features(ext, sizeof(ext));
	CHECK(ext[9] == 0x03, "sync train bit cleared, got 0x%02x", ext[9]);
	CHECK(memcmp(ext + 10, "\x00\x00\x00\x00\x00\x00\x00", 7) == 0, "other feature bytes untouched");
	CHECK(ext[7] == 0x02 && ext[6] == 0x00, "header untouched");

	/* Already clear: must stay clear. */
	ext[9] = 0x01;
	patch_features(ext, sizeof(ext));
	CHECK(ext[9] == 0x01, "clear bit stays clear");

	/* Page 1 and page 0 carry different features in that position and must
	 * be left alone (on page 0, bit 2 of a byte can be LE Coded PHY). */
	ext[9] = 0x07;
	ext[7] = 1;
	patch_features(ext, sizeof(ext));
	CHECK(ext[9] == 0x07, "page 1 left alone");
	ext[7] = 0;
	patch_features(ext, sizeof(ext));
	CHECK(ext[9] == 0x07, "page 0 left alone");

	/* The command failed: nothing to trust, nothing to touch. */
	ext[7] = 2;
	ext[6] = 0x01;
	patch_features(ext, sizeof(ext));
	CHECK(ext[9] == 0x07, "failed read left alone");
	ext[6] = 0x00;

	/* A different command with the same shape is not touched. */
	unsigned char other[17] = { 0x04, 0x0e, 0x0e, 0x01, 0x09, 0x10, 0x00, 0x02, 0x02,
				   0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00 };
	patch_features(other, sizeof(other));
	CHECK(other[9] == 0x07, "other opcode left alone");

	/* The plain Read_Local_Supported_Features reply (page 0) is never
	 * touched, even though its bytes look similar. */
	unsigned char feat[15] = { 0x04, 0x0e, 0x0c, 0x01, 0x03, 0x10, 0x00,
				  0xbf, 0x3e, 0x8d, 0xfe, 0xdb, 0xff, 0x5b, 0x87 };
	patch_features(feat, sizeof(feat));
	CHECK(feat[14] == 0x87, "page 0 plain features left alone");

	/* Too short to hold a feature page: must not read or write past the
	 * buffer (the last byte is a guard). */
	unsigned char shortbuf[17] = { 0x04, 0x0e, 0x0e, 0x01, 0x04, 0x10, 0x00, 0x02, 0x02,
				       0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xee };
	patch_features(shortbuf, 16);
	CHECK(shortbuf[9] == 0x07 && shortbuf[16] == 0xee, "short buffer untouched");

	/* Supported-commands fix-up. Header, then 64 bitmap bytes; the chip
	 * sends zeros for bytes 26..28. Fill the rest with a recognisable
	 * pattern so unintended changes show up. */
	unsigned char cmds[71];
	memcpy(cmds, "\x04\x0e\x44\x01\x02\x10\x00", 7);
	for (int i = 0; i < 64; i++)
		cmds[7 + i] = (unsigned char)(i * 3 + 1);
	cmds[7 + 26] = cmds[7 + 27] = 0;
	unsigned char before[71];
	memcpy(before, cmds, sizeof(cmds));
	patch_commands(cmds, sizeof(cmds));
	CHECK(cmds[7 + 26] == 0x18, "byte 26 gets Scan Enable + Create Connection, got 0x%02x", cmds[7 + 26]);
	CHECK(cmds[7 + 27] == 0x24, "byte 27 gets Connection Update + Read Remote Features, got 0x%02x", cmds[7 + 27]);
	cmds[7 + 26] = cmds[7 + 27] = 0;
	CHECK(memcmp(cmds, before, sizeof(cmds)) == 0, "every other byte untouched");

	/* Running it again changes nothing. */
	patch_commands(cmds, sizeof(cmds));
	CHECK(cmds[7 + 26] == 0x18 && cmds[7 + 27] == 0x24, "idempotent");

	/* Bits the firmware already sets are kept. */
	cmds[7 + 26] = 0x20;
	patch_commands(cmds, sizeof(cmds));
	CHECK(cmds[7 + 26] == 0x38, "existing bit kept, got 0x%02x", cmds[7 + 26]);

	/* Failed read, other opcode, and a short buffer are left alone. */
	cmds[7 + 26] = 0;
	cmds[6] = 0x01;
	patch_commands(cmds, sizeof(cmds));
	CHECK(cmds[7 + 26] == 0x00, "failed read left alone");
	cmds[6] = 0x00;
	cmds[4] = 0x03;
	patch_commands(cmds, sizeof(cmds));
	CHECK(cmds[7 + 26] == 0x00, "other opcode left alone");
	cmds[4] = 0x02;
	patch_commands(cmds, 70);
	CHECK(cmds[7 + 26] == 0x00 && cmds[7 + 63] == before[7 + 63], "short buffer untouched");

	printf(fails ? "H4 FRAMING AND FIX-UPS: %d FAILURE(S)\n"
		     : "H4 FRAMING AND FIX-UPS: ok\n", fails);
	return fails != 0;
}
