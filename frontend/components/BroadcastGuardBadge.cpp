#include "BroadcastGuardBadge.hpp"

#include <OBSApp.hpp>

#include <QStyle>

#include "moc_BroadcastGuardBadge.cpp"

BroadcastGuardBadge::BroadcastGuardBadge(QWidget *parent) : QLabel(parent)
{
	setObjectName("guardBadge");
	setToolTip(QTStr("BroadcastGuard.Status.Tip"));
	connect(&timer, &QTimer::timeout, this, &BroadcastGuardBadge::refresh);
	timer.start(100);
	refresh();
}

void BroadcastGuardBadge::refresh()
{
	const obs_guard_state state = obs_guard_get_state(nullptr, 0);
	if (state == shown)
		return;
	shown = state;

	const char *text = "BroadcastGuard.Status.Idle";
	const char *style = "guard-idle";
	switch (state) {
	case OBS_GUARD_IDLE:
		break;
	case OBS_GUARD_CLEAR:
		text = "BroadcastGuard.Status.Clear";
		style = "guard-clear";
		break;
	case OBS_GUARD_WAITING:
		text = "BroadcastGuard.Status.Waiting";
		style = "guard-waiting";
		break;
	case OBS_GUARD_BLOCKED:
		text = "BroadcastGuard.Status.Blocked";
		style = "guard-blocked";
		break;
	}
	setText(QTStr(text));
	setProperty("class", style);
	this->style()->unpolish(this);
	this->style()->polish(this);
	adjustSize();
}
