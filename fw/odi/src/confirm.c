/* The confirm/rollback state machine; see confirm.h. */
#include "confirm.h"

#include <stdlib.h>

#include "util.h"

unsigned confirm_step(struct cstate *s, int ev, long long now, unsigned timeout,
		      int reboot)
{
	switch (ev) {
	case CE_APPLY:
		if (s->st != CS_IDLE)
			return CA_REFUSE;
		if (!timeout)
			return 0;
		s->st = CS_ARMED;
		s->reboot = reboot;
		s->timeout = timeout;
		s->deadline = now + timeout;
		s->id++;
		s->mac = 0;
		s->misses = 0;
		return CA_SAVE_POINT | CA_START_TIMER;
	case CE_CONFIRM:
		if (s->st == CS_IDLE)
			return CA_REFUSE;
		s->st = CS_IDLE;
		s->reboot = 0;
		s->mac = 0;
		return CA_DROP_POINT;
	case CE_TICK:
		if (s->st == CS_IDLE || now < s->deadline)
			return 0;
		/* expired */
		FALLTHROUGH;
	case CE_ROLLBACK:
		if (s->st == CS_IDLE)
			return CA_REFUSE;
		if (s->st == CS_TRIAL) {
			s->st = CS_IDLE;
			s->reboot = 0;
			return CA_RESTORE_STARTUP | CA_REBOOT | CA_DROP_POINT;
		}
		s->st = CS_IDLE;
		if (s->reboot) {
			s->reboot = 0;
			return CA_RESTORE_APPLIED | CA_RESTORE_STARTUP | CA_DROP_POINT;
		}
		return CA_RESTORE_APPLIED | CA_DROP_POINT;
	case CE_BOOT:
		if (s->st == CS_ARMED && s->reboot) {
			s->st = CS_TRIAL;
			s->deadline = now + s->timeout;
			s->id++;
			return CA_START_TIMER;
		}
		if (s->st == CS_ARMED) {
			s->st = CS_IDLE;
			return CA_DROP_POINT;
		}
		if (s->st == CS_TRIAL) {
			s->st = CS_IDLE;
			s->reboot = 0;
			return CA_RESTORE_STARTUP | CA_DROP_POINT;
		}
		return 0;
	default:
		return CA_REFUSE;
	}
}

unsigned confirm_omci_check(struct cstate *s, int omci_running)
{
	if (s->st != CS_TRIAL || !s->mac)
		return 0;
	if (omci_running) {
		s->misses = 0;
		return 0;
	}
	if (++s->misses < CONFIRM_MAC_MISSES)
		return 0;
	return confirm_step(s, CE_ROLLBACK, 0, 0, 0);
}

const char *confirm_state_name(int st)
{
	return st == CS_ARMED ? "armed" : st == CS_TRIAL ? "trial" : "idle";
}

long confirm_parse_time(const char *s)
{
	char *end;
	long v, mul = 1;

	if (!s || *s < '0' || *s > '9')
		return -1;
	v = strtol(s, &end, 10);
	if (*end == 's')
		end++;
	else if (*end == 'm') {
		mul = 60;
		end++;
	} else if (*end == 'h') {
		mul = 3600;
		end++;
	}
	if (*end || v > 86400)
		return -1;
	v *= mul;
	if (v < 30 || v > 86400)
		return -1;
	return v;
}
