/* Fuzz the /metrics request parser (metrics.c) the way `odi daemon`
 * drives it: the first byte sets the size of each recv() (1..256), the
 * rest is what an untrusted client on the LAN sends. The request grows a
 * chunk at a time in a HTTP_REQ_MAX buffer, and http_parse() runs on each
 * prefix until it gives a verdict. Properties: the verdict is one of the
 * statuses http_parse() documents; a full buffer never stays HTTP_MORE;
 * 200 only for "GET /metrics HTTP/1.x"; every verdict has a response
 * that fits. */
#include "fuzz.h"

#include "../src/metrics.h"

static int known(int st)
{
	return st == HTTP_OK || st == HTTP_BAD || st == HTTP_NOT_FOUND || st == HTTP_METHOD ||
	       st == HTTP_TOO_BIG || st == HTTP_VERSION;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
	static char out[METRICS_OUT_MAX];
	char *req;
	size_t chunk, len = 0, n;
	int st = HTTP_MORE;

	if (size < 1)
		return 0;
	chunk = (size_t)data[0] + 1;
	data++;
	size--;
	/* exactly HTTP_REQ_MAX, as in the daemon: ASan sees a read past it */
	req = malloc(HTTP_REQ_MAX);
	FUZZ_ASSERT(req);
	while (len < size && len < HTTP_REQ_MAX) {
		n = size - len < chunk ? size - len : chunk;
		if (n > HTTP_REQ_MAX - len)
			n = HTTP_REQ_MAX - len;
		memcpy(req + len, data + len, n);
		len += n;
		if ((st = http_parse(req, len)) != HTTP_MORE)
			break;
	}
	if (st == HTTP_MORE) {
		FUZZ_ASSERT(len < HTTP_REQ_MAX);
		free(req);
		return 0;
	}
	FUZZ_ASSERT(known(st));
	if (st == HTTP_OK)
		FUZZ_ASSERT(len > 21 && !memcmp(req, "GET /metrics HTTP/1.", 20));
	out[HTTP_HEAD_MAX] = 'x';
	out[HTTP_HEAD_MAX + 1] = '\n';
	n = http_response(out, sizeof(out), st, 2);
	FUZZ_ASSERT(n > 12 && n <= sizeof(out) && !memcmp(out, "HTTP/1.1 ", 9));
	free(req);
	return 0;
}
