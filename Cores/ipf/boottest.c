/* Headless boot check for a PUAE or Hatari build on macOS: loads a disk, runs frames with no input, and saves
 * screenshots, so you can see whether the game got past the Kickstart "insert disk" screen or the TOS desktop. The
 * core's log goes to stderr.
 *
 *   cc -O2 -I../src/puae/libretro-common/include -o /tmp/boottest boottest.c
 *   /tmp/boottest puae_libretro.dylib system-dir disk.ipf out-prefix frames shot-every [option=value ...]
 *
 * PUAE: pass puae_model=A500 puae_kickstart=auto with kick34005.A500 (Kickstart 1.3) in system-dir: left unset, the
 * core finds no Kickstart and falls back to its built-in AROS ROM, which many games do not boot on.
 * Hatari: needs tos.img in system-dir.
 * More arguments act as the app does around save states: @save=N saves a state every N frames (rewind, autosave),
 * @load=N loads the newest one at frame N, @keep=file writes the newest one to a file at the end, and @resume=file
 * loads such a file before the first frame, in a new run, as "continue where you left off" does.
 * Writes out-prefix-<frame>.bmp. */
#include <dlfcn.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "libretro.h"

static const char *system_dir;
static char **options; /* "key=value" core options from the command line */
static int option_count;
static enum retro_pixel_format format = RETRO_PIXEL_FORMAT_0RGB1555;
static uint8_t *shot; /* last frame as bottom-up BGR rows, the way BMP stores them */
static unsigned shot_w, shot_h;

static void log_cb(enum retro_log_level level, const char *fmt, ...)
{
	(void)level;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(stderr, fmt, ap);
	va_end(ap);
}

static bool environment(unsigned cmd, void *data)
{
	switch (cmd) {
	case RETRO_ENVIRONMENT_GET_SYSTEM_DIRECTORY:
	case RETRO_ENVIRONMENT_GET_SAVE_DIRECTORY:
		*(const char **)data = system_dir;
		return true;
	case RETRO_ENVIRONMENT_SET_PIXEL_FORMAT:
		format = *(enum retro_pixel_format *)data;
		return true;
	case RETRO_ENVIRONMENT_GET_LOG_INTERFACE:
		((struct retro_log_callback *)data)->log = log_cb;
		return true;
	case RETRO_ENVIRONMENT_GET_CAN_DUPE:
		*(bool *)data = true;
		return true;
	case RETRO_ENVIRONMENT_GET_VARIABLE: {
		struct retro_variable *var = data;
		size_t len = strlen(var->key);
		for (int i = 0; i < option_count; i++)
			if (!strncmp(options[i], var->key, len) && options[i][len] == '=') {
				var->value = options[i] + len + 1;
				return true;
			}
		return false; /* the core uses its default */
	}
	default:
		return false;
	}
}

static void video(const void *data, unsigned width, unsigned height, size_t pitch)
{
	if (!data)
		return;
	if (width != shot_w || height != shot_h) {
		shot_w = width;
		shot_h = height;
		shot = realloc(shot, (size_t)width * height * 3);
	}
	for (unsigned y = 0; y < height; y++) {
		const uint8_t *row = (const uint8_t *)data + y * pitch;
		uint8_t *out = shot + (size_t)(height - 1 - y) * width * 3;
		for (unsigned x = 0; x < width; x++, out += 3) {
			if (format == RETRO_PIXEL_FORMAT_XRGB8888) {
				memcpy(out, row + x * 4, 3);
			} else {
				uint16_t v;
				memcpy(&v, row + x * 2, 2);
				out[0] = (v & 0x1f) << 3;
				out[1] = format == RETRO_PIXEL_FORMAT_RGB565 ? (v >> 5 & 0x3f) << 2 : (v >> 5 & 0x1f) << 3;
				out[2] = format == RETRO_PIXEL_FORMAT_RGB565 ? (v >> 11) << 3 : (v >> 10 & 0x1f) << 3;
			}
		}
	}
}

static void save_bmp(const char *prefix, unsigned frame)
{
	char name[1024];
	snprintf(name, sizeof(name), "%s-%05u.bmp", prefix, frame);
	uint32_t row = (shot_w * 3 + 3) & ~3u, size = 54 + row * shot_h;
	uint8_t head[54] = { 'B', 'M', size, size >> 8, size >> 16, size >> 24, 0, 0, 0, 0, 54, 0, 0, 0, 40, 0, 0, 0,
	                     shot_w, shot_w >> 8, 0, 0, shot_h, shot_h >> 8, 0, 0, 1, 0, 24 };
	FILE *f = fopen(name, "wb");
	if (!f || !shot)
		return;
	fwrite(head, 1, 54, f);
	for (unsigned y = 0; y < shot_h; y++) {
		fwrite(shot + (size_t)y * shot_w * 3, 1, shot_w * 3, f);
		fwrite("\0\0\0", 1, row - shot_w * 3, f);
	}
	fclose(f);
}

static void audio_sample(int16_t l, int16_t r) { (void)l; (void)r; }
static size_t audio_batch(const int16_t *data, size_t frames) { (void)data; return frames; }
static void input_poll(void) {}
static int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id)
{
	(void)port; (void)device; (void)index; (void)id;
	return 0;
}

#define SYM(name) dlsym(core, name)

int main(int argc, char **argv)
{
	if (argc < 7) {
		fprintf(stderr, "usage: %s core.dylib system-dir disk out-prefix frames shot-every [option=value ...]\n", argv[0]);
		return 2;
	}
	void *core = dlopen(argv[1], RTLD_NOW);
	if (!core) {
		fprintf(stderr, "%s\n", dlerror());
		return 2;
	}
	system_dir = argv[2];
	unsigned frames = atoi(argv[5]), every = atoi(argv[6]), save_every = 0, load_at = 0;
	const char *keep = NULL, *resume = NULL;
	options = argv + 7;
	option_count = argc - 7;
	for (int i = 0; i < option_count; i++) {
		sscanf(options[i], "@save=%u", &save_every);
		sscanf(options[i], "@load=%u", &load_at);
		if (!strncmp(options[i], "@keep=", 6))
			keep = options[i] + 6;
		if (!strncmp(options[i], "@resume=", 8))
			resume = options[i] + 8;
	}

	((void (*)(retro_environment_t))SYM("retro_set_environment"))(environment);
	((void (*)(retro_video_refresh_t))SYM("retro_set_video_refresh"))(video);
	((void (*)(retro_audio_sample_t))SYM("retro_set_audio_sample"))(audio_sample);
	((void (*)(retro_audio_sample_batch_t))SYM("retro_set_audio_sample_batch"))(audio_batch);
	((void (*)(retro_input_poll_t))SYM("retro_set_input_poll"))(input_poll);
	((void (*)(retro_input_state_t))SYM("retro_set_input_state"))(input_state);
	((void (*)(void))SYM("retro_init"))();

	struct retro_game_info game = { .path = argv[3] };
	if (!((bool (*)(const struct retro_game_info *))SYM("retro_load_game"))(&game)) {
		fprintf(stderr, "core rejected the game\n");
		return 1;
	}
	void (*run)(void) = SYM("retro_run");
	void *state = NULL;
	size_t state_size = 0;
	FILE *f = resume ? fopen(resume, "rb") : NULL;
	if (f) {
		state = malloc(64 << 20);
		state_size = fread(state, 1, 64 << 20, f);
		fclose(f);
		if (!((bool (*)(const void *, size_t))SYM("retro_unserialize"))(state, state_size))
			fprintf(stderr, "the core did not load %s\n", resume);
	}
	for (unsigned frame = 1; frame <= frames; frame++) {
		run();
		if (save_every && frame % save_every == 0) {
			size_t size = ((size_t (*)(void))SYM("retro_serialize_size"))();
			if (size > state_size)
				state = realloc(state, state_size = size);
			if (!((bool (*)(void *, size_t))SYM("retro_serialize"))(state, state_size))
				fprintf(stderr, "frame %u: the core did not save a state\n", frame);
		}
		if (frame == load_at && state && !((bool (*)(const void *, size_t))SYM("retro_unserialize"))(state, state_size))
			fprintf(stderr, "frame %u: the core did not load the state\n", frame);
		if (every && frame % every == 0)
			save_bmp(argv[4], frame);
	}
	if (keep && state && (f = fopen(keep, "wb"))) {
		fwrite(state, 1, state_size, f);
		fclose(f);
	}
	return 0;
}
