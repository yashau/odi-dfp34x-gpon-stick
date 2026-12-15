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
	int restarts, reboots;
	int omci_down;
	int set_rc;
	uint32_t meters;
	int nosync, storm_off;
	int steps, slews;
	long long clock_off;
};

extern struct fake fake;

struct hw *fake_hw(void);
void fake_reset(void);

#endif
