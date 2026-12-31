/*
 * OwnTracks Recorder
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation; either version 2
 * of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 */

/*
 * Find out when a device was near a place, most recent visit first.
 *
 * The Recorder handles HTTP and MQTT in a single loop, so a search must not
 * take long. A call stops between .rec files once it has used up its time, and
 * returns a cursor with which the next call carries on. All state is in the
 * cursor; nothing is kept here.
 *
 * Going back in time, a visit is a run of positions within the radius. It ends
 * at a position which is certainly outside, i.e. farther away than its own
 * accuracy accounts for. Silence does not end a visit, because devices which do
 * not move often report nothing, and neither does being away for a moment.
 */

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include "util.h"
#include "visits.h"

/* Seconds away from the place which do not split a visit in two */
#define MAX_AWAY	(10 * 60)

struct fix {
	time_t tst;
	double lat, lon, acc;
};

struct fixes {
	struct fix *list;
	size_t count, size;
};

/* Where a search has got to; this is what the cursor holds */
struct state {
	long long before;	/* Positions from here on have been dealt with */
	long long from, to;	/* Visit being put together, if points > 0 */
	long points;
	int away;		/* True if a position before the visit was outside */
	int ongoing;		/* True if nothing newer than the visit was outside */
};

/*
 * Get the members we need from the location object in `s'. This is run on every
 * line of a history, most of which are of no interest, so it doesn't build a
 * JSON tree. Return true if this is a location with a time and a position.
 */

static int parse_fix(const char *s, struct fix *fix)
{
	int depth = 0, is_location = 0, have = 0;
	const char *key, *end;
	size_t len;

	fix->acc = 0;

	for (; *s; s++) {
		if (*s == '{' || *s == '[') {
			depth++;
			continue;
		}
		if (*s == '}' || *s == ']') {
			depth--;
			continue;
		}
		if (*s != '"')
			continue;

		key = ++s;
		while (*s && *s != '"') {
			if (*s == '\\' && s[1])
				s++;
			s++;
		}
		if (*s == 0)
			return (0);		/* Truncated line */
		if (depth != 1)
			continue;

		len = s - key;
		end = s + 1 + strspn(s + 1, " ");
		if (*end != ':')
			continue;		/* A value, not a key */
		end += 1 + strspn(end + 1, " ");

		if (len == 5 && !strncmp(key, "_type", len)) {
			is_location = !strncmp(end, "\"location\"", 10);
		} else if (len == 3 && (*end == '-' || (*end >= '0' && *end <= '9'))) {
			if (!strncmp(key, "tst", len)) {
				fix->tst = (time_t)strtod(end, NULL);
				have |= 1;
			} else if (!strncmp(key, "lat", len)) {
				fix->lat = strtod(end, NULL);
				have |= 2;
			} else if (!strncmp(key, "lon", len)) {
				fix->lon = strtod(end, NULL);
				have |= 4;
			} else if (!strncmp(key, "acc", len)) {
				fix->acc = strtod(end, NULL);
			}
		}
	}
	return (is_location && have == 7);
}

/* Newest first */
static int cmp_fix(const void *a, const void *b)
{
	time_t ta = ((const struct fix *)a)->tst, tb = ((const struct fix *)b)->tst;

	return (ta < tb) - (ta > tb);
}

/*
 * Read the positions in a .rec file with lo <= tst < hi, newest first. They
 * can be in any order in the file, as devices deliver late what they recorded
 * while offline. Return false if out of memory.
 */

static int read_fixes(const char *filename, long long lo, long long hi, struct fixes *fixes)
{
	FILE *fp;
	char *line = NULL, *bp;
	size_t linesize = 0;
	struct fix fix, *list;
	int ok = 1;

	fixes->count = 0;

	if ((fp = fopen(filename, "r")) == NULL) {
		fprintf(stderr, "failed to open file \'%s\'\n", filename);
		return (1);
	}

	while (getline(&line, &linesize, fp) != -1) {
		/* As in candidate_line(): only the base topic has locations */
		if ((bp = strstr(line, "Z\t* ")) == NULL || (bp = strrchr(bp, '\t')) == NULL)
			continue;
		if (!parse_fix(bp, &fix) || fix.tst < lo || fix.tst >= hi)
			continue;

		if (fixes->count == fixes->size) {
			size_t size = fixes->size ? fixes->size * 2 : 4096;

			if ((list = realloc(fixes->list, size * sizeof(struct fix))) == NULL) {
				ok = 0;
				break;
			}
			fixes->list = list;
			fixes->size = size;
		}
		fixes->list[fixes->count++] = fix;
	}
	free(line);
	fclose(fp);

	if (fixes->count > 1)
		qsort(fixes->list, fixes->count, sizeof(struct fix), cmp_fix);
	return (ok);
}

/* Add the visit in `st' to the results and forget it. */
static void finish_visit(struct state *st, JsonNode *results, int *found)
{
	JsonNode *visit = json_mkobject();

	json_append_member(visit, "from", json_mknumber(st->from));
	json_append_member(visit, "to", json_mknumber(st->to));
	json_append_member(visit, "points", json_mknumber(st->points));
	json_append_member(visit, "ongoing", json_mkbool(st->ongoing));
	json_append_element(results, visit);

	st->points = 0;
	st->away = 0;
	st->ongoing = 0;
	++*found;
}

/*
 * Take account of the next older position. Return false, without having done
 * so, if there are enough visits already.
 */

static int add_fix(struct state *st, const struct fix *fix, struct visits_query *q, JsonNode *results, int *found)
{
	double dist;

	if (st->points && st->away && st->from - fix->tst > MAX_AWAY) {
		finish_visit(st, results, found);
		if (*found >= q->limit)
			return (0);
	}

	dist = haversine_dist(q->lat, q->lon, fix->lat, fix->lon);

	if (dist > q->radius) {
		if (dist > q->radius + fix->acc) {
			st->away = 1;
			if (!st->points)
				st->ongoing = 0;
		}
	} else if (fix->acc <= q->accuracy) {
		if (!st->points)
			st->to = fix->tst;
		st->from = fix->tst;
		st->points++;
		st->away = 0;
	}
	return (1);
}

/* First second of the month `months' after January of year 0 */
static long long month_start(int months)
{
	struct tm tm;

	memset(&tm, 0, sizeof(tm));
	tm.tm_year = months / 12 - 1900;
	tm.tm_mon = months % 12;
	tm.tm_mday = 1;
	return (timegm(&tm));
}

/*
 * Find the newest .rec file in `directory' with positions older than `before'
 * and return its month, or -1.
 */

static int newest_month(const char *directory, long long before)
{
	DIR *dirp;
	struct dirent *dp;
	int year, month, months, n, newest = -1;

	if ((dirp = opendir(directory)) == NULL)
		return (-1);

	while ((dp = readdir(dirp)) != NULL) {
		n = 0;
		if (strlen(dp->d_name) != 11 ||
			sscanf(dp->d_name, "%4d-%2d.rec%n", &year, &month, &n) != 2 ||
			n != 11 || year < 1970 || month < 1 || month > 12)
			continue;
		months = year * 12 + month - 1;
		if (months > newest && month_start(months) < before)
			newest = months;
	}
	closedir(dirp);
	return (newest);
}

static int parse_cursor(const char *cursor, struct state *st)
{
	int n = 0;

	return (sscanf(cursor, "%lld:%lld:%lld:%ld:%d:%d%n", &st->before, &st->from,
			&st->to, &st->points, &st->away, &st->ongoing, &n) == 6 &&
		cursor[n] == 0 && st->points >= 0);
}

static long elapsed_ms(const struct timespec *start)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return ((now.tv_sec - start->tv_sec) * 1000 +
		(now.tv_nsec - start->tv_nsec) / 1000000);
}

/*
 * Search the .rec files in `directory', which are those of a single device.
 * Return an object with
 *
 *	visits	array of { from, to, points, ongoing }, most recent first
 *	next	cursor to continue with; absent if the search is complete
 *	until	with `next': any visit still to come ended at this time or before
 *
 * or NULL if the cursor is invalid or if out of memory.
 */

JsonNode *visits(const char *directory, struct visits_query *q)
{
	struct state st = { .before = (long long)q->s_hi + 1, .ongoing = 1 };
	struct fixes fixes = { NULL, 0, 0 };
	struct timespec start;
	JsonNode *obj, *results;
	char path[PATH_MAX], cursor[160];
	long long lo;
	int months, found = 0, complete = 0;
	size_t i;

	if (q->cursor != NULL) {
		if (!parse_cursor(q->cursor, &st))
			return (NULL);
		/* The cursor comes from outside; it can't extend the period */
		if (st.before > (long long)q->s_hi + 1)
			st.before = (long long)q->s_hi + 1;
	}

	clock_gettime(CLOCK_MONOTONIC, &start);
	results = json_mkarray();

	while (found < q->limit) {
		if (st.before <= q->s_lo || (months = newest_month(directory, st.before)) < 0) {
			complete = 1;
			break;
		}
		lo = month_start(months);
		snprintf(path, sizeof(path), "%s/%04d-%02d.rec", directory, months / 12, months % 12 + 1);

		if (!read_fixes(path, lo > q->s_lo ? lo : q->s_lo, st.before, &fixes)) {
			free(fixes.list);
			json_delete(results);
			return (NULL);
		}
		for (i = 0; i < fixes.count; i++) {
			if (!add_fix(&st, &fixes.list[i], q, results, &found))
				break;
		}
		/* If interrupted, continue with the position not dealt with */
		st.before = (i < fixes.count) ? (long long)fixes.list[i].tst + 1 : lo;

		if (elapsed_ms(&start) >= q->budget_ms)
			break;
	}
	free(fixes.list);

	if (complete && st.points)
		finish_visit(&st, results, &found);

	obj = json_mkobject();
	json_append_member(obj, "visits", results);
	if (!complete) {
		snprintf(cursor, sizeof(cursor), "%lld:%lld:%lld:%ld:%d:%d", st.before,
			st.from, st.to, st.points, st.away, st.ongoing);
		json_append_member(obj, "next", json_mkstring(cursor));
		json_append_member(obj, "until", json_mknumber(st.points ? st.to : st.before - 1));
	}
	return (obj);
}
