/*
 * Check the time zones added to locations without one, which are cached by
 * position. Build and run with `make check`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "json.h"
#include "storage.h"
#include "zonedetect.h"

#define ROUNDS 3000

extern ZoneDetect *zdb;

static struct place {
	double lat, lon;
	const char *tzname, *isolocal;	/* The latter at 2025-07-01T00:00:00Z */
} places[] = {
	{ 52.1, 5.1, "Europe/Amsterdam", "2025-07-01T02:00:00+0200" },
	{ 41.5, -74.5, "America/New_York", "2025-06-30T20:00:00-0400" },
	{ -33.5, 150.5, "Australia/Sydney", "2025-07-01T10:00:00+1000" },
	{ -23.0, -47.0, "America/Sao_Paulo", "2025-06-30T21:00:00-0300" },
	{ 91.0, 5.0, NULL, NULL },	/* Nowhere */
};
#define NPLACES (int)(sizeof(places) / sizeof(places[0]))

static int is(JsonNode *location, const char *key, const char *want)
{
	JsonNode *j = json_find_member(location, key);

	if (want == NULL)
		return (j == NULL);
	return (j && j->tag == JSON_STRING && !strcmp(j->string_, want));
}

int main(void)
{
	char path[] = "/tmp/timezone.XXXXXX";
	JsonNode *obj = json_mkobject(), *arr = json_mkarray(), *location;
	int i, fd, n = 0, failures = 0;
	FILE *fp;

	storage_init(0);
	if ((zdb = ZDOpenDatabase("contrib/tzdatadb/timezone16.bin")) == NULL) {
		printf("FAIL: cannot open the time zone database\n");
		return (1);
	}
	if ((fd = mkstemp(path)) == -1 || (fp = fdopen(fd, "w")) == NULL)
		return (1);

	/*
	 * Alternate between the places, moving on by a cell every other round:
	 * each cell is used again at once, and later replaced by another place's.
	 */
	for (i = 0; i < ROUNDS * NPLACES; i++) {
		struct place *p = &places[i % NPLACES];
		int step = i / NPLACES / 2;

		fprintf(fp, "2025-07-01T00:00:00Z\t*                 \t"
			"{\"_type\":\"location\",\"tst\":1751328000,\"lat\":%.4f,\"lon\":%.4f}\n",
			p->lat + (step % 40) * 0.001, p->lon + (step / 40) * 0.001);
	}
	fclose(fp);

	locations(path, obj, arr, 0, 4000000000L, JSON, 0, NULL, NULL, NULL);
	unlink(path);

	json_foreach(location, arr) {
		struct place *p = &places[n % NPLACES];

		if ((!is(location, "tzname", p->tzname) || !is(location, "isolocal", p->isolocal)) && failures++ < 5)
			printf("FAIL: location %d: %s\n", n, json_encode(location));
		n++;
	}
	if (n != ROUNDS * NPLACES) {
		printf("FAIL: %d locations, expected %d\n", n, ROUNDS * NPLACES);
		failures++;
	}
	if (failures == 0)
		printf("ok\n");
	return (failures != 0);
}
