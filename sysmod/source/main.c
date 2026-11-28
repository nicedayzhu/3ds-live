#include <3ds.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include "buffers.h"
#include "small_memory.h"
#include "capture.h"
#ifdef LIVE_SMALL_MEMORY
#include "capture_probe.h"
#include "hotkey_watch.h"
#endif
#include "live_launcher.h"
#include "live_stream.h"
#include "live_timing.h"
#include "status_led.h"

extern const char live_module_build_id[];

// This is a system title with no APT foreground session. Initialize only its
// own heap, SRV and SD.
extern char *fake_heap_start, *fake_heap_end;
extern u32 __ctru_heap, __ctru_heap_size, __ctru_linear_heap,
    __ctru_linear_heap_size;
void __sync_init(void);
void __sync_fini(void);
void __system_initSyscalls(void);
void __libc_init_array(void);
void __libc_fini_array(void);

#ifdef LIVE_SMALL_MEMORY
static const u32 heapBytes = LIVE_SMALL_HEAP_BYTES;
#else
static const u32 heapBytes = 384 * 1024;
#endif
static bool fsReady, sdReady, clockService;
static LightLock indicatorLock;
static bool statusFinalizing;
static bool reportFailed;
static Result ptmResult;
static bool oldModel;

void __system_allocateHeaps(void)
{
	u32 address = 0;
	if (R_FAILED(svcControlMemory(&address, 0x08000000, 0, heapBytes,
				      MEMOP_ALLOC, MEMPERM_READWRITE)))
		svcExitProcess();
	__ctru_heap = address;
	__ctru_heap_size = heapBytes;
	__ctru_linear_heap = __ctru_linear_heap_size = 0;
	fake_heap_start = (char *)address;
	fake_heap_end = fake_heap_start + heapBytes;
}

void __appInit(void)
{
	Result rc;
	LightLock_Init(&indicatorLock);
	do {
		rc = srvInit();
		if (rc == (Result)0xD88007FA)
			svcSleepThread(500000);
	} while (rc == (Result)0xD88007FA);
	if (R_FAILED(rc))
		svcExitProcess();
	srvSetBlockingPolicy(true);
	fsReady = R_SUCCEEDED(fsInit());
	sdReady = fsReady && R_SUCCEEDED(archiveMountSdmc());
	ptmResult = ptmSysmInit();
	clockService = R_SUCCEEDED(ptmResult);
}

void initSystem(void (*returnAddress)(void))
{
	(void)returnAddress;
	__sync_init();
	__system_initSyscalls();
	__system_allocateHeaps();
	__appInit();
	__libc_init_array();
}

void __appExit(void)
{
	if (clockService)
		ptmSysmExit();
	if (sdReady)
		archiveUnmountAll();
	if (fsReady)
		fsExit();
	srvExit();
}

void __ctru_exit(int code)
{
	(void)code;
	__libc_fini_array();
	__appExit();
	__sync_fini();
	svcExitProcess();
}

// These allocations belong to this process and exist only for the active
// stream. All callers release their references before the arena is freed,
// including after partial startup.
static u32 arenaNext = 0x09000000u;
static u32 arenaSizes[8], arenaCount;

bool live_pages_available(u32 bytes)
{
	const u32 reserve = 4 * 1024 * 1024;
	return osGetMemRegionFree(MEMREGION_SYSTEM) >= (u64)bytes + reserve;
}

void *live_map_pages(u32 address, u32 bytes)
{
	if (!live_pages_available(bytes))
		return NULL;
	u32 result;
	if (R_FAILED(svcControlMemory(&result, address, 0, bytes, MEMOP_ALLOC,
				      MEMPERM_READWRITE)))
		return NULL;
	return (void *)result;
}

void live_free_pages(u32 address, u32 bytes)
{
	u32 ignored;
	svcControlMemory(&ignored, address, 0, bytes, MEMOP_FREE,
			 MEMPERM_DONTCARE);
}

static void *allocate(u32 bytes)
{
	if (!bytes || bytes > 0x01000000 || arenaCount == 8)
		return NULL;
	bytes = (bytes + 4095u) & ~4095u;
	if (arenaNext > 0x0C000000u - bytes)
		return NULL;
	void *address = live_map_pages(arenaNext, bytes);
	if (!address)
		return NULL;
	arenaSizes[arenaCount++] = bytes;
	arenaNext += bytes;
	return address;
}

static void release_arenas(void)
{
	while (arenaCount) {
		const u32 size = arenaSizes[--arenaCount];
		arenaNext -= size;
		live_free_pages(arenaNext, size);
	}
}

#ifdef LIVE_FRAME_TIMING
static void *allocate_timing(u32 bytes)
{
	/* LCD DMA buffers are mapped on first capture, after the optional ring.
	 */
	if (!live_pages_available(bytes + LIVE_CAPTURE_MAX_DMA_BYTES))
		return NULL;
	return allocate(bytes);
}
#endif

typedef enum {
	MODULE_IDLE,
	MODULE_SEARCHING,
	MODULE_PAIRED,
	MODULE_ERROR,
	MODULE_SLEEP,
	MODULE_STOPPED,
	MODULE_STARTING,
	MODULE_STOPPING
} ModuleState;

static Result apply_indicator(ModuleState state, LedState light)
{
	if (!clockService)
		return ptmResult;
	LightLock_Lock(&indicatorLock);
	/* An old worker refresh may race the stop edge. Never relight the
	 * lamp after the input thread has acknowledged that edge. */
	if (state != MODULE_STOPPING &&
	    __atomic_load_n(&statusFinalizing, __ATOMIC_ACQUIRE))
		light = LED_STATE_OFF;
	Result rc = status_led_apply(light);
	LightLock_Unlock(&indicatorLock);
	return rc;
}

/*
 * The launcher leaves the build it just installed in update.txt. When that
 * names another build and nothing is streaming, this module steps aside so
 * the launcher can start the new one without a reboot.
 */
static bool update_build_changed(void)
{
	FILE *file = fopen("sdmc:/3ds/3ds-live/update.txt", "r");
	char line[96];
	bool changed = false;

	if (!file)
		return false;
	if (fgets(line, sizeof line, file)) {
		line[strcspn(line, "\r\n")] = '\0';
		changed = !strncmp(line, "build=", 6) &&
			  strcmp(line + 6, live_module_build_id) != 0;
	}
	fclose(file);
	return changed;
}

static void update_status(ModuleState state, Result result, LedState light)
{
	static const char *const names[] = {
	    "idle",  "searching", "streaming", "error",
	    "sleep", "stopped",	  "starting",  "stopping"};
	static const char *const lights[] = {[LED_STATE_OFF] = "off",
					     [LED_STATE_READY] = "ready",
					     [LED_STATE_WAITING] = "waiting",
					     [LED_STATE_STREAMING] =
						 "receiving",
					     [LED_STATE_ERROR] = "error"};
	static int lastLight = -1, lastState = -1;
	static unsigned failures;
	static u64 nextWrite;
	static Result ledResult, lastResult;
	const bool changed = (int)light != lastLight;
	const bool statusChanged =
	    changed || (int)state != lastState || result != lastResult;
	const bool persistent = light == LED_STATE_READY ||
				light == LED_STATE_WAITING ||
				light == LED_STATE_STREAMING;
	if (!statusChanged &&
	    (!clockService || failures >= 3 || (!persistent && !failures)))
		return;
	const u64 now = svcGetSystemTick();
	if (!statusChanged && now < nextWrite)
		return;
	if (changed)
		failures = 0;
	const Result previousLedResult = ledResult;
	// System notifications share this lamp. Restore a persistent pattern
	// after they have had time to display, without writing IPC or SD on
	// every frame.
	if (changed || (clockService && failures < 3 &&
			(persistent || failures) && now >= nextWrite)) {
		ledResult = apply_indicator(state, light);
		failures = R_FAILED(ledResult) ? failures + 1 : 0;
		nextWrite = now + (failures ? 1ull : 16ull) * SYSCLOCK_ARM11;
		lastLight = (int)light;
	}
	if (!statusChanged && ledResult == previousLedResult)
		return;
	lastState = (int)state;
	lastResult = result;
	if (!sdReady)
		return;
	FILE *file = fopen("sdmc:/3ds/3ds-live/status.txt", "w");
	if (file) {
		u32 pid = 0;
		svcGetProcessId(&pid, CUR_PROCESS_HANDLE);
		fprintf(file,
			"pid=%lu\nbuild=%s\nexit_if_idle=1\nstate=%s\nresult=%"
			"08lx\nled=%s\nled_result=%08lx\nmodel=%s\n",
			(unsigned long)pid, live_module_build_id, names[state],
			(unsigned long)(u32)result, lights[light],
			(unsigned long)(u32)ledResult,
			oldModel ? "Old3DS" : "New3DS");
		fclose(file);
	}
}

typedef struct {
	ModuleState state;
	Result result;
	LedState light;
} ModuleStatus;

static ModuleStatus requestedStatus;
static Thread statusWorker;
static LightEvent statusWake;
static LightLock statusLock;
static bool statusStopping;

static void finalize_stream(void)
{
	bool trace_saved = capture_stop();
	reportFailed = !live_stop() || !trace_saved;
	release_arenas();
}

static void status_main(void *unused)
{
	(void)unused;
	for (;;) {
		LightLock_Lock(&statusLock);
		const ModuleStatus next = requestedStatus;
		const bool stopping = statusStopping;
		LightLock_Unlock(&statusLock);
#ifdef LIVE_SMALL_MEMORY
		if (__atomic_load_n(&statusFinalizing, __ATOMIC_ACQUIRE)) {
			update_status(MODULE_STOPPING, 0, LED_STATE_OFF);
			finalize_stream();
			live_flush_network_report(true);
			return;
		}
#endif
		update_status(next.state, next.result, next.light);
#ifdef LIVE_SMALL_MEMORY
		capture_note_status_update();
#endif
		live_flush_network_report(stopping);
		if (stopping)
			return;
		/* Changes signal immediately. Periodic wakes restore a
		 * persistent LED or retry a failed PTM call on its original
		 * wall clock. */
		LightEvent_WaitTimeout(&statusWake, 250000000);
	}
}

#ifdef LIVE_SMALL_MEMORY
/* Only main joins and releases this worker. New capture/probe sessions
 * must not reuse the arenas and counters until both archives are closed. */
static bool reap_stream_save(bool wait)
{
	if (!__atomic_load_n(&statusFinalizing, __ATOMIC_ACQUIRE))
		return false;
	if (threadJoin(statusWorker, wait ? U64_MAX : 0) != 0)
		return true;
	threadFree(statusWorker);
	statusWorker = NULL;
	__atomic_store_n(&statusFinalizing, false, __ATOMIC_RELEASE);
	return false;
}

static bool stream_save_pending(void)
{
	return reap_stream_save(false);
}
#endif

static void start_status_worker(void)
{
	LightLock_Init(&statusLock);
	LightEvent_Init(&statusWake, RESET_ONESHOT);
	statusStopping = false;
	statusWorker = threadCreate(status_main, NULL, 8192, 0x3f, 1, false);
	if (!statusWorker)
		live_flush_network_report(true);
}

static void publish_status(ModuleState state, Result result, LedState light)
{
#ifdef LIVE_SMALL_MEMORY
	if (reap_stream_save(state == MODULE_STOPPED))
		return;
#endif
	if (state == MODULE_IDLE && reportFailed) {
		state = MODULE_ERROR;
		result = -8;
		light = LED_STATE_ERROR;
	}
	const ModuleStatus next = {state, result, light};
	if (!statusWorker) {
#ifdef LIVE_SMALL_MEMORY
		bool watch = state != MODULE_SLEEP && state != MODULE_STOPPED &&
			     (state != requestedStatus.state ||
			      result != requestedStatus.result ||
			      light != requestedStatus.light);
		if (watch)
			hotkey_watch_slow_begin();
#endif
		requestedStatus = next;
		update_status(state, result, light);
		live_flush_network_report(false);
#ifdef LIVE_SMALL_MEMORY
		if (watch)
			hotkey_watch_slow_end();
#endif
		return;
	}
	/* Only the main thread changes the desired status. The worker copies
	 * it under lock and releases the lock before touching PTM or the SD. */
	if (state == requestedStatus.state &&
	    result == requestedStatus.result && light == requestedStatus.light)
		return;
	LightLock_Lock(&statusLock);
	requestedStatus = next;
	LightLock_Unlock(&statusLock);
	LightEvent_Signal(&statusWake);
}

static void stop_status_worker(void)
{
	if (!statusWorker) {
		live_flush_network_report(true);
		return;
	}
	LightLock_Lock(&statusLock);
	statusStopping = true;
	LightLock_Unlock(&statusLock);
	LightEvent_Signal(&statusWake);
	threadJoin(statusWorker, U64_MAX);
	threadFree(statusWorker);
	statusWorker = NULL;
}

static Result prepare_stream(bool resume)
{
	reportFailed = false;
	publish_status(MODULE_STARTING, 0, LED_STATE_WAITING);
	if (!live_requested(oldModel, resume))
		return -2;
	Result rc = live_start(allocate);
	if (R_SUCCEEDED(rc)) {
		if (capture_start(oldModel)) {
			if (!oldModel)
				live_timing_prepare(allocate_timing);
			return 0;
		}
		capture_stop();
		live_stop();
		rc = -7;
	}
	live_flush_network_report(true);
	release_arenas();
	return rc;
}

static Result start_stream(bool resume)
{
#ifdef LIVE_SMALL_MEMORY
	hotkey_watch_slow_begin();
#endif
	Result rc = prepare_stream(resume);
#ifdef LIVE_SMALL_MEMORY
	/* The sampler and status worker both need a stack and thread-local
	 * storage. Return the temporary allocation before starting status. */
	hotkey_watch_slow_end();
#endif
	if (R_FAILED(rc))
		return rc;
	start_status_worker();
#ifdef LIVE_SMALL_MEMORY
	/* A paired main loop must never run synchronous SD or PTM work. */
	if (!statusWorker) {
		live_request_stop();
		finalize_stream();
		live_flush_network_report(true);
		return -9;
	}
	capture_start_vram_worker();
#endif
	return 0;
}

static int clockBefore = -1;
static u32 clockPid;
static bool boostActive;
static u64 quietUntil;

enum { MCU_HOME_PRESSED = 0x204, MCU_HOME_RELEASED = 0x205 };
static const u64 homeTransitionTicks = 3ull * SYSCLOCK_ARM11 / 4;

static int clock_state(void)
{
	s64 mhz, cache;
	if (R_FAILED(svcGetSystemInfo(&mhz, 0x10001, 0)) ||
	    R_FAILED(svcGetSystemInfo(&cache, 0x10001, 2)))
		return -1;
	return (mhz > 300 ? 1 : 0) | (cache ? 2 : 0);
}

static void set_boost(bool streaming)
{
	if (oldModel || !clockService || streaming == boostActive ||
	    (streaming && svcGetSystemTick() < quietUntil))
		return;
	const int state = clock_state();
	if (streaming) {
		clockBefore = -1;
		clockPid = capture_application_pid();
		if (state >= 0 && state != 3 &&
		    R_SUCCEEDED(PTMSYSM_ConfigureNew3DSCPU(3)))
			clockBefore = state;
	} else {
		if (clockBefore >= 0 && state == 3 &&
		    clockPid == capture_application_pid())
			PTMSYSM_ConfigureNew3DSCPU((u8)clockBefore);
		clockBefore = -1;
	}
	boostActive = streaming;
}

static void stop_stream(void)
{
	live_request_stop();
	set_boost(false);
#ifdef LIVE_SMALL_MEMORY
	if (statusWorker) {
		__atomic_store_n(&statusFinalizing, true, __ATOMIC_RELEASE);
		LightEvent_Signal(&statusWake);
		return;
	}
#endif
	publish_status(MODULE_STOPPING, 0, LED_STATE_OFF);
	finalize_stream();
	stop_status_worker();
}

int main(void)
{
#ifdef LIVE_SMALL_MEMORY
	hotkey_watch_init();
#endif
	s64 newModel = 0;
	if (R_SUCCEEDED(svcGetSystemInfo(&newModel, 0x10000, 0x201)))
		oldModel = !newModel;
	else
		oldModel = osGetApplicationMemType() < 6;
	if (sdReady) {
		mkdir("sdmc:/3ds", 0777);
		mkdir("sdmc:/3ds/3ds-live", 0777);
	}
	Handle notification = 0;
	if (R_SUCCEEDED(srvEnableNotification(&notification))) {
		srvSubscribe(0x100); // PM requests termination.
		srvSubscribe(PTMNOTIFID_SHUTDOWN);
		srvSubscribe(0x10C); // NS may choose a different CPU mode for a
				     // newly started application.
		srvSubscribe(MCU_HOME_PRESSED);
		srvSubscribe(MCU_HOME_RELEASED);
		srvSubscribe(0x213); // Lid opened.
		srvSubscribe(0x214); // Lid closed.
		srvSubscribe(LIVE_LAUNCHER_OPENED);
		srvSubscribe(LIVE_LAUNCHER_CLOSED);
		srvSubscribe(LIVE_EXIT_IF_IDLE);
	}
	LedState idleLight = LED_STATE_READY;
	Result startResult = 0;
	publish_status(MODULE_IDLE, 0, idleLight);
	bool running = false, awake = true, resume = false, quit = false,
	     previousPeer = false;
#ifdef LIVE_SMALL_MEMORY
	bool pendingStart = false;
#else
	bool held = false;
#endif
	u64 homeResumeAt = 0;
	u64 nextUpdateCheck = 0;
	while (!quit) {
		while (notification &&
		       svcWaitSynchronization(notification, 0) == 0) {
			u32 note;
			if (R_FAILED(srvReceiveNotification(&note)))
				break;
			if (note == 0x100 || note == PTMNOTIFID_SHUTDOWN) {
				quit = true;
				break;
			}
#ifdef LIVE_SMALL_MEMORY
			if (note == 0x214 || note == 0x213 || note == 0x10C ||
			    note == MCU_HOME_PRESSED ||
			    note == MCU_HOME_RELEASED) {
				hotkey_watch_discard();
				pendingStart = false;
			}
			if (capture_probe_busy()) {
				if (note == LIVE_EXIT_IF_IDLE)
					continue;
				if (note == MCU_HOME_PRESSED ||
				    note == MCU_HOME_RELEASED ||
				    note == 0x214 || note == 0x10C)
					capture_probe_cancel();
			}
#endif
			if (note == LIVE_EXIT_IF_IDLE && !running && !resume) {
				quit = true;
				break;
			}
			if (note == LIVE_LAUNCHER_OPENED ||
			    note == LIVE_LAUNCHER_CLOSED) {
				idleLight = note == LIVE_LAUNCHER_OPENED
						? LED_STATE_READY
						: LED_STATE_OFF;
				if (note == LIVE_LAUNCHER_OPENED && !running)
					startResult = 0;
			}
#ifdef LIVE_SMALL_MEMORY
			if (running &&
			    (note == 0x10C || note == MCU_HOME_PRESSED ||
			     note == MCU_HOME_RELEASED))
				live_note_display_event(note);
#endif
			if (note == 0x10C) {
				if (running)
					capture_invalidate();
				clockBefore = -1;
				boostActive = false;
				quietUntil =
				    svcGetSystemTick() + 15ull * SYSCLOCK_ARM11;
			}
			if ((note == MCU_HOME_PRESSED ||
			     note == MCU_HOME_RELEASED) &&
			    running) {
				// Both edges belong to the button. Neither
				// tells us when the switch has finished. Resume
				// even if only one edge arrives.
				if (!homeResumeAt) {
					live_set_capture_paused(true);
					capture_invalidate();
				}
				homeResumeAt =
				    svcGetSystemTick() + homeTransitionTicks;
			}
			if (note == 0x214) {
				awake = false;
				if (running) {
					stop_stream();
					running = false;
					homeResumeAt = 0;
					resume = true;
				}
			}
			if (note == 0x213)
				awake = true;
		}
		if (quit)
			break;
#ifdef LIVE_SMALL_MEMORY
		if (capture_probe_reap(false, &startResult))
			idleLight = R_SUCCEEDED(startResult) ? LED_STATE_OFF
							     : LED_STATE_ERROR;
#endif
		if (awake) {
#ifdef LIVE_SMALL_MEMORY
			struct live_hotkey_press press = hotkey_watch_next();
			if (press.action == HOTKEY_PROBE && !running &&
			    !resume && !pendingStart &&
			    !stream_save_pending()) {
				if (capture_probe_busy())
					capture_probe_cancel();
				else {
					hotkey_watch_slow_begin();
					startResult =
					    sdReady ? capture_probe_start()
						    : -1;
					hotkey_watch_slow_end();
					idleLight = R_SUCCEEDED(startResult)
							? LED_STATE_READY
							: LED_STATE_ERROR;
				}
			}
			const bool toggle = press.action == HOTKEY_STREAM &&
					    !capture_probe_busy();
			if (toggle)
				hotkey_watch_dispatched(press.tick);
			bool change = toggle || resume;
			if (!running && (change || pendingStart))
				change = live_hotkey_take_start(
				    &pendingStart, toggle, resume,
				    stream_save_pending());
#else
			const u32 keys = ~*(const volatile u32 *)0x1EC46000u;
			const u32 toggle_keys = KEY_R | KEY_SELECT;
			const bool pressed =
			    (keys & toggle_keys) == toggle_keys;
			const bool toggle = pressed && !held;
			held = pressed;
			const bool change = toggle || resume;
#endif
			if (change) {
				if (running) {
					stop_stream();
					running = false;
					homeResumeAt = 0;
					startResult = 0;
					idleLight = LED_STATE_OFF;
				} else {
					startResult = start_stream(resume);
					running = R_SUCCEEDED(startResult);
					previousPeer = false;
					if (!running)
						idleLight = LED_STATE_ERROR;
				}
				resume = false;
			}
			if (running) {
				const bool peer = live_peer_ready();
				if (peer != previousPeer) {
					if (!peer)
						capture_reset();
					previousPeer = peer;
				}
				if (homeResumeAt &&
				    svcGetSystemTick() >= homeResumeAt) {
					live_set_capture_paused(false);
					homeResumeAt = 0;
				}
				if (!homeResumeAt) {
					set_boost(peer);
					if (peer)
						capture_poll();
				}
			}
		}
		/* Replacing the CXI must not need a reboot: when the launcher
		 * has installed another build, leave as soon as nothing
		 * streams. */
		if (!running && awake &&
		    svcGetSystemTick() >= nextUpdateCheck) {
			nextUpdateCheck = svcGetSystemTick() + SYSCLOCK_ARM11;
			if (update_build_changed())
				break;
		}
		ModuleState state = MODULE_IDLE;
		if (!awake)
			state = MODULE_SLEEP;
		else if (running)
			state = previousPeer ? MODULE_PAIRED : MODULE_SEARCHING;
		else if (R_FAILED(startResult))
			state = MODULE_ERROR;
		const LedState light = status_led_state(
		    awake, running,
		    running && previousPeer && live_receiver_has_video(),
		    idleLight);
		publish_status(state, startResult, light);
		s64 wait_ns = 12000000;
		if (running && previousPeer && !homeResumeAt) {
			wait_ns = 2000000;
#ifdef LIVE_SMALL_MEMORY
			/* Keep the 30 Hz capture schedule while sleeping. */
			if (oldModel)
				wait_ns = capture_top_sleep_ns();
#endif
		}
#ifdef LIVE_SMALL_MEMORY
		if (awake && wait_ns > LIVE_HOTKEY_POLL_NS)
			wait_ns = LIVE_HOTKEY_POLL_NS;
		if (awake && hotkey_watch_pending())
			continue;
#endif
		svcSleepThread(wait_ns);
	}
	if (running)
		stop_stream();
#ifdef LIVE_SMALL_MEMORY
	capture_probe_cancel();
	capture_probe_reap(true, &startResult);
#endif
	if (notification)
		svcCloseHandle(notification);
	publish_status(MODULE_STOPPED, 0, LED_STATE_OFF);
	return 0;
}
