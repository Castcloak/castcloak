#pragma once

#include <QLabel>
#include <QTimer>

/** Always-visible label that says whether checked video is going out. Colours come from the theme class. */
class BroadcastGuardBadge : public QLabel {
	Q_OBJECT

public:
	explicit BroadcastGuardBadge(QWidget *parent);

private:
	void refresh();

	QTimer timer;
	int shown = -1;
};
