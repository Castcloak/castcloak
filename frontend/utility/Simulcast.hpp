#pragma once

#include <utility/VerticalCanvas.hpp>

#include <obs-frontend-api.h>
#include <obs.hpp>

#include <QObject>
#include <QString>

#include <map>
#include <memory>
#include <vector>

/** Sends the stream to more platforms at the same time.
 *
 *  Horizontal destinations reuse the encoders of the main stream, so the picture is encoded once and has already
 *  passed the broadcast guard. Vertical ones share one encoder of the vertical canvas, which has its own guard. Destinations follow the main stream: they start
 *  when it is up and stop when it stops. */
class Simulcast : public QObject {
	Q_OBJECT

public:
	struct Target {
		QString id;
		QString platform;
		QString name;
		QString server;
		QString key;
		bool enabled = true;
		bool vertical = false;
	};

	enum class State { Off, Connecting, Live, Reconnecting, Failed };

	struct Status {
		State state = State::Off;
		QString error;
		uint64_t bytes = 0;
		int droppedFrames = 0;
	};

	Simulcast(VerticalCanvas *vertical, QObject *parent);
	~Simulcast();

	const std::vector<Target> &targets() const { return list; }
	/** Adds the target, or replaces the one with the same id. */
	void put(Target target);
	void remove(const QString &id);
	void setEnabled(const QString &id, bool enabled);

	bool running() const { return active; }
	Status status(const QString &id) const;

signals:
	void changed();

private:
	struct Session;

	static void frontendEvent(obs_frontend_event event, void *data);
	void load();
	void save() const;
	Target *find(const QString &id);
	void start(const Target &target);
	void stopAll(bool force);
	void update(const QString &id, uint64_t serial, State state, const QString &error);

	VerticalCanvas *vertical;
	std::vector<Target> list;
	std::map<QString, std::unique_ptr<Session>> sessions;
	uint64_t nextSerial = 0;
	bool active = false;
	bool loaded = false;
	bool exiting = false; /* the frontend API is gone soon after */
};
