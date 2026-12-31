#pragma once

#include <obs-frontend-api.h>
#include <obs.hpp>

#include <QObject>
#include <QString>
#include <QTimer>

/** A 1080x1920 picture built from the program scene, for Shorts, Reels and TikTok.
 *
 *  It is a canvas of its own, so it passes its own broadcast guard before anything is sent. */
class VerticalCanvas : public QObject {
	Q_OBJECT

public:
	static constexpr int Width = 1080;
	static constexpr int Height = 1920;

	enum class Layout { Fill, Split, Fit };

	struct Settings {
		bool enabled = false;
		Layout layout = Layout::Fill;
		QString camera;     /* source name, shown on top in the split layout */
		double zoom = 1.0;  /* 1 = as much of the scene as fits */
		double focus = 0.5; /* 0 = left edge, 1 = right edge */
		double split = 0.35;
		int bitrate = 4000;
	};

	explicit VerticalCanvas(QObject *parent);
	~VerticalCanvas();

	const Settings &settings() const { return config; }
	void apply(const Settings &settings);

	/** The canvas, or nullptr while it is switched off. */
	OBSCanvas canvas() const { return current; }

	/** Encoder like `main` but for this picture. Shared by all vertical destinations; nullptr on failure. */
	OBSEncoder encoder(obs_encoder_t *main);

signals:
	void changed();

private:
	static void frontendEvent(obs_frontend_event event, void *data);
	void load();
	void create();
	void destroy();
	void clearScene();
	void compose();

	Settings config;
	OBSCanvas current;
	OBSScene scene;
	OBSWeakEncoder shared;
	QTimer timer;
	bool loaded = false;
	bool exiting = false;
};
