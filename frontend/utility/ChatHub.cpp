#include "ChatHub.hpp"

#include "ChatFilter.hpp"

#include <qt-wrappers.hpp>
#include <util/curl/curl-helper.h>
#include <util/config-file.h>
#include <util/platform.h>
#include <util/threading.h>

#include <nlohmann/json.hpp>

#include <QRegularExpression>
#include <QUuid>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <optional>
#include <thread>

#include "moc_ChatHub.cpp"

using nlohmann::json;

namespace {
constexpr const char *UserAgent = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) Castcloak";

/* Services change their data without notice, so a missing or odd field is an empty string and never an error. */
std::string Text(const json &object, const char *key)
{
	if (!object.is_object())
		return {};
	const auto it = object.find(key);
	if (it == object.end())
		return {};
	return it->is_string() ? it->get<std::string>() : it->is_number_integer() ? std::to_string(it->get<int64_t>()) : "";
}

const json &Child(const json &object, const char *key)
{
	static const json none;
	const auto it = object.is_object() ? object.find(key) : object.end();
	return object.is_object() && it != object.end() ? *it : none;
}

json Parse(const std::string &text)
{
	return json::parse(text, nullptr, false);
}

/* With a body the request is a POST. */
json Get(const std::string &url, const std::string &body = {})
{
	std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
	std::string answer;
	std::unique_ptr<curl_slist, decltype(&curl_slist_free_all)> headers(
		curl_slist_append(nullptr, "Content-Type: application/json"), curl_slist_free_all);
	if (!body.empty()) {
		curl_easy_setopt(curl.get(), CURLOPT_POSTFIELDS, body.c_str());
		curl_easy_setopt(curl.get(), CURLOPT_HTTPHEADER, headers.get());
	}
	curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
	curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, UserAgent);
	curl_easy_setopt(curl.get(), CURLOPT_TIMEOUT, 10L);
	curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
	curl_easy_setopt(curl.get(), CURLOPT_ACCEPT_ENCODING, "");
	curl_easy_setopt(curl.get(), CURLOPT_FAILONERROR, 1L);
	curl_easy_setopt(
		curl.get(), CURLOPT_WRITEFUNCTION, +[](char *data, size_t size, size_t count, std::string *out) {
			out->append(data, size * count);
			return out->size() > (4u << 20) ? (size_t)0 : size * count;
		});
	curl_easy_setopt(curl.get(), CURLOPT_WRITEDATA, &answer);
	curl_obs_set_revoke_setting(curl.get());
	const CURLcode code = curl_easy_perform(curl.get());
	if (code == CURLE_OK)
		return Parse(answer);
	long status = 0;
	curl_easy_getinfo(curl.get(), CURLINFO_RESPONSE_CODE, &status);
	blog(LOG_INFO, "[chat] lookup failed: %s (%ld)", curl_easy_strerror(code), status);
	return {};
}

struct Line {
	std::string author, color, text;
	bool moderator = false;
};

/* What differs between the platforms. Used by one reader thread only. */
struct Protocol {
	using Send = std::function<void(const std::string &)>;
	using Emit = std::function<void(Line)>;

	virtual ~Protocol() = default;
	/* Looks up what is needed and returns the WebSocket address, empty when the channel has no chat now. */
	virtual std::string address() = 0;
	virtual void opened(const Send &send) = 0;
	/* Returns true once the server confirmed the chat. */
	virtual bool received(const std::string &text, const Send &send, const Emit &deliver) = 0;
	virtual void keepAlive(const Send &) {}
};

struct Twitch : Protocol {
	std::string channel;
	explicit Twitch(std::string channel) : channel(std::move(channel)) {}

	std::string address() override { return "wss://irc-ws.chat.twitch.tv:443/"; }
	void opened(const Send &send) override
	{
		send("CAP REQ :twitch.tv/tags twitch.tv/commands");
		send("NICK justinfan" + std::to_string(10000 + os_gettime_ns() % 80000)); /* anonymous reader */
		send("JOIN #" + channel);
	}
	bool received(const std::string &text, const Send &send, const Emit &deliver) override
	{
		bool joined = false;
		for (size_t start = 0; start < text.size();) {
			size_t end = text.find("\r\n", start);
			if (end == text.npos)
				end = text.size();
			joined |= line(text.substr(start, end - start), send, deliver);
			start = end + 2;
		}
		return joined;
	}
	bool line(const std::string &line, const Send &send, const Emit &deliver)
	{
		if (line.rfind("PING", 0) == 0) {
			send("PONG" + line.substr(4));
			return false;
		}
		/* @tags :nick!user@host COMMAND #channel :text */
		size_t at = 0;
		std::string tags;
		if (line[0] == '@') {
			at = line.find(' ');
			if (at == line.npos)
				return false;
			tags = ";" + line.substr(1, at - 1) + ";";
			at++;
		}
		const size_t command = line.find(' ', at);
		if (command == line.npos)
			return false;
		if (line.compare(command, 11, " ROOMSTATE ") == 0)
			return true;
		if (line.compare(command, 9, " PRIVMSG ") != 0)
			return false;
		const size_t colon = line.find(" :", command);
		if (colon == line.npos)
			return false;
		auto tag = [&](const std::string &name) {
			const size_t from = tags.find(";" + name + "=");
			if (from == tags.npos)
				return std::string();
			const size_t value = from + name.size() + 2;
			return tags.substr(value, tags.find(';', value) - value);
		};
		Line out;
		out.author = tag("display-name");
		if (out.author.empty())
			out.author = line.substr(at + 1, line.find('!', at) - at - 1);
		out.color = tag("color");
		const std::string badges = tag("badges");
		out.moderator = badges.find("moderator/") != badges.npos || badges.find("broadcaster/") != badges.npos;
		out.text = line.substr(colon + 2);
		if (out.text.rfind("\x01"
				   "ACTION ",
				   0) == 0)
			out.text = out.text.substr(8, out.text.size() - 9);
		deliver(std::move(out));
		return true;
	}
};

struct Kick : Protocol {
	std::string channel, id, room;
	explicit Kick(std::string channel) : channel(std::move(channel)) {}

	std::string address() override
	{
		if (room.empty()) {
			const json info = Get("https://kick.com/api/v2/channels/" + channel);
			id = Text(info, "id");
			room = Text(Child(info, "chatroom"), "id");
		}
		if (id.empty() || room.empty())
			return "";
		/* Kick names the chat server and its public key for every connection, and changes them. */
		const json request{{"client",
				    {{"id", QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString()},
				     {"type", "web"}}},
				   {"capabilities", {{"accepted_providers", json::array({{{"provider", "pusher"}}})}}}};
		const json answer = Get("https://web.kick.com/api/v1/realtime/channels/" + id + "/chat/connection",
					request.dump());
		for (const json &connection : Child(Child(answer, "data"), "connections")) {
			const json &access = Child(connection, "credentials");
			const std::string key = Text(access, "app_key"), cluster = Text(access, "cluster");
			static const QRegularExpression plain("^[a-z0-9-]{2,64}$");
			if (Text(connection, "provider") == "pusher" &&
			    plain.match(QString::fromStdString(key)).hasMatch() &&
			    plain.match(QString::fromStdString(cluster)).hasMatch())
				return "wss://ws-" + cluster + ".pusher.com/app/" + key +
				       "?protocol=7&client=js&version=8.4.0&flash=false";
		}
		return "";
	}
	void opened(const Send &send) override
	{
		send(json{{"event", "pusher:subscribe"},
			  {"data", {{"auth", ""}, {"channel", "chatrooms." + room + ".v2"}}}}
			     .dump());
	}
	void keepAlive(const Send &send) override { send(R"({"event":"pusher:ping","data":{}})"); }
	bool received(const std::string &text, const Send &send, const Emit &deliver) override
	{
		const json packet = Parse(text);
		const std::string event = Text(packet, "event");
		if (event == "pusher:ping")
			send(R"({"event":"pusher:pong","data":{}})");
		if (event == "pusher:error")
			blog(LOG_INFO, "[chat] kick: %s", Text(Child(packet, "data"), "message").c_str());
		if (event == "pusher_internal:subscription_succeeded")
			return true;
		if (event != "App\\Events\\ChatMessageEvent")
			return false;
		const json data = Parse(Text(packet, "data"));
		const json &sender = Child(data, "sender");
		const json &identity = Child(sender, "identity");
		Line out;
		out.author = Text(sender, "username");
		out.color = Text(identity, "color");
		for (const json &badge : Child(identity, "badges")) {
			const std::string type = Text(badge, "type");
			out.moderator |= type == "moderator" || type == "broadcaster";
		}
		out.text = QString::fromStdString(Text(data, "content"))
				   .replace(QRegularExpression(R"(\[emote:\d+:([^\]]*)\])"), ":\\1:")
				   .toStdString();
		deliver(std::move(out));
		return true;
	}
};

/* CHZZK has no published protocol for reading without an account; this is what its own page uses. */
struct Chzzk : Protocol {
	std::string channel, chat, token;
	explicit Chzzk(std::string channel) : channel(std::move(channel)) {}

	std::string address() override
	{
		/* a new chat id is made for every broadcast */
		chat = Text(Child(Get("https://api.chzzk.naver.com/polling/v2/channels/" + channel + "/live-status"),
				  "content"),
			    "chatChannelId");
		if (chat.empty())
			return "";
		token = Text(Child(Get("https://comm-api.game.naver.com/nng_main/v1/chats/access-token?channelId=" + chat +
				       "&chatType=STREAMING"),
				   "content"),
			     "accessToken");
		int server = 0;
		for (const char c : chat)
			server += (unsigned char)c;
		return token.empty() ? "" : "wss://kr-ss" + std::to_string(server % 9 + 1) + ".chat.naver.com/chat";
	}
	void opened(const Send &send) override
	{
		send(json{{"ver", "2"},
			  {"cmd", 100},
			  {"svcid", "game"},
			  {"cid", chat},
			  {"tid", 1},
			  {"bdy", {{"uid", nullptr}, {"devType", 2001}, {"accTkn", token}, {"auth", "READ"}}}}
			     .dump());
	}
	void keepAlive(const Send &send) override { send(R"({"ver":"2","cmd":0})"); }
	bool received(const std::string &text, const Send &send, const Emit &deliver) override
	{
		const json packet = Parse(text);
		const std::string command = Text(packet, "cmd");
		if (command == "0")
			send(R"({"ver":"2","cmd":10000})");
		if (command == "10100")
			return Text(packet, "retCode") == "0";
		if (command != "93101" && command != "93102") /* chat, donation */
			return false;
		for (const json &item : Child(packet, "bdy")) {
			if (Text(item, "msgStatusType") == "HIDDEN")
				continue;
			const json profile = Parse(Text(item, "profile"));
			const std::string role = Text(profile, "userRoleCode");
			Line out;
			out.author = Text(profile, "nickname");
			out.text = Text(item, "msg");
			out.moderator = !role.empty() && role != "common_user";
			if (!out.author.empty())
				deliver(std::move(out));
		}
		return true;
	}
};

std::unique_ptr<Protocol> MakeProtocol(const ChatHub::Channel &channel)
{
	const std::string name = channel.name.toStdString();
	if (channel.platform == "twitch")
		return std::make_unique<Twitch>(name);
	if (channel.platform == "kick")
		return std::make_unique<Kick>(name);
	return std::make_unique<Chzzk>(name);
}
} // namespace

struct ChatHub::Reader {
	ChatHub *hub;
	Channel channel;
	State state = State::Connecting; /* UI thread only */
	std::atomic<bool> stop = false;
	std::thread thread;

	Reader(ChatHub *hub, const Channel &channel) : hub(hub), channel(channel), thread([this] { run(); }) {}
	~Reader()
	{
		stop = true;
		thread.join();
	}

	void report(State next)
	{
		QMetaObject::invokeMethod(
			hub, [hub = hub, id = channel.id, next] {
				for (auto &reader : hub->readers)
					if (reader->channel.id == id && reader->state != next) {
						reader->state = next;
						emit hub->changed();
					}
			},
			Qt::QueuedConnection);
	}

	void pass(Line line)
	{
		ChatMessage out;
		out.channel = channel.id;
		out.platform = channel.platform;
		out.author = QString::fromStdString(line.author).left(60);
		static const QRegularExpression hex("^#[0-9A-Fa-f]{6}$");
		const QString color = QString::fromStdString(line.color);
		out.color = hex.match(color).hasMatch() ? color : QString();
		out.scam = !line.moderator && ChatFilter::IsScam(line.text);
		out.text = QString::fromStdString(line.text).left(600);
		out.moderator = line.moderator;
		QMetaObject::invokeMethod(
			hub, [hub = hub, out] { emit hub->message(out); }, Qt::QueuedConnection);
	}

	void run()
	{
		os_set_thread_name("chat reader");
		auto protocol = MakeProtocol(channel);
		for (int wait = 2; !stop; wait = std::min(wait * 2, 30)) {
			if (session(*protocol))
				wait = 2;
			if (stop)
				return;
			report(State::Retrying);
			for (int i = 0; i < wait * 10 && !stop; i++)
				std::this_thread::sleep_for(std::chrono::milliseconds(100));
		}
	}

	/* One connection. Returns true when it got as far as the chat. */
	bool session(Protocol &protocol)
	{
		const std::string url = protocol.address();
		if (url.empty() || stop)
			return false;
		std::unique_ptr<CURL, decltype(&curl_easy_cleanup)> curl(curl_easy_init(), curl_easy_cleanup);
		curl_easy_setopt(curl.get(), CURLOPT_URL, url.c_str());
		curl_easy_setopt(curl.get(), CURLOPT_USERAGENT, UserAgent);
		curl_easy_setopt(curl.get(), CURLOPT_CONNECT_ONLY, 2L); /* WebSocket */
		curl_easy_setopt(curl.get(), CURLOPT_CONNECTTIMEOUT, 10L);
		curl_easy_setopt(curl.get(), CURLOPT_NOSIGNAL, 1L);
		curl_obs_set_revoke_setting(curl.get());
		if (const CURLcode code = curl_easy_perform(curl.get()); code != CURLE_OK) {
			blog(LOG_INFO, "[chat] %s: %s", QT_TO_UTF8(channel.platform), curl_easy_strerror(code));
			return false;
		}

		bool failed = false, live = false;
		const Protocol::Send send = [&](const std::string &text) {
			size_t sent = 0;
			failed |= curl_ws_send(curl.get(), text.data(), text.size(), &sent, 0, CURLWS_TEXT) != CURLE_OK;
		};
		const Protocol::Emit emitLine = [this](Line line) { pass(std::move(line)); };
		protocol.opened(send);

		std::string text;
		std::vector<char> buffer(64 * 1024);
		uint64_t lastSeen = os_gettime_ns(), lastPing = lastSeen;
		while (!stop && !failed) {
			size_t size = 0;
			const curl_ws_frame *frame = nullptr;
			const CURLcode code = curl_ws_recv(curl.get(), buffer.data(), buffer.size(), &size, &frame);
			const uint64_t now = os_gettime_ns();
			if (now - lastPing > 20000000000ULL) {
				protocol.keepAlive(send);
				lastPing = now;
			}
			if (code == CURLE_AGAIN) {
				/* Twitch pings every five minutes; everything else answers our own pings. */
				if (now - lastSeen > 360000000000ULL)
					break;
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
				continue;
			}
			if (code != CURLE_OK || !frame || (frame->flags & CURLWS_CLOSE))
				break;
			lastSeen = now;
			if (!(frame->flags & CURLWS_TEXT))
				continue;
			text.append(buffer.data(), size);
			if (text.size() > (8u << 20))
				break;
			if (frame->bytesleft || (frame->flags & CURLWS_CONT))
				continue;
			if (protocol.received(text, send, emitLine) && !live) {
				live = true;
				report(State::Live);
				blog(LOG_INFO, "[chat] %s connected", QT_TO_UTF8(channel.platform));
			}
			text.clear();
		}
		return live;
	}
};

ChatHub::ChatHub(QObject *parent) : QObject(parent)
{
	obs_frontend_add_event_callback(frontendEvent, this);
}

ChatHub::~ChatHub()
{
	if (!exiting)
		obs_frontend_remove_event_callback(frontendEvent, this);
	for (auto &reader : readers)
		reader->stop = true; /* all at once, so they do not wait for each other */
	readers.clear();
}

void ChatHub::frontendEvent(obs_frontend_event event, void *data)
{
	auto self = static_cast<ChatHub *>(data);
	if (event == OBS_FRONTEND_EVENT_FINISHED_LOADING) {
		self->load();
	} else if (event == OBS_FRONTEND_EVENT_EXIT) {
		self->exiting = true;
		for (auto &reader : self->readers)
			reader->stop = true;
		self->readers.clear();
	}
}

void ChatHub::load()
{
	const char *stored = config_get_string(obs_frontend_get_user_config(), "Chat", "Channels");
	for (const json &item : Parse(stored && *stored ? stored : "[]")) {
		const Channel channel{QString::fromStdString(Text(item, "id")),
				      QString::fromStdString(Text(item, "platform")),
				      QString::fromStdString(Text(item, "name"))};
		if (channel.id.isEmpty() || channel.name.isEmpty())
			continue;
		list.push_back(channel);
		open(channel);
	}
	emit changed();
}

void ChatHub::save() const
{
	json out = json::array();
	for (const Channel &channel : list)
		out.push_back({{"id", channel.id.toStdString()},
			       {"platform", channel.platform.toStdString()},
			       {"name", channel.name.toStdString()}});
	config_set_string(obs_frontend_get_user_config(), "Chat", "Channels", out.dump().c_str());
	config_save_safe(obs_frontend_get_user_config(), "tmp", nullptr);
}

void ChatHub::open(const Channel &channel)
{
	readers.push_back(std::make_unique<Reader>(this, channel));
}

bool ChatHub::add(const QString &platform, const QString &input)
{
	QString name = input.trimmed();
	QRegularExpression pattern("^[A-Za-z0-9_-]{2,40}$");
	if (platform == "chzzk") {
		static const QRegularExpression id("[0-9a-f]{32}");
		name = id.match(name).captured();
	} else {
		name.remove(QRegularExpression("^(https?://)?(www\\.|m\\.)?(twitch\\.tv|kick\\.com)/(popout/)?"));
		name = name.section('/', 0, 0).section('?', 0, 0).remove('@').toLower();
	}
	if (!pattern.match(name).hasMatch())
		return false;
	for (const Channel &channel : list)
		if (channel.platform == platform && channel.name == name)
			return true;
	list.push_back({QUuid::createUuid().toString(QUuid::WithoutBraces), platform, name});
	open(list.back());
	save();
	emit changed();
	return true;
}

void ChatHub::remove(const QString &id)
{
	readers.erase(std::remove_if(readers.begin(), readers.end(),
				     [&](const auto &reader) { return reader->channel.id == id; }),
		      readers.end());
	list.erase(std::remove_if(list.begin(), list.end(), [&](const Channel &channel) { return channel.id == id; }),
		   list.end());
	save();
	emit changed();
}

ChatHub::State ChatHub::state(const QString &id) const
{
	for (const auto &reader : readers)
		if (reader->channel.id == id)
			return reader->state;
	return State::Retrying;
}
