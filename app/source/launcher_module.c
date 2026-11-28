/*
 * Module discovery, installation and status polling for the launcher.
 */
#include "launcher_module.h"

#include "live_launcher.h"
#include "module_id.h"
#include "small_module_id.h"
#include "small_memory.h"
#include "module_install.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Only inspect the title ID. The streaming hotkey is owned by the module. */
bool launcher_module_running(u32 pid)
{
	Handle process;
	if (!pid || R_FAILED(svcOpenProcess(&process, pid)))
		return false;
	s64 title = 0;
	Result rc = svcGetProcessInfo(&title, process, 0x10001);
	svcCloseHandle(process);
	return R_SUCCEEDED(rc) && (u64)title == LIVE_MODULE_ID;
}

static u32 running_pid(void)
{
	u32 ids[64];
	s32 count = 0;
	if (R_FAILED(svcGetProcessList(&count, ids, 64)))
		return 0;
	for (s32 i = 0; i < count && i < 64; ++i)
		if (launcher_module_running(ids[i]))
			return ids[i];
	return 0;
}

static const char *build_id = LIVE_MODULE_BUILD_ID;

enum resident_module { UNCONFIRMED, CURRENT_BUILD, OLD_IDLE, OLD_BUSY };
static const char status_path[] = "sdmc:/3ds/3ds-live/status.txt";

/* The resident module polls this file and exits when it names a build other
 * than its own. Replacing the CXI then needs no reboot even when the
 * notification below is missed. */
static void write_build_marker(const char *id)
{
	FILE *file = fopen("sdmc:/3ds/3ds-live/update.txt", "w");

	if (!file)
		return;
	fprintf(file, "build=%s\n", id);
	fclose(file);
}

static enum resident_module resident_status(u32 pid)
{
	FILE *status = fopen(status_path, "r");
	if (!status)
		return UNCONFIRMED;
	char line[96];
	unsigned long reported = 0;
	bool matches = false, active = false, idle = false, can_exit = false;
	while (fgets(line, sizeof line, status)) {
		line[strcspn(line, "\r\n")] = '\0';
		if (strncmp(line, "pid=", 4) == 0)
			sscanf(line + 4, "%lu", &reported);
		if (strncmp(line, "build=", 6) == 0 &&
		    !strcmp(line + 6, build_id))
			matches = true;
		if (strcmp(line, "exit_if_idle=1") == 0)
			can_exit = true;
		if (strncmp(line, "state=", 6) == 0) {
			/* "stopped" is the last thing a module writes before it
			 * exits: treat it as idle so the launcher waits for the
			 * process instead of demanding a reboot. */
			idle = strcmp(line + 6, "idle") == 0 ||
			       strcmp(line + 6, "error") == 0 ||
			       strcmp(line + 6, "stopped") == 0;
			active = idle || strcmp(line + 6, "streaming") == 0 ||
				 strcmp(line + 6, "starting") == 0 ||
				 strcmp(line + 6, "stopping") == 0 ||
				 strcmp(line + 6, "searching") == 0 ||
				 strcmp(line + 6, "sleep") == 0;
		}
	}
	fclose(status);
	if (reported != pid || !active)
		return UNCONFIRMED;
	if (matches)
		return CURRENT_BUILD;
	if (!can_exit)
		return UNCONFIRMED;
	return idle ? OLD_IDLE : OLD_BUSY;
}

/* PTM is a resident OTHER-class sysmodule on both hardware families.
 * Its resource-limit handle reports the group's shared counters. */
static Result other_limit(Handle *limit)
{
	u32 pids[64];
	s32 count = 0;
	Result rc = svcGetProcessList(&count, pids, 64);
	if (R_FAILED(rc))
		return rc;
	for (s32 i = 0; i < count && i < 64; ++i) {
		Handle process;
		s64 title = 0;
		if (R_FAILED(svcOpenProcess(&process, pids[i])))
			continue;
		rc = svcGetProcessInfo(&title, process, 0x10001);
		bool ptm = R_SUCCEEDED(rc) && ((u64)title & ~0xF0000000ull) ==
						  0x0004013000002202ull;
		if (ptm)
			rc = svcGetResourceLimit(limit, process);
		svcCloseHandle(process);
		if (ptm)
			return rc;
	}
	return MAKERESULT(RL_PERMANENT, RS_NOTFOUND, RM_APPLICATION,
			  RD_NOT_FOUND);
}

static Result read_other_limits(ResourceLimitType *types, int count,
				s64 *current, s64 *maximum)
{
	Handle limit;
	Result rc = other_limit(&limit);
	if (R_FAILED(rc))
		return rc;
	rc = svcGetResourceLimitLimitValues(maximum, limit, types, count);
	if (R_SUCCEEDED(rc))
		rc = svcGetResourceLimitCurrentValues(current, limit, types,
						      count);
	svcCloseHandle(limit);
	return rc;
}

#define SMALL_STREAM_BYTES                                                     \
	(SMALL_IMAGE_BYTES + LIVE_SMALL_HEAP_BYTES + LIVE_SMALL_SOC_BYTES)
/* Regression budget from the target Old 3DS. The runtime compares against
 * its actual remaining OTHER commitment on this boot. */
_Static_assert(SMALL_STREAM_BYTES <= 644u * 1024,
	       "Old 3DS commit budget exceeded");

static void log_module_limits(FILE *file)
{
	ResourceLimitType types[] = {
	    RESLIMIT_COMMIT,	   RESLIMIT_THREAD,	   RESLIMIT_EVENT,
	    RESLIMIT_MUTEX,	   RESLIMIT_SEMAPHORE,	   RESLIMIT_TIMER,
	    RESLIMIT_SHAREDMEMORY, RESLIMIT_ADDRESSARBITER};
	const char *const names[] = {"commit_bytes",
				     "threads",
				     "events",
				     "mutexes",
				     "semaphores",
				     "timers",
				     "shared_memory_objects",
				     "address_arbiters"};
	enum { count = sizeof types / sizeof types[0] };
	s64 current[count], maximum[count];
	Result rc = read_other_limits(types, count, current, maximum);
	fprintf(file, "ptm_limit_query=%08lx\\n", (unsigned long)(u32)rc);
	if (R_SUCCEEDED(rc))
		for (unsigned i = 0; i < count; ++i)
			fprintf(file,
				"other_%s_used=%lld other_%s_limit=%lld\\n",
				names[i], (long long)current[i], names[i],
				(long long)maximum[i]);
}

static void log_launch_failure(const char *stage, Result result)
{
	mkdir("sdmc:/3ds", 0777);
	mkdir("sdmc:/3ds/3ds-live", 0777);
	FILE *file = fopen("sdmc:/3ds/3ds-live/launch-error.txt", "w");
	if (!file)
		return;
	fprintf(file, "stage=%s\nresult=%08lx\nbuild=%s\napp_mem_type=%lu\n",
		stage, (unsigned long)(u32)result, build_id,
		(unsigned long)osGetApplicationMemType());
	fflush(file);
	s64 used = 0;
	Result rc = svcGetSystemInfo(&used, 0, MEMREGION_SYSTEM);
	if (R_SUCCEEDED(rc))
		fprintf(file, "system_bytes=%lu system_used_bytes=%lld\n",
			(unsigned long)osGetMemRegionSize(MEMREGION_SYSTEM),
			(long long)used);
	else
		fprintf(file, "system_memory_query=%08lx\n",
			(unsigned long)(u32)rc);
	if (osGetApplicationMemType() < 6)
		fprintf(file, "small_stream_commit_bytes=%lu\n",
			(unsigned long)SMALL_STREAM_BYTES);
	log_module_limits(file);
	fclose(file);
}

/*
 * Same detection as the module: the Luma system-info flag first, the
 * application memory class as a fallback. Both the launcher and the module
 * must agree, or the wrong CXI is installed for the running console.
 */
bool launcher_old_model(void)
{
	s64 newModel = 0;
	if (R_SUCCEEDED(svcGetSystemInfo(&newModel, 0x10000, 0x201)))
		return !newModel;
	return osGetApplicationMemType() < 6;
}

LauncherPage launcher_module_start(struct launcher_module_watch *watch,
				   uint32_t *detail)
{
	Result rc = romfsInit();
	if (R_FAILED(rc)) {
		*detail = (u32)rc;
		return UI_ROMFS;
	}
	const bool small = launcher_old_model();
	build_id = small ? SMALL_MODULE_BUILD_ID : LIVE_MODULE_BUILD_ID;
	const char *bundle =
	    small ? "romfs:/3ds-live-old.cxi" : "romfs:/3ds-live.cxi";
	ModuleInstallResult install = module_install(bundle, "sdmc:/");
	int install_errno = errno;
	romfsExit();
	if (install == MODULE_INVALID_BUNDLE)
		return UI_BUNDLE;
	if (install == MODULE_TARGET_CONFLICT)
		return UI_CONFLICT;
	if (install == MODULE_INSTALL_ERROR) {
		*detail = (u32)install_errno;
		return UI_INSTALL;
	}
	write_build_marker(build_id);
	u32 pid = running_pid();
	if (pid) {
		// A status update briefly truncates the file. Allow the writer
		// to finish.
		enum resident_module resident = resident_status(pid);
		for (int retry = 0; resident == UNCONFIRMED && retry < 5;
		     ++retry) {
			svcSleepThread(50000000);
			resident = resident_status(pid);
		}
		if (resident == CURRENT_BUILD) {
			watch->enabled = true;
			watch->pid = pid;
			return UI_WAIT_STATUS;
		}
		if (resident == OLD_BUSY)
			return UI_OLD_BUSY;
		if (resident == OLD_IDLE &&
		    R_SUCCEEDED(srvPublishToSubscriber(LIVE_EXIT_IF_IDLE, 0))) {
			for (int retry = 0; pid && retry < 20; ++retry) {
				svcSleepThread(100000000);
				if (!launcher_module_running(pid))
					pid = running_pid();
			}
		}
		if (pid) {
			/* The old module may simply be on its way out (an
			 * unreadable or "stopped" status is common right after
			 * a stream ends). Give it the same two seconds before
			 * asking for a reboot. */
			for (int retry = 0; pid && retry < 20; ++retry) {
				svcSleepThread(100000000);
				if (!launcher_module_running(pid))
					pid = running_pid();
			}
			if (pid) {
				// A late status from the current build can
				// still confirm this process.
				watch->enabled = resident == UNCONFIRMED;
				watch->pid = pid;
				return UI_REBOOT;
			}
		}
	}
	/* ns:s is included in Luma's Homebrew Launcher service list. */
	if (small) {
		ResourceLimitType type = RESLIMIT_COMMIT;
		s64 used, maximum;
		Result check = read_other_limits(&type, 1, &used, &maximum);
		if (R_FAILED(check) || maximum - used < SMALL_STREAM_BYTES) {
			if (R_SUCCEEDED(check))
				check = (Result)0xD8609013;
			*detail = (u32)check;
			log_launch_failure("preflight_other_commit", check);
			return UI_RESOURCES;
		}
	}
	const char *stage = "nsInit";
	rc = nsInit();
	if (R_SUCCEEDED(rc)) {
		// On a new boot the OS can reuse a PID recorded on SD before
		// shutdown.
		watch->enabled = unlink(status_path) == 0 || errno == ENOENT;
		stage = "NS_LaunchTitle";
		rc = NS_LaunchTitle(LIVE_MODULE_ID,
				    PMLAUNCHFLAG_LOAD_DEPENDENCIES, &pid);
		nsExit();
	}
	if (R_FAILED(rc)) {
		log_launch_failure(stage, rc);
		watch->enabled = false;
		*detail = (u32)rc;
		return (u32)rc == 0xD8609013u ? UI_RESOURCES : UI_LAUNCH;
	}
	watch->pid = pid;
	return UI_WAIT_STATUS;
}

void launcher_module_update(struct launcher_module_watch *watch,
			    LauncherView *view, u64 now)
{
	if (watch->pid && !launcher_module_running(watch->pid)) {
		watch->pid = watch->announced_pid = 0;
		watch->last_valid = 0;
	}
	if (!watch->pid && now >= watch->lookup_at) {
		watch->pid = running_pid();
		watch->lookup_at = now + 2ull * SYSCLOCK_ARM11;
	}
	if (launcher_read_status(status_path, watch->pid, build_id,
				 &view->module)) {
		watch->last_valid = now;
		view->page = UI_LIVE;
		if (watch->announced_pid != watch->pid &&
		    R_SUCCEEDED(
			srvPublishToSubscriber(LIVE_LAUNCHER_OPENED, 0)))
			watch->announced_pid = watch->pid;
	} else if (view->page == UI_LIVE &&
		   (!watch->last_valid ||
		    now - watch->last_valid >= SYSCLOCK_ARM11)) {
		// A concurrent write can produce a short file for one poll. If
		// reports stay unreadable, stop displaying the previous live
		// state.
		view->page = UI_WAIT_STATUS;
	}
}
