#ifndef LIVE_SESSION_REPORT_H
#define LIVE_SESSION_REPORT_H

#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <sys/stat.h>

/* A session name is immutable. A partial SD write must not appear under it
 * or replace an archive left by an earlier run. There is one writer. */
static inline bool live_report_stage(const char *path, char tmp[96])
{
	struct stat info;
	if (stat(path, &info) == 0 || errno != ENOENT)
		return false;
	int n = snprintf(tmp, 96, "%s.tmp", path);
	return n > 0 && n < 96;
}

static inline bool live_report_commit(const char *tmp, const char *path,
				      bool closed_ok)
{
	if (closed_ok && rename(tmp, path) == 0)
		return true;
	remove(tmp);
	return false;
}

#endif
