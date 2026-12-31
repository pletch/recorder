/*
 * Check the search for visits to a place. Build and run with `make check`.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "json.h"
#include "visits.h"

#define MIN 60
#define HOUR 3600
#define DAY 86400
#define JAN 1735689600L		/* 2025-01-01T00:00:00Z */
#define FEB 1738368000L
#define MAR 1740787200L

static int failures;
static char dir[] = "/tmp/visits.XXXXXX";

/* The place is at 50, 8; `north' is in meters from there */
static void put(const char *month, long tst, double north, double acc)
{
	char path[128];
	FILE *fp;

	snprintf(path, sizeof(path), "%s/%s.rec", dir, month);
	fp = fopen(path, "a");
	/* `poi' and `nested' are there to confuse the parser */
	fprintf(fp, "2025-01-01T00:00:00Z\t*                 \t"
		"{\"poi\":\"a \\\"lat\\\":1,\\\\\",\"nested\":{\"lat\":1,\"tst\":2},"
		"\"_type\": \"location\",\"tst\":%ld,\"lat\":%.7f,\"lon\": 8,\"acc\":%g}\n",
		tst, 50 + north / 111194.9, acc);
	fclose(fp);
}

static void put_line(const char *month, const char *line)
{
	char path[128];
	FILE *fp;

	snprintf(path, sizeof(path), "%s/%s.rec", dir, month);
	fp = fopen(path, "a");
	fprintf(fp, "%s\n", line);
	fclose(fp);
}

/* Search until complete, and print the visits relative to JAN in minutes */
static void expect(const char *what, int limit, int budget, long lo, long hi, const char *want)
{
	struct visits_query q = { 50, 8, 100, 500, lo, hi, limit, budget, NULL };
	char got[1024] = "", *cursor = NULL;
	long until = hi + 1;
	int rounds = 0;

	do {
		JsonNode *obj, *v, *next;

		q.cursor = cursor;
		obj = visits(dir, &q);
		free(cursor);
		cursor = NULL;
		if (obj == NULL) {
			strcat(got, "NULL");
			break;
		}
		json_foreach(v, json_find_member(obj, "visits")) {
			long from = json_find_member(v, "from")->number_;
			long to = json_find_member(v, "to")->number_;

			if (to > until)
				strcat(got, "LATE ");
			sprintf(got + strlen(got), "%ld-%ld/%d%s ", (from - JAN) / MIN, (to - JAN) / MIN,
				(int)json_find_member(v, "points")->number_,
				json_find_member(v, "ongoing")->bool_ ? "!" : "");
		}
		if ((next = json_find_member(obj, "next")) != NULL) {
			cursor = strdup(next->string_);
			until = json_find_member(obj, "until")->number_;
		}
		json_delete(obj);
	} while (cursor && ++rounds < 100);

	if (strcmp(got, want) != 0) {
		printf("FAIL: %s (limit %d, budget %d): got \"%s\", expected \"%s\"\n",
			what, limit, budget, got, want);
		failures++;
	}
}

/* The result must not depend on how the search is divided into calls */
static void expect_all(const char *what, const char *want)
{
	expect(what, 100, 10000, 0, MAR + 30L * DAY, want);
	expect(what, 100, 0, 0, MAR + 30L * DAY, want);
	expect(what, 1, 10000, 0, MAR + 30L * DAY, want);
	expect(what, 1, 0, 0, MAR + 30L * DAY, want);
}

static void reset(void)
{
	char cmd[128];

	snprintf(cmd, sizeof(cmd), "rm -f %s/*", dir);
	if (system(cmd) != 0)
		failures++;
}

int main(void)
{
	struct visits_query bad = { 50, 8, 100, 500, 0, MAR, 10, 0, "1:2:3" };

	if (mkdtemp(dir) == NULL)
		return (1);

	expect_all("no history", "");
	if (visits(dir, &bad) != NULL) {
		printf("FAIL: accepted an invalid cursor\n");
		failures++;
	}

	/* Two visits, one with a long silence; recorded out of order */
	put("2025-01", JAN + 600 * MIN, 5000, 5);
	put("2025-01", JAN + 10 * MIN, 0, 5);
	put("2025-01", JAN, 5000, 5);
	put("2025-01", JAN + 500 * MIN, 50, 5);
	put("2025-01", JAN + 700 * MIN, 99, 5);
	put("2025-01", JAN + 720 * MIN, 101, 0);
	expect_all("silence", "700-700/1 10-500/2 ");
	expect("period", 9, 0, JAN + 20 * MIN, JAN + 650 * MIN, "500-500/1 ");

	/* Away for 5 minutes is the same visit, for 20 it is not */
	reset();
	put("2025-01", JAN, 0, 5);
	put("2025-01", JAN + 2 * MIN, 900, 5);
	put("2025-01", JAN + 5 * MIN, 0, 5);
	put("2025-01", JAN + 15 * MIN, 900, 5);
	put("2025-01", JAN + 25 * MIN, 0, 5);
	expect_all("away", "25-25/1! 0-5/2 ");

	/* Inaccurate positions neither end a visit nor make one */
	reset();
	put("2025-01", JAN, 0, 5);
	put("2025-01", JAN + HOUR, 900, 1000);
	put("2025-01", JAN + 2 * HOUR, 0, 5);
	put("2025-01", JAN + 3 * HOUR, 900, 5);
	put("2025-01", JAN + 4 * HOUR, 0, 2000);
	expect_all("accuracy", "0-120/2 ");

	/* Across files, with a month missing; other kinds of lines are skipped */
	reset();
	put("2025-01", JAN + 5 * MIN, 0, 5);
	put("2025-03", MAR, 0, 5);
	put("2025-03", MAR + HOUR, 0, 5);
	put_line("2025-03", "2025-03-02T00:00:00Z\tevent             \t{\"_type\":\"transition\",\"tst\":1740873600,\"lat\":1,\"lon\":1}");
	put_line("2025-03", "2025-03-02T00:00:00Z\t*                 \t{\"_type\":\"lwt\",\"tst\":1740873600,\"lat\":1,\"lon\":1}");
	put_line("2025-03", "2025-03-02T00:00:00Z\t*                 \t{\"_type\":\"location\",\"tst\":1740873600,\"lat\":1,\"lon");
	put_line("2025-03", "nonsense");
	put_line("2025-02x", "nonsense");
	expect_all("months", "5-85020/3! ");
	put("2025-02", FEB, 5000, 5);
	expect_all("months apart", "84960-85020/2! 5-5/1 ");

	reset();
	rmdir(dir);
	if (failures == 0)
		printf("ok\n");
	return (failures != 0);
}
