/* The unit tests' checks, shared by unit.c and unit_net.c. */
#ifndef ODI_CHECK_H
#define ODI_CHECK_H

#include <stdio.h>
#include <string.h>

extern int fails, checks;

#define CHECK(cond)                                                                              \
	do {                                                                                     \
		checks++;                                                                        \
		if (!(cond)) {                                                                   \
			fails++;                                                                 \
			fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
		}                                                                                \
	} while (0)
#define CHECK_STR(a, b)                                                                         \
	do {                                                                                    \
		const char *a_ = (a), *b_ = (b);                                                \
		checks++;                                                                       \
		if (!a_ || strcmp(a_, b_)) {                                                    \
			fails++;                                                                \
			fprintf(stderr, "%s:%d: got \"%s\", want \"%s\"\n", __FILE__, __LINE__, \
				a_ ? a_ : "(null)", b_);                                        \
		}                                                                               \
	} while (0)

/* unit_net.c */
void test_log(void);
void test_dns(void);
void test_sntp(void);
void test_clock(void);
void test_safe(void);
void test_backup(void);

#endif
