#include "OBSBasic.hpp"

#include <qt-wrappers.hpp>

#include <qrcodegen.hpp>

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QFormLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QStorageInfo>
#include <QUrl>
#include <QUrlQuery>
#include <QVBoxLayout>

#include <functional>

/* The Crypto menu: overlays for the stream, highlight notes, and a check before going live. */

namespace {
struct Overlay {
	const char *file; /* in data/overlays */
	const char *name; /* locale key, also the source name */
	int width, height;
	Qt::Alignment place;
	int margin;
};

const Overlay ticker{"ticker.html", "Crypto.Ticker", 1920, 64, Qt::AlignHCenter | Qt::AlignBottom, 0};
const Overlay notice{"notice.html", "Crypto.Notice", 900, 60, Qt::AlignLeft | Qt::AlignTop, 24};
const Overlay donate{"donate.html", "Crypto.Donate", 360, 480, Qt::AlignLeft | Qt::AlignVCenter, 24};
const Overlay chat{"chat.html", "Crypto.ChatOverlay", 460, 700, Qt::AlignRight | Qt::AlignTop, 32};

/* The browser source serves local files under this address, which also lets them take parameters. */
QString OverlayUrl(const Overlay &overlay, const QUrlQuery &query)
{
	std::string path;
	if (!GetDataFilePath((std::string("overlays/") + overlay.file).c_str(), path))
		return {};
	const QString full = QFileInfo(QString::fromStdString(path)).absoluteFilePath();
	QString url = "http://absolute/" + QString::fromUtf8(QUrl::toPercentEncoding(full, "/:"));
	if (!query.isEmpty())
		url += "?" + query.toString(QUrl::FullyEncoded);
	return url;
}

QUrlQuery Query(std::initializer_list<std::pair<QString, QString>> values)
{
	QUrlQuery query;
	for (const auto &[key, value] : values)
		/* QUrlQuery leaves '+' alone, which the page would read as a space */
		query.addQueryItem(key, QString::fromUtf8(QUrl::toPercentEncoding(value)));
	return query;
}

/* The source of this overlay in the current scene, so a second visit to the menu changes it. */
OBSSceneItem FindOverlay(const Overlay &overlay)
{
	struct Search {
		std::string marker;
		OBSSceneItem found;
	} search{std::string("/overlays/") + overlay.file, {}};
	OBSSourceAutoRelease current = obs_frontend_get_current_scene();
	obs_scene_enum_items(
		obs_scene_from_source(current),
		[](obs_scene_t *, obs_sceneitem_t *item, void *data) {
			auto search = static_cast<Search *>(data);
			OBSDataAutoRelease settings = obs_source_get_settings(obs_sceneitem_get_source(item));
			if (!strstr(obs_data_get_string(settings, "url"), search->marker.c_str()))
				return true;
			search->found = item;
			return false;
		},
		&search);
	return search.found;
}

/* What the overlay in the scene was given last time. */
QString Given(const Overlay &overlay, const char *key, const QString &fallback)
{
	OBSSceneItem item = FindOverlay(overlay);
	if (!item)
		return fallback;
	OBSDataAutoRelease settings = obs_source_get_settings(obs_sceneitem_get_source(item));
	const QUrlQuery query(QUrl(QString::fromUtf8(obs_data_get_string(settings, "url"))));
	return query.hasQueryItem(key) ? query.queryItemValue(key, QUrl::FullyDecoded) : fallback;
}

void PutOverlay(QWidget *parent, const Overlay &overlay, const QUrlQuery &query = {})
{
	const QString url = OverlayUrl(overlay, query);
	if (url.isEmpty() || !obs_source_get_display_name("browser_source")) {
		OBSMessageBox::warning(parent, QTStr("Crypto.Menu"), QTStr("Crypto.NoBrowser"));
		return;
	}
	OBSDataAutoRelease settings = obs_data_create();
	obs_data_set_string(settings, "url", QT_TO_UTF8(url));
	if (OBSSceneItem existing = FindOverlay(overlay)) {
		obs_source_update(obs_sceneitem_get_source(existing), settings);
		return;
	}

	obs_video_info ovi;
	OBSSourceAutoRelease current = obs_frontend_get_current_scene();
	obs_scene_t *scene = obs_scene_from_source(current);
	if (!scene || !obs_get_video_info(&ovi))
		return;
	obs_data_set_int(settings, "width", overlay.width);
	obs_data_set_int(settings, "height", overlay.height);
	obs_data_set_string(settings, "css", "");
	std::string name = Str(overlay.name);
	for (int i = 2; OBSSourceAutoRelease(obs_get_source_by_name(name.c_str())); i++)
		name = std::string(Str(overlay.name)) + " " + std::to_string(i);
	OBSSourceAutoRelease source = obs_source_create("browser_source", name.c_str(), settings, nullptr);
	obs_sceneitem_t *item = source ? obs_scene_add(scene, source) : nullptr;
	if (!item)
		return;

	/* Sizes are for a 1080p canvas. */
	const float scale = ovi.base_width / 1920.0f;
	const float w = overlay.width * scale, h = overlay.height * scale, margin = overlay.margin * scale;
	vec2 size, position;
	vec2_set(&size, scale, scale);
	position.x = overlay.place & Qt::AlignRight     ? ovi.base_width - w - margin
		     : overlay.place & Qt::AlignHCenter ? (ovi.base_width - w) / 2
							: margin;
	position.y = overlay.place & Qt::AlignBottom    ? ovi.base_height - h - margin
		     : overlay.place & Qt::AlignVCenter ? (ovi.base_height - h) / 2
							: margin;
	obs_sceneitem_set_scale(item, &size);
	obs_sceneitem_set_pos(item, &position);
}

/* Asks for a few values. `check` returns the locale key of what is wrong, or nullptr. */
bool Ask(QWidget *parent, const char *title, const char *hint, std::initializer_list<std::pair<const char *, QWidget *>> rows,
	 const std::function<const char *()> &check)
{
	QDialog dialog(parent);
	dialog.setWindowTitle(QTStr(title));
	dialog.setMinimumWidth(480);
	auto layout = new QVBoxLayout(&dialog);
	auto form = new QFormLayout;
	for (const auto &[label, widget] : rows)
		form->addRow(QTStr(label), widget);
	layout->addLayout(form);
	auto text = new QLabel(QTStr(hint), &dialog);
	text->setObjectName("simulcastHint");
	text->setWordWrap(true);
	layout->addWidget(text);
	auto buttons = new QDialogButtonBox(&dialog);
	QPushButton *accept = buttons->addButton(QTStr("Crypto.Show"), QDialogButtonBox::AcceptRole);
	setClasses(accept, "button-primary");
	buttons->addButton(QTStr("Cancel"), QDialogButtonBox::RejectRole);
	layout->addWidget(buttons);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
		if (const char *problem = check()) {
			text->setObjectName({}); /* its color would win over that of the class */
			setClasses(text, "simulcast-failed");
			text->setText(QTStr(problem));
		} else {
			dialog.accept();
		}
	});
	const bool accepted = dialog.exec() == QDialog::Accepted;
	for (const auto &[label, widget] : rows)
		widget->setParent(nullptr); /* belongs to the caller; the dialog would delete it */
	return accepted;
}

bool LooksPrivate(const QString &text)
{
	static const QRegularExpression key(R"(^((0x)?[0-9a-fA-F]{64}|[5KL][1-9A-HJ-NP-Za-km-z]{50,51}|[xyz]prv\w+)$)");
	/* a Solana secret key is 87 or 88 characters, an address at most 44 */
	static const QRegularExpression solana(R"(^[1-9A-HJ-NP-Za-km-z]{85,90}$)");
	return key.match(text).hasMatch() || solana.match(text).hasMatch() ||
	       text.split(QRegularExpression("\\s+"), Qt::SkipEmptyParts).size() >= 3;
}

QString Clock(qint64 ms)
{
	const qint64 seconds = ms / 1000;
	return QString("%1:%2:%3")
		.arg(seconds / 3600, 2, 10, QChar('0'))
		.arg(seconds / 60 % 60, 2, 10, QChar('0'))
		.arg(seconds % 60, 2, 10, QChar('0'));
}
} // namespace

void OBSBasic::SetupCryptoMenu()
{
	/* Queued: a dialog must not run inside the call of a screen reader that chose the menu item. */
	auto menu = new QMenu(QTStr("Crypto.Menu"), this);
	ui->menubar->insertMenu(ui->menuTools->menuAction(), menu);
	menu->addAction(QTStr("Crypto.Check"), this, &OBSBasic::ShowStreamCheck, Qt::QueuedConnection);
	menu->addAction(QTStr("Crypto.Highlight"), this, &OBSBasic::MarkHighlight);
	menu->addSeparator();
	menu->addAction(QTStr("Crypto.Ticker") + "...", this, [this] {
		QLineEdit coins(Given(ticker, "coins", "BTC,ETH,SOL,XRP"));
		QComboBox market;
		market.addItem("Binance (USDT)", "binance");
		market.addItem("Upbit (KRW)", "upbit");
		market.setCurrentIndex(std::max(0, market.findData(Given(ticker, "market", "binance"))));
		static const QRegularExpression valid("^\\s*[A-Za-z0-9]{2,10}(\\s*,\\s*[A-Za-z0-9]{2,10}){0,7}\\s*$");
		if (Ask(this, "Crypto.Ticker", "Crypto.Ticker.Hint",
			{{"Crypto.Ticker.Coins", &coins}, {"Crypto.Ticker.Market", &market}},
			[&] { return valid.match(coins.text()).hasMatch() ? nullptr : "Crypto.Ticker.Invalid"; }))
			PutOverlay(this, ticker,
				   Query({{"coins", coins.text().remove(' ').toUpper()},
					  {"market", market.currentData().toString()}}));
	}, Qt::QueuedConnection);
	menu->addAction(QTStr("Crypto.Notice") + "...", this, [this] {
		QLineEdit text(Given(notice, "text", QTStr("Crypto.Notice.Default")));
		if (Ask(this, "Crypto.Notice", "Crypto.Notice.Hint", {{"Crypto.Notice.Text", &text}},
			[&] { return text.text().trimmed().isEmpty() ? "Crypto.Notice.Hint" : nullptr; }))
			PutOverlay(this, notice, Query({{"text", text.text().trimmed()}}));
	}, Qt::QueuedConnection);
	menu->addAction(QTStr("Crypto.Donate") + "...", this, [this] {
		QLineEdit title(Given(donate, "title", QTStr("Crypto.Donate.Default")));
		QLineEdit address(Given(donate, "address", ""));
		if (!Ask(this, "Crypto.Donate", "Crypto.Donate.Hint",
			 {{"Crypto.Donate.Title", &title}, {"Crypto.Donate.Address", &address}}, [&]() -> const char * {
				 const QString text = address.text().trimmed();
				 static const QRegularExpression valid("^[A-Za-z0-9:_.-]{20,110}$");
				 if (LooksPrivate(text)) {
					 address.clear();
					 return "Crypto.Donate.Private";
				 }
				 return valid.match(text).hasMatch() ? nullptr : "Crypto.Donate.Invalid";
			 }))
			return;
		const QString text = address.text().trimmed();
		const auto code = qrcodegen::QrCode::encodeText(QT_TO_UTF8(text), qrcodegen::QrCode::Ecc::MEDIUM);
		QString bits;
		for (int y = 0; y < code.getSize(); y++)
			for (int x = 0; x < code.getSize(); x++)
				bits += code.getModule(x, y) ? '1' : '0';
		PutOverlay(this, donate,
			   Query({{"title", title.text().trimmed()},
				  {"address", text},
				  {"size", QString::number(code.getSize())},
				  {"qr", bits}}));
		OBSMessageBox::information(this, QTStr("Crypto.Donate"),
					   QTStr("Crypto.Donate.Confirm").arg(text.left(6), text.right(6)));
	}, Qt::QueuedConnection);
	menu->addAction(QTStr("Crypto.ChatOverlay"), this, [this] { PutOverlay(this, chat); });

	auto start = [this](QElapsedTimer &timer) {
		timer.start();
		highlights = 0;
	};
	connect(this, &OBSBasic::StreamingStarted, this, [this, start] { start(streamClock); });
	connect(this, &OBSBasic::StreamingStopped, this, [this] { streamClock.invalidate(); });
	connect(this, &OBSBasic::RecordingStarted, this, [this, start] { start(recordClock); });
	connect(this, &OBSBasic::RecordingStopped, this, [this] { recordClock.invalidate(); });
}

void OBSBasic::MarkHighlight()
{
	if (!streamClock.isValid() && !recordClock.isValid()) {
		ui->statusbar->showMessage(QTStr("Crypto.Highlight.Idle"), 4000);
		return;
	}
	BPtr<char> folder = obs_frontend_get_current_record_output_path();
	QFile file(QString::fromUtf8(folder.Get()) +
		   QString("/Castcloak highlights %1.txt").arg(QDate::currentDate().toString("yyyy-MM-dd")));
	QString line;
	if (streamClock.isValid())
		line += "stream " + Clock(streamClock.elapsed()) + "  ";
	if (recordClock.isValid())
		line += "recording " + Clock(recordClock.elapsed()) + "  ";
	line += QString("(%1)  Highlight %2\n").arg(QTime::currentTime().toString("HH:mm:ss")).arg(++highlights);
	const bool written = file.open(QIODevice::Append | QIODevice::Text) && file.write(line.toUtf8()) > 0;
	ui->statusbar->showMessage(QTStr(written ? "Crypto.Highlight.Done" : "Crypto.Highlight.Failed").arg(file.fileName()),
				   5000);
	blog(LOG_INFO, "[highlight] %s", written ? "saved" : "could not be saved");
}

void OBSBasic::ShowStreamCheck()
{
	struct Item {
		bool good;
		QString text;
	};
	std::vector<Item> items;
	auto add = [&](bool good, const char *yes, const char *no) {
		items.push_back({good, QTStr(good ? yes : no)});
	};

	const char *key = obs_service_get_connect_info(service, OBS_SERVICE_CONNECT_INFO_STREAM_KEY);
	add(key && *key, "Crypto.Check.Key", "Crypto.Check.NoKey");

	const char *safe = config_get_string(App()->GetUserConfig(), "BroadcastGuard", "Scene");
	add(safe && *safe && OBSSourceAutoRelease(obs_get_source_by_name(safe)), "Crypto.Check.Safe", "Crypto.Check.NoSafe");

	OBSDataArrayAutoRelease bindings = obs_hotkey_save(hideNowHotkey);
	add(obs_data_array_count(bindings) > 0, "Crypto.Check.Hotkey", "Crypto.Check.NoHotkey");

	/* Input sources in use that are not muted; desktop sound does not count as a microphone. */
	bool microphone = false;
	obs_enum_sources(
		[](void *data, obs_source_t *source) {
			if (strcmp(obs_source_get_unversioned_id(source), "wasapi_input_capture") == 0 &&
			    obs_source_active(source) && !obs_source_muted(source))
				*static_cast<bool *>(data) = true;
			return true;
		},
		&microphone);
	add(microphone, "Crypto.Check.Mic", "Crypto.Check.NoMic");

	BPtr<char> folder = obs_frontend_get_current_record_output_path();
	const QStorageInfo disk(QString::fromUtf8(folder.Get()));
	add(disk.isValid() && disk.bytesAvailable() > 20LL << 30, "Crypto.Check.Disk", "Crypto.Check.NoDisk");

	QString html;
	int open = 0;
	for (const Item &item : items) {
		open += !item.good;
		html += QString("<p><span style='color:%1'>%2</span>&nbsp; %3</p>")
				.arg(item.good ? "#6FD6CA" : "#ECB248", item.good ? "&#10003;" : "&#9679;",
				     item.text.toHtmlEscaped());
	}
	QMessageBox box(this);
	box.setWindowTitle(QTStr("Crypto.Check"));
	box.setTextFormat(Qt::RichText);
	box.setText("<b>" + (open ? QTStr("Crypto.Check.Open").arg(open) : QTStr("Crypto.Check.Ready")) + "</b>" + html);
	box.exec();
}
