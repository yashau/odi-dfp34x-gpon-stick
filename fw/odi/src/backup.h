/* `odi system backup` / `restore`: what a replacement stick, or this one
 * after a broken config partition, needs to be the same ONU again:
 * odi.toml (with the identity: GPON serial, PLOAM password, LOID,
 * identity.mac and mac_key), the SSH host key and the stock XML
 * (lastgood_hs.xml holds the factory MAC and the hardware identity).
 *
 * The archive is text framing around the files, versioned and checksummed:
 *
 *   odi-backup 1
 *   created <UTC time> odi <version>
 *   file <name> <bytes> <md5>
 *   <bytes of the file>
 *   ...
 *   end <md5 of everything above this line>
 *
 * Names are a fixed list; each file and the whole archive are checked,
 * and the files are staged in the run directory, before anything is
 * written. The archive holds secrets (PLOAM password, MAC_KEY, the host
 * key): keep it like a password. */
#ifndef ODI_BACKUP_H
#define ODI_BACKUP_H

#include <stddef.h>
#include <stdio.h>

#define BK_VERSION 1
#define BK_FILE_MAX ((size_t)128 * 1024)

/* The files, in archive order: index into bk_files. */
enum { BKF_TOML, BKF_HOSTKEY, BKF_XML_HS, BKF_XML_CS, BKF_N };
extern const int bk_paths[BKF_N]; /* P_* of each */

struct bk_info {
	int have[BKF_N];
	char created[192];
};

/* Write the archive of the files that exist. 0, or -1 with err. */
int bk_write(FILE *out, const char *created, char *err, size_t cap);

/* Read and check an archive; each file is staged as <stage>/<name>.
 * 0, or -1 with err (nothing outside stage is touched). */
int bk_read(FILE *in, const char *stage, struct bk_info *info, char *err, size_t cap);

/* The staged file's path (name as in the archive). */
void bk_stage_path(const char *stage, int f, char *out, size_t cap);
const char *bk_name(int f);

#endif
