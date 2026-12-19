/* docs/odi-reference.md, generated from odi's own usage text and key
 * registry (`odi config keys --markdown`, tools/odi-reference.sh). */
#ifndef ODI_REFERENCE_H
#define ODI_REFERENCE_H

#include <stdio.h>

/* usage: the CLI's usage text (main.c's command table), "usage:\n" then
 * one command per line. */
int odi_reference(const char *usage, FILE *o);

#endif
