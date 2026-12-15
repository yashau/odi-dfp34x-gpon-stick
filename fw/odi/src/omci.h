/* omci_app's command line, rendered from the config the way stock
 * /etc/runomci.sh renders it from the mib store. */
#ifndef ODI_OMCI_H
#define ODI_OMCI_H

#include <stddef.h>

#include "cfg.h"

#ifndef ODI_OMCI_APP
#define ODI_OMCI_APP "/bin/omci_app"
#endif

#define OMCI_ARGV_MAX 48

struct omci_argv {
	int argc;
	char *argv[OMCI_ARGV_MAX + 1];
	char buf[512];
	size_t used;
};

/* 0, or -1 with err set (e.g. no GPON serial). */
int omci_build_argv(const struct cfg *c, struct omci_argv *a, char *err, size_t cap);

#endif
