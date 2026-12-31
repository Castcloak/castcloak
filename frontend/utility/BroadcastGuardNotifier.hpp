#pragma once

#include <obs.hpp>

#include <QPointer>
#include <QTimer>
#include <QWidget>

class QMessageBox;

/** Reacts when the broadcast guard blocks the output: moves to the scene chosen in the settings, or
 *  keeps the shield up until the streamer resumes. */
class BroadcastGuardNotifier : public QObject {
	Q_OBJECT

public:
	explicit BroadcastGuardNotifier(QWidget *window);

private:
	enum class Phase { Watching, Switching, Blocked };

	void poll();
	bool startSwitch();
	void showBox(const QString &text, const QString &button, bool resumes);

	QWidget *window;
	QTimer timer;
	Phase phase = Phase::Watching;
	OBSSource target;
	QString reason;
	bool manual = false;
	QPointer<QMessageBox> box;
};
