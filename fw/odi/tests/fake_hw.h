#ifndef ODI_FAKE_HW_H
#define ODI_FAKE_HW_H

#include "../src/hw.h"

#define FAKE_MAXSETS 64
#define FAKE_MAXLOG 64

struct fake {
	struct {
		int call;
		uint8_t buf[RT_BUF_MAX];
	} sets[FAKE_MAXSETS];
	int nsets, ngets;
	char log[FAKE_MAXLOG][256];
	int nlog;
	int nwrites;    /* every logged call, past the log's end too */
	int restarts, reboots;
	int omci_down;
	int set_rc;
	uint32_t meters;
	uint32_t learn_max; /* devinfo learning maximum; 0 = 2048 */
	int nosync, storm_off;
	int steps, slews;
	long long clock_off;
	int pon;        /* ONU state served; 0 = 5 (or $FAKE_PON) */
	int port_down;  /* port 0 admin-disabled */
};

extern struct fake fake;

struct hw *fake_hw(void);
void fake_reset(void);

#endif
