#include <3ds.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "launcher_module.h"
#include "launcher_ui.h"
#include "live_launcher.h"
#include "module_id.h"
#include "module_install.h"

static bool resumed;

static void on_applet_event(APT_HookType event, void *unused)
{
	(void)unused;
	if (event == APTHOOK_ONRESTORE || event == APTHOOK_ONWAKEUP)
		__atomic_store_n(&resumed, true, __ATOMIC_RELEASE);
}

static LauncherLanguage system_language(void)
{
	if (R_FAILED(cfguInit()))
		return LAUNCHER_LANG_EN;
	u8 language = CFG_LANGUAGE_EN;
	Result rc = CFGU_GetSystemLanguage(&language);
	cfguExit();
	return R_SUCCEEDED(rc) && (language == CFG_LANGUAGE_ZH ||
				   language == CFG_LANGUAGE_TW)
		   ? LAUNCHER_LANG_ZH
		   : LAUNCHER_LANG_EN;
}

static const char language_path[] = "sdmc:/3ds/3ds-live/launcher-language.txt";

static void exit_stage(FILE *trace, const char *stage)
{
	if (trace) {
		fprintf(trace, "%s\n", stage);
		fflush(trace);
	}
}

int main(void)
{
	gfxInitDefault();
	const LauncherLanguage system = system_language();
	LauncherView view = {.page = UI_STARTING,
			     .device = {-1, -1, -1, -1},
			     .language =
				 launcher_language_load(language_path, system)};
	/* The Old 3DS module always streams the native top screen in gray. */
	view.gray_jpeg = launcher_old_model();
	launcher_ui_draw(&view, NULL);
	gspWaitForVBlank();
	aptHookCookie hook;
	aptHook(&hook, on_applet_event, NULL);
	struct launcher_module_watch watch = {0};
	LauncherView previous = view;
	view.page = launcher_module_start(&watch, &view.detail);
	const bool sample_hardware =
	    view.page == UI_WAIT_STATUS || watch.enabled;
	if (sample_hardware)
		launcher_device_init();
	u64 next_module = 0, next_device = 0, fast_poll_until = 0;
	bool stream_keys_held = false;
	while (aptMainLoop()) {
		hidScanInput();
		const u32 keys = hidKeysDown();
		if (keys & KEY_START)
			break;
		const bool switch_language = (keys & KEY_X) != 0;
		if (switch_language)
			view.language = view.language == LAUNCHER_LANG_ZH
					    ? LAUNCHER_LANG_EN
					    : LAUNCHER_LANG_ZH;
		const u64 now = svcGetSystemTick();
		const bool restore =
		    __atomic_exchange_n(&resumed, false, __ATOMIC_ACQ_REL);
		const u32 chord = KEY_R | KEY_SELECT;
		const bool pressed = (hidKeysHeld() & chord) == chord;
		if (restore || (pressed && !stream_keys_held)) {
			// The module owns the toggle. Poll its confirmed state
			// through the transition.
			next_module = now;
			fast_poll_until = now + 2ull * SYSCLOCK_ARM11;
		}
		stream_keys_held = pressed;
		const bool sample_module =
		    watch.enabled && (restore || now >= next_module);
		const bool sample_device =
		    sample_hardware && (restore || now >= next_device);
		if (sample_module) {
			launcher_module_update(&watch, &view, now);
			const bool transitioning =
			    view.page == UI_LIVE &&
			    (view.module.state == LAUNCHER_STARTING ||
			     view.module.state == LAUNCHER_STOPPING);
			next_module =
			    now + SYSCLOCK_ARM11 /
				      ((now < fast_poll_until || transitioning)
					   ? 16
					   : 2);
		}
		if (sample_device) {
			view.device = launcher_device_read();
			next_device = now + 2ull * SYSCLOCK_ARM11;
		}
		if (restore || switch_language || sample_module ||
		    sample_device || previous.page != view.page) {
			launcher_ui_draw(&view, restore ? NULL : &previous);
			previous = view;
		}
		if (switch_language &&
		    !launcher_language_save(language_path, view.language,
					    system) &&
		    errno == ENOENT) {
			// A CIA can be started before its SD data directory
			// exists.
			mkdir("sdmc:/3ds", 0777);
			mkdir("sdmc:/3ds/3ds-live", 0777);
			launcher_language_save(language_path, view.language,
					       system);
		}
		gspWaitForVBlank();
	}
	FILE *trace = fopen("sdmc:/3ds/3ds-live/launcher-exit.txt", "w");
	exit_stage(trace, "leaving_ui");
	if (watch.announced_pid && launcher_module_running(watch.announced_pid))
		srvPublishToSubscriber(LIVE_LAUNCHER_CLOSED, 0);
	exit_stage(trace, "unhook_apt");
	aptUnhook(&hook);
	exit_stage(trace, "close_device_services");
	if (sample_hardware)
		launcher_device_exit();
	exit_stage(trace, "close_graphics");
	gfxExit();
	exit_stage(trace, "return_to_runtime");
	if (trace)
		fclose(trace);
	return 0;
}
