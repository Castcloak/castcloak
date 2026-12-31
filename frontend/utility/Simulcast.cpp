#include "Simulcast.hpp"

#include <OBSApp.hpp>

#include <qt-wrappers.hpp>
#include <util/platform.h>

#include <QUuid>

#include <algorithm>
#include <cstring>

#include <windows.h>
#include <dpapi.h>

#include "moc_Simulcast.cpp"

#pragma comment(lib, "crypt32")

/* Stream keys are stored so that only this Windows account can read them. */
static QByteArray Protect(const QByteArray &plain)
{
	DATA_BLOB in{(DWORD)plain.size(), (BYTE *)plain.data()}, out{};
	if (!CryptProtectData(&in, L"Castcloak stream key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return {};
	QByteArray result = QByteArray((const char *)out.pbData, out.cbData).toBase64();
	LocalFree(out.pbData);
	return result;
}

static QByteArray Unprotect(const QByteArray &stored)
{
	QByteArray raw = QByteArray::fromBase64(stored);
	DATA_BLOB in{(DWORD)raw.size(), (BYTE *)raw.data()}, out{};
	if (raw.isEmpty() ||
	    !CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
		return {};
	QByteArray result((const char *)out.pbData, out.cbData);
	SecureZeroMemory(out.pbData, out.cbData);
	LocalFree(out.pbData);
	return result;
}

/* Signals arrive on output threads. The serial tells a late one from the session that replaced it. */
struct Simulcast::Session {
	Simulcast *owner;
	QString id;
	uint64_t serial;
	State state = State::Connecting;
	QString error;
	OBSServiceAutoRelease service;
	OBSOutputAutoRelease output;
	OBSSignal started, stopped, reconnecting, reconnected; /* disconnected before the output goes */

	void post(State next, const QString &text = {})
	{
		QMetaObject::invokeMethod(
			owner, [owner = owner, id = id, serial = serial, next, text] {
				owner->update(id, serial, next, text);
			},
			Qt::QueuedConnection);
	}
};

static QString StopReason(int code, const char *detail)
{
	switch (code) {
	case OBS_OUTPUT_INVALID_STREAM:
		return QTStr("Simulcast.Error.Key");
	case OBS_OUTPUT_CONNECT_FAILED:
	case OBS_OUTPUT_BAD_PATH:
		return QTStr("Simulcast.Error.Connect");
	case OBS_OUTPUT_DISCONNECTED:
		return QTStr("Simulcast.Error.Disconnected");
	default:
		return detail && *detail ? QString::fromUtf8(detail) : QTStr("Simulcast.Error.Unknown").arg(code);
	}
}

Simulcast::Simulcast(VerticalCanvas *vertical, QObject *parent) : QObject(parent), vertical(vertical)
{
	obs_frontend_add_event_callback(frontendEvent, this);
}

Simulcast::~Simulcast()
{
	/* The window is being torn down, so nobody may be told about this any more. */
	if (!exiting)
		obs_frontend_remove_event_callback(frontendEvent, this);
	sessions.clear();
}

void Simulcast::frontendEvent(obs_frontend_event event, void *data)
{
	auto self = static_cast<Simulcast *>(data);
	switch (event) {
	case OBS_FRONTEND_EVENT_FINISHED_LOADING:
	case OBS_FRONTEND_EVENT_PROFILE_CHANGED:
		self->load();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STARTED:
		self->active = true;
		if (!self->loaded) /* started from the command line */
			self->load();
		for (const Target &target : self->list)
			if (target.enabled)
				self->start(target);
		emit self->changed();
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPING:
		self->active = false;
		self->stopAll(false);
		break;
	case OBS_FRONTEND_EVENT_STREAMING_STOPPED:
		self->active = false;
		self->stopAll(true);
		break;
	case OBS_FRONTEND_EVENT_EXIT:
		self->active = false;
		self->exiting = true;
		self->sessions.clear();
		break;
	default:
		break;
	}
}

static std::string FilePath()
{
	BPtr<char> profile = obs_frontend_get_current_profile_path();
	return profile ? std::string(profile) + "/simulcast.json" : std::string();
}

void Simulcast::load()
{
	loaded = true;
	list.clear();
	OBSDataAutoRelease data = obs_data_create_from_json_file(FilePath().c_str());
	OBSDataArrayAutoRelease array = data ? obs_data_get_array(data, "targets") : nullptr;
	for (size_t i = 0; i < obs_data_array_count(array); i++) {
		OBSDataAutoRelease item = obs_data_array_item(array, i);
		Target target;
		target.id = QString::fromUtf8(obs_data_get_string(item, "id"));
		target.platform = QString::fromUtf8(obs_data_get_string(item, "platform"));
		target.name = QString::fromUtf8(obs_data_get_string(item, "name"));
		target.server = QString::fromUtf8(obs_data_get_string(item, "server"));
		target.key = QString::fromUtf8(Unprotect(obs_data_get_string(item, "protected_key")));
		target.enabled = obs_data_get_bool(item, "enabled");
		target.vertical = obs_data_get_bool(item, "vertical");
		if (!target.id.isEmpty())
			list.push_back(std::move(target));
	}
	emit changed();
}

void Simulcast::save() const
{
	OBSDataAutoRelease data = obs_data_create();
	OBSDataArrayAutoRelease array = obs_data_array_create();
	for (const Target &target : list) {
		OBSDataAutoRelease item = obs_data_create();
		obs_data_set_string(item, "id", QT_TO_UTF8(target.id));
		obs_data_set_string(item, "platform", QT_TO_UTF8(target.platform));
		obs_data_set_string(item, "name", QT_TO_UTF8(target.name));
		obs_data_set_string(item, "server", QT_TO_UTF8(target.server));
		obs_data_set_string(item, "protected_key", Protect(target.key.toUtf8()).constData());
		obs_data_set_bool(item, "enabled", target.enabled);
		obs_data_set_bool(item, "vertical", target.vertical);
		obs_data_array_push_back(array, item);
	}
	obs_data_set_array(data, "targets", array);
	if (!obs_data_save_json_safe(data, FilePath().c_str(), "tmp", "bak"))
		blog(LOG_ERROR, "[simulcast] could not save the destinations");
}

Simulcast::Target *Simulcast::find(const QString &id)
{
	auto it = std::find_if(list.begin(), list.end(), [&](const Target &target) { return target.id == id; });
	return it == list.end() ? nullptr : &*it;
}

void Simulcast::put(Target target)
{
	if (target.id.isEmpty())
		target.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
	sessions.erase(target.id);
	Target *existing = find(target.id);
	if (existing)
		*existing = target;
	else
		list.push_back(target);
	save();
	if (active && target.enabled)
		start(target);
	emit changed();
}

void Simulcast::remove(const QString &id)
{
	sessions.erase(id);
	list.erase(std::remove_if(list.begin(), list.end(), [&](const Target &target) { return target.id == id; }),
		   list.end());
	save();
	emit changed();
}

void Simulcast::setEnabled(const QString &id, bool enabled)
{
	Target *target = find(id);
	if (!target || target->enabled == enabled)
		return;
	target->enabled = enabled;
	save();
	sessions.erase(id);
	if (active && enabled)
		start(*target);
	emit changed();
}

Simulcast::Status Simulcast::status(const QString &id) const
{
	auto it = sessions.find(id);
	if (it == sessions.end())
		return {};
	const Session &session = *it->second;
	return {session.state, session.error, session.output ? obs_output_get_total_bytes(session.output) : 0,
		session.output ? obs_output_get_frames_dropped(session.output) : 0};
}

void Simulcast::start(const Target &target)
{
	auto owned = std::make_unique<Session>();
	Session *session = owned.get();
	session->owner = this;
	session->id = target.id;
	session->serial = ++nextSerial;
	sessions[target.id] = std::move(owned);

	auto fail = [&](const QString &error) {
		session->state = State::Failed;
		session->error = error;
		blog(LOG_WARNING, "[simulcast] '%s' failed: %s", QT_TO_UTF8(target.name), QT_TO_UTF8(error));
	};

	OBSOutputAutoRelease main = obs_frontend_get_streaming_output();
	obs_encoder_t *video = main ? obs_output_get_video_encoder(main) : nullptr;
	obs_encoder_t *audio = main ? obs_output_get_audio_encoder(main, 0) : nullptr;
	if (!video || !audio || strcmp(obs_encoder_get_codec(audio), "aac") != 0)
		return fail(QTStr("Simulcast.Error.Encoder"));
	if (target.key.isEmpty())
		return fail(QTStr("Simulcast.Error.NoKey"));
	OBSEncoder verticalVideo; /* kept until the output holds it */
	if (target.vertical) {
		verticalVideo = vertical->encoder(video);
		video = verticalVideo;
		if (!video)
			return fail(QTStr("Simulcast.Error.Vertical"));
	}

	OBSDataAutoRelease serviceSettings = obs_data_create();
	obs_data_set_string(serviceSettings, "server", QT_TO_UTF8(target.server));
	obs_data_set_string(serviceSettings, "key", QT_TO_UTF8(target.key));
	session->service = obs_service_create_private("rtmp_custom", "simulcast_service", serviceSettings);

	OBSDataAutoRelease settings = obs_data_create();
	OBSDataAutoRelease mainSettings = obs_output_get_settings(main);
	obs_data_apply(settings, mainSettings);
	/* The encoder is shared, so one slow destination must not lower the quality of all of them. */
	obs_data_set_bool(settings, "dyn_bitrate", false);
	const std::string name = "simulcast_" + target.id.toStdString();
	session->output = obs_output_create("rtmp_output", name.c_str(), settings, nullptr);
	if (!session->output || !session->service)
		return fail(QTStr("Simulcast.Error.Unknown").arg(OBS_OUTPUT_ERROR));

	config_t *config = obs_frontend_get_profile_config();
	const bool reconnect = config_get_bool(config, "Output", "Reconnect");
	const bool preserve = config_get_bool(config, "Output", "DelayPreserve");
	obs_output_set_video_encoder(session->output, video);
	obs_output_set_audio_encoder(session->output, audio, 0);
	obs_output_set_service(session->output, session->service);
	obs_output_set_delay(session->output, obs_output_get_delay(main), preserve ? OBS_OUTPUT_DELAY_PRESERVE : 0);
	obs_output_set_reconnect_settings(session->output,
					  reconnect ? (int)config_get_uint(config, "Output", "MaxRetries") : 0,
					  (int)config_get_uint(config, "Output", "RetryDelay"));

	signal_handler_t *signals_ = obs_output_get_signal_handler(session->output);
	session->started.Connect(
		signals_, "start", [](void *data, calldata_t *) { static_cast<Session *>(data)->post(State::Live); },
		session);
	session->reconnected.Connect(
		signals_, "reconnect_success",
		[](void *data, calldata_t *) { static_cast<Session *>(data)->post(State::Live); }, session);
	session->reconnecting.Connect(
		signals_, "reconnect",
		[](void *data, calldata_t *) { static_cast<Session *>(data)->post(State::Reconnecting); }, session);
	session->stopped.Connect(
		signals_, "stop",
		[](void *data, calldata_t *params) {
			const int code = (int)calldata_int(params, "code");
			auto session = static_cast<Session *>(data);
			if (code == OBS_OUTPUT_SUCCESS)
				session->post(State::Off);
			else
				session->post(State::Failed, StopReason(code, calldata_string(params, "last_error")));
		},
		session);

	if (!obs_output_start(session->output)) {
		const char *error = obs_output_get_last_error(session->output);
		return fail(StopReason(OBS_OUTPUT_ERROR, error));
	}
	blog(LOG_INFO, "[simulcast] connecting to '%s'", QT_TO_UTF8(target.name));
}

void Simulcast::stopAll(bool force)
{
	if (force) {
		sessions.clear(); /* releasing an output stops it */
	} else {
		for (auto &[id, session] : sessions)
			if (session->output)
				obs_output_stop(session->output);
	}
	emit changed();
}

void Simulcast::update(const QString &id, uint64_t serial, State state, const QString &error)
{
	auto it = sessions.find(id);
	if (it == sessions.end() || it->second->serial != serial)
		return;
	const Target *target = find(id);
	const char *names[] = {"stopped", "connecting", "live", "reconnecting", "failed"};
	blog(LOG_INFO, "[simulcast] '%s' %s %s", target ? QT_TO_UTF8(target->name) : "", names[(int)state],
	     QT_TO_UTF8(error));
	if (state == State::Off) {
		sessions.erase(it);
	} else {
		it->second->state = state;
		it->second->error = error;
	}
	emit changed();
}
