#include "SimulcastDock.hpp"

#include <OBSApp.hpp>

#include <qt-wrappers.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QStyle>
#include <QUrl>

#include "moc_SimulcastDock.cpp"

namespace {
struct Platform {
	const char *id;
	const char *name; /* nullptr: locale text */
	const char *server;
	const char *keyPage;
};

/* Servers and key pages as listed in plugins/rtmp-services/data/services.json. Kick and TikTok give
 * every channel its own server address, so there is nothing to fill in. */
const Platform platforms[] = {
	{"youtube", "YouTube", "rtmps://a.rtmps.youtube.com:443/live2", "https://www.youtube.com/live_dashboard"},
	{"twitch", "Twitch", "rtmp://live.twitch.tv/app", "https://dashboard.twitch.tv/settings/stream"},
	{"chzzk", "CHZZK", "rtmp://global-rtmp.lip2.navercorp.com:8080/relay", "https://studio.chzzk.naver.com/setting"},
	{"soop", "SOOP", "rtmp://stream.soop.live/app/", nullptr},
	{"tiktok", "TikTok", "", "https://livecenter.tiktok.com/producer"},
	{"kick", "Kick", "", "https://dashboard.kick.com/channel/stream"},
	{"custom", nullptr, "", nullptr},
};

const Platform &FindPlatform(const QString &id)
{
	for (const Platform &platform : platforms)
		if (id == platform.id)
			return platform;
	return platforms[std::size(platforms) - 1];
}

void SetClass(QWidget *widget, const char *name)
{
	if (widget->property("class").toString() == name)
		return;
	widget->setProperty("class", name);
	widget->style()->unpolish(widget);
	widget->style()->polish(widget);
}

bool SameAsMainStream(const QString &key)
{
	obs_service_t *service = obs_frontend_get_streaming_service();
	const char *mainKey = service ? obs_service_get_connect_info(service, OBS_SERVICE_CONNECT_INFO_STREAM_KEY)
				      : nullptr;
	return mainKey && *mainKey && key == QString::fromUtf8(mainKey);
}

/* Bitrate the main stream is set to, 0 when unknown. */
int ConfiguredKbps()
{
	config_t *config = obs_frontend_get_profile_config();
	const char *mode = config_get_string(config, "Output", "Mode");
	if (!mode || strcmp(mode, "Advanced") != 0)
		return (int)(config_get_uint(config, "SimpleOutput", "VBitrate") +
			     config_get_uint(config, "SimpleOutput", "ABitrate"));
	BPtr<char> profile = obs_frontend_get_current_profile_path();
	OBSDataAutoRelease encoder =
		obs_data_create_from_json_file((std::string(profile) + "/streamEncoder.json").c_str());
	const int video = encoder ? (int)obs_data_get_int(encoder, "bitrate") : 0;
	return video ? video + (int)config_get_uint(config, "AdvOut", "Track1Bitrate") : 0;
}
} // namespace

SimulcastDock::SimulcastDock(VerticalCanvas *vertical, QWidget *parent)
	: QFrame(parent),
	  vertical(vertical),
	  simulcast(new Simulcast(vertical, this))
{
	setObjectName("simulcastFrame");
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	auto scroll = new QScrollArea(this);
	scroll->setObjectName("simulcastScroll");
	scroll->setWidgetResizable(true);
	scroll->setFrameShape(QFrame::NoFrame);
	scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	auto content = new QWidget(scroll);
	rows = new QVBoxLayout(content);
	rows->setContentsMargins(8, 8, 8, 0);
	rows->setSpacing(4);
	scroll->setWidget(content);
	layout->addWidget(scroll, 1);

	upload = new QLabel(this);
	upload->setObjectName("simulcastUpload");
	upload->setWordWrap(true);
	layout->addWidget(upload);

	auto add = new QPushButton(QTStr("Simulcast.Add"), this);
	add->setObjectName("simulcastAdd");
	connect(add, &QPushButton::clicked, this, [this] { edit({}); });
	layout->addWidget(add);

	connect(simulcast, &Simulcast::changed, this, &SimulcastDock::rebuild);
	connect(&timer, &QTimer::timeout, this, &SimulcastDock::refresh);
	timer.start(1000);
}

void SimulcastDock::rebuild()
{
	while (QLayoutItem *item = rows->takeAt(0)) {
		if (item->widget())
			item->widget()->deleteLater();
		delete item;
	}
	std::map<QString, Row> previous;
	previous.swap(shown);

	for (const Simulcast::Target &target : simulcast->targets()) {
		auto frame = new QFrame;
		frame->setObjectName("simulcastRow");
		auto line = new QHBoxLayout(frame);
		line->setContentsMargins(8, 6, 6, 6);
		line->setSpacing(8);

		auto toggle = new QCheckBox(frame);
		toggle->setChecked(target.enabled);
		toggle->setAccessibleName(QTStr("Simulcast.Use").arg(target.name));
		toggle->setToolTip(QTStr("Simulcast.Use").arg(target.name));
		/* queued: the change rebuilds the rows, which removes this checkbox */
		connect(toggle, &QCheckBox::toggled, this,
			[this, id = target.id](bool on) { simulcast->setEnabled(id, on); }, Qt::QueuedConnection);

		auto text = new QVBoxLayout;
		text->setSpacing(0);
		auto name = new QLabel(target.vertical ? target.name + "  9:16" : target.name, frame);
		name->setObjectName("simulcastName");
		name->setTextFormat(Qt::PlainText);
		Row row{new QLabel(frame), new QLabel(frame)};
		row.dot->setObjectName("simulcastDot");
		row.dot->setFixedSize(8, 8);
		row.detail->setTextFormat(Qt::PlainText);
		row.detail->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		row.bytes = previous.count(target.id) ? previous[target.id].bytes : 0;
		text->addWidget(name);
		text->addWidget(row.detail);

		auto settings = new QPushButton(frame);
		settings->setProperty("class", "icon-gear btn-tool");
		settings->setAccessibleName(QTStr("Simulcast.Edit").arg(target.name));
		settings->setToolTip(QTStr("Simulcast.Edit").arg(target.name));
		connect(settings, &QPushButton::clicked, this, [this, id = target.id] {
			for (const Simulcast::Target &candidate : simulcast->targets())
				if (candidate.id == id)
					return edit(candidate);
		});

		line->addWidget(toggle);
		line->addLayout(text, 1);
		line->addWidget(row.dot);
		line->addWidget(settings);
		rows->addWidget(frame);
		shown[target.id] = row;
	}
	if (simulcast->targets().empty()) {
		auto empty = new QLabel(QTStr("Simulcast.Empty"));
		empty->setObjectName("simulcastEmpty");
		empty->setWordWrap(true);
		rows->addWidget(empty);
	}
	rows->addStretch(1);
	refresh();
}

void SimulcastDock::refresh()
{
	int horizontal = 0, upright = 0;
	for (const Simulcast::Target &target : simulcast->targets()) {
		(target.vertical ? upright : horizontal) += target.enabled;
		auto it = shown.find(target.id);
		if (it == shown.end())
			continue;
		Row &row = it->second;
		const Simulcast::Status status = simulcast->status(target.id);
		QString text;
		const char *style = "simulcast-off";
		switch (status.state) {
		case Simulcast::State::Off:
			text = QTStr(target.enabled ? "Simulcast.State.Ready" : "Simulcast.State.Off");
			break;
		case Simulcast::State::Connecting:
			text = QTStr("Simulcast.State.Connecting");
			style = "simulcast-wait";
			break;
		case Simulcast::State::Live: {
			const uint64_t delta = status.bytes > row.bytes && row.bytes ? status.bytes - row.bytes : 0;
			text = QTStr("Simulcast.State.Live").arg(delta * 8 / 1000);
			if (status.droppedFrames)
				text += " · " + QTStr("Simulcast.Dropped").arg(status.droppedFrames);
			style = "simulcast-live";
			break;
		}
		case Simulcast::State::Reconnecting:
			text = QTStr("Simulcast.State.Reconnecting");
			style = "simulcast-wait";
			break;
		case Simulcast::State::Failed:
			text = status.error;
			style = "simulcast-failed";
			break;
		}
		if (sender() == &timer || !status.bytes)
			row.bytes = status.bytes;
		row.detail->setText(text);
		row.detail->setToolTip(text);
		SetClass(row.detail, style);
		SetClass(row.dot, style);
	}
	const int main = horizontal + upright ? ConfiguredKbps() : 0;
	const int kbps = main ? main * (horizontal + 1) + (vertical->settings().bitrate + 160) * upright : 0;
	upload->setVisible(kbps > 0);
	if (kbps > 0)
		upload->setText(QTStr("Simulcast.Upload").arg(kbps / 1000.0, 0, 'f', 1));
}

void SimulcastDock::edit(Simulcast::Target target)
{
	const bool existing = !target.id.isEmpty();
	QDialog dialog(window());
	dialog.setWindowTitle(QTStr(existing ? "Simulcast.Dialog.Edit" : "Simulcast.Dialog.Add"));
	dialog.setMinimumWidth(480);
	auto layout = new QVBoxLayout(&dialog);
	auto form = new QFormLayout;
	form->setLabelAlignment(Qt::AlignRight | Qt::AlignVCenter);

	auto platform = new QComboBox(&dialog);
	for (const Platform &entry : platforms)
		platform->addItem(entry.name ? QString::fromUtf8(entry.name) : QTStr("Simulcast.Custom"), entry.id);
	auto picture = new QComboBox(&dialog);
	picture->addItem(QTStr("Simulcast.Dialog.Horizontal"));
	picture->addItem(QTStr("Simulcast.Dialog.Vertical"));
	picture->setCurrentIndex(target.vertical);
	auto name = new QLineEdit(target.name, &dialog);
	auto server = new QLineEdit(target.server, &dialog);
	auto key = new QLineEdit(target.key, &dialog);
	key->setEchoMode(QLineEdit::Password);
	auto keyPage = new QPushButton(QTStr("Simulcast.Dialog.GetKey"), &dialog);
	auto keyLine = new QHBoxLayout;
	keyLine->addWidget(key, 1);
	keyLine->addWidget(keyPage);
	form->addRow(QTStr("Simulcast.Dialog.Platform"), platform);
	form->addRow(QTStr("Simulcast.Dialog.Picture"), picture);
	form->addRow(QTStr("Simulcast.Dialog.Name"), name);
	form->addRow(QTStr("Simulcast.Dialog.Server"), server);
	form->addRow(QTStr("Simulcast.Dialog.Key"), keyLine);
	layout->addLayout(form);

	auto hint = new QLabel(QTStr("Simulcast.Dialog.Hint"), &dialog);
	hint->setObjectName("simulcastHint");
	hint->setWordWrap(true);
	layout->addWidget(hint);
	auto problem = new QLabel(&dialog);
	problem->setProperty("class", "simulcast-failed");
	problem->setWordWrap(true);
	problem->hide();
	layout->addWidget(problem);

	auto choose = [&](bool fill) {
		const Platform &entry = FindPlatform(platform->currentData().toString());
		if (fill) {
			name->setText(entry.name ? QString::fromUtf8(entry.name) : QString());
			server->setText(entry.server);
		}
		server->setPlaceholderText(QTStr(entry.id != std::string_view("custom") ? "Simulcast.Dialog.KickServer"
										: "Simulcast.Dialog.AnyServer"));
		keyPage->setVisible(entry.keyPage != nullptr);
	};
	platform->setCurrentIndex(existing ? platform->findData(target.platform) : 0);
	choose(!existing);
	connect(platform, &QComboBox::currentIndexChanged, &dialog, [&] { choose(true); });
	connect(keyPage, &QPushButton::clicked, &dialog, [&] {
		QDesktopServices::openUrl(QUrl(FindPlatform(platform->currentData().toString()).keyPage));
	});

	auto buttons = new QDialogButtonBox(&dialog);
	QPushButton *accept = buttons->addButton(QTStr("Simulcast.Dialog.Save"), QDialogButtonBox::AcceptRole);
	setClasses(accept, "button-primary");
	buttons->addButton(QTStr("Cancel"), QDialogButtonBox::RejectRole);
	if (existing) {
		QPushButton *remove = buttons->addButton(QTStr("Remove"), QDialogButtonBox::DestructiveRole);
		connect(remove, &QPushButton::clicked, &dialog, [&] {
			if (OBSMessageBox::question(&dialog, QTStr("Remove"),
						    QTStr("Simulcast.RemoveConfirm").arg(target.name)) !=
			    QMessageBox::Yes)
				return;
			simulcast->remove(target.id);
			dialog.reject();
		});
	}
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		const QString url = server->text().trimmed(), secret = key->text().trimmed();
		const QUrl parsed(url);
		const char *error = nullptr;
		if (name->text().trimmed().isEmpty())
			error = "Simulcast.Problem.Name";
		else if ((parsed.scheme() != "rtmp" && parsed.scheme() != "rtmps") || parsed.host().isEmpty())
			error = "Simulcast.Problem.Server";
		else if (secret.isEmpty())
			error = "Simulcast.Problem.Key";
		else if (SameAsMainStream(secret))
			error = "Simulcast.Problem.SameAsMain";
		if (error) {
			problem->setText(QTStr(error));
			problem->show();
			return;
		}
		target.platform = platform->currentData().toString();
		target.name = name->text().trimmed();
		target.server = url;
		target.key = secret;
		target.vertical = picture->currentIndex() == 1;
		simulcast->put(target);
		dialog.accept();
	});
	dialog.exec();
}
