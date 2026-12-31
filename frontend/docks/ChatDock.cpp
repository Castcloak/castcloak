#include "ChatDock.hpp"

#include <OBSApp.hpp>
#include <utility/ChatFilter.hpp>
#include <utility/platform.hpp>

#include <qt-wrappers.hpp>

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollBar>
#include <QTextBrowser>
#include <QTextDocument>
#include <QVBoxLayout>

#include <filesystem>
#include <fstream>

#include "moc_ChatDock.cpp"

namespace {
struct Platform {
	const char *id;
	const char *name;
	const char *color;
	const char *page; /* its own chat page, for when reading the chat does not work */
};

const Platform platforms[] = {
	{"twitch", "Twitch", "#A970FF", "https://www.twitch.tv/popout/%1/chat"},
	{"kick", "Kick", "#53FC18", "https://kick.com/popout/%1/chat"},
	{"chzzk", "CHZZK", "#00FFA3", "https://chzzk.naver.com/live/%1/chat"},
};

const Platform &FindPlatform(const QString &id)
{
	for (const Platform &platform : platforms)
		if (id == platform.id)
			return platform;
	return platforms[0];
}

/* Names in very dark colours cannot be read on this background. */
QString Readable(const QString &color)
{
	QColor value(color);
	if (!value.isValid())
		return "#B9C9C9";
	if (value.lightnessF() < 0.6)
		value.setHslF(value.hslHueF() < 0 ? 0 : value.hslHueF(), value.hslSaturationF(), 0.65f);
	return value.name();
}
} // namespace

ChatDock::ChatDock(QWidget *parent) : QFrame(parent), hub(new ChatHub(this))
{
	setObjectName("chatFrame");
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(8, 8, 8, 8);
	layout->setSpacing(6);

	view = new QTextBrowser(this);
	view->setObjectName("chatView");
	view->setOpenLinks(false); /* links from strangers are text here, never one click away */
	view->document()->setMaximumBlockCount(500);
	view->setPlaceholderText(QTStr("Chat.Empty"));
	layout->addWidget(view, 1);

	status = new QLabel(this);
	status->setObjectName("simulcastEmpty");
	status->setWordWrap(true);
	status->setTextFormat(Qt::RichText);
	connect(status, &QLabel::linkActivated, this, [this](const QString &id) {
		for (const ChatHub::Channel &channel : hub->channels()) {
			const Platform &platform = FindPlatform(channel.platform);
			if (channel.id == id)
				return emit openPage(QString(platform.name) + " Chat", QString(platform.page).arg(channel.name));
		}
	});
	layout->addWidget(status);

	hideScams = new QCheckBox(QTStr("Chat.HideScams"), this);
	hideScams->setChecked(true);
	layout->addWidget(hideScams);

	manage = new QPushButton(QTStr("Chat.Channels"), this);
	auto menu = new QMenu(manage);
	manage->setMenu(menu);
	connect(menu, &QMenu::aboutToShow, this, [this, menu] {
		menu->clear();
		menu->addAction(QTStr("Chat.Add"), this, &ChatDock::add);
		if (!hub->channels().empty())
			menu->addSeparator();
		for (const ChatHub::Channel &channel : hub->channels())
			menu->addAction(QTStr("Chat.Remove").arg(FindPlatform(channel.platform).name, channel.name), this,
					[this, id = channel.id] { hub->remove(id); });
	});
	layout->addWidget(manage);

	std::string path;
	if (GetDataFilePath("bip39-english.txt", path)) {
		std::ifstream file(std::filesystem::u8path(path));
		for (std::string word; file >> word;)
			seedWords.insert(word);
	}
	connect(hub, &ChatHub::message, this, [this](const ChatMessage &message) {
		append(message);
		forward(message);
	});
	connect(hub, &ChatHub::changed, this, &ChatDock::refresh);
	refresh();
}

void ChatDock::append(const ChatMessage &message)
{
	const Platform &platform = FindPlatform(message.platform);
	QString body = message.text.toHtmlEscaped();
	if (message.scam) {
		scams++;
		refresh();
		body = hideScams->isChecked()
			       ? QString("<span style='color:#8FA3A4'>%1</span>").arg(QTStr("Chat.ScamHidden"))
			       : QString("<span style='color:#FF8A80'>%1</span> <s>%2</s>").arg(QTStr("Chat.Scam"), body);
	}
	QScrollBar *bar = view->verticalScrollBar();
	const bool following = bar->value() >= bar->maximum() - 4;
	const int position = bar->value();
	view->append(QString("<span style='color:%1'>&#9679;</span> <b style='color:%2'>%3%4</b>&nbsp; %5")
			     .arg(platform.color, Readable(message.color), message.moderator ? "&#9733; " : "",
				  message.author.toHtmlEscaped(), body));
	bar->setValue(following ? bar->maximum() : position);
}

/* Hands the message to every chat overlay on stream. Anything a viewer could use to raise the shield stays out. */
void ChatDock::forward(const ChatMessage &message)
{
	if (message.scam)
		return;
	/* Several viewers could spell out a phrase together, so the lines on screen are judged as one text. */
	while (onScreen.size() >= 14)
		onScreen.removeFirst();
	onScreen << message.author + " " + message.text;
	if (ChatFilter::LooksLikeSecret(onScreen.join(" ").toStdString(), seedWords)) {
		onScreen.removeLast();
		return;
	}
	const QByteArray payload = QJsonDocument(QJsonObject{{"platform", FindPlatform(message.platform).name},
							     {"platformColor", FindPlatform(message.platform).color},
							     {"author", message.author},
							     {"color", Readable(message.color)},
							     {"text", message.text}})
					   .toJson(QJsonDocument::Compact);
	obs_enum_sources(
		[](void *data, obs_source_t *source) {
			if (strcmp(obs_source_get_unversioned_id(source), "browser_source") != 0)
				return true;
			OBSDataAutoRelease settings = obs_source_get_settings(source);
			if (!strstr(obs_data_get_string(settings, "url"), "/overlays/chat.html"))
				return true;
			calldata_t params = {};
			calldata_set_string(&params, "eventName", "castcloakChat");
			calldata_set_string(&params, "jsonString", static_cast<const QByteArray *>(data)->constData());
			proc_handler_call(obs_source_get_proc_handler(source), "javascript_event", &params);
			calldata_free(&params);
			return true;
		},
		const_cast<QByteArray *>(&payload));
}

void ChatDock::refresh()
{
	QStringList parts;
	for (const ChatHub::Channel &channel : hub->channels()) {
		const char *text = "Chat.State.Retrying";
		if (hub->state(channel.id) == ChatHub::State::Live)
			text = "Chat.State.Live";
		else if (hub->state(channel.id) == ChatHub::State::Connecting)
			text = "Chat.State.Connecting";
		QString part = QString("%1: %2").arg(FindPlatform(channel.platform).name, QTStr(text));
		if (hub->state(channel.id) == ChatHub::State::Retrying)
			part += QString(" <a style='color:#6FD6CA' href='%1'>%2</a>").arg(channel.id, QTStr("Chat.OpenPage"));
		parts << part;
	}
	if (scams)
		parts << QTStr("Chat.ScamCount").arg(scams);
	status->setText(parts.join("  ·  "));
	status->setVisible(!parts.isEmpty());
}

void ChatDock::add()
{
	QDialog dialog(window());
	dialog.setWindowTitle(QTStr("Chat.Add"));
	dialog.setMinimumWidth(440);
	auto layout = new QVBoxLayout(&dialog);
	auto form = new QFormLayout;
	auto platform = new QComboBox(&dialog);
	for (const Platform &entry : platforms)
		platform->addItem(entry.name, entry.id);
	platform->addItem("YouTube", "youtube");
	platform->addItem("SOOP", "soop");
	auto channel = new QLineEdit(&dialog);
	form->addRow(QTStr("Chat.Platform"), platform);
	form->addRow(QTStr("Chat.Channel"), channel);
	layout->addLayout(form);
	auto hint = new QLabel(&dialog);
	hint->setObjectName("simulcastHint");
	hint->setWordWrap(true);
	layout->addWidget(hint);
	auto explain = [&] {
		const QString id = platform->currentData().toString();
		hint->setText(QTStr(id == "youtube" ? "Chat.Hint.YouTube"
				    : id == "soop"  ? "Chat.Hint.SOOP"
				    : id == "chzzk" ? "Chat.Hint.CHZZK"
						    : "Chat.Hint.Name"));
	};
	explain();
	connect(platform, &QComboBox::currentIndexChanged, &dialog, explain);

	auto buttons = new QDialogButtonBox(&dialog);
	QPushButton *accept = buttons->addButton(QTStr("Chat.Connect"), QDialogButtonBox::AcceptRole);
	setClasses(accept, "button-primary");
	buttons->addButton(QTStr("Cancel"), QDialogButtonBox::RejectRole);
	layout->addWidget(buttons);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		const QString id = platform->currentData().toString(), text = channel->text().trimmed();
		if (id == "youtube" || id == "soop") {
			static const QRegularExpression video(R"((?:v=|youtu\.be/|/live/|/video/|^)([A-Za-z0-9_-]{11})(?:[?&/]|$))");
			static const QRegularExpression bj(R"((?:play\.sooplive\.\w+(?:\.\w+)?/|^)([a-z0-9]{2,20})(?:/(\d+))?)");
			const auto match = (id == "youtube" ? video : bj).match(text);
			if (match.hasMatch()) {
				if (id == "youtube")
					emit openPage("YouTube Chat", "https://www.youtube.com/live_chat?is_popout=1&v=" +
									      match.captured(1));
				else
					emit openPage("SOOP Chat", "https://play.sooplive.co.kr/" + match.captured(1) +
									   (match.captured(2).isEmpty()
										    ? QString()
										    : "/" + match.captured(2)) +
									   "?vtype=chat");
				return dialog.accept();
			}
		} else if (hub->add(id, text)) {
			return dialog.accept();
		}
		setClasses(hint, "simulcast-failed");
		hint->setText(QTStr("Chat.Invalid"));
	});
	dialog.exec();
}
