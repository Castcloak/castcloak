/******************************************************************************
    Copyright (C) 2026 by Castcloak contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

/* Rule for every frame: it goes out only if a scan of that frame or a later
 * one came back clean, and no scan reported danger since the last
 * acknowledgement. While a scan is late, the last frame that passed stays up
 * for a moment. Anything else, including any failure here, shows the shield.
 *
 * Scans are slower than the frame rate, so a small grey copy of every frame is
 * compared with the scanned ones. A frame that shows something no scan has
 * seen, such as a window that flashed up, is scanned itself before anything
 * from that point on may leave. */

#ifndef _WIN32
#error "The broadcast guard is only implemented for Windows. Building without it would send unchecked video."
#endif

#include "obs-internal.h"
#include "obs-guard.h"
#include "cloak-guard-protocol.h"

#include <windows.h>

#define SCAN_TIMEOUT_NS 6000000000ULL
#define RESTART_INTERVAL_NS 2000000000ULL
#define GAP_NS 500000000ULL
#define MAX_FREEZE_NS 2000000000ULL

/* small grey copy, compared in cells */
#define THUMB_CX 480
#define THUMB_CY 270
#define CELL 15
#define CELLS_X (THUMB_CX / CELL)
#define CELLS_Y (THUMB_CY / CELL)
#define THUMB_LATENCY 2       /* frames between staging and reading back, avoids stalling the GPU */
#define PIXEL_CHANGED 18      /* of 255 */
#define CELL_CHANGED 5        /* pixels of 225 */
#define STILL_NS 60000000ULL  /* unseen content that holds still this long is readable */
#define TEXT_EDGES 3          /* brightness jumps in one row; the outline of an object gives one or two */
#define TEXT_ROWS 2           /* rows with that many jumps */
#define SUSPECT_CELLS 3       /* a phrase of several words never fits into fewer */

struct held_frame {
	gs_texture_t *tex;
	uint64_t ts;
	uint64_t seq; /* 0 = empty */
	uint8_t *thumb;
	bool has_thumb;
};

enum scan_stage { SCAN_READY, SCAN_STAGED, SCAN_SUBMITTED };

struct obs_guard {
	DARRAY(struct held_frame) ring;
	size_t next;
	uint64_t seq;
	uint64_t last_ts;
	uint64_t interval;
	uint64_t clean_seq;   /* newest frame that was scanned and clean */
	uint64_t cleared_seq; /* every frame up to this one is covered by a scan */
	uint64_t suspect_seq; /* frame that must be scanned next, 0 = none */
	uint64_t min_seq;   /* frames before this one are never shown */
	long epoch;

	gs_texture_t *shield;
	gs_texture_t *shown; /* copy of the last frame that went out */
	uint64_t shown_seq;
	uint64_t shown_ts;
	gs_texture_t *scan_tex;
	gs_stagesurf_t *scan_stage;
	enum scan_stage stage;
	bool scan_is_suspect;

	gs_texture_t *thumb_tex;
	gs_stagesurf_t *thumb_stage[THUMB_LATENCY];
	uint64_t thumb_seq[THUMB_LATENCY];
	size_t thumb_next;
	uint8_t *base_thumb;  /* scanned frame at or before cleared_seq */
	uint8_t *extra_thumb; /* last suspect that was scanned and clean */
	bool has_base, has_extra;
	uint64_t scan_seq;
	uint64_t scan_ts;

	HANDLE mapping;
	HANDLE request;
	HANDLE job;
	HANDLE process;
	struct cloak_shared *shared;
	uint64_t last_launch;
	bool showing_shield;
	bool standalone; /* not the program picture, so the active sources say nothing about it */

	uint64_t scans, scan_total_ns, scan_max_ns, late_frames, sent_frames, suspects;
};

/* One latch for all outputs: danger on any canvas stops everything. */
static SRWLOCK status_lock = SRWLOCK_INIT;
static bool status_blocked;
static bool status_waiting;
static uint64_t status_time;
static char status_reason[CLOAK_REASON_SIZE];
static volatile long acknowledge_epoch;
static volatile long guard_serial;
static volatile bool captures_windows = true;

enum obs_guard_state obs_guard_get_state(char *reason, size_t size)
{
	enum obs_guard_state state;
	AcquireSRWLockShared(&status_lock);
	if (status_blocked)
		state = OBS_GUARD_BLOCKED;
	else if (os_gettime_ns() - status_time > 2 * GAP_NS)
		state = OBS_GUARD_IDLE;
	else
		state = status_waiting ? OBS_GUARD_WAITING : OBS_GUARD_CLEAR;
	if (reason && size)
		strncpy_s(reason, size, state == OBS_GUARD_BLOCKED ? status_reason : "", _TRUNCATE);
	ReleaseSRWLockShared(&status_lock);
	return state;
}

void obs_guard_acknowledge(void)
{
	AcquireSRWLockExclusive(&status_lock);
	os_atomic_inc_long(&acknowledge_epoch);
	status_blocked = false;
	status_reason[0] = 0;
	ReleaseSRWLockExclusive(&status_lock);
	blog(LOG_INFO, "[guard] block acknowledged by user");
}

/* Ignored when the user acknowledged after this scan's epoch: that scan is about an old frame. */
static void set_blocked(const char *reason, long epoch)
{
	AcquireSRWLockExclusive(&status_lock);
	if (epoch == os_atomic_load_long(&acknowledge_epoch) && !status_blocked) {
		status_blocked = true;
		strncpy_s(status_reason, sizeof(status_reason), reason, _TRUNCATE);
		blog(LOG_WARNING, "[guard] output blocked: %s", status_reason);
	}
	ReleaseSRWLockExclusive(&status_lock);
}

bool obs_guard_block(void)
{
	AcquireSRWLockExclusive(&status_lock);
	const bool active = os_gettime_ns() - status_time <= 2 * GAP_NS;
	const bool changed = active && !status_blocked;
	if (changed) {
		status_blocked = true;
		strncpy_s(status_reason, sizeof(status_reason), "manual", _TRUNCATE);
	}
	ReleaseSRWLockExclusive(&status_lock);
	if (changed)
		blog(LOG_INFO, "[guard] output blocked: manual");
	return active;
}

static bool update_status(bool waiting)
{
	AcquireSRWLockExclusive(&status_lock);
	status_waiting = waiting;
	status_time = os_gettime_ns();
	bool blocked = status_blocked;
	ReleaseSRWLockExclusive(&status_lock);
	return blocked;
}

/* ------------------------------------------------------------------------- */

static void stop_scanner(struct obs_guard *guard)
{
	if (guard->job)
		CloseHandle(guard->job); /* kill-on-close */
	if (guard->process)
		CloseHandle(guard->process);
	if (guard->shared)
		UnmapViewOfFile(guard->shared);
	if (guard->mapping)
		CloseHandle(guard->mapping);
	if (guard->request)
		CloseHandle(guard->request);
	guard->job = guard->process = guard->mapping = guard->request = NULL;
	guard->shared = NULL;
	guard->stage = SCAN_READY;
}

static bool start_scanner(struct obs_guard *guard)
{
	wchar_t exe[MAX_PATH], mapping_name[64], event_name[64], command[MAX_PATH + 192];
	const long serial = os_atomic_inc_long(&guard_serial);
	const DWORD pid = GetCurrentProcessId();

	DWORD len = GetModuleFileNameW(NULL, exe, MAX_PATH);
	wchar_t *slash = (len && len < MAX_PATH) ? wcsrchr(exe, L'\\') : NULL;
	if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - exe), L"castcloak-scan.exe") != 0)
		return false;

	swprintf_s(mapping_name, 64, L"Local\\CastcloakGuard-%lu-%ld", pid, serial);
	swprintf_s(event_name, 64, L"Local\\CastcloakGuardRequest-%lu-%ld", pid, serial);
	swprintf_s(command, MAX_PATH + 192, L"\"%s\" --serve %s %s %lu", exe, mapping_name, event_name, pid);

	guard->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(struct cloak_shared),
					    mapping_name);
	guard->request = CreateEventW(NULL, FALSE, FALSE, event_name);
	guard->job = CreateJobObjectW(NULL, NULL);
	if (!guard->mapping || !guard->request || !guard->job)
		goto fail;
	guard->shared = MapViewOfFile(guard->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct cloak_shared));
	if (!guard->shared)
		goto fail;
	guard->shared->magic = CLOAK_PROTOCOL_MAGIC;
	guard->shared->version = CLOAK_PROTOCOL_VERSION;

	JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits = {0};
	limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
	SetInformationJobObject(guard->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));

	STARTUPINFOW si = {.cb = sizeof(si)};
	PROCESS_INFORMATION pi;
	if (!CreateProcessW(exe, command, NULL, NULL, FALSE,
			    CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS, NULL, NULL, &si, &pi))
		goto fail;
	AssignProcessToJobObject(guard->job, pi.hProcess);
	ResumeThread(pi.hThread);
	CloseHandle(pi.hThread);
	guard->process = pi.hProcess;
	blog(LOG_INFO, "[guard] scanner started");
	return true;

fail:
	blog(LOG_ERROR, "[guard] could not start scanner (error %lu), output stays shielded", GetLastError());
	stop_scanner(guard);
	return false;
}

/* ------------------------------------------------------------------------- */

static void draw_texture(gs_texture_t *target, gs_texture_t *source, int x, int y, uint32_t w, uint32_t h)
{
	const uint32_t cx = gs_texture_get_width(target), cy = gs_texture_get_height(target);
	gs_effect_t *effect = obs_get_base_effect(OBS_EFFECT_DEFAULT);

	gs_set_render_target(target, NULL);
	gs_ortho(0.0f, (float)cx, 0.0f, (float)cy, -100.0f, 100.0f);
	gs_set_viewport(0, 0, cx, cy);
	gs_enable_framebuffer_srgb(true);
	gs_enable_blending(false);
	gs_effect_set_texture_srgb(gs_effect_get_param_by_name(effect, "image"), source);
	gs_matrix_push();
	gs_matrix_identity();
	gs_matrix_translate3f((float)x, (float)y, 0.0f);
	while (gs_effect_loop(effect, "Draw"))
		gs_draw_sprite(source, 0, w, h);
	gs_matrix_pop();
	gs_enable_blending(true);
	gs_enable_framebuffer_srgb(false);
	gs_set_render_target(NULL, NULL);
}

static void draw_shield(gs_texture_t *target)
{
	const uint32_t cx = gs_texture_get_width(target), cy = gs_texture_get_height(target);
	struct vec4 color;
	vec4_set(&color, 0.006f, 0.008f, 0.014f, 1.0f);
	gs_set_render_target(target, NULL);
	gs_clear(GS_CLEAR_COLOR, &color, 1.0f, 0);
	gs_set_render_target(NULL, NULL);

	char *path = obs_find_data_file("castcloak-shield.png");
	gs_texture_t *image = path ? gs_texture_create_from_file(path) : NULL;
	bfree(path);
	if (!image)
		return; /* the plain colour is still a shield */
	/* covers the whole picture, so a vertical one shows the middle part */
	uint32_t w = cx, h = w * gs_texture_get_height(image) / gs_texture_get_width(image);
	if (h < cy) {
		h = cy;
		w = h * gs_texture_get_width(image) / gs_texture_get_height(image);
	}
	draw_texture(target, image, ((int)cx - (int)w) / 2, ((int)cy - (int)h) / 2, w, h);
	gs_texture_destroy(image);
}

static struct obs_guard *guard_create(gs_texture_t *canvas, gs_texture_t *output, uint64_t frame_interval)
{
	struct obs_guard *guard = bzalloc(sizeof(*guard));
	const enum gs_color_format format = gs_texture_get_color_format(output);
	const uint32_t cx = gs_texture_get_width(output), cy = gs_texture_get_height(output);

	guard->shield = gs_texture_create(cx, cy, format, 1, NULL, GS_RENDER_TARGET);
	if (guard->shield)
		draw_shield(guard->shield);
	guard->shown = gs_texture_create(cx, cy, format, 1, NULL, 0);

	uint32_t scan_cx = gs_texture_get_width(canvas), scan_cy = gs_texture_get_height(canvas);
	if (scan_cx > CLOAK_MAX_WIDTH) {
		scan_cy = (uint32_t)((uint64_t)scan_cy * CLOAK_MAX_WIDTH / scan_cx);
		scan_cx = CLOAK_MAX_WIDTH;
	}
	if (scan_cy > CLOAK_MAX_HEIGHT) {
		scan_cx = (uint32_t)((uint64_t)scan_cx * CLOAK_MAX_HEIGHT / scan_cy);
		scan_cy = CLOAK_MAX_HEIGHT;
	}
	guard->scan_tex = gs_texture_create(scan_cx, scan_cy, GS_BGRA, 1, NULL, GS_RENDER_TARGET);
	guard->scan_stage = gs_stagesurface_create(scan_cx, scan_cy, GS_BGRA);

	guard->interval = frame_interval;
	guard->thumb_tex = gs_texture_create(THUMB_CX, THUMB_CY, GS_BGRA, 1, NULL, GS_RENDER_TARGET);
	for (size_t i = 0; i < THUMB_LATENCY; i++)
		guard->thumb_stage[i] = gs_stagesurface_create(THUMB_CX, THUMB_CY, GS_BGRA);
	guard->base_thumb = bmalloc(THUMB_CX * THUMB_CY);
	guard->extra_thumb = bmalloc(THUMB_CX * THUMB_CY);

	/* Room for frames that wait for a suspect scan on top of the normal delay. */
	const size_t count = (size_t)(OBS_GUARD_DELAY_NS * 2 / frame_interval) + 3;
	da_resize(guard->ring, count);
	for (size_t i = 0; i < count; i++) {
		guard->ring.array[i].thumb = bmalloc(THUMB_CX * THUMB_CY);
		guard->ring.array[i].tex = gs_texture_create(cx, cy, format, 1, NULL, 0);
		if (!guard->ring.array[i].tex) {
			blog(LOG_ERROR, "[guard] not enough video memory, output stays shielded");
			break;
		}
	}
	guard->epoch = os_atomic_load_long(&acknowledge_epoch);
	blog(LOG_INFO, "[guard] holding %zu frames of %ux%u, scanning at %ux%u", count, cx, cy, scan_cx, scan_cy);
	return guard;
}

void obs_guard_free(struct obs_guard *guard)
{
	if (!guard)
		return;
	if (guard->scans)
		blog(LOG_INFO, "[guard] %llu scans, average %llu ms, longest %llu ms, %llu of %llu frames repeated, "
		     "%llu frames needed their own scan",
		     guard->scans, guard->scan_total_ns / guard->scans / 1000000, guard->scan_max_ns / 1000000,
		     guard->late_frames, guard->sent_frames, guard->suspects);
	stop_scanner(guard);
	for (size_t i = 0; i < guard->ring.num; i++) {
		gs_texture_destroy(guard->ring.array[i].tex);
		bfree(guard->ring.array[i].thumb);
	}
	for (size_t i = 0; i < THUMB_LATENCY; i++)
		gs_stagesurface_destroy(guard->thumb_stage[i]);
	gs_texture_destroy(guard->thumb_tex);
	bfree(guard->base_thumb);
	bfree(guard->extra_thumb);
	da_free(guard->ring);
	gs_texture_destroy(guard->shield);
	gs_texture_destroy(guard->shown);
	gs_texture_destroy(guard->scan_tex);
	gs_stagesurface_destroy(guard->scan_stage);
	bfree(guard);
}

/* ------------------------------------------------------------------------- */

static void drop_held_frames(struct obs_guard *guard)
{
	guard->min_seq = guard->seq + 1;
	guard->suspect_seq = 0;
	guard->has_base = guard->has_extra = false;
}

static bool find_capture(void *param, obs_source_t *source)
{
	const char *id = obs_source_get_unversioned_id(source);
	if (!id || !obs_source_active(source))
		return true;
	if (strcmp(id, "monitor_capture") != 0 && strcmp(id, "window_capture") != 0 && strcmp(id, "game_capture") != 0)
		return true;
	*(bool *)param = true;
	return false;
}

/* Takes the source list lock, so it must run outside the graphics context. */
void obs_guard_tick(void)
{
	bool found = false;
	obs_enum_sources(find_capture, &found);
	os_atomic_set_bool(&captures_windows, found);
}

static struct held_frame *find_frame(struct obs_guard *guard, uint64_t seq)
{
	for (size_t i = 0; i < guard->ring.num; i++)
		if (seq && guard->ring.array[i].seq == seq)
			return &guard->ring.array[i];
	return NULL;
}

/* ------------------------------------------------------------------------- */

static void read_thumb(struct obs_guard *guard)
{
	gs_stagesurf_t *stage = guard->thumb_stage[guard->thumb_next];
	struct held_frame *frame = find_frame(guard, guard->thumb_seq[guard->thumb_next]);
	uint8_t *data;
	uint32_t linesize;
	if (!frame || !stage || !gs_stagesurface_map(stage, &data, &linesize))
		return;
	for (size_t y = 0; y < THUMB_CY; y++) {
		const uint8_t *in = data + y * linesize;
		uint8_t *out = frame->thumb + y * THUMB_CX;
		for (size_t x = 0; x < THUMB_CX; x++)
			out[x] = (uint8_t)((in[x * 4] + in[x * 4 + 1] * 2 + in[x * 4 + 2]) >> 2);
	}
	gs_stagesurface_unmap(stage);
	frame->has_thumb = true;
}

static void take_thumb(struct obs_guard *guard, gs_texture_t *canvas)
{
	read_thumb(guard);
	guard->thumb_seq[guard->thumb_next] = guard->seq;
	if (guard->thumb_tex && guard->thumb_stage[guard->thumb_next]) {
		draw_texture(guard->thumb_tex, canvas, 0, 0, THUMB_CX, THUMB_CY);
		gs_stage_texture(guard->thumb_stage[guard->thumb_next], guard->thumb_tex);
	}
	guard->thumb_next = (guard->thumb_next + 1) % THUMB_LATENCY;
}

/* Number of clearly different pixels in one cell. */
static int cell_diff(const uint8_t *a, const uint8_t *b, size_t cell_x, size_t cell_y)
{
	int changed = 0;
	for (size_t y = cell_y * CELL; y < (cell_y + 1) * CELL; y++) {
		const size_t row = y * THUMB_CX + cell_x * CELL;
		for (size_t x = 0; x < CELL; x++)
			changed += abs((int)a[row + x] - (int)b[row + x]) > PIXEL_CHANGED;
	}
	return changed;
}

static bool looks_like_text(const uint8_t *thumb, size_t cell_x, size_t cell_y)
{
	int rows = 0;
	for (size_t y = cell_y * CELL; y < (cell_y + 1) * CELL; y++) {
		const uint8_t *row = thumb + y * THUMB_CX + cell_x * CELL;
		int edges = 0;
		for (size_t x = 1; x < CELL; x++)
			edges += abs((int)row[x] - (int)row[x - 1]) > PIXEL_CHANGED;
		rows += edges >= TEXT_EDGES;
	}
	return rows >= TEXT_ROWS;
}

/* True when `frame` shows text that neither neighbouring scan has seen: it differs from both while they resemble
 * each other (a flash), or it held still long enough to read. A flash of less than STILL_NS on top of video that is
 * already moving in the same place is not recognised. */
static bool shows_unseen(struct obs_guard *guard, struct held_frame *frame, struct held_frame *scanned)
{
	const size_t still_frames = (size_t)(STILL_NS / guard->interval);
	struct held_frame *later = find_frame(guard, frame->seq + (still_frames ? still_frames : 1));
	struct held_frame *next = find_frame(guard, frame->seq + 1);
	struct held_frame *prev1 = find_frame(guard, frame->seq - 1);
	struct held_frame *prev2 = frame->seq > 2 ? find_frame(guard, frame->seq - 2) : NULL;
	struct held_frame *prev3 = frame->seq > 3 ? find_frame(guard, frame->seq - 3) : NULL;
	const bool history = prev1 && prev2 && prev3 && prev1->has_thumb && prev2->has_thumb && prev3->has_thumb;
	const bool future = later && next && later->has_thumb && next->has_thumb;
	int cells = 0;

	for (size_t y = 0; y < CELLS_Y; y++) {
		for (size_t x = 0; x < CELLS_X; x++) {
			const int before = cell_diff(frame->thumb, guard->base_thumb, x, y);
			if (before < CELL_CHANGED || !looks_like_text(frame->thumb, x, y))
				continue;
			const int after = cell_diff(frame->thumb, scanned->thumb, x, y);
			if (after < CELL_CHANGED)
				continue;
			if (guard->has_extra && cell_diff(frame->thumb, guard->extra_thumb, x, y) < CELL_CHANGED)
				continue;

			const bool moving = history && cell_diff(prev1->thumb, prev2->thumb, x, y) >= CELL_CHANGED &&
					    cell_diff(prev2->thumb, prev3->thumb, x, y) >= CELL_CHANGED;
			const bool flash = !moving &&
					   cell_diff(guard->base_thumb, scanned->thumb, x, y) * 2 < min(before, after);
			const bool still = future && cell_diff(frame->thumb, next->thumb, x, y) == 0 &&
					   cell_diff(frame->thumb, later->thumb, x, y) == 0;
			if ((flash || still) && ++cells >= SUSPECT_CELLS)
				return true;
		}
	}
	return false;
}

/* Extends cleared_seq towards the newest clean scan and stops at the first frame that needs its own scan. */
static void clear_frames(struct obs_guard *guard)
{
	struct held_frame *scanned = find_frame(guard, guard->clean_seq);
	if (guard->suspect_seq || !scanned || scanned->seq < guard->min_seq || guard->cleared_seq >= guard->clean_seq)
		return;
	if (!scanned->has_thumb)
		return; /* arrives within THUMB_LATENCY frames */

	/* Nothing before min_seq can leave, so the first scan after a start or block only covers itself. */
	if (!guard->has_base) {
		guard->min_seq = max(guard->min_seq, scanned->seq);
		guard->cleared_seq = scanned->seq;
	}
	while (guard->cleared_seq < scanned->seq) {
		struct held_frame *frame = find_frame(guard, guard->cleared_seq + 1);
		/* A frame that already left the ring can no longer be shown. */
		if (frame && frame != scanned && (!frame->has_thumb || shows_unseen(guard, frame, scanned))) {
			guard->suspect_seq = frame->seq;
			guard->suspects++;
			return;
		}
		guard->cleared_seq++;
	}
	memcpy(guard->base_thumb, scanned->thumb, THUMB_CX * THUMB_CY);
	guard->has_base = true;
	guard->has_extra = false;
}

/* ------------------------------------------------------------------------- */

static bool submit_staged(struct obs_guard *guard)
{
	uint8_t *data;
	uint32_t linesize;
	if (!gs_stagesurface_map(guard->scan_stage, &data, &linesize))
		return false;
	const uint32_t cx = gs_stagesurface_get_width(guard->scan_stage);
	const uint32_t cy = gs_stagesurface_get_height(guard->scan_stage);
	for (uint32_t y = 0; y < cy; y++)
		memcpy(guard->shared->pixels + (size_t)y * cx * 4, data + (size_t)y * linesize, (size_t)cx * 4);
	gs_stagesurface_unmap(guard->scan_stage);
	guard->shared->width = cx;
	guard->shared->height = cy;
	guard->shared->verdict = CLOAK_VERDICT_NONE;
	guard->shared->captures_windows = guard->standalone || os_atomic_load_bool(&captures_windows);
	InterlockedExchange(&guard->shared->state, CLOAK_SLOT_SUBMITTED);
	return SetEvent(guard->request);
}

static void advance_scan(struct obs_guard *guard, gs_texture_t *canvas, uint64_t now)
{
	const bool died = guard->process && WaitForSingleObject(guard->process, 0) != WAIT_TIMEOUT;
	const bool stuck = guard->stage == SCAN_SUBMITTED && now - guard->scan_ts > SCAN_TIMEOUT_NS;
	if (died || stuck) {
		blog(LOG_ERROR, "[guard] scanner %s, restarting", died ? "exited" : "stopped responding");
		stop_scanner(guard);
	}
	if (!guard->process) {
		if (guard->last_launch && now - guard->last_launch < RESTART_INTERVAL_NS)
			return;
		guard->last_launch = now;
		if (!start_scanner(guard))
			return;
	}

	if (guard->stage == SCAN_STAGED) {
		if (submit_staged(guard))
			guard->stage = SCAN_SUBMITTED;
		else
			guard->stage = SCAN_READY;
		return;
	}
	if (guard->stage == SCAN_SUBMITTED) {
		if (InterlockedCompareExchange(&guard->shared->state, CLOAK_SLOT_IDLE, CLOAK_SLOT_DONE) != CLOAK_SLOT_DONE)
			return;
		const uint64_t took = now - guard->scan_ts;
		guard->scans++;
		guard->scan_total_ns += took;
		if (took > guard->scan_max_ns)
			guard->scan_max_ns = took;
		if (guard->shared->verdict == CLOAK_VERDICT_CLEAN) {
			struct held_frame *frame = find_frame(guard, guard->scan_seq);
			if (!guard->scan_is_suspect) {
				guard->clean_seq = guard->scan_seq;
			} else if (guard->scan_seq == guard->suspect_seq) {
				guard->suspect_seq = 0;
				guard->cleared_seq = guard->scan_seq;
				if (frame && frame->has_thumb)
					memcpy(guard->extra_thumb, frame->thumb, THUMB_CX * THUMB_CY);
				guard->has_extra = frame && frame->has_thumb;
			}
		} else if (guard->shared->verdict == CLOAK_VERDICT_DANGER && guard->scan_seq >= guard->min_seq) {
			char reason[CLOAK_REASON_SIZE];
			strncpy_s(reason, sizeof(reason), guard->shared->reason, _TRUNCATE);
			set_blocked(reason, guard->epoch);
		}
		guard->stage = SCAN_READY;
	}

	clear_frames(guard);
	struct held_frame *suspect = find_frame(guard, guard->suspect_seq);
	if (guard->suspect_seq && !suspect)
		guard->suspect_seq = 0; /* it left the ring, so it can no longer be shown */
	guard->scan_is_suspect = suspect != NULL;

	draw_texture(guard->scan_tex, suspect ? suspect->tex : canvas, 0, 0, gs_texture_get_width(guard->scan_tex),
		     gs_texture_get_height(guard->scan_tex));
	gs_stage_texture(guard->scan_stage, guard->scan_tex);
	guard->scan_seq = suspect ? suspect->seq : guard->seq;
	guard->scan_ts = now;
	guard->stage = SCAN_STAGED;
}

/* Moves `shown` on to the newest frame that passed and is old enough. False when there is nothing safe to show. */
static bool update_shown(struct obs_guard *guard, uint64_t now)
{
	struct held_frame *best = NULL;
	for (size_t i = 0; i < guard->ring.num; i++) {
		struct held_frame *frame = &guard->ring.array[i];
		if (frame->seq >= guard->min_seq && frame->seq > guard->shown_seq && frame->seq <= guard->cleared_seq &&
		    frame->ts + OBS_GUARD_DELAY_NS <= now + guard->interval / 2 && (!best || frame->seq > best->seq))
			best = frame;
	}
	if (!guard->shown)
		return false;
	if (best) {
		gs_copy_texture(guard->shown, best->tex);
		guard->shown_seq = best->seq;
		guard->shown_ts = now;
	}
	const bool safe = guard->shown_seq && guard->shown_seq >= guard->min_seq &&
			  now - guard->shown_ts <= MAX_FREEZE_NS;
	if (safe) {
		guard->sent_frames++;
		guard->late_frames += !best;
	}
	return safe;
}

gs_texture_t *obs_guard_filter(struct obs_guard **p_guard, gs_texture_t *canvas, gs_texture_t *output, uint64_t now,
			       uint64_t frame_interval)
{
	if (!*p_guard)
		*p_guard = guard_create(canvas, output, frame_interval);
	struct obs_guard *guard = *p_guard;

	if (guard->last_ts == now)
		return guard->showing_shield ? guard->shield : guard->shown;

	/* outputs were stopped in between, so what is held belongs to an earlier session */
	if (guard->last_ts && now - guard->last_ts > GAP_NS) {
		drop_held_frames(guard);
		guard->scan_ts = now; /* nobody collected its answer meanwhile, so the scanner is not stuck */
	}
	guard->last_ts = now;

	const long epoch = os_atomic_load_long(&acknowledge_epoch);
	if (epoch != guard->epoch) {
		guard->epoch = epoch;
		drop_held_frames(guard);
	}

	struct held_frame *slot = &guard->ring.array[guard->next];
	if (slot->tex) {
		gs_copy_texture(slot->tex, output);
		slot->ts = now;
		slot->seq = ++guard->seq;
		slot->has_thumb = false;
		guard->next = (guard->next + 1) % guard->ring.num;
	}

	if (slot->tex && guard->scan_tex && guard->scan_stage) {
		take_thumb(guard, canvas);
		clear_frames(guard);
		advance_scan(guard, canvas, now);
	}

	const bool safe = update_shown(guard, now);
	const bool blocked = update_status(!safe);
	if (blocked)
		drop_held_frames(guard);

	const bool shield = blocked || !safe;
	if (shield != guard->showing_shield) {
		guard->showing_shield = shield;
		blog(LOG_INFO, "[guard] %s",
		     shield ? (blocked ? "shield on: blocked" : "shield on: waiting for scan") : "shield off");
	}
	/* A missing shield texture yields NULL, which callers must treat as "send nothing". */
	return shield ? guard->shield : guard->shown;
}

gs_texture_t *obs_guard_texture(struct obs_guard **guard, gs_texture_t *texture)
{
	if (!texture)
		return NULL;
	if (*guard && (*guard)->shown &&
	    (gs_texture_get_width((*guard)->shown) != gs_texture_get_width(texture) ||
	     gs_texture_get_height((*guard)->shown) != gs_texture_get_height(texture))) {
		obs_guard_free(*guard);
		*guard = NULL;
	}
	gs_texture_t *checked = obs_guard_filter(guard, texture, texture, obs->video.video_time,
						 obs->video.video_frame_interval_ns);
	(*guard)->standalone = true;
	return checked;
}
