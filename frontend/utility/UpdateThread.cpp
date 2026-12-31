#include "UpdateThread.hpp"

#include <OBSApp.hpp>
#include <utility/crypto-helpers.hpp>

#include <util/curl/curl-helper.h>
#include <curl/curl.h>
#include <util/base.h>
#include <qt-wrappers.hpp>

#include <QCryptographicHash>
#include <QFile>
#include <QJsonDocument>
#include <QJsonObject>

#include <functional>
#include <memory>

#include "moc_UpdateThread.cpp"
#include "ui-config.h"

namespace {

/* The private half is not in this repository. An update without its signature is refused. */
constexpr char PublicKey[] = R"(-----BEGIN PUBLIC KEY-----
MIICIjANBgkqhkiG9w0BAQEFAAOCAg8AMIICCgKCAgEA+Rou/31Uv+9ruWBm+9vn
gri/6JTcqaagrJN9Awr6hD15AJz81H346/BZ7UDyFGI7mC5YK2Wui9OSraglqHVj
hYttcYuv+UsRGfA01d3WYlsiG3J4Q6Xv0SSuK6GJpKEHIlQ5vEw7Vt3iTDeGRqb8
wQMjfNVGvf1KpMbJWwIQGZPDzmE3vSAQ+76VzyiSbnjjIFtS9q/gEVJPBTQ0pnpg
a4NS/EL5L1r8IP627ESk95XIH+UYTwSGLC6mshGDHOWjd4u+ETxzZs2KuAHyk140
mbWEGjS5cbeOV8aSK61HSaM3+/Vt1kliYn4V29oI4dtLSnker+Ddx8EzLXPw3RFN
a17a9wh+iWnlj4yTUdeqZAJazN3Ff2esu3RGnolFrMDhpTx3cwHHmkPtS+ViOXPY
PgUktzcYlD7Th2jFvRNZ33OWv3XN/9AmIJ8JpCk4A25PZKD4SgA08oFTt1uhNphh
D9I3nAClA+npW71erUe1eQXOantvhFhOyWDzLh2ZU7dr8kvfP4OCgcShyj6s87IG
yUhHluvUR4iF1nklKNEZoqqrbg7j2n2XIoiAxnaauwsDrdWcK3kRQrCSBH4ZR5kA
K/4P1ZgnrjkktnS7w0i1mN3pzr6FOapE+xJuIIR82HJCzWNvlEyTPA+jcqwWNavj
Ba3ZO+1CKMvzO+DugSNU9gECAwEAAQ==
-----END PUBLIC KEY-----
)";
constexpr qint64 MaxListSize = 256 * 1024;

using Sink = std::function<bool(const char *, size_t)>;

size_t WriteToSink(char *data, size_t size, size_t count, void *param)
{
	return (*static_cast<Sink *>(param))(data, size * count) ? size * count : 0;
}

int StopWhenAsked(void *param, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
	return static_cast<QThread *>(param)->isInterruptionRequested();
}

/* Sends no more than the address and the app version. Returns an error text or an empty one. */
QString Fetch(QThread *thread, const QByteArray &url, Sink sink)
{
	std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
	char error[CURL_ERROR_SIZE] = "";
	curl_easy_setopt(curl.get(), CURLOPT_URL, url.constData());
	curl_easy_setopt(curl.get(), CURLOPT_PROTOCOLS_STR, "https,http");
	curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, "Castcloak/" CASTCLOAK_VERSION);
	curl_easy_setopt(curl.get(), CURLOPT_FOLLOWLOCATION, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
	curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_LIMIT, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_LOW_SPEED_TIME, 30L);
	curl_easy_setopt(curl.get(), CURLOPT_ERRORBUFFER, error);
	curl_easy_setopt(curl.get(), CURLOPT_WRITEFUNCTION, WriteToSink);
	curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &sink);
	curl_easy_setopt(curl.get(), CURLOPT_NOPROGRESS, 0L);
	curl_easy_setopt(curl.get(), CURLOPT_XFERINFOFUNCTION, StopWhenAsked);
	curl_easy_setopt(curl.get(), CURLOPT_XFERINFODATA, thread);
	curl_obs_set_revoke_setting(curl.get());

	const CURLcode code = curl_easy_perform(curl.get());
	if (code == CURLE_OK) {
		return {};
	}
	return QString::fromUtf8(*error ? error : curl_easy_strerror(code));
}

} // namespace

void UpdateCheckThread::run()
{
	const QByteArray address = qEnvironmentVariable("CASTCLOAK_UPDATE_URL", CASTCLOAK_UPDATE_URL).toUtf8();
	QByteArray body;
	const QString error = Fetch(this, address, [&body](const char *data, size_t size) {
		body.append(data, (qsizetype)size);
		return body.size() <= MaxListSize;
	});
	if (!error.isEmpty()) {
		blog(LOG_WARNING, "Update check failed: %s", QT_TO_UTF8(error));
		emit Result({}, error);
		return;
	}

	const QJsonObject envelope = QJsonDocument::fromJson(body).object();
	const QByteArray payload = QByteArray::fromBase64(envelope["payload"].toString().toLatin1());
	const QByteArray signature = QByteArray::fromBase64(envelope["signature"].toString().toLatin1());
	if (payload.isEmpty() || signature.isEmpty() ||
	    !VerifySignature((const uint8_t *)PublicKey, sizeof(PublicKey) - 1, (const uint8_t *)payload.constData(),
			     payload.size(), (const uint8_t *)signature.constData(), signature.size())) {
		blog(LOG_WARNING, "Update list refused: its signature is not valid");
		emit Result({}, QTStr("Update.BadSignature"));
		return;
	}

	const QJsonObject list = QJsonDocument::fromJson(payload).object();
	UpdateInfo info;
	info.build = list["build"].toInt();
	if (info.build <= CASTCLOAK_BUILD) {
		blog(LOG_INFO, "Update check: this is the newest version");
		emit Result({}, {});
		return;
	}
	info.version = list["version"].toString();
	info.url = list["url"].toString();
	info.sha256 = list["sha256"].toString().toLower();
	info.size = list["size"].toInteger();
	const QJsonObject notes = list["notes"].toObject();
	info.notes = notes[App()->GetLocale()].toString(notes["en-US"].toString());
	blog(LOG_INFO, "Update check: %s is available", QT_TO_UTF8(info.version));
	emit Result(info, {});
}

UpdateDownloadThread::UpdateDownloadThread(const UpdateInfo &info, const QString &path, QObject *parent)
	: QThread(parent),
	  info(info),
	  path(path)
{
}

void UpdateDownloadThread::run()
{
	QFile file(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
		emit Result(file.errorString());
		return;
	}

	QCryptographicHash hash(QCryptographicHash::Sha256);
	int percent = -1;
	QString error = Fetch(this, info.url.toUtf8(), [&](const char *data, size_t size) {
		hash.addData(QByteArrayView(data, (qsizetype)size));
		if (file.write(data, (qint64)size) != (qint64)size || file.pos() > info.size) {
			return false;
		}
		if (const int now = int(file.pos() * 100 / info.size); now != percent) {
			emit Progress(percent = now);
		}
		return true;
	});
	file.close();
	const bool matches = file.error() == QFile::NoError && file.size() == info.size &&
			     hash.result().toHex() == info.sha256.toLatin1();
	if (error.isEmpty() && !matches) {
		error = QTStr("Update.BadFile");
	}
	if (!error.isEmpty()) {
		blog(LOG_WARNING, "Update download refused: %s", QT_TO_UTF8(error));
		file.remove();
	}
	emit Result(error);
}
