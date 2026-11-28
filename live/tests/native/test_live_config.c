/*
 * Host tests for live.ini parsing.  The file is intentionally written next to
 * the test binary so the suite needs no SD card or libctru.
 */
#include "live_config.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static const char *test_path = "live-config-test.ini";

static void write_file(const char *text)
{
	FILE *file = fopen(test_path, "w");

	assert(file);
	fputs(text, file);
	fclose(file);
}

static void test_missing_file_keeps_defaults(void)
{
	struct live_config config;

	remove(test_path);
	assert(live_config_load(&config, test_path, false));
	assert(config.enabled);
	assert(config.fps == 30);
	assert(config.rate == 800000);
	assert(config.port == 8001);
	assert(config.automatic_host);
	assert(strcmp(config.host, "auto") == 0);
}

static void test_parses_comments_and_keys(void)
{
	struct live_config config;

	write_file("# comment\n"
		   "enabled=on\n"
		   "host=192.168.0.104\n"
		   "port=9000\n"
		   "fps=24\n"
		   "bytes_per_second=1500000\n"
		   "compact_jpeg=off\n"
		   "audio=off\n"
		   "combined_fec=off\n");

	assert(live_config_load(&config, test_path, false));
	assert(config.enabled);
	assert(!config.automatic_host);
	assert(strcmp(config.host, "192.168.0.104") == 0);
	assert(config.port == 9000);
	assert(config.fps == 24);
	assert(config.rate == 1500000);
	assert(!config.compact_jpeg);
	assert(!config.audio_enabled);
	assert(!config.combined_fec);
	assert(live_config_valid(&config));
}

static void test_rejects_invalid_values(void)
{
	struct live_config config;

	write_file("enabled=on\nhost=127.0.0.1\nfps=17\n"
		   "bytes_per_second=100\nport=0\n");
	assert(live_config_load(&config, test_path, false));
	assert(!live_config_valid(&config));

	write_file("enabled=on\nhost=auto\nfps=30\n"
		   "bytes_per_second=2000000\nport=8001\n");
	assert(live_config_load(&config, test_path, false));
	assert(live_config_valid(&config));
}

static void test_old_model(void)
{
	struct live_config cfg;

	remove(test_path);
	assert(live_config_load(&cfg, test_path, true));
	assert(live_config_valid(&cfg) && cfg.fps == 15 && cfg.rate == 600000);
	assert(!cfg.audio_enabled);
	uint32_t fps = 20, rate = 800000;
	live_limit_old_model(&fps, &rate, false);
	assert(fps == 15 && rate == 600000);
	fps = 20;
	live_limit_old_model(&fps, &rate, true);
	assert(fps == 20);
	fps = 30;
	live_limit_old_model(&fps, &rate, true);
	assert(fps == 15);
	write_file("fps=24\nbytes_per_second=2000000\naudio=on\n");
	assert(live_config_load(&cfg, test_path, true));
	assert(cfg.fps == 15 && cfg.rate == 600000 && cfg.audio_enabled);
	write_file("fps=30\nbytes_per_second=400000\n");
	assert(live_config_load(&cfg, test_path, true) && cfg.rate == 400000);
	write_file("fps=17\nbytes_per_second=100\n");
	assert(live_config_load(&cfg, test_path, true) &&
	       !live_config_valid(&cfg));
}

/* Old 3DS no longer selects a stream mode: the console always streams the
 * native top screen as gray. Unknown keys must not change the defaults. */
static void test_old_model_ignores_mode_key(void)
{
	struct live_config cfg;

	remove(test_path);
	assert(live_config_load(&cfg, test_path, true));
	assert(cfg.fps == 15 && cfg.rate == 600000 && !cfg.audio_enabled);
	write_file("old3ds_mode=dual\n");
	assert(live_config_load(&cfg, test_path, true));
	assert(cfg.fps == 15 && cfg.rate == 600000 && !cfg.audio_enabled);
	write_file("old3ds_mode=gray\n");
	assert(live_config_load(&cfg, test_path, true));
	assert(cfg.fps == 15 && cfg.rate == 600000 && !cfg.audio_enabled);
	write_file("old3ds_mode=\n");
	assert(live_config_load(&cfg, test_path, true) && cfg.fps == 15 &&
	       cfg.rate == 600000);
	/* A New 3DS ignores the Old 3DS caps. */
	write_file("old3ds_mode=dual\n");
	assert(live_config_load(&cfg, test_path, false));
	assert(cfg.fps == 30 && cfg.rate == 800000 && cfg.audio_enabled);
}

int main(void)
{
	test_missing_file_keeps_defaults();
	test_parses_comments_and_keys();
	test_rejects_invalid_values();
	test_old_model();
	test_old_model_ignores_mode_key();
	remove(test_path);
	puts("test_live_config: ok");
	return 0;
}
