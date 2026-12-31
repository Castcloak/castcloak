#pragma once

#include <QString>
#include <QThread>

struct UpdateInfo {
	int build = 0;
	QString version;
	QString url;
	QString sha256;
	qint64 size = 0;
	QString notes;
};

/* Reads the signed update list. Nothing in it is used before the signature is checked. */
class UpdateCheckThread : public QThread {
	Q_OBJECT

	void run() override;

public:
	using QThread::QThread;

signals:
	/* error is empty when the list was read. info.build is 0 when there is nothing newer. */
	void Result(const UpdateInfo &info, const QString &error);
};

/* Downloads the installer and keeps it only when size and SHA-256 match the signed list. */
class UpdateDownloadThread : public QThread {
	Q_OBJECT

	UpdateInfo info;
	QString path;

	void run() override;

public:
	UpdateDownloadThread(const UpdateInfo &info, const QString &path, QObject *parent = nullptr);

signals:
	void Progress(int percent);
	void Result(const QString &error);
};
