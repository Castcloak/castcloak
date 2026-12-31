#pragma once

#include <obs-frontend-api.h>

#include <QObject>
#include <QString>

#include <memory>
#include <vector>

struct ChatMessage {
	QString channel; /* id of the ChatHub::Channel it came from */
	QString platform;
	QString author;
	QString color; /* "#rrggbb", or empty */
	QString text;
	bool moderator = false;
	bool scam = false;
};

/** Reads the public chat of several platforms. Read-only and without an account. */
class ChatHub : public QObject {
	Q_OBJECT

public:
	enum class State { Connecting, Live, Retrying };

	struct Channel {
		QString id;
		QString platform; /* "twitch", "kick" or "chzzk" */
		QString name;
	};

	explicit ChatHub(QObject *parent);
	~ChatHub();

	const std::vector<Channel> &channels() const { return list; }
	/** Takes a channel name, id or address. Returns false when it is not one. */
	bool add(const QString &platform, const QString &input);
	void remove(const QString &id);
	State state(const QString &id) const;

signals:
	void changed();
	void message(const ChatMessage &message);

private:
	struct Reader;

	static void frontendEvent(obs_frontend_event event, void *data);
	void load();
	void save() const;
	void open(const Channel &channel);

	std::vector<Channel> list;
	std::vector<std::unique_ptr<Reader>> readers;
	bool exiting = false;
};
