#ifndef VISITS_H_INCLUDED
# define VISITS_H_INCLUDED

#include <time.h>
#include "json.h"

struct visits_query {
	double lat, lon;	/* The place in question */
	double radius;		/* Meters around it which are part of it */
	double accuracy;	/* Ignore positions less accurate than this, in meters */
	time_t s_lo, s_hi;	/* Period to search, inclusive */
	int limit;		/* Return at most so many visits */
	int budget_ms;		/* Read no further file after this many milliseconds */
	const char *cursor;	/* `next' of the previous response, or NULL */
};

JsonNode *visits(const char *directory, struct visits_query *q);

#endif
