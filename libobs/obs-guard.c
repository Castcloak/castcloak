/******************************************************************************
    Copyright (C) 2026 by Veilcast contributors

    This program is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.
******************************************************************************/

/* Rule for every frame: it goes out only if a scan of that frame or a later
 * one came back clean, and no scan reported danger since the last
 * acknowledgement. While a scan is late, the last frame that passed stays up
 * for a moment. Anything else, including any failure here, shows the shield. */

#ifndef _WIN32
#error "The broadcast guard is only implemented for Windows. Building without it would send unchecked video."
#endif

#include "obs-internal.h"
#include "obs-guard.h"
#include "veil-guard-protocol.h"

#include <windows.h>

#define SCAN_TIMEOUT_NS 6000000000ULL
#define RESTART_INTERVAL_NS 2000000000ULL
#define GAP_NS 500000000ULL
#define MAX_FREEZE_NS 2000000000ULL

struct held_frame {
	gs_texture_t *tex;
	uint64_t ts;
	uint64_t seq; /* 0 = empty */
};

enum scan_stage { SCAN_READY, SCAN_STAGED, SCAN_SUBMITTED };

struct obs_guard {
	DARRAY(struct held_frame) ring;
	size_t next;
	uint64_t seq;
	uint64_t last_ts;
	uint64_t interval;
	uint64_t clean_seq; /* frames up to this one passed */
	uint64_t min_seq;   /* frames before this one are never shown */
	long epoch;

	gs_texture_t *shield;
	gs_texture_t *shown; /* copy of the last frame that went out */
	uint64_t shown_seq;
	uint64_t shown_ts;
	gs_texture_t *scan_tex;
	gs_stagesurf_t *scan_stage;
	enum scan_stage stage;
	uint64_t scan_seq;
	uint64_t scan_ts;

	HANDLE mapping;
	HANDLE request;
	HANDLE job;
	HANDLE process;
	struct veil_shared *shared;
	uint64_t last_launch;
	bool showing_shield;

	uint64_t scans, scan_total_ns, scan_max_ns, late_frames, sent_frames;
};

/* One latch for all outputs: danger on any canvas stops everything. */
static SRWLOCK status_lock = SRWLOCK_INIT;
static bool status_blocked;
static bool status_waiting;
static uint64_t status_time;
static char status_reason[VEIL_REASON_SIZE];
static volatile long acknowledge_epoch;
static volatile long guard_serial;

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
	if (!slash || wcscpy_s(slash + 1, MAX_PATH - (slash + 1 - exe), L"veilcast-scan.exe") != 0)
		return false;

	swprintf_s(mapping_name, 64, L"Local\\VeilcastGuard-%lu-%ld", pid, serial);
	swprintf_s(event_name, 64, L"Local\\VeilcastGuardRequest-%lu-%ld", pid, serial);
	swprintf_s(command, MAX_PATH + 192, L"\"%s\" --serve %s %s %lu", exe, mapping_name, event_name, pid);

	guard->mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(struct veil_shared),
					    mapping_name);
	guard->request = CreateEventW(NULL, FALSE, FALSE, event_name);
	guard->job = CreateJobObjectW(NULL, NULL);
	if (!guard->mapping || !guard->request || !guard->job)
		goto fail;
	guard->shared = MapViewOfFile(guard->mapping, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(struct veil_shared));
	if (!guard->shared)
		goto fail;
	guard->shared->magic = VEIL_PROTOCOL_MAGIC;
	guard->shared->version = VEIL_PROTOCOL_VERSION;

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

static void draw_texture(gs_texture_t *target, gs_texture_t *source, uint32_t x, uint32_t y, uint32_t w, uint32_t h)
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

	char *path = obs_find_data_file("veilcast-shield.png");
	gs_texture_t *image = path ? gs_texture_create_from_file(path) : NULL;
	bfree(path);
	if (!image)
		return; /* the plain colour is still a shield */
	uint32_t w = cx, h = w * gs_texture_get_height(image) / gs_texture_get_width(image);
	if (h > cy) {
		h = cy;
		w = h * gs_texture_get_width(image) / gs_texture_get_height(image);
	}
	draw_texture(target, image, (cx - w) / 2, (cy - h) / 2, w, h);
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
	if (scan_cx > VEIL_MAX_WIDTH) {
		scan_cy = (uint32_t)((uint64_t)scan_cy * VEIL_MAX_WIDTH / scan_cx);
		scan_cx = VEIL_MAX_WIDTH;
	}
	if (scan_cy > VEIL_MAX_HEIGHT) {
		scan_cx = (uint32_t)((uint64_t)scan_cx * VEIL_MAX_HEIGHT / scan_cy);
		scan_cy = VEIL_MAX_HEIGHT;
	}
	guard->scan_tex = gs_texture_create(scan_cx, scan_cy, GS_BGRA, 1, NULL, GS_RENDER_TARGET);
	guard->scan_stage = gs_stagesurface_create(scan_cx, scan_cy, GS_BGRA);

	guard->interval = frame_interval;
	const size_t count = (size_t)(OBS_GUARD_DELAY_NS / frame_interval) + 3;
	da_resize(guard->ring, count);
	for (size_t i = 0; i < count; i++) {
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
		blog(LOG_INFO, "[guard] %llu scans, average %llu ms, longest %llu ms, %llu of %llu frames repeated",
		     guard->scans, guard->scan_total_ns / guard->scans / 1000000, guard->scan_max_ns / 1000000,
		     guard->late_frames, guard->sent_frames);
	stop_scanner(guard);
	for (size_t i = 0; i < guard->ring.num; i++)
		gs_texture_destroy(guard->ring.array[i].tex);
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
}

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
	guard->shared->verdict = VEIL_VERDICT_NONE;
	InterlockedExchange(&guard->shared->state, VEIL_SLOT_SUBMITTED);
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
		if (InterlockedCompareExchange(&guard->shared->state, VEIL_SLOT_IDLE, VEIL_SLOT_DONE) != VEIL_SLOT_DONE)
			return;
		const uint64_t took = now - guard->scan_ts;
		guard->scans++;
		guard->scan_total_ns += took;
		if (took > guard->scan_max_ns)
			guard->scan_max_ns = took;
		if (guard->shared->verdict == VEIL_VERDICT_CLEAN) {
			guard->clean_seq = guard->scan_seq;
		} else if (guard->shared->verdict == VEIL_VERDICT_DANGER && guard->scan_seq >= guard->min_seq) {
			char reason[VEIL_REASON_SIZE];
			strncpy_s(reason, sizeof(reason), guard->shared->reason, _TRUNCATE);
			set_blocked(reason, guard->epoch);
		}
		guard->stage = SCAN_READY;
	}

	draw_texture(guard->scan_tex, canvas, 0, 0, gs_texture_get_width(guard->scan_tex),
		     gs_texture_get_height(guard->scan_tex));
	gs_stage_texture(guard->scan_stage, guard->scan_tex);
	guard->scan_seq = guard->seq;
	guard->scan_ts = now;
	guard->stage = SCAN_STAGED;
}

/* Moves `shown` on to the newest frame that passed and is old enough. False when there is nothing safe to show. */
static bool update_shown(struct obs_guard *guard, uint64_t now)
{
	struct held_frame *best = NULL;
	for (size_t i = 0; i < guard->ring.num; i++) {
		struct held_frame *frame = &guard->ring.array[i];
		if (frame->seq >= guard->min_seq && frame->seq > guard->shown_seq && frame->seq <= guard->clean_seq &&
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

	/* outputs were stopped in between, so what is held belongs to an earlier session */
	if (guard->last_ts && now - guard->last_ts > GAP_NS)
		drop_held_frames(guard);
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
		guard->next = (guard->next + 1) % guard->ring.num;
	}

	if (slot->tex && guard->scan_tex && guard->scan_stage)
		advance_scan(guard, canvas, now);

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
