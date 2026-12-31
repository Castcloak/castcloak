#include "BroadcastGuardNotifier.hpp"

#include <OBSApp.hpp>

#include <obs-frontend-api.h>

#include <QMessageBox>
#include <QPushButton>

#include "moc_BroadcastGuardNotifier.cpp"

static QString RuleText(const QByteArray &rule)
{
	if (rule == "seed-phrase")
		return QTStr("BroadcastGuard.Rule.SeedPhrase");
	if (rule == "window-name")
		return QTStr("BroadcastGuard.Rule.Window");
	if (rule == "process-name")
		return QTStr("BroadcastGuard.Rule.Process");
	if (rule == "manual")
		return QTStr("BroadcastGuard.Rule.Manual");
	return QTStr("BroadcastGuard.Rule.Key");
}

/* The scene viewers would see. During a transition this is still the old one. */
static OBSSourceAutoRelease ProgramScene()
{
	OBSSourceAutoRelease output = obs_get_output_source(0);
	if (output && obs_source_get_type(output) == OBS_SOURCE_TYPE_TRANSITION)
		return obs_transition_get_source(output, OBS_TRANSITION_SOURCE_A);
	return output;
}

BroadcastGuardNotifier::BroadcastGuardNotifier(QWidget *window) : QObject(window), window(window)
{
	connect(&timer, &QTimer::timeout, this, &BroadcastGuardNotifier::poll);
	timer.start(50);
}

bool BroadcastGuardNotifier::startSwitch()
{
	const char *name = config_get_string(App()->GetUserConfig(), "BroadcastGuard", "Scene");
	if (!name || !*name)
		return false;
	OBSSourceAutoRelease scene = obs_get_source_by_name(name);
	if (!scene || !obs_source_is_scene(scene) || scene == ProgramScene())
		return false;
	target = scene.Get();
	blog(LOG_INFO, "[guard] switching to the safe scene");
	obs_frontend_set_current_scene(scene);
	return true;
}

void BroadcastGuardNotifier::showBox(const QString &text, const QString &button, bool resumes)
{
	if (box)
		box->close();
	box = new QMessageBox(QMessageBox::Warning, QTStr("BroadcastGuard.Title"), text, QMessageBox::NoButton, window);
	box->setAttribute(Qt::WA_DeleteOnClose);
	box->setWindowFlag(Qt::WindowStaysOnTopHint);
	box->setInformativeText(manual ? reason
				       : QTStr("BroadcastGuard.Reason").arg(reason) + "\n\n" +
						 QTStr("BroadcastGuard.Advice"));
	QPushButton *action = box->addButton(button, QMessageBox::AcceptRole);
	/* Not reachable by keyboard focus, so a stray Enter or Space cannot resume the broadcast. */
	action->setAutoDefault(false);
	action->setFocusPolicy(Qt::NoFocus);
	if (resumes)
		connect(action, &QPushButton::clicked, this, [] { obs_guard_acknowledge(); });
	box->setModal(false);
	box->show();
}

void BroadcastGuardNotifier::poll()
{
	char rule[128];
	const bool blocked = obs_guard_get_state(rule, sizeof(rule)) == OBS_GUARD_BLOCKED;

	switch (phase) {
	case Phase::Watching:
		if (!blocked)
			return;
		reason = RuleText(rule);
		/* The user hid the picture on purpose, so nothing may bring it back on its own. */
		manual = strcmp(rule, "manual") == 0;
		phase = !manual && startSwitch() ? Phase::Switching : Phase::Blocked;
		if (phase == Phase::Blocked)
			showBox(QTStr(manual ? "BroadcastGuard.ManualText" : "BroadcastGuard.Text"), QTStr("BroadcastGuard.Resume"), true);
		return;

	case Phase::Switching:
		if (ProgramScene() != target)
			return; /* the shield stays up until the old scene is completely gone */
		showBox(QTStr("BroadcastGuard.Switched").arg(QString::fromUtf8(obs_source_get_name(target))),
			QTStr("BroadcastGuard.OK"), false);
		target = nullptr;
		phase = Phase::Watching;
		obs_guard_acknowledge();
		return;

	case Phase::Blocked:
		if (!blocked) {
			phase = Phase::Watching;
			if (box)
				box->close();
		} else if (!box) {
			showBox(QTStr(manual ? "BroadcastGuard.ManualText" : "BroadcastGuard.Text"), QTStr("BroadcastGuard.Resume"), true);
		}
		return;
	}
}
