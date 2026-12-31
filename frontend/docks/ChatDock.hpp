#pragma once

#include <utility/ChatHub.hpp>

#include <QFrame>

#include <string>
#include <unordered_set>

class QCheckBox;
class QLabel;
class QPushButton;
class QTextBrowser;

/** The chats of all platforms in one list. Likely scams are folded away, and the rest can be shown on stream. */
class ChatDock : public QFrame {
	Q_OBJECT

public:
	explicit ChatDock(QWidget *parent = nullptr);

signals:
	/** For platforms that only offer their own chat page. */
	void openPage(const QString &title, const QString &url);

private:
	void append(const ChatMessage &message);
	void forward(const ChatMessage &message);
	void refresh();
	void add();

	ChatHub *hub;
	QTextBrowser *view;
	QLabel *status;
	QCheckBox *hideScams;
	QPushButton *manage;
	std::unordered_set<std::string> seedWords;
	QStringList onScreen; /* what the chat overlay shows, newest last */
	int scams = 0;
};
