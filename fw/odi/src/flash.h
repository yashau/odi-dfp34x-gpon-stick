/* /etc/scripts/flash (and /bin/flash): stock omci_app and its hsq
 * plugin run `flash get <KEY>` and `flash set <KEY> <value>` through
 * popen. The vendor script asks configd; this answers from the config
 * this boot runs (load_running: a reboot-class apply waits for the next
 * boot) without anything resident:
 *
 *   get     "KEY=value\n" in the vendor's form; omci_app takes what
 *           follows the first '=' up to the newline. A key odi has no
 *           value for gets the vendor's failure line (no '='), exit 0
 *           like the vendor script.
 *   set     kept in RAM (/var/run/odi/flash-set) and logged; later gets
 *           return it until reboot. Never written to flash: odi.toml is
 *           the only persistent settings store.
 *   default refused (the hsq plugin's "flash default cs|hs").
 *   all     every key odi answers.
 *
 * Exit status as odi's: 0 done, 1 failed or refused, 2 bad usage. */
#ifndef ODI_FLASH_H
#define ODI_FLASH_H

#include <stddef.h>

#include "cfg.h"
#include "import.h"
#include "omci.h"

/* The keys answered, in `flash all` order. */
extern const char *const flash_keys[];

/* "KEY=value" into out; 0, or -1 if odi has no value for key. x holds
 * the stock XML values (for identity.mac/mac_key = "auto"), or NULL. */
int flash_get(const char *key, const struct cfg *c, const struct omci_vers *v,
	      const struct xmlvals *x, char *out, size_t cap);

int flash_main(int argc, char **argv);

#endif
