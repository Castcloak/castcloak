#include "BroadcastGuardBadge.hpp"

#include <OBSApp.hpp>

#include <QCoreApplication>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QStyle>

#include "moc_BroadcastGuardBadge.cpp"

BroadcastGuardBadge::BroadcastGuardBadge(QWidget *parent)
	: QWidget(parent),
	  hide(new QPushButton(QTStr("BroadcastGuard.HideNow"), this)),
	  badge(new QLabel(this))
{
	auto layout = new QHBoxLayout(this);
	layout->setContentsMargins(0, 4, 8, 4);
	layout->setSpacing(8);
	layout->addWidget(hide);
	layout->addWidget(badge);
	hide->setObjectName("guardHide");
	hide->setToolTip(QTStr("BroadcastGuard.HideNow.Tip"));
	hide->setFocusPolicy(Qt::NoFocus);
	/* Keeps the window from shifting when the button appears. */
	QSizePolicy policy = hide->sizePolicy();
	policy.setRetainSizeWhenHidden(true);
	hide->setSizePolicy(policy);
	connect(hide, &QPushButton::clicked, this, [] { obs_guard_block(); });
	badge->setObjectName("guardBadge");
	badge->setToolTip(QTStr("BroadcastGuard.Status.Tip"));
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
	badge->setText(QTStr(text));
	badge->setProperty("class", style);
	badge->style()->unpolish(badge);
	badge->style()->polish(badge);
	this->hide->setVisible(state == OBS_GUARD_CLEAR || state == OBS_GUARD_WAITING);
	adjustSize();
	/* The menu bar only places its corner widget again when told to. */
	if (parentWidget())
		QCoreApplication::postEvent(parentWidget(), new QEvent(QEvent::LayoutRequest));
}
