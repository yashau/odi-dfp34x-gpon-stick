#ifndef ODI_FAKE_HW_H
#define ODI_FAKE_HW_H

#include <stddef.h>

#include "../src/hw.h"

#define FAKE_MAXSETS 64
#define FAKE_MAXLOG 64
#define FAKE_MAXSTATE 128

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
	int rg_idx;     /* the next RG LAN interface index */
	/* the last value written to each hardware target (fake_hw.c) */
	struct {
		char key[48];
		uint32_t val;
	} state[FAKE_MAXSTATE];
	int nstate;
};

extern struct fake fake;

struct hw *fake_hw(void);
void fake_reset(void);
void fake_state_set(const char *key, const void *val, size_t len);
/* 1, with the target in key, if a target both know holds different values */
int fake_state_diff(const struct fake *a, const struct fake *b, char *key, size_t cap);

#endif
