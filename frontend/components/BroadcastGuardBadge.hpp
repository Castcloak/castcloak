#pragma once

#include <obs.h>

#include <QTimer>
#include <QWidget>

class QLabel;
class QPushButton;

/** Shows what the broadcast guard is doing right now, next to a button that hides the picture at once. */
class BroadcastGuardBadge : public QWidget {
	Q_OBJECT

public:
	explicit BroadcastGuardBadge(QWidget *parent = nullptr);

private:
	void refresh();

	QPushButton *hide;
	QLabel *badge;
	QTimer timer;
	int shown = -1;
};
