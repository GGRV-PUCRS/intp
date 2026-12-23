/* SPDX-License-Identifier: MIT */
/*
 * test_netp_ifaces.c — traffic between two readings of the interfaces.
 *
 * The delta of the sum over all interfaces wraps when one of them goes
 * away, and netp then read 99 for one sample. A name alone is not enough
 * either: a renamed interface would add all that it ever carried.
 */

#include "../../src/backends/netp/netp.h"
#include "intp_test.h"

static struct netp_ifaces prev, cur;

static void add(struct netp_ifaces *l, unsigned int index, const char *name,
		unsigned long long bytes)
{
	INTP_EXPECT_EQ(netp_ifaces_add(l, 0, index, name, bytes), 0);
}

/* An interface of another network namespace, whose index is not known. */
static void add_ns(struct netp_ifaces *l, ino_t netns, const char *name,
		   unsigned long long bytes)
{
	INTP_EXPECT_EQ(netp_ifaces_add(l, netns, 0, name, bytes), 0);
}

static long advance(void)
{
	return (long)netp_ifaces_advance(&prev, &cur);
}

static void test_host(void)
{
	add(&prev, 2, "eth0", 1000);
	add(&prev, 7, "veth1", 5000000);

	/* Both moved. */
	add(&cur, 2, "eth0", 1100);
	add(&cur, 7, "veth1", 5000050);
	INTP_EXPECT_EQ(advance(), 150);
	INTP_EXPECT_EQ(cur.n, 0);
	INTP_EXPECT_EQ(prev.n, 2);

	/* The kernel detaches the peer of a veth before it removes it, and
	 * the count of what came from there is gone. */
	add(&cur, 2, "eth0", 1110);
	add(&cur, 7, "veth1", 90);
	INTP_EXPECT_EQ(advance(), 10);

	/* veth1 went away: only eth0 counts. */
	add(&cur, 2, "eth0", 1130);
	INTP_EXPECT_EQ(advance(), 20);

	/* A new interface counts from its second reading on, wherever it is
	 * in the list: a container that stops can give back one that already
	 * carried a lot, with the highest index of all. */
	add(&cur, 8, "eth1", 7000000);
	add(&cur, 2, "eth0", 1135);
	INTP_EXPECT_EQ(advance(), 5);
	add(&cur, 8, "eth1", 7000005);
	add(&cur, 2, "eth0", 1135);
	INTP_EXPECT_EQ(advance(), 5);

	/* It was removed, and another one got its name. */
	add(&cur, 2, "eth0", 1135);
	add(&cur, 9, "eth1", 7000090);
	INTP_EXPECT_EQ(advance(), 0);

	/* eth0 has a new name. */
	add(&cur, 2, "wan0", 1138);
	add(&cur, 9, "eth1", 7000090);
	INTP_EXPECT_EQ(advance(), 3);

	/* Nothing left. */
	INTP_EXPECT_EQ(advance(), 0);
	INTP_EXPECT_EQ(prev.n, 0);
}

static void test_namespaces(void)
{
	/* The same name in two network namespaces is two interfaces. */
	add_ns(&prev, 11, "eth0", 1000);
	add_ns(&prev, 12, "eth0", 10);
	add_ns(&cur, 12, "eth0", 25);
	add_ns(&cur, 11, "eth0", 1001);
	INTP_EXPECT_EQ(advance(), 16);

	/* One namespace leaves the target, and another one joins it with
	 * what it counted before. */
	add_ns(&cur, 12, "eth0", 30);
	add_ns(&cur, 13, "eth0", 9000000);
	INTP_EXPECT_EQ(advance(), 5);
	add_ns(&cur, 12, "eth0", 30);
	add_ns(&cur, 13, "eth0", 9000007);
	INTP_EXPECT_EQ(advance(), 7);

	/* A container restarts: nothing to compare with, not 0 bytes. The
	 * kernel can give the new namespace the number of the old one. */
	add_ns(&cur, 14, "eth0", 40);
	INTP_EXPECT_EQ(advance(), -1);
	add_ns(&cur, 14, "eth0", 15);
	INTP_EXPECT_EQ(advance(), -1);
	add_ns(&cur, 14, "eth0", 18);
	INTP_EXPECT_EQ(advance(), 3);

	/* The same with a network that only has lo. */
	INTP_EXPECT_EQ(advance(), 0);
}

/* The share of a link of 1000 bytes/s, in tenths of a percent. */
static long share(double at, unsigned long long bytes)
{
	add(&cur, 2, "eth0", bytes);
	cur.at = at;

	double v = netp_link_share(&prev, &cur, 1000);

	return v < 0 ? -1 : (long)(v * 10 + 0.5);
}

static void test_link_share(void)
{
	netp_ifaces_free(&prev);
	add(&prev, 2, "eth0", 0);
	prev.at = 10;
	INTP_EXPECT_EQ(share(11, 200), 200);
	/* The readings at 12, 13 and 14 s failed. */
	INTP_EXPECT_EQ(share(15, 1000), 200);
	INTP_EXPECT_EQ(share(15.5, 1100), 200);
	INTP_EXPECT_EQ(share(16.5, 9100), 990);
	/* Read again, or created again, at the same moment or not. */
	INTP_EXPECT_EQ(share(16.5, 9100), -1);
	INTP_EXPECT_EQ(share(17.5, 5), -1);
	INTP_EXPECT_EQ(share(18.5, 205), 200);
}

int main(void)
{
	INTP_TEST_BEGIN("backends/netp-interfaces");

	test_host();
	test_namespaces();
	test_link_share();
	netp_ifaces_free(&prev);

	/* More than one allocation step. */
	for (unsigned int i = 0; i < 100; i++) {
		char name[16];

		snprintf(name, sizeof(name), "veth%u", i);
		add(&prev, i + 1, name, 100);
		add(&cur, i + 1, name, 103);
	}
	INTP_EXPECT_EQ(advance(), 300);

	netp_ifaces_free(&prev);
	netp_ifaces_free(&cur);
	INTP_EXPECT_EQ(prev.cap, 0);
	return INTP_TEST_END();
}
