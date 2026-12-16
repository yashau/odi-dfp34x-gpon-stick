/* Event detection, the status snapshot and the host link drop; see
 * events.h. */
#include "events.h"

#include <math.h>
#include <string.h>

struct odi_stat ev_stat;

void ev_init(struct ev_det *d, long long now)
{
	memset(d, 0, sizeof(*d));
	d->start = now;
	d->omci_pid = -1;
}

static int emit(struct ev *out, int n, int max, int trap, int arg, uint32_t repeat)
{
	if (n < max) {
		out[n].trap = (uint8_t)trap;
		out[n].arg = (uint8_t)arg;
		out[n].repeat = repeat;
		n++;
	}
	return n;
}

/* One raised/cleared condition. active < 0: unknown this pass. */
static int cond(struct ev_det *d, int k, int active, int up, int down, int arg, int repeats,
		const struct ev_cfg *c, long long now, struct ev *out, int n, int max)
{
	if (active < 0)
		return n;
	if (active && !d->c[k].active) {
		d->c[k].active = 1;
		d->c[k].repeats = 0;
		d->c[k].sent = now;
		return emit(out, n, max, up, arg, 0);
	}
	if (!active && d->c[k].active) {
		d->c[k].active = 0;
		return emit(out, n, max, down, arg, 0);
	}
	if (active && repeats && c->repeat && now - d->c[k].sent >= (long long)c->repeat) {
		d->c[k].sent = now;
		return emit(out, n, max, up, arg, ++d->c[k].repeats);
	}
	return n;
}

int ev_detect(struct ev_det *d, const struct odi_stat *s, const struct ev_cfg *c, long long now,
	      struct ev *out, int max)
{
	int n = 0, t, a;

	if (!d->started) {
		d->started = 1;
		d->rollbacks = s->cfg_rollbacks;
		d->omci_checks = s->omci_checks;
		n = emit(out, n, max, TRAP_COLDSTART, 0, 0);
	}
	/* GPON: out of O5, once O5 was seen or the boot grace is over. */
	a = -1;
	if (s->pon_rc == 0) {
		if (s->pon == 5)
			d->seen_o5 = 1;
		a = s->pon != 5 && (d->seen_o5 || now - d->start >= EV_BOOT_GRACE);
	}
	n = cond(d, EC_GPON, a, TRAP_GPON_DOWN, TRAP_GPON_UP, 0, 1, c, now, out, n, max);
	for (t = 1; t <= 7; t++)
		n = cond(d, EC_ALARM + t - 1, s->alarm_rc ? -1 : (int)(s->alarms >> t & 1),
			 TRAP_ALARM_RAISED, TRAP_ALARM_CLEARED, t, 1, c, now, out, n, max);
	/* omci_app: gone at a check; back, or a new pid between checks. */
	if (s->omci_checks != d->omci_checks && s->omci_pid >= 0) {
		int was = d->c[EC_OMCI].active;

		n = cond(d, EC_OMCI, s->omci_pid == 0, TRAP_OMCI_DOWN, TRAP_OMCI_UP, 0, 1, c, now,
			 out, n, max);
		if (!was && s->omci_pid > 0 && d->omci_pid > 0 && s->omci_pid != d->omci_pid)
			n = emit(out, n, max, TRAP_OMCI_UP, 0, 0);
		d->omci_pid = s->omci_pid;
	}
	d->omci_checks = s->omci_checks;
	while (d->rollbacks != s->cfg_rollbacks) {
		d->rollbacks++;
		n = emit(out, n, max, TRAP_CONFIG_ROLLBACK, 0, 0);
	}
	a = -1;
	if (!c->rx_low_on)
		a = 0;
	else if (s->optics_rc == 0)
		a = s->rx_cdbm < c->rx_low + (d->c[EC_RXLOW].active ? EV_RX_HYST : 0);
	n = cond(d, EC_RXLOW, a, TRAP_RX_LOW, TRAP_RX_NORMAL, 0, 1, c, now, out, n, max);
	/* no repeats: the link that would carry them is down */
	n = cond(d, EC_LINK, s->link_dropped != 0, TRAP_LINK_DROPPED, TRAP_LINK_RESTORED, 0, 0, c,
		 now, out, n, max);
	/* safe mode lasts the whole boot: raised once, repeated, never cleared */
	n = cond(d, EC_SAFE, s->safe_mode != 0, TRAP_SAFE_MODE, TRAP_SAFE_MODE, 0, 1, c, now, out, n,
		 max);
	return n;
}

int ld_step(struct ld *l, int enabled, int pon_known, uint32_t pon, long long now, unsigned grace,
	    unsigned hold)
{
	int held = !l->changed || now - l->change >= (long long)hold;

	if (pon_known) {
		if (pon == 5) {
			l->seen_o5 = 1;
			l->bad = 0;
		} else if (!l->bad) {
			l->bad = 1;
			l->bad_since = now;
		}
	}
	if (l->down) {
		if (enabled && !(pon_known && pon == 5 && held))
			return LD_NONE;
		l->down = 0;
	} else {
		if (!enabled || !pon_known || !l->seen_o5 || !l->bad ||
		    now - l->bad_since < (long long)grace || !held)
			return LD_NONE;
		l->down = 1;
	}
	l->changed = 1;
	l->change = now;
	return l->down ? LD_DROP : LD_RESTORE;
}

int ev_power_cdbm(unsigned w)
{
	return w ? (int)lround(1000.0 * log10((double)w) - 4000.0) : -4000;
}

static unsigned word(const uint8_t *raw)
{
	return (unsigned)raw[0] << 8 | raw[1];
}

void ev_collect(const struct hw_ro *h, struct odi_stat *s, int pass, long long now, uint32_t ticks)
{
	uint32_t st, v;
	uint8_t raw[24];
	int t, rc;

	s->t = now;
	rc = rt_pon_status(&h->rt, &st);
	if (rc == 0 && (!s->pon_known || st != s->pon)) {
		s->pon_known = 1;
		s->pon = st;
		s->pon_since = now;
		s->pon_change = ticks;
	}
	s->pon_rc = rc;
	s->alarms = 0;
	s->alarm_rc = 0;
	for (t = 1; t <= 7 && !s->alarm_rc; t++) {
		if ((s->alarm_rc = rt_alarm(&h->rt, t, &v)) == 0 && v)
			s->alarms |= 1u << t;
	}
	{
		uint32_t mode;

		s->link_rc = rt_link(&h->rt, &mode, &s->sd, &s->sync);
	}
	if (pass % 5 != 1)
		return;
	if ((rc = rt_trcv(&h->rt, RT_TRCV_TEMP, raw)) == 0)
		s->temp_dc = (int16_t)word(raw) * 10 / 256;
	if (!rc && !(rc = rt_trcv(&h->rt, RT_TRCV_VOLT, raw)))
		s->volt_mv = (int)(word(raw) / 10);
	if (!rc && !(rc = rt_trcv(&h->rt, RT_TRCV_BIAS, raw)))
		s->bias_ua = (int)word(raw) * 2;
	if (!rc && !(rc = rt_trcv(&h->rt, RT_TRCV_TXPWR, raw)))
		s->tx_cdbm = ev_power_cdbm(word(raw));
	if (!rc && !(rc = rt_trcv(&h->rt, RT_TRCV_RXPWR, raw)))
		s->rx_cdbm = ev_power_cdbm(word(raw));
	s->optics_rc = rc;
}

int ev_port_admin_get(const struct hw_ro *h, uint32_t *en)
{
	uint8_t b[260];
	int rc;

	rt_enc_port_admin_get(b, RT_PORT_LAN);
	if (!(rc = rt_do_get(&h->rt, RT_PORT_ADMIN_GET, b)))
		*en = rt_dec_port_admin(b);
	return rc;
}

int ev_port_admin(const struct hw *h, int enable)
{
	uint8_t b[260];

	rt_enc_port_admin_set(b, RT_PORT_LAN, enable);
	return rt_do_set(&h->rt, RT_PORT_ADMIN_SET, b);
}
