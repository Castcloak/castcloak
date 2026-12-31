#include "VerticalCanvas.hpp"

#include <qt-wrappers.hpp>
#include <util/config-file.h>

#include <algorithm>

#include "moc_VerticalCanvas.cpp"

namespace {
constexpr const char *Section = "Vertical";

struct Region {
	float x, y, w, h;
};

/* Shows the part of the source around `focus` that has the shape of the region. */
void Place(obs_sceneitem_t *item, const Region &region, double zoom, double focus)
{
	obs_source_t *source = obs_sceneitem_get_source(item);
	const double w = obs_source_get_width(source), h = obs_source_get_height(source);
	if (w < 1 || h < 1) /* a camera that has not started yet */
		return;
	const double aspect = region.w / region.h;
	double seenHeight = h / zoom, seenWidth = seenHeight * aspect;
	if (seenWidth > w / zoom) {
		seenWidth = w / zoom;
		seenHeight = seenWidth / aspect;
	}
	const double left = std::clamp(focus * w - seenWidth / 2, 0.0, w - seenWidth);
	const double top = (h - seenHeight) / 2;

	obs_sceneitem_crop crop{(int)left, (int)top, (int)(w - left - seenWidth), (int)(h - top - seenHeight)};
	obs_sceneitem_crop previous;
	obs_sceneitem_get_crop(item, &previous);
	if (memcmp(&crop, &previous, sizeof(crop)) != 0)
		obs_sceneitem_set_crop(item, &crop);

	/* Bounds absorb the rounding of the crop, so no gap shows at the edge. */
	obs_transform_info info{};
	obs_sceneitem_get_info2(item, &info);
	vec2_set(&info.pos, region.x, region.y);
	vec2_set(&info.scale, 1.0f, 1.0f);
	vec2_set(&info.bounds, region.w, region.h);
	info.rot = 0.0f;
	info.alignment = OBS_ALIGN_LEFT | OBS_ALIGN_TOP;
	info.bounds_type = OBS_BOUNDS_STRETCH;
	info.bounds_alignment = OBS_ALIGN_CENTER;
	info.crop_to_bounds = false;
	obs_sceneitem_set_info2(item, &info);
}
} // namespace

VerticalCanvas::VerticalCanvas(QObject *parent) : QObject(parent)
{
	obs_frontend_add_event_callback(frontendEvent, this);
	/* Sources change size on their own, for example when a camera starts. */
	connect(&timer, &QTimer::timeout, this, &VerticalCanvas::compose);
	timer.setInterval(500);
}

VerticalCanvas::~VerticalCanvas()
{
	if (!exiting)
		obs_frontend_remove_event_callback(frontendEvent, this);
	destroy();
}

void VerticalCanvas::frontendEvent(obs_frontend_event event, void *data)
{
	auto self = static_cast<VerticalCanvas *>(data);
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
		self->load();
		break;
	case OBS_FRONTEND_EVENT_SCENE_CHANGED:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGED:
		self->compose();
		break;
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CHANGING:
	case OBS_FRONTEND_EVENT_SCENE_COLLECTION_CLEANUP:
		self->clearScene(); /* holds sources that are about to go */
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		self->exiting = true;
		self->destroy();
		emit self->changed();
		break;
	default:
		break;
	}
}

void VerticalCanvas::load()
{
	config_t *profile = obs_frontend_get_profile_config();
	config_set_default_double(profile, Section, "Zoom", 1.0);
	config_set_default_double(profile, Section, "Focus", 0.5);
	config_set_default_double(profile, Section, "Split", 0.35);
	config_set_default_int(profile, Section, "Bitrate", 4000);
	Settings next;
	next.enabled = config_get_bool(profile, Section, "Enabled");
	next.layout = (Layout)std::clamp((int)config_get_int(profile, Section, "Layout"), 0, 2);
	next.camera = QString::fromUtf8(config_get_string(profile, Section, "Camera"));
	next.zoom = std::clamp(config_get_double(profile, Section, "Zoom"), 1.0, 4.0);
	next.focus = std::clamp(config_get_double(profile, Section, "Focus"), 0.0, 1.0);
	next.split = std::clamp(config_get_double(profile, Section, "Split"), 0.2, 0.6);
	next.bitrate = std::clamp((int)config_get_int(profile, Section, "Bitrate"), 500, 20000);
	config = next;
	loaded = true;
	config.enabled ? create() : destroy();
	compose();
	emit changed();
}

void VerticalCanvas::apply(const Settings &settings)
{
	config = settings;
	config_t *profile = obs_frontend_get_profile_config();
	config_set_bool(profile, Section, "Enabled", config.enabled);
	config_set_int(profile, Section, "Layout", (int)config.layout);
	config_set_string(profile, Section, "Camera", QT_TO_UTF8(config.camera));
	config_set_double(profile, Section, "Zoom", config.zoom);
	config_set_double(profile, Section, "Focus", config.focus);
	config_set_double(profile, Section, "Split", config.split);
	config_set_int(profile, Section, "Bitrate", config.bitrate);
	config_save_safe(profile, "tmp", nullptr);

	const bool active = current && obs_canvas_video_active(current);
	if (config.enabled)
		create();
	else if (!active) /* in use by a stream; goes when the app is told again */
		destroy();
	compose();
	emit changed();
}

void VerticalCanvas::create()
{
	obs_video_info ovi;
	if (!obs_get_video_info(&ovi))
		return;
	ovi.base_width = ovi.output_width = Width;
	ovi.base_height = ovi.output_height = Height;
	if (current) {
		obs_video_info existing;
		if (obs_canvas_get_video_info(current, &existing) && existing.fps_num == ovi.fps_num &&
		    existing.fps_den == ovi.fps_den)
			return;
		obs_canvas_reset_video(current, &ovi);
		return;
	}
	OBSCanvasAutoRelease made = obs_canvas_create_private("Vertical", &ovi, DEVICE);
	if (!made)
		return;
	current = made.Get();
	timer.start();
	blog(LOG_INFO, "[vertical] canvas on");
}

void VerticalCanvas::clearScene()
{
	if (current)
		obs_canvas_set_channel(current, 0, nullptr);
	scene = nullptr;
}

void VerticalCanvas::destroy()
{
	timer.stop();
	clearScene();
	if (current)
		blog(LOG_INFO, "[vertical] canvas off");
	current = nullptr;
}

/* Brings the scene in line with the settings and the program scene. Safe to call at any time. */
void VerticalCanvas::compose()
{
	if (!current || exiting)
		return;
	OBSSourceAutoRelease program = obs_frontend_get_current_scene();
	if (!program)
		return clearScene();
	OBSSourceAutoRelease camera =
		config.layout == Layout::Split && !config.camera.isEmpty()
			? obs_get_source_by_name(QT_TO_UTF8(config.camera))
			: nullptr;

	/* Two items at most: the program scene, then the camera. Anything else means the scene is out of date. */
	std::vector<OBSSceneItem> items;
	if (scene)
		obs_scene_enum_items(
			scene,
			[](obs_scene_t *, obs_sceneitem_t *item, void *out) {
				static_cast<std::vector<OBSSceneItem> *>(out)->emplace_back(item);
				return true;
			},
			&items);
	const bool fits = items.size() == (camera ? 2u : 1u) && obs_sceneitem_get_source(items[0]) == program &&
			  (!camera || obs_sceneitem_get_source(items[1]) == camera);
	if (!fits) {
		OBSSceneAutoRelease fresh = obs_scene_create_private("Vertical");
		items.clear();
		items.emplace_back(obs_scene_add(fresh, program));
		if (camera)
			items.emplace_back(obs_scene_add(fresh, camera));
		if (std::any_of(items.begin(), items.end(), [](const OBSSceneItem &item) { return !item; }))
			return;
		scene = fresh.Get();
	}

	const float w = Width, h = Height;
	if (config.layout == Layout::Split && camera) {
		const float top = h * (float)config.split;
		Place(items[0], {0, top, w, h - top}, config.zoom, config.focus);
		Place(items[1], {0, 0, w, top}, 1.0, 0.5);
	} else if (config.layout == Layout::Fit) {
		obs_video_info ovi;
		const bool known = obs_get_video_info(&ovi) && ovi.base_width;
		const float shown = known ? std::min(h, w * ovi.base_height / ovi.base_width * (float)config.zoom)
					  : h;
		Place(items[0], {0, (h - shown) / 2, w, shown}, 1.0, config.focus);
	} else {
		Place(items[0], {0, 0, w, h}, config.zoom, config.focus);
	}
	if (!fits)
		obs_canvas_set_channel(current, 0, obs_scene_get_source(scene));
}

OBSEncoder VerticalCanvas::encoder(obs_encoder_t *main)
{
	if (!loaded)
		load();
	create();
	compose();
	if (!current || !main)
		return nullptr;
	if (OBSEncoder existing = OBSGetStrongRef(shared); existing && obs_encoder_active(existing))
		return existing;

	OBSDataAutoRelease settings = obs_data_create();
	OBSDataAutoRelease mainSettings = obs_encoder_get_settings(main);
	obs_data_apply(settings, mainSettings);
	obs_data_set_int(settings, "bitrate", config.bitrate);
	obs_data_set_int(settings, "max_bitrate", config.bitrate);
	obs_data_set_int(settings, "buffer_size", config.bitrate);
	OBSEncoderAutoRelease made =
		obs_video_encoder_create(obs_encoder_get_id(main), "vertical_video", settings, nullptr);
	if (!made)
		return nullptr;
	obs_encoder_set_video(made, obs_canvas_get_video(current));
	shared = OBSGetWeakRef(made);
	return made.Get();
}
