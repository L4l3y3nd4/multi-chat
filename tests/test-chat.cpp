// Pruebas de los parsers (sin red ni OBS). Se compilan en CI y con tests/CMakeLists.txt.

#include "../src/chat/message.hpp"
#include "../src/chat/platforms.hpp"
#include "../src/chat/emotes.hpp"
#include "../src/chat/updates.hpp"

#include <QJsonDocument>
#include <QThread>
#include <QtTest/QtTest>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <functional>
#include <mutex>

using namespace chat;

namespace netstub {
using RequestHandler =
	std::function<net::Response(const std::string &method, const std::string &url, const std::string &body)>;
using SocketFactory = std::function<std::shared_ptr<net::WebSocket>(const std::string &url)>;
void set(RequestHandler handler, SocketFactory factory);
} // namespace netstub

// Datos de prueba en fixtures.cpp (moc no entiende los raw strings).
const char *fixture(int index);

namespace {

// WebSocket programado: guarda lo que envía el conector y le entrega las tramas de la prueba.
class FakeSocket : public net::WebSocket {
public:
	explicit FakeSocket(std::string socketUrl) : url(std::move(socketUrl)) {}

	Result receive(std::string &message) override
	{
		std::unique_lock<std::mutex> lock(mutex_);
		cv_.wait(lock, [this] { return closed_ || !incoming_.empty(); });
		if (incoming_.empty())
			return Result::Closed;
		message = std::move(incoming_.front());
		incoming_.pop_front();
		return Result::Message;
	}
	bool send(const std::string &text) override
	{
		std::lock_guard<std::mutex> lock(mutex_);
		if (closed_ || failSends_)
			return false;
		sent_.push_back(QString::fromStdString(text));
		return true;
	}
	bool sendBinary(const std::string &) override { return true; }
	void close() override
	{
		std::lock_guard<std::mutex> lock(mutex_);
		closed_ = true;
		cv_.notify_all();
	}

	void push(const QByteArray &frame)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		incoming_.push_back(frame.toStdString());
		cv_.notify_all();
	}
	QStringList sent()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return sent_;
	}
	// El envío falla pero receive sigue bloqueado, como en una conexión muerta sin aviso.
	void failSends()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		failSends_ = true;
	}
	bool closed()
	{
		std::lock_guard<std::mutex> lock(mutex_);
		return closed_;
	}

	const std::string url;

private:
	std::mutex mutex_;
	std::condition_variable cv_;
	std::deque<std::string> incoming_;
	QStringList sent_;
	bool closed_ = false;
	bool failSends_ = false;
};

// Entorno de una prueba del conector: respuestas de red, sockets abiertos y lo que publica.
struct StarviosRig {
	std::mutex mutex;
	std::vector<std::shared_ptr<FakeSocket>> sockets;
	QList<QJsonObject> posted;
	QStringList statuses;
	QStringList requests;
	QString streamId = "s1";
	QString status = "live";
	std::function<net::Response(const std::string &, const std::string &)> extra;
	std::shared_ptr<Connector> connector;

	StarviosRig()
	{
		starvios::resetSharedState();
		netstub::set(
			[this](const std::string &method, const std::string &url, const std::string &body) {
				return handle(method, url, body);
			},
			[this](const std::string &url) {
				auto socket = std::make_shared<FakeSocket>(url);
				std::lock_guard<std::mutex> lock(mutex);
				sockets.push_back(socket);
				return socket;
			});
	}
	~StarviosRig()
	{
		if (connector) {
			connector->stop();
			connector->join();
		}
		netstub::set(nullptr, nullptr);
		starvios::resetSharedState();
	}

	net::Response handle(const std::string &method, const std::string &url, const std::string &body)
	{
		net::Response res;
		{
			std::lock_guard<std::mutex> lock(mutex);
			requests << QString::fromStdString(method + " " + url);
		}
		if (extra) {
			res = extra(url, body);
			if (res.status)
				return res;
		}
		if (url.find("/api/public/discovery") != std::string::npos) {
			std::lock_guard<std::mutex> lock(mutex);
			res.status = 200;
			res.body = QJsonDocument(QJsonObject{
							 {"channel", QJsonObject{{"id", "c1"}, {"username", "ana_test"}}},
							 {"stream", QJsonObject{{"id", streamId}, {"status", status}}},
						 }).toJson().toStdString();
			return res;
		}
		res.status = 404;
		return res;
	}

	void start(starvios::Timing timing = fastTiming())
	{
		SourceInfo info;
		QString error;
		parseEntry("starvios:ana_test", info, error);
		connector = starvios::create(
			info,
			[this](QJsonObject m) {
				std::lock_guard<std::mutex> lock(mutex);
				posted << m;
			},
			[this](const QString &status, const Text &detail) {
				std::lock_guard<std::mutex> lock(mutex);
				statuses << status + ':' + translate(detail);
			},
			timing);
		connector->start();
	}
	static starvios::Timing fastTiming()
	{
		starvios::Timing t;
		t.joinTimeoutMs = 5000;
		t.heartbeatMs = 100000;
		t.discoveryMs = 100000;
		t.offlineMs = 50;
		return t;
	}

	static bool until(const std::function<bool()> &condition, int ms = 8000)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
		while (!condition()) {
			if (std::chrono::steady_clock::now() > deadline)
				return false;
			QThread::msleep(5);
		}
		return true;
	}
	std::shared_ptr<FakeSocket> socket(int index)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return index < int(sockets.size()) ? sockets[size_t(index)] : nullptr;
	}
	std::shared_ptr<FakeSocket> waitSocket(int index)
	{
		std::shared_ptr<FakeSocket> out;
		until([&] { return (out = socket(index)) != nullptr; });
		return out;
	}
	int postedCount()
	{
		std::lock_guard<std::mutex> lock(mutex);
		return int(posted.size());
	}
	QJsonObject postedAt(int index)
	{
		std::lock_guard<std::mutex> lock(mutex);
		return posted.value(index);
	}
	bool hasStatus(const QString &prefix)
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (const QString &s : statuses)
			if (s.startsWith(prefix))
				return true;
		return false;
	}
	int requestCount(const QString &part)
	{
		std::lock_guard<std::mutex> lock(mutex);
		int n = 0;
		for (const QString &r : requests)
			n += r.contains(part) ? 1 : 0;
		return n;
	}
	QString lastRequest(const QString &part)
	{
		std::lock_guard<std::mutex> lock(mutex);
		for (auto it = requests.rbegin(); it != requests.rend(); ++it)
			if (it->contains(part))
				return *it;
		return {};
	}
	// Abre la sesión: espera el socket y el phx_join, y acepta la entrada al canal.
	std::shared_ptr<FakeSocket> joined(int index = 0)
	{
		auto s = waitSocket(index);
		if (!s)
			return nullptr;
		until([&] { return !s->sent().isEmpty(); });
		const QJsonArray join = QJsonDocument::fromJson(s->sent().value(0).toUtf8()).array();
		s->push(QJsonDocument(QJsonArray{join[0], join[1], join[2], "phx_reply",
						 QJsonObject{{"status", "ok"}, {"response", QJsonObject{}}}})
				.toJson(QJsonDocument::Compact));
		return s;
	}
};

QByteArray starviosMsg(const QJsonObject &row, const QByteArray &op = "INSERT")
{
	const QByteArray payload =
		QJsonDocument(QJsonObject{{"op", QString::fromLatin1(op)}, {"msg", row}}).toJson(QJsonDocument::Compact);
	const QByteArray topic = "realtime:stream:s1";
	QByteArray out;
	out.append(char(4));
	out.append(char(topic.size()));
	out.append(char(3));
	out.append(char(0));
	out.append(char(1));
	return out + topic + "msg" + payload;
}

// Difusión en texto construida según decode() del cliente de Realtime de la página (no es una captura real).
QByteArray textBroadcast(const QString &event, const QJsonObject &payload, const QString &topic = "realtime:stream:s1")
{
	const QJsonArray frame{QJsonValue::Null, QJsonValue::Null, topic, "broadcast",
			       QJsonObject{{"type", "broadcast"}, {"event", event}, {"payload", payload}}};
	return QJsonDocument(frame).toJson(QJsonDocument::Compact);
}

// Recoge lo que se escribe en el registro mientras existe.
class LogCapture {
public:
	LogCapture()
	{
		std::lock_guard<std::mutex> lock(mutex());
		lines().clear();
		previous_ = qInstallMessageHandler(&LogCapture::handler);
	}
	~LogCapture() { qInstallMessageHandler(previous_); }
	bool contains(const QString &part) const
	{
		std::lock_guard<std::mutex> lock(mutex());
		for (const QString &line : lines())
			if (line.contains(part))
				return true;
		return false;
	}

private:
	static void handler(QtMsgType, const QMessageLogContext &, const QString &text)
	{
		std::lock_guard<std::mutex> lock(mutex());
		lines() << text;
	}
	static std::mutex &mutex()
	{
		static std::mutex m;
		return m;
	}
	static QStringList &lines()
	{
		static QStringList l;
		return l;
	}
	QtMessageHandler previous_ = nullptr;
};

QJsonObject chatRow(const QString &id, const QString &body, const QString &created = "2026-01-02T03:04:05.100000+00:00",
		    bool profile = true)
{
	QJsonObject row{{"id", id}, {"user_id", "u1"}, {"body", body}, {"coins", 0}, {"kind", "chat"}, {"created_at", created}};
	if (profile)
		row.insert("profiles", QJsonObject{{"username", "ana_test"}, {"display_name", "Ana"}});
	return row;
}

QString firstText(const QJsonObject &message)
{
	return message["parts"].toArray()[0].toObject()["text"].toString();
}

// data/locale/<name> as key → value (quotes removed, \" unescaped).
QHash<QString, QString> readLocale(const QString &name)
{
	QHash<QString, QString> values;
	QFile file(QStringLiteral(MULTICHAT_LOCALE_DIR "/") + name);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
		return values;
	for (const QString &line : QString::fromUtf8(file.readAll()).split('\n')) {
		const qsizetype eq = line.indexOf('=');
		if (eq <= 0)
			continue;
		QString value = line.mid(eq + 1).trimmed();
		if (value.startsWith('"') && value.endsWith('"') && value.size() >= 2)
			value = value.mid(1, value.size() - 2);
		values.insert(line.left(eq).trimmed(), value.replace("\\\"", "\""));
	}
	return values;
}

} // namespace

class ChatTest : public QObject {
	Q_OBJECT

private:
	static SourceInfo entry(const QString &text)
	{
		SourceInfo s;
		QString error;
		if (!parseEntry(text, s, error))
			qWarning() << "parseEntry falló:" << text << error;
		return s;
	}

	// Trama binaria de Supabase Realtime construida según _decodeUserBroadcast del bundle de la
	// página (no es una captura real): tipo, longitudes de topic, evento y metadatos, codificación y
	// después esos campos seguidos del contenido.
	static QByteArray realtimeFrame(const QByteArray &topic, const QByteArray &event, const QByteArray &meta,
					const QByteArray &payload, char kind = 4, char encoding = 1)
	{
		QByteArray out;
		out.append(kind);
		out.append(char(topic.size()));
		out.append(char(event.size()));
		out.append(char(meta.size()));
		out.append(encoding);
		return out + topic + event + meta + payload;
	}

private slots:
	void starviosBroadcastFrame()
	{
		using starvios::Frame;
		const QByteArray payload = "{\"op\":\"INSERT\",\"msg\":{\"id\":\"m1\",\"body\":\"hóla\"}}";
		for (const QByteArray &meta : {QByteArray(), QByteArray("{\"id\":\"x\"}")}) {
			const Frame f = starvios::decodeFrame(realtimeFrame("realtime:stream:s1", "msg", meta, payload));
			QVERIFY(f.type == Frame::Type::Broadcast);
			QCOMPARE(f.topic, QString("realtime:stream:s1"));
			QCOMPARE(f.event, QString("msg"));
			QCOMPARE(f.payload["op"].toString(), QString("INSERT"));
			QCOMPARE(f.payload["msg"].toObject()["body"].toString(), QString("hóla"));
		}
		// Metadatos que no son JSON: la página los descartaría, aquí no invalidan el mensaje.
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "{", payload)).type == Frame::Type::Broadcast);
		// Bien formadas, pero sin contenido JSON o de otro tipo: se ignoran sin ser un error.
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "", "\x01\x02", 4, 0)).type == Frame::Type::Ignored);
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "", payload, 3)).type == Frame::Type::Ignored);
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "", payload, 9)).type == Frame::Type::Ignored);
	}

	void starviosDatabaseChanges()
	{
		using starvios::Frame;
		// Lo que manda Realtime por cada mensaje nuevo de la tabla del chat (sin el perfil del autor).
		const QByteArray raw =
			"[\"1\",null,\"realtime:stream:s1\",\"postgres_changes\",{\"ids\":[1],\"data\":{"
			"\"table\":\"live_chat_messages\",\"type\":\"INSERT\",\"schema\":\"public\","
			"\"record\":{\"id\":\"m1\",\"body\":\"hola\",\"user_id\":\"u1\",\"stream_id\":\"s1\"}}}]";
		const Frame f = starvios::decodeFrame(raw);
		QVERIFY(f.type == Frame::Type::Control);
		QCOMPARE(f.event, QString("postgres_changes"));
		const QJsonObject added = starvios::broadcastFromChange(f.payload);
		QCOMPARE(added["op"].toString(), QString("INSERT"));
		QCOMPARE(added["msg"].toObject()["body"].toString(), QString("hola"));
		QVERIFY(starvios::toDeletion(added).isEmpty());

		auto change = [](const char *type, const QJsonObject &record, const QJsonObject &old = {}) {
			return QJsonObject{{"data", QJsonObject{{"table", "live_chat_messages"},
							       {"type", type},
							       {"record", record},
							       {"old_record", old}}}};
		};
		// Borrado por moderación: un UPDATE con is_deleted, o un DELETE que solo trae la clave.
		const QJsonObject hidden =
			starvios::broadcastFromChange(change("UPDATE", {{"id", "m1"}, {"is_deleted", true}}));
		QCOMPARE(starvios::toDeletion(hidden)["id"].toString(), QString("m1"));
		const QJsonObject removed = starvios::broadcastFromChange(change("DELETE", {}, {{"id", "m2"}}));
		QCOMPARE(starvios::toDeletion(removed)["id"].toString(), QString("m2"));

		QVERIFY(starvios::broadcastFromChange(change("TRUNCATE", {{"id", "m1"}})).isEmpty());
		QVERIFY(starvios::broadcastFromChange(change("INSERT", {})).isEmpty());
		QVERIFY(starvios::broadcastFromChange({{"data", QJsonObject{{"table", "otra"}, {"type", "INSERT"},
									     {"record", QJsonObject{{"id", "x"}}}}}})
				.isEmpty());
		QVERIFY(starvios::broadcastFromChange({}).isEmpty());
	}

	void starviosMalformedFrames()
	{
		using starvios::Frame;
		QVERIFY(starvios::decodeFrame(QByteArray()).type == Frame::Type::Invalid);
		QVERIFY(starvios::decodeFrame(QByteArray("\x04", 1)).type == Frame::Type::Invalid);
		const QByteArray good = realtimeFrame("topic", "msg", "{}", "{\"op\":\"INSERT\"}");
		// Cortada en cualquier punto, nunca se lee fuera de los límites ni se da por buena.
		for (qsizetype cut = 0; cut < good.size(); ++cut)
			QVERIFY(starvios::decodeFrame(QByteArrayView(good).first(cut)).type == Frame::Type::Invalid);
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "", "no json")).type == Frame::Type::Invalid);
		QVERIFY(starvios::decodeFrame(realtimeFrame("t", "msg", "", "[1,2]")).type == Frame::Type::Invalid);
		QVERIFY(starvios::decodeFrame(QByteArray(32, char(0xFF))).type != Frame::Type::Broadcast);
		for (const char *text : {"[", "{}", "[1,2,3]", "\"hola\"", "[null,null,\"t\",\"e\"]"})
			QVERIFY(starvios::decodeFrame(QByteArray(text)).type == Frame::Type::Invalid);
	}

	void starviosControlFrame()
	{
		using starvios::Frame;
		const Frame reply = starvios::decodeFrame(QByteArray(
			"[\"1\",\"1\",\"realtime:stream:s1\",\"phx_reply\",{\"status\":\"ok\",\"response\":{}}]"));
		QVERIFY(reply.type == Frame::Type::Control);
		QCOMPARE(reply.ref, QString("1"));
		QCOMPARE(reply.topic, QString("realtime:stream:s1"));
		QCOMPARE(reply.event, QString("phx_reply"));
		QCOMPARE(reply.payload["status"].toString(), QString("ok"));
		const Frame beat = starvios::decodeFrame(QByteArray("[null,\"7\",\"phoenix\",\"phx_reply\",{}]"));
		QVERIFY(beat.type == Frame::Type::Control);
		QCOMPARE(beat.ref, QString("7"));
		// ref numérico o nulo, y un contenido que no es un objeto: no rompen la trama.
		const Frame other = starvios::decodeFrame(QByteArray("[null,5,\"t\",\"system\",null]"));
		QVERIFY(other.type == Frame::Type::Control);
		QCOMPARE(other.ref, QString("5"));
		QVERIFY(other.payload.isEmpty());
		// Una difusión en texto se entrega igual que la binaria: el evento y el contenido de dentro.
		const Frame text = starvios::decodeFrame(textBroadcast("msg", QJsonObject{{"op", "INSERT"}}));
		QVERIFY(text.type == Frame::Type::Broadcast);
		QCOMPARE(text.topic, QString("realtime:stream:s1"));
		QCOMPARE(text.event, QString("msg"));
		QCOMPARE(text.payload["op"].toString(), QString("INSERT"));
		// Sin evento o sin contenido no es una difusión válida: queda como control.
		for (const char *bad : {"[null,null,\"t\",\"broadcast\",{\"payload\":{}}]",
					"[null,null,\"t\",\"broadcast\",{\"event\":\"msg\",\"payload\":3}]"})
			QVERIFY(starvios::decodeFrame(QByteArray(bad)).type == Frame::Type::Control);
	}

	void starviosEntries()
	{
		QCOMPARE(entry("starvios:Ana_Test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("starvios:@ana_test").channel, QString("ana_test"));
		QCOMPARE(entry("https://starvios.com/live/Ana_Test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("https://www.starvios.com/live/ana_test/").channel, QString("ana_test"));
		QCOMPARE(entry("starvios.com/live/ana_test?ref=x#chat").channel, QString("ana_test"));
		QCOMPARE(entry("starvios.com/live/ana_test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("www.starvios.com/live/ana_test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("http://starvios.com/live/ana_test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("https://starvios.com/live/ana_test/").key, QString("starvios:ana_test"));
		QCOMPARE(entry("https://starvios.com/live/ana_test/?ref=x").key, QString("starvios:ana_test"));
		QCOMPARE(entry("https://starvios.com/live/ana_test?ref=x").key, QString("starvios:ana_test"));
		QCOMPARE(entry("HTTPS://StarVios.com/live/Ana_Test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("  https://starvios.com/live/ana_test  ").key, QString("starvios:ana_test"));
		// Usuario suelto con la plataforma elegida: la ventana de chats antepone "starvios:".
		QCOMPARE(entry("starvios:ana_test").key, QString("starvios:ana_test"));
		QCOMPARE(entry("starvios:@ana_test").key, QString("starvios:ana_test"));
		// La página del canal, y las demás rutas de la web que llevan al mismo canal.
		for (const QString &path : {"ana_test", "canal/ana_test", "directo/ana_test", "live/ana_test", "Canal/Ana_Test",
					    "DIRECTO/ana_test", "LIVE/ana_test", "Ana_Test"})
			for (const QString &prefix : {"https://starvios.com/", "http://starvios.com/", "https://www.starvios.com/",
						      "HTTPS://StarVios.com/", "starvios.com/", "www.starvios.com/"})
				for (const QString &suffix : {"", "/", "?ref=x", "/?ref=x", "#chat", "  "})
					QCOMPARE(entry(prefix + path + suffix).key, QString("starvios:ana_test"));
		QString error;
		SourceInfo s;
		for (const char *bad :
		     {"starvios:", "starvios:ab", "starvios:mal nombre", "starvios:a/b", "starvios:../etc", "starvios:a&b=c",
		      "starvios:nombre_de_mas_de_veinticinco_letras", "https://starvios.com/clip/abc", "https://starvios.com/",
		      "https://starvios.com/live/", "https://starvios.com/live/mal%20nombre", "https://starvios.com/live?x=1",
		      "https://starvios.com/live/?x=1", "www.starvios.com/", "https://evil.com/live/ana_test",
		      "https://starvios.com.evil.io/live/ana_test", "ana_test", "https://evil.com/ana_test",
		      "https://starvios.com.evil.io/ana_test", "https://starvios.com/canal", "https://starvios.com/canal/",
		      "https://starvios.com/directo", "https://starvios.com/LIVE", "starvios.com/live", "starvios.com/earn",
		      "https://starvios.com/auth", "https://starvios.com/terms/", "https://starvios.com/privacy?x=1",
		      "https://starvios.com/api", "https://starvios.com/assets", "https://starvios.com/Settings",
		      "https://starvios.com/explore", "https://starvios.com/clips", "https://starvios.com/studio",
		      "https://starvios.com/api/public/discovery", "https://starvios.com/ana_test/clips",
		      "https://starvios.com/live/ana_test/extra", "https://starvios.com/popout/chat/ana_test",
		      "https://starvios.com/clip/new/ana_test", "https://starvios.com/@ana_test", "https://starvios.com/live/@ana_test",
		      "https://starvios.com/ab", "https://starvios.com/mal%20nombre", "https://starvios.com/?u=ana_test"})
			QVERIFY2(!parseEntry(bad, s, error), bad);
		QCOMPARE(platformName("starvios"), QString("Starvios"));
	}

	void starviosChatMessage()
	{
		const QJsonObject row = QJsonDocument::fromJson(fixture(10)).object();
		const starvios::EmoteMap emotes{{"abc_d", "https://starvios.com/api/public/img?p=c1%2Fx.png"}};
		const QJsonObject m = starvios::toMessage(row, "ana_test", "c9", emotes);
		QCOMPARE(m["platform"].toString(), QString("starvios"));
		QCOMPARE(m["channel"].toString(), QString("ana_test"));
		QCOMPARE(m["id"].toString(), QString("m1"));
		QCOMPARE(m["author"].toString(), QString("Ana Test"));
		QCOMPARE(m["color"].toString(), QString("#12ab9F"));
		QCOMPARE(m["kind"].toString(), QString("chat"));
		QVERIFY(!m.contains("amount"));
		QVERIFY(!m.contains("recovered"));
		QStringList badges;
		for (const QJsonValue b : m["badges"].toArray())
			badges << b.toString();
		QCOMPARE(badges, QStringList({"vip", "moderator", "subscriber", "owner", "staff", "verified"}));
		// El :código: conocido es un emote; el del enlace y el desconocido siguen siendo texto.
		const QJsonArray parts = m["parts"].toArray();
		QCOMPARE(parts.size(), qsizetype(3));
		QCOMPARE(parts[0].toObject()["text"].toString(), QString("hola "));
		QCOMPARE(parts[1].toObject()["type"].toString(), QString("emote"));
		QCOMPARE(parts[1].toObject()["name"].toString(), QString(":abc_d:"));
		QCOMPARE(parts[1].toObject()["url"].toString(), emotes.value("abc_d"));
		QCOMPARE(parts[2].toObject()["text"].toString(), QString(" y https://x.io/:abc_d: fin :nada:"));
		QVERIFY(starvios::toMessage(row, "ana_test", {}, {}, true)["recovered"].toBool());
	}

	void starviosAuthorAndBadges()
	{
		QJsonObject row = chatRow("m2", "hola");
		QCOMPARE(starvios::authorOf(row), QString("Ana"));
		row.insert("profiles", QJsonObject{{"username", "ana_test"}, {"display_name", ""}});
		QCOMPARE(starvios::authorOf(row), QString("ana_test"));
		// Color que no es un color: no se copia al mensaje.
		row.insert("profiles", QJsonObject{{"username", "x_y"}, {"chat_color", "red;}"}});
		QVERIFY(!starvios::toMessage(row, "c").contains("color"));
		// Sin perfil: mensaje con una etiqueta neutra, nunca un error.
		row.remove("profiles");
		QVERIFY(starvios::authorOf(row).isEmpty());
		QVERIFY(!starvios::toMessage(row, "c")["author"].toString().isEmpty());
		// Banderas del perfil.
		row.insert("profiles", QJsonObject{{"username", "x_y"}, {"is_verified", true}, {"is_team", true}});
		QCOMPARE(starvios::toMessage(row, "c")["badges"].toArray().size(), qsizetype(2));
		// El dueño sin insignias en la fila, igual que en la página.
		row.insert("profiles", QJsonObject{{"username", "x_y"}});
		const QJsonObject owner = starvios::toMessage(row, "c", "u1");
		QCOMPARE(owner["badges"].toArray()[0].toString(), QString("owner"));
	}

	void starviosPaidAndSystemMessages()
	{
		QJsonObject row = chatRow("m3", "toma");
		row.insert("coins", 250);
		QJsonObject m = starvios::toMessage(row, "c");
		QCOMPARE(m["kind"].toString(), QString("highlight"));
		QCOMPARE(m["amount"].toString(), QString("250 Starvies"));
		QCOMPARE(firstText(m), QString("toma"));
		row.insert("coins", 1);
		QCOMPARE(starvios::toMessage(row, "c")["amount"].toString(), QString("1 Starvie"));
		// Con Starvies pero sin texto sigue siendo una donación que hay que mostrar.
		row.insert("body", "");
		QCOMPARE(starvios::toMessage(row, "c")["amount"].toString(), QString("1 Starvie"));

		const auto withKind = [](const QString &kind, const QJsonObject &meta, const QString &body = {}) {
			QJsonObject r = chatRow("k", body);
			r.insert("kind", kind);
			r.insert("meta", meta);
			return starvios::toMessage(r, "c");
		};
		// Un "%2" en el nombre es texto, no un marcador del formato.
		QJsonObject tricky = chatRow("k", "");
		tricky.insert("kind", "raid");
		tricky.insert("meta", QJsonObject{{"viewers", 2}});
		tricky.insert("profiles", QJsonObject{{"username", "a%2b%3"}});
		QVERIFY(starvios::toMessage(tricky, "c")["system"].toString().startsWith("a%2b%3 is raiding"));

		QJsonObject raid = withKind("raid", {{"viewers", 12}});
		QCOMPARE(raid["kind"].toString(), QString("highlight"));
		QCOMPARE(raid["system"].toString(), QString("Ana is raiding with 12 viewers"));
		QCOMPARE(raid["systemKey"].toString(), QString("Event.Raid"));
		QCOMPARE(raid["systemArgs"].toArray(), QJsonArray({"Ana", "12"}));
		QCOMPARE(withKind("raid", {{"viewers", 1}})["systemKey"].toString(), QString("Event.RaidOne"));
		QVERIFY(raid["parts"].toArray().isEmpty());

		const QJsonObject reward{{"reward_title", "Lluvia"}, {"cost", 70}, {"emoji", "X"}, {"has_input", false}};
		QJsonObject redeemed = withKind("reward", reward, "no se muestra");
		QVERIFY(redeemed["system"].toString().contains("Lluvia"));
		QCOMPARE(redeemed["amount"].toString(), QString("70"));
		QVERIFY(redeemed["parts"].toArray().isEmpty());
		QJsonObject withInput = reward;
		withInput.insert("has_input", true);
		QCOMPARE(firstText(withKind("reward", withInput, "léelo")), QString("léelo"));

		QVERIFY(withKind("sub", {{"months", 3}})["system"].toString().contains("3"));
		QJsonObject gift = withKind("gift_sub", {{"recipient", "beto"}, {"anonymous", true}});
		QCOMPARE(gift["system"].toString(), QString("Anonymous gifted a sub to beto"));
		QCOMPARE(gift["author"].toString(), QString("Anonymous"));
		QCOMPARE(gift["authorKey"].toString(), QString("Author.Anonymous"));
		QCOMPARE(withKind("starfall", {}, "cae una estrella")["system"].toString(), QString("cae una estrella"));
		QCOMPARE(withKind("pumpkin_win", {})["systemKey"].toString(), QString("Event.PumpkinWin"));
		QVERIFY(withKind("starfall", {}, "x")["systemKey"].toString().isEmpty()); // platform text, as is
		// Otro tipo cualquiera con texto se muestra como chat, igual que en la página.
		QCOMPARE(firstText(withKind("algo_nuevo", {}, "hola")), QString("hola"));
	}

	void starviosMessagesNotShown()
	{
		QVERIFY(starvios::toMessage(QJsonObject{}, "c").isEmpty());
		QVERIFY(starvios::toMessage(chatRow("", "sin id"), "c").isEmpty());
		QVERIFY(starvios::toMessage(chatRow("m", ""), "c").isEmpty());
		QJsonObject deleted = chatRow("m", "hola");
		deleted.insert("is_deleted", true);
		QVERIFY(starvios::toMessage(deleted, "c").isEmpty());
		QJsonObject numeric = chatRow("m", "hola");
		numeric.insert("id", 5);
		numeric.insert("body", 7);
		numeric.insert("meta", "x");
		numeric.insert("profiles", "x");
		numeric.insert("badges", "x");
		QVERIFY(starvios::toMessage(numeric, "c").isEmpty()); // tipos inesperados: sin romperse
	}

	void starviosDiscovery()
	{
		const QJsonObject live = QJsonDocument::fromJson(fixture(11)).object();
		QString stream, owner;
		LiveResult r = starvios::parseDiscovery(live, stream, owner);
		QCOMPARE(r.live, 1);
		QCOMPARE(stream, QString("s1"));
		QCOMPARE(owner, QString("c1"));
		const Profile p = starvios::profileFromDiscovery(live);
		QCOMPARE(p.name, QString("Ana Test"));
		QCOMPARE(p.avatar, QString("https://starvios.com/api/public/img?p=c1%2Ffoto.png&w=128&sq=1"));

		// La foto solo se pide a los sitios que usa la página: la petición saldría desde la IP del usuario.
		const auto avatarOf = [&live](const QString &value) {
			QJsonObject channel = live["channel"].toObject();
			channel.insert("avatar_url", value);
			QJsonObject response = live;
			response.insert("channel", channel);
			return starvios::profileFromDiscovery(response).avatar;
		};
		for (const char *good : {"https://starvios.com/api/public/avatar/ana_test",
					 "https://naiijcvngtkkocligwvk.supabase.co/storage/v1/object/public/a.png"})
			QCOMPARE(avatarOf(good), QString(good));
		for (const char *bad :
		     {"https://evil.example/a.png", "https://starvios.com.evil.example/a.png", "https://evil.example/starvios.com/a.png",
		      "https://starvios.com@evil.example/a.png", "https://starvios.com:8443/a.png", "http://starvios.com/a.png",
		      "https://evil.example\\@starvios.com/a.png", "https://starvios.com\\@evil.example/a.png",
		      "https://user:pass@starvios.com/a.png", "https://otro-proyecto.supabase.co/a.png", "https://www.starvios.com.", ""})
			QVERIFY(avatarOf(bad).isEmpty());

		QJsonObject ended = live;
		ended.insert("stream", QJsonObject{{"id", "s1"}, {"status", "ended"}});
		stream.clear();
		QCOMPARE(starvios::parseDiscovery(ended, stream, owner).live, 0);
		QVERIFY(stream.isEmpty());
		QJsonObject none = live;
		none.insert("stream", QJsonValue::Null);
		QCOMPARE(starvios::parseDiscovery(none, stream, owner).live, 0);
		QCOMPARE(starvios::parseDiscovery(QJsonObject{}, stream, owner).live, -1);
		// Un id que no se puede usar sin más en una URL o un topic no se da por bueno.
		QJsonObject weird = live;
		weird.insert("stream", QJsonObject{{"id", "a/b&c"}, {"status", "live"}});
		QCOMPARE(starvios::parseDiscovery(weird, stream, owner).live, -1);

		const QJsonArray counts{QJsonObject{{"stream_id", "s0"}, {"viewers", 3}},
					QJsonObject{{"stream_id", "s1"}, {"viewers", 42}}};
		QCOMPARE(starvios::viewersFromCounts(counts, "s1"), 42);
		QCOMPARE(starvios::viewersFromCounts(counts, "s2"), -1);
		QCOMPARE(starvios::viewersFromCounts(QJsonArray{"x"}, "s1"), -1);
	}

	void starviosEmoteCatalog()
	{
		const starvios::EmoteMap emotes = starvios::parseEmoteCatalog(QJsonDocument::fromJson(fixture(12)).object());
		QCOMPARE(emotes.size(), qsizetype(1));
		QCOMPARE(emotes.value("abc_d"), QString("https://starvios.com/api/public/img?p=c1%2Fabc%20d.png"));
		QVERIFY(starvios::parseEmoteCatalog(QJsonObject{{"rows", "x"}}).isEmpty());
		// El emote de la plataforma (:starvios_gtavi:) está en una ruta de la web, no del almacenamiento.
		auto row = [](const char *code, const char *path) { return QJsonObject{{"code", code}, {"storage_path", path}}; };
		const starvios::EmoteMap platform = starvios::parseEmoteCatalog(QJsonObject{{"rows", QJsonArray{
			row("starvios_gtavi", "/__l5e/assets-v1/58fa43be-f1da/gtavi-logo.webp"),
			row("web", "https://starvios.com/api/public/img?p=x.png"),
			row("fuera", "https://evil.example/x.png"),
			row("subir", "/__l5e/assets-v1/../../secreto"),
			row("otra", "/etc/passwd"),
		}}});
		QCOMPARE(platform.value("starvios_gtavi"),
			 QString("https://starvios.com/__l5e/assets-v1/58fa43be-f1da/gtavi-logo.webp"));
		QCOMPARE(platform.value("web"), QString("https://starvios.com/api/public/img?p=x.png"));
		QCOMPARE(platform.size(), qsizetype(2));
		QCOMPARE(starvios::splitBody("hola :starvios_gtavi:", platform)[1].toObject()["type"].toString(), QString("emote"));
		// Mayúsculas indiferentes, como en la página, y códigos pegados.
		const QJsonArray parts = starvios::splitBody(":ABC_D::abc_d:", emotes);
		QCOMPARE(parts.size(), qsizetype(2));
		QCOMPARE(parts[1].toObject()["type"].toString(), QString("emote"));
		QVERIFY(starvios::splitBody("", emotes).isEmpty());
		QCOMPARE(starvios::splitBody(":abc_d:", {})[0].toObject()["text"].toString(), QString(":abc_d:"));
	}

	void starviosCredentialRecovery()
	{
		QCOMPARE(starvios::clientScriptFromHtml(fixture(13)), QString("/assets/client-D8x_9-q.js"));
		QVERIFY(starvios::clientScriptFromHtml("<script src=\"https://evil.example/assets/client-a.js\">").isEmpty());
		QVERIFY(starvios::clientScriptFromHtml("<html></html>").isEmpty());
		QString key, url;
		QVERIFY(starvios::credentialsFromScript(fixture(14), key, url));
		QCOMPARE(key, QString("sb_publishable_Nueva-Clave_123"));
		QCOMPARE(url, QString("https://abcdefgh.supabase.co"));
		// Solo sin comillas invertidas también vale; otro dominio no.
		QVERIFY(starvios::credentialsFromScript("k=\"sb_publishable_abcdefgh\";u=\"https://zz1.supabase.co\"", key, url));
		QVERIFY(!starvios::credentialsFromScript("k=`sb_publishable_abcdefgh`,u=`https://evil.example`", key, url));
		QVERIFY(!starvios::credentialsFromScript("u=`https://zz1.supabase.co`", key, url));
	}

	void starviosSessionShowsOnlyNewLiveMessages()
	{
		StarviosRig rig;
		rig.start();
		auto ws = rig.waitSocket(0);
		QVERIFY(ws);
		QVERIFY(QString::fromStdString(ws->url).startsWith("wss://naiijcvngtkkocligwvk.supabase.co/realtime/v1/websocket?apikey=sb_publishable_"));
		QVERIFY(QString::fromStdString(ws->url).endsWith("&vsn=2.0.0"));
		ws = rig.joined();
		const QJsonArray join = QJsonDocument::fromJson(ws->sent().value(0).toUtf8()).array();
		QCOMPARE(join[2].toString(), QString("realtime:stream:s1"));
		QCOMPARE(join[3].toString(), QString("phx_join"));
		QJsonObject config = join[4].toObject()["config"].toObject();
		QCOMPARE(config["presence"].toObject()["enabled"].toBool(true), false);
		QCOMPARE(config["broadcast"].toObject()["self"].toBool(true), false);
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("connected"); }));

		// El mensaje normal, un duplicado, una edición, uno borrado y formas desconocidas.
		ws->push(starviosMsg(chatRow("m1", "uno")));
		ws->push(starviosMsg(chatRow("m1", "uno")));
		ws->push(starviosMsg(chatRow("m1", "uno editado"), "UPDATE"));
		ws->push(starviosMsg(chatRow("m9", "nunca visto"), "UPDATE"));
		QJsonObject deleted = chatRow("m2", "borrado");
		deleted.insert("is_deleted", true);
		ws->push(starviosMsg(deleted));
		ws->push(QByteArray("\x04\x01", 2));
		ws->push("nada que ver");
		ws->push(starviosMsg(QJsonObject{{"sin", "id"}}));
		ws->push("[null,null,\"realtime:stream:s1\",\"presence_state\",{}]");
		ws->push(starviosMsg(chatRow("m3", "dos")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() >= 2; }));
		QThread::msleep(50);
		QCOMPARE(rig.postedCount(), 2);
		QCOMPARE(firstText(rig.postedAt(0)), QString("uno"));
		QCOMPARE(firstText(rig.postedAt(1)), QString("dos"));
		QCOMPARE(rig.postedAt(0)["author"].toString(), QString("Ana"));
		// Nada del historial al conectar.
		QCOMPARE(rig.requestCount("live_chat_messages"), 0);
	}

	void starviosTextBroadcast()
	{
		StarviosRig rig;
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		const QByteArray frame = textBroadcast("msg", QJsonObject{{"op", "INSERT"}, {"msg", chatRow("m1", "en texto")}});
		ws->push(frame);
		ws->push(frame);
		ws->push(starviosMsg(chatRow("m1", "copia binaria")));
		ws->push(textBroadcast("msg", QJsonObject{{"op", "UPDATE"}, {"msg", chatRow("m9", "editado")}}));
		ws->push(starviosMsg(chatRow("m2", "binario")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() >= 2; }));
		QThread::msleep(50);
		QCOMPARE(rig.postedCount(), 2);
		QCOMPARE(firstText(rig.postedAt(0)), QString("en texto"));
		QCOMPARE(firstText(rig.postedAt(1)), QString("binario"));
	}

	void starviosUnknownEventsAreLogged()
	{
		LogCapture log;
		const QByteArray payload = QJsonDocument(QJsonObject{{"secreto", "contenido"}}).toJson(QJsonDocument::Compact);
		{
			StarviosRig rig;
			rig.start();
			auto ws = rig.joined();
			QVERIFY(ws);
			// Los eventos que la propia página espera en este canal no son una forma desconocida.
			for (const char *event : {"system", "presence_state", "presence_diff", "postgres_changes", "access_token"})
				ws->push(QJsonDocument(QJsonArray{QJsonValue::Null, QJsonValue::Null, "realtime:stream:s1", event,
								  QJsonObject{}})
						 .toJson(QJsonDocument::Compact));
			for (const char *event : {"live_row", "ping", "raid", "collaboration"})
				ws->push(realtimeFrame("realtime:stream:s1", event, "", payload));
			// Otro canal tampoco es asunto de este conector.
			ws->push(textBroadcast("de_otro_canal", {}, "realtime:stream:otro"));
			ws->push(starviosMsg(chatRow("m1", "marca")));
			QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
			QVERIFY(!log.contains("unknown event"));
			// Un evento nuevo deja rastro con su nombre, nunca con el contenido.
			ws->push(textBroadcast("evento_nuevo", QJsonObject{{"secreto", "contenido"}}));
			QVERIFY(StarviosRig::until([&] { return log.contains("evento_nuevo"); }));
			QVERIFY(!log.contains("secreto"));
		}
		// Cada forma, en una sesión propia: el registro admite una línea cada varios minutos.
		const QList<QPair<QByteArray, QString>> others{
			{realtimeFrame("realtime:stream:s1", "binario_nuevo", "", payload), "binario_nuevo"},
			{"[null,null,\"realtime:stream:s1\",\"control_nuevo\",{}]", "control_nuevo"},
			{"[null,null,\"realtime:stream:s1\",\"broadcast\",{\"event\":\"msg\"}]", "broadcast"},
		};
		for (const auto &[frame, expected] : others) {
			LogCapture each;
			StarviosRig rig;
			rig.start();
			auto ws = rig.joined();
			QVERIFY(ws);
			ws->push(frame);
			QVERIFY(StarviosRig::until([&, name = expected] { return each.contains(name); }));
		}
	}

	void starviosHeartbeats()
	{
		StarviosRig rig;
		starvios::Timing t = StarviosRig::fastTiming();
		t.heartbeatMs = 100;
		rig.start(t);
		auto ws = rig.joined();
		QVERIFY(ws);
		const auto beats = [&ws] {
			QStringList out;
			for (const QString &sent : ws->sent())
				if (sent.contains("\"heartbeat\""))
					out << sent;
			return out;
		};
		QVERIFY(StarviosRig::until([&] { return !beats().isEmpty(); }));
		const QJsonArray beat = QJsonDocument::fromJson(beats().value(0).toUtf8()).array();
		QVERIFY(beat[0].isNull());
		QCOMPARE(beat[2].toString(), QString("phoenix"));
		QCOMPARE(beat[3].toString(), QString("heartbeat"));

		// Mientras se responde a cada latido, el socket sigue abierto.
		const auto answer = [&ws](const QJsonValue &ref) {
			ws->push(QJsonDocument(QJsonArray{QJsonValue::Null, ref, "phoenix", "phx_reply", QJsonObject{{"status", "ok"}}})
					 .toJson(QJsonDocument::Compact));
		};
		qsizetype answered = 0;
		const bool healthy = StarviosRig::until(
			[&] {
				const QStringList sent = beats();
				for (; answered < sent.size(); ++answered)
					answer(QJsonDocument::fromJson(sent[answered].toUtf8()).array()[1]);
				return answered >= 6 || ws->closed();
			},
			4000);
		QVERIFY(healthy);
		QVERIFY(!ws->closed());
		QVERIFY(!rig.socket(1));

		// Una respuesta a otro latido no cuenta: sin la suya, cierra y vuelve a conectar.
		answer("no-es-este");
		QVERIFY(StarviosRig::until([&] { return ws->closed(); }, 2000));
		QVERIFY(rig.waitSocket(1));
	}

	void starviosFailedHeartbeatReconnects()
	{
		StarviosRig rig;
		starvios::Timing t = StarviosRig::fastTiming();
		t.heartbeatMs = 30;
		rig.start(t);
		auto ws = rig.joined();
		QVERIFY(ws);
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("connected"); }));
		ws->failSends();
		QVERIFY(StarviosRig::until([&] { return ws->closed(); }, 2000));
		QVERIFY(rig.waitSocket(1));
	}

	void starviosChannelClosedOrFailedReconnects()
	{
		for (const char *event : {"phx_close", "phx_error"}) {
			StarviosRig rig;
			rig.start();
			auto ws = rig.joined();
			QVERIFY(ws);
			QVERIFY(StarviosRig::until([&] { return rig.hasStatus("connected"); }));
			// El de otro canal no afecta a este.
			ws->push(QJsonDocument(QJsonArray{QJsonValue::Null, QJsonValue::Null, "realtime:stream:otro", event, QJsonObject{}})
					 .toJson(QJsonDocument::Compact));
			ws->push(starviosMsg(chatRow("m1", "sigue")));
			QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
			QVERIFY(!rig.hasStatus("error"));
			ws->push(QJsonDocument(QJsonArray{QJsonValue::Null, QJsonValue::Null, "realtime:stream:s1", event, QJsonObject{}})
					 .toJson(QJsonDocument::Compact));
			QVERIFY(StarviosRig::until([&] { return rig.hasStatus("error:Starvios closed the chat channel"); }));
			QVERIFY(StarviosRig::until([&] { return ws->closed(); }));
			QVERIFY(rig.waitSocket(1));
		}
	}

	void starviosJoinTimeoutReconnects()
	{
		StarviosRig rig;
		starvios::Timing t = StarviosRig::fastTiming();
		t.joinTimeoutMs = 30;
		rig.start(t);
		auto ws = rig.waitSocket(0);
		QVERIFY(ws);
		QVERIFY(StarviosRig::until([&] { return ws->closed(); }));
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("error:Starvios didn't accept the connection"); }));
		QVERIFY(!rig.hasStatus("connected"));
		QVERIFY(rig.waitSocket(1));
	}

	void starviosStreamEndingWaitsWithoutError()
	{
		StarviosRig rig;
		starvios::Timing t = StarviosRig::fastTiming();
		t.discoveryMs = 30;
		rig.start(t);
		auto ws = rig.joined();
		QVERIFY(ws);
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("connected"); }));
		{
			std::lock_guard<std::mutex> lock(rig.mutex);
			rig.status = "ended";
		}
		QVERIFY(StarviosRig::until([&] { return ws->closed(); }));
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("waiting"); }));
		QVERIFY(!rig.hasStatus("error"));
		QVERIFY(!rig.socket(1));
	}

	void starviosMissingAuthorIsFetchedOnce()
	{
		StarviosRig rig;
		std::atomic<int> rowsOk{1};
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url.find("/rest/v1/live_chat_messages") == std::string::npos)
				return res;
			if (!rowsOk) {
				res.status = 500;
				return res;
			}
			res.status = 200;
			res.body = QJsonDocument(QJsonArray{chatRow("m1", "uno")}).toJson().toStdString();
			return res;
		};
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		ws->push(starviosMsg(chatRow("m1", "uno", {}, false)));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
		QCOMPARE(rig.postedAt(0)["author"].toString(), QString("Ana"));
		QCOMPARE(rig.requestCount("id=eq.m1"), 1);
		QVERIFY(rig.lastRequest("id=eq.m1").startsWith("GET "));
		// El siguiente mensaje de esa persona ya no necesita otra consulta.
		ws->push(starviosMsg(chatRow("m2", "dos", {}, false)));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 2; }));
		QCOMPARE(rig.postedAt(1)["author"].toString(), QString("Ana"));
		QCOMPARE(rig.requestCount("id=eq.m2"), 0);
		// Otra persona, y la consulta falla: etiqueta neutra y el socket sigue vivo.
		rowsOk = 0;
		QJsonObject stranger = chatRow("m3", "tres", {}, false);
		stranger.insert("user_id", "u2");
		ws->push(starviosMsg(stranger));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 3; }));
		QCOMPARE(rig.postedAt(2)["author"].toString(), QString("Viewer"));
		QCOMPARE(rig.postedAt(2)["authorKey"].toString(), QString("Author.Viewer"));
		QCOMPARE(firstText(rig.postedAt(2)), QString("tres"));
		QVERIFY(!rig.socket(1));
	}

	void starviosDiscardedLookupsAreNotLost()
	{
		std::atomic<bool> release{false};
		StarviosRig rig;
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url.find("/api/public/emotes") != std::string::npos) {
				// Mantiene ocupado el hilo de las consultas para que las siguientes queden en cola.
				StarviosRig::until([&] { return release.load(); }, 5000);
				res.status = 500;
			} else if (url.find("id=eq.n1") != std::string::npos) {
				res.status = 200;
				res.body = QJsonDocument(QJsonArray{chatRow("n1", "nuevo")}).toJson().toStdString();
			} else if (url.find("/rest/v1/live_chat_messages") != std::string::npos) {
				res.status = 200;
				res.body = "[]"; // las filas ya recordadas no vuelven en la consulta del hueco
			}
			return res;
		};
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		ws->push(starviosMsg(chatRow("m0", "hola :abc_d:")));
		QVERIFY(StarviosRig::until([&] { return rig.requestCount("/api/public/emotes") == 1; }));
		// Tantas consultas en cola como admite el conector, y el socket se cae antes de hacerlas.
		for (int i = 0; i < 16; ++i) {
			QJsonObject row = chatRow(QStringLiteral("q%1").arg(i), QStringLiteral("en cola %1").arg(i), {}, false);
			row.insert("user_id", QStringLiteral("espectador%1").arg(i)); // nadie conocido: todos necesitan consulta
			ws->push(starviosMsg(row));
		}
		ws->push(starviosMsg(chatRow("marca", "marca")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 2; }));
		QCOMPARE(rig.requestCount("id=eq."), 0);
		ws->close();
		release = true;
		// Cada mensaje en cola se muestra con la etiqueta neutra, sin esperar a la consulta.
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 18; }));
		for (int i = 0; i < 16; ++i) {
			const QJsonObject message = rig.postedAt(2 + i);
			QCOMPARE(firstText(message), QStringLiteral("en cola %1").arg(i));
			QCOMPARE(message["author"].toString(), QString("Viewer"));
			QVERIFY(!message["recovered"].toBool());
		}
		// Al caer el socket, el hilo de consultas puede alcanzar a empezar una de las que estaban en
		// cola antes de enterarse (no encuentra al autor y el mensaje sale igual con la etiqueta
		// neutra): como mucho una.
		QVERIFY(rig.requestCount("id=eq.") <= 1);
		// Lo descartado no gasta el cupo: en la sesión siguiente se sigue preguntando por el autor.
		auto second = rig.joined(1);
		QVERIFY(second);
		QJsonObject fresh = chatRow("n1", "nuevo", {}, false);
		fresh.insert("user_id", "u99");
		second->push(starviosMsg(fresh));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 19; }));
		QCOMPARE(rig.requestCount("id=eq.n1"), 1);
		QCOMPARE(rig.postedAt(18)["author"].toString(), QString("Ana"));
	}

	void starviosNothingIsPublishedAfterStop()
	{
		std::atomic<bool> release{false};
		StarviosRig rig;
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url.find("id=eq.") == std::string::npos)
				return res;
			StarviosRig::until([&] { return release.load(); }, 5000);
			res.status = 200;
			res.body = QJsonDocument(QJsonArray{chatRow("m1", "uno")}).toJson().toStdString();
			return res;
		};
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		// Una consulta en curso y otra en cola cuando se quita el chat.
		ws->push(starviosMsg(chatRow("m1", "uno", {}, false)));
		QVERIFY(StarviosRig::until([&] { return rig.requestCount("id=eq.m1") == 1; }));
		QJsonObject queued = chatRow("m2", "dos", {}, false);
		queued.insert("user_id", "u2");
		ws->push(starviosMsg(queued));
		ws->push(starviosMsg(chatRow("m3", "marca")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
		rig.connector->stop();
		release = true;
		rig.connector->join();
		QCOMPARE(rig.postedCount(), 1);
	}

	void starviosReconnectRecoversGap()
	{
		StarviosRig rig;
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url.find("/rest/v1/live_chat_messages") == std::string::npos)
				return res;
			res.status = 200;
			QJsonObject deleted = chatRow("m4", "borrado", "2026-01-02T03:04:07+00:00");
			deleted.insert("is_deleted", true);
			res.body = QJsonDocument(QJsonArray{chatRow("m1", "ya visto"),
							    chatRow("m2", "recuperado", "2026-01-02T03:04:06+00:00"),
							    deleted})
					   .toJson()
					   .toStdString();
			return res;
		};
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		QCOMPARE(rig.requestCount("live_chat_messages"), 0);
		ws->push(starviosMsg(chatRow("m1", "vivo", "2026-01-02T03:04:05.100000+00:00")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
		ws->close();
		auto second = rig.joined(1);
		QVERIFY(second);
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 2; }));
		const QJsonObject recovered = rig.postedAt(1);
		QCOMPARE(firstText(recovered), QString("recuperado"));
		QVERIFY(recovered["recovered"].toBool());
		QVERIFY(!rig.postedAt(0).contains("recovered"));
		const QString gap = rig.lastRequest("created_at=gt.");
		QVERIFY(gap.contains("stream_id=eq.s1"));
		QVERIFY(gap.contains("created_at=gt.2026-01-02T03%3A04%3A05.100000%2B00%3A00"));
		QVERIFY(gap.contains("limit=100"));
		QVERIFY(gap.contains("order=created_at.asc"));
		// Un directo nuevo no recupera lo del anterior: ni socket viejo ni historial.
		const int before = rig.requestCount("created_at=gt.");
		{
			std::lock_guard<std::mutex> lock(rig.mutex);
			rig.streamId = "s2";
		}
		second->close();
		auto third = rig.joined(2);
		QVERIFY(third);
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("connected"); }));
		const QJsonArray join = QJsonDocument::fromJson(third->sent().value(0).toUtf8()).array();
		QCOMPARE(join[2].toString(), QString("realtime:stream:s2"));
		QThread::msleep(50);
		QCOMPARE(rig.requestCount("created_at=gt."), before);
	}

	void starviosOfflineWaitsAndFollowsNewStream()
	{
		StarviosRig rig;
		rig.status = "ended";
		rig.start();
		QVERIFY(StarviosRig::until([&] { return rig.hasStatus("waiting"); }));
		QVERIFY(!rig.socket(0));
		{
			std::lock_guard<std::mutex> lock(rig.mutex);
			rig.status = "live";
		}
		QVERIFY(rig.joined());
	}

	void starviosStreamChangeMovesTheSocket()
	{
		StarviosRig rig;
		starvios::Timing t = StarviosRig::fastTiming();
		t.discoveryMs = 30;
		rig.start(t);
		auto ws = rig.joined();
		QVERIFY(ws);
		{
			std::lock_guard<std::mutex> lock(rig.mutex);
			rig.streamId = "s2";
		}
		auto second = rig.waitSocket(1);
		QVERIFY(second);
		QVERIFY(StarviosRig::until([&] { return !second->sent().isEmpty(); }));
		QCOMPARE(QJsonDocument::fromJson(second->sent().value(0).toUtf8()).array()[2].toString(),
			 QString("realtime:stream:s2"));
	}

	void starviosRecoversRotatedKey()
	{
		StarviosRig rig;
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url == "https://starvios.com/") {
				res.status = 200;
				res.body = fixture(13);
			} else if (url == "https://starvios.com/assets/client-D8x_9-q.js") {
				res.status = 200;
				res.body = fixture(14);
			}
			return res;
		};
		rig.start();
		auto ws = rig.waitSocket(0);
		QVERIFY(ws);
		QVERIFY(StarviosRig::until([&] { return !ws->sent().isEmpty(); }));
		const QJsonArray join = QJsonDocument::fromJson(ws->sent().value(0).toUtf8()).array();
		ws->push(QJsonDocument(QJsonArray{join[0], join[1], join[2], "phx_reply",
						  QJsonObject{{"status", "error"}, {"response", QJsonObject{{"reason", "bad key"}}}}})
				 .toJson(QJsonDocument::Compact));
		auto second = rig.waitSocket(1);
		QVERIFY(second);
		QCOMPARE(QString::fromStdString(second->url),
			 QString("wss://abcdefgh.supabase.co/realtime/v1/websocket?apikey=sb_publishable_Nueva-Clave_123&vsn=2.0.0"));
		QCOMPARE(rig.requestCount("https://starvios.com/assets/client-"), 1);
	}

	void starviosRotationDoesNotLoop()
	{
		StarviosRig rig;
		rig.start();
		for (int i = 0; i < 2; ++i) {
			auto ws = rig.waitSocket(i);
			QVERIFY(ws);
			QVERIFY(StarviosRig::until([&] { return !ws->sent().isEmpty(); }));
			const QJsonArray join = QJsonDocument::fromJson(ws->sent().value(0).toUtf8()).array();
			ws->push(QJsonDocument(QJsonArray{join[0], join[1], join[2], "phx_reply", QJsonObject{{"status", "error"}}})
					 .toJson(QJsonDocument::Compact));
		}
		QVERIFY(rig.waitSocket(2));
		// Dos rechazos, pero la portada se consulta una sola vez; el error llega al usuario sin la clave.
		QVERIFY(rig.hasStatus("error:"));
		std::lock_guard<std::mutex> lock(rig.mutex);
		QCOMPARE(int(rig.requests.count("GET https://starvios.com/")), 1);
		for (const QString &s : rig.statuses)
			QVERIFY(!s.contains("sb_publishable_"));
	}

	void starviosEmotesLoadOnceWithoutBlocking()
	{
		StarviosRig rig;
		std::atomic<bool> release{false};
		rig.extra = [&](const std::string &url, const std::string &) {
			net::Response res;
			if (url == "https://starvios.com/api/public/emotes") {
				StarviosRig::until([&] { return release.load(); });
				res.status = 200;
				res.body = fixture(12);
			}
			return res;
		};
		rig.start();
		auto ws = rig.joined();
		QVERIFY(ws);
		ws->push(starviosMsg(chatRow("m0", "sin codigos")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 1; }));
		QCOMPARE(rig.requestCount("api/public/emotes"), 0);
		// El catálogo tarda, pero el mensaje no espera: de momento va como texto.
		ws->push(starviosMsg(chatRow("m1", "a :abc_d:")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 2; }));
		QCOMPARE(firstText(rig.postedAt(1)), QString("a :abc_d:"));
		ws->push(starviosMsg(chatRow("m2", "b :abc_d:")));
		QVERIFY(StarviosRig::until([&] { return rig.postedCount() == 3; }));
		release = true;
		QVERIFY(StarviosRig::until([&] {
			ws->push(starviosMsg(chatRow(QString::number(rig.postedCount() + 10), ":abc_d:")));
			return rig.postedAt(rig.postedCount() - 1)["parts"].toArray()[0].toObject()["type"].toString() == "emote";
		}));
		QCOMPARE(rig.requestCount("api/public/emotes"), 1);
	}

	void starviosCheckLiveReadsViewers()
	{
		StarviosRig rig;
		std::mutex bodyMutex;
		std::string body;
		rig.extra = [&](const std::string &url, const std::string &sent) {
			net::Response res;
			if (url.find("/rest/v1/rpc/live_viewer_counts") != std::string::npos) {
				std::lock_guard<std::mutex> lock(bodyMutex);
				body = sent;
				res.status = 200;
				res.body = "[{\"stream_id\":\"s1\",\"viewers\":42}]";
			}
			return res;
		};
		const LiveResult r = starvios::checkLive("ana_test");
		QCOMPARE(r.live, 1);
		QCOMPARE(r.viewers, 42);
		QCOMPARE(QJsonDocument::fromJson(QByteArray::fromStdString(body)).object()["_stream_ids"].toArray()[0].toString(),
			 QString("s1"));
		QCOMPARE(rig.lastRequest("discovery"),
			 QString("GET https://starvios.com/api/public/discovery?kind=channel&username=ana_test"));
		SourceInfo info;
		QString error;
		QVERIFY(parseEntry("starvios:ana_test", info, error));
		QCOMPARE(checkLive(info).live, 1);
		QCOMPARE(createConnector(info, {}, {}) != nullptr, true);
	}

	void parseEntries()
	{
		QCOMPARE(entry("twitch:MiCanal").key, QString("twitch:micanal"));
		QCOMPARE(entry("kick:Canal").channel, QString("canal"));
		QCOMPARE(entry("kick:canal#1234").extra, QString("1234"));
		QCOMPARE(entry("youtube:@Canal").channel, QString("@Canal"));
		QCOMPARE(entry("youtube:Canal").channel, QString("@Canal"));
		QCOMPARE(entry("yt:UCabcdefghijklmnopqrstuv").channel, QString("UCabcdefghijklmnopqrstuv"));
		QCOMPARE(entry("https://www.twitch.tv/MiCanal").channel, QString("micanal"));
		QCOMPARE(entry("https://kick.com/canal").platform, QString("kick"));
		QCOMPARE(entry("https://www.youtube.com/@Canal").channel, QString("@Canal"));
		SourceInfo v = entry("https://www.youtube.com/watch?v=dQw4w9WgXcQ");
		QCOMPARE(v.channel, QString("dQw4w9WgXcQ"));
		QVERIFY(v.videoFixed);
		QCOMPARE(entry("https://youtu.be/dQw4w9WgXcQ").extra, QString("dQw4w9WgXcQ"));
		QCOMPARE(entry("youtube.com/live/dQw4w9WgXcQ").extra, QString("dQw4w9WgXcQ"));
		QCOMPARE(entry("tiktok:@Mi.Canal").key, QString("tiktok:@mi.canal"));
		QCOMPARE(entry("tiktok:mi_canal").channel, QString("@mi_canal"));
		QCOMPARE(entry("https://www.tiktok.com/@MiCanal/live").channel, QString("@micanal"));

		SourceInfo s;
		QString error;
		for (const char *bad : {"canal", "facebook:x", "twitch:", "", "tiktok:mal nombre", "tiktok:@"})
			QVERIFY2(!parseEntry(bad, s, error), bad);
	}

	// Validation reports a code (translated by the UI) plus the offending text.
	void entryErrorCodes()
	{
		auto code = [](const QString &text, QString *arg = nullptr) {
			SourceInfo s;
			EntryError error = EntryError::None;
			QString detail;
			parseEntry(text, s, error, detail);
			if (arg)
				*arg = detail;
			return error;
		};
		QCOMPARE(code("twitch:ok"), EntryError::None);
		QCOMPARE(code("   "), EntryError::Empty);
		QString arg;
		QCOMPARE(code("canal", &arg), EntryError::Format);
		QCOMPARE(arg, QString("canal"));
		QCOMPARE(code("twitch:"), EntryError::Format);
		QCOMPARE(code("facebook:x", &arg), EntryError::Platform);
		QCOMPARE(arg, QString("facebook"));
		QCOMPARE(code("tiktok:mal nombre", &arg), EntryError::TikTokUser);
		QCOMPARE(arg, QString("mal nombre"));
		QCOMPARE(code("starvios:ab"), EntryError::StarviosUser);
		// Twitch and Kick names: a typo with spaces or symbols is caught before looking it up.
		QCOMPARE(code("twitch:mal nombre", &arg), EntryError::TwitchUser);
		QCOMPARE(arg, QString("mal nombre"));
		QCOMPARE(code("twitch:#a/b"), EntryError::TwitchUser);
		QCOMPARE(code("https://twitch.tv/mal%20x"), EntryError::TwitchUser);
		QCOMPARE(code("twitch:#Mi_Canal"), EntryError::None);
		QCOMPARE(code("kick:mal nombre"), EntryError::KickUser);
		QCOMPARE(code("https://kick.com/a.b"), EntryError::KickUser);
		QCOMPARE(code("kick:mi-canal_2#123"), EntryError::None);
		QCOMPARE(code("https://www.youtube.com/feed"), EntryError::YouTubeUrl);
		QCOMPARE(code("https://starvios.com/clip/abc"), EntryError::StarviosUrl);
		// Every error has its own translation key.
		QSet<QString> keys;
		for (EntryError e : {EntryError::Empty, EntryError::Format, EntryError::Platform, EntryError::TwitchUser,
				     EntryError::KickUser, EntryError::TikTokUser, EntryError::StarviosUser,
				     EntryError::YouTubeUrl, EntryError::StarviosUrl}) {
			const QString key = QString::fromLatin1(entryErrorKey(e));
			QVERIFY(key.startsWith("Entry.Error."));
			keys.insert(key);
		}
		QCOMPARE(keys.size(), 9);
		QVERIFY(entryErrorKey(EntryError::None) == nullptr);
		// The text overload still explains the problem (logs, tests).
		SourceInfo s;
		QString text;
		QVERIFY(!parseEntry("facebook:x", s, text));
		QVERIFY(text.contains("facebook"));
	}

	// The assistant preselects the platform from OBS's streaming service (Settings → Stream).
	void platformFromStreamingService()
	{
		QCOMPARE(platformForService("Twitch"), QString("twitch"));
		QCOMPARE(platformForService("YouTube - RTMPS"), QString("youtube"));
		QCOMPARE(platformForService("YouTube - HLS"), QString("youtube"));
		QCOMPARE(platformForService("Kick"), QString("kick"));
		QCOMPARE(platformForService("TikTok LIVE"), QString("tiktok"));
		QCOMPARE(platformForService("Starvios"), QString("starvios"));
		QCOMPARE(platformForService("kick.com"), QString("kick")); // case and extra words do not matter
		QCOMPARE(platformForService("Restream.io"), QString("twitch")); // multistream services: the default
		QCOMPARE(platformForService("Custom"), QString("twitch"));
		QCOMPARE(platformForService(""), QString("twitch"));
	}

	// What the user typed in the settings dialog: a platform prefix or URL is kept, anything else
	// belongs to the platform picked in the list. Only known platform names count as a prefix.
	void entryFromInputText()
	{
		QCOMPARE(entryFromInput("micanal", "twitch"), QString("twitch:micanal"));
		QCOMPARE(entryFromInput("  @canal ", "youtube"), QString("youtube:@canal"));
		QCOMPARE(entryFromInput("kick:otro", "twitch"), QString("kick:otro"));
		QCOMPARE(entryFromInput("YT:@canal", "twitch"), QString("YT:@canal"));
		QCOMPARE(entryFromInput("demo:demo", "twitch"), QString("demo:demo"));
		QCOMPARE(entryFromInput("https://kick.com/canal", "twitch"), QString("https://kick.com/canal"));
		QCOMPARE(entryFromInput("twitch.tv/canal", "kick"), QString("twitch.tv/canal"));
		QCOMPARE(entryFromInput("youtu.be/dQw4w9WgXcQ", "kick"), QString("youtu.be/dQw4w9WgXcQ"));
		QCOMPARE(entryFromInput("www.starvios.com/ana_test", "kick"), QString("www.starvios.com/ana_test"));
		// Kick's manual chat id is not a prefix.
		QCOMPARE(entryFromInput("canal#123", "kick"), QString("kick:canal#123"));
		// An unknown word before ":" is still an explicit platform, so the user hears it is unsupported.
		QCOMPARE(entryFromInput("facebook:x", "twitch"), QString("facebook:x"));
		QCOMPARE(entryFromInput("", "twitch"), QString());
		QVERIFY(isDemo(entry("demo:demo")));
		QVERIFY(!isDemo(entry("twitch:demo")));
	}

	// config.json: "chats" keeps the user's order; paused chats are listed in "disabled".
	void chatConfigCompat()
	{
		// A config written by earlier versions loads as before: every chat enabled, same order.
		const QJsonObject old = QJsonDocument::fromJson(
			"{\"chats\":[\"twitch:uno\",\"https://kick.com/dos\",\"youtube:@tres\"],\"mode\":\"always\","
			"\"filters\":{\"hiddenUsers\":[\"Nightbot\"]}}").object();
		const QList<ChatEntry> loaded = chatEntriesFromJson(old);
		QCOMPARE(loaded.size(), 3);
		QCOMPARE(loaded[0].entry, QString("twitch:uno"));
		QCOMPARE(loaded[1].entry, QString("https://kick.com/dos"));
		QCOMPARE(loaded[2].entry, QString("youtube:@tres"));
		for (const ChatEntry &e : loaded)
			QVERIFY(e.enabled);
		// Writing it back without changes produces the same keys: no "disabled" list appears.
		QJsonObject same = old;
		chatEntriesToJson(loaded, same);
		QCOMPARE(same, old);

		// Objects without "enabled" count as enabled; blanks are dropped.
		const QJsonObject objects = QJsonDocument::fromJson(
			"{\"chats\":[{\"entry\":\"twitch:a\"},{\"entry\":\"kick:b\",\"enabled\":false},\"  \",\"\"]}")
						    .object();
		const QList<ChatEntry> fromObjects = chatEntriesFromJson(objects);
		QCOMPARE(fromObjects.size(), 2);
		QVERIFY(fromObjects[0].enabled);
		QVERIFY(!fromObjects[1].enabled);

		// Round trip keeps order and the paused ones, and other keys stay untouched.
		const QList<ChatEntry> list{{"kick:b", true}, {"twitch:a", false}, {"youtube:@c", true}};
		QJsonObject cfg{{"mode", "auto"}, {"wizardShown", true}};
		chatEntriesToJson(list, cfg);
		QCOMPARE(cfg.value("chats").toArray(), (QJsonArray{"kick:b", "twitch:a", "youtube:@c"}));
		QCOMPARE(cfg.value("disabled").toArray(), (QJsonArray{"twitch:a"}));
		QCOMPARE(cfg.value("wizardShown").toBool(), true);
		QCOMPARE(chatEntriesFromJson(cfg), list);
		// Enabling it again removes the list.
		chatEntriesToJson({{"kick:b", true}}, cfg);
		QVERIFY(!cfg.contains("disabled"));
	}

	// Which sources ChatManager connects, in the order the user chose; demo goes last.
	void sourcePlan()
	{
		const QList<ChatEntry> list{{"youtube:@c", true}, {"twitch:a", true}, {"kick:b", false},
					    {"twitch:A", true}, {"facebook:x", true}};
		const SourcePlan plan = planSources(list, true);
		QStringList keys;
		for (const SourceInfo &s : plan.sources)
			keys << s.key;
		QCOMPARE(keys, (QStringList{"youtube:@c", "twitch:a", "demo:demo"}));
		QCOMPARE(plan.errors.size(), 1);
		QCOMPARE(plan.errors[0].code, EntryError::Platform);
		QCOMPARE(plan.errors[0].arg, QString("facebook"));
		QCOMPARE(planSources({}, false).sources.size(), size_t(0));
	}

	// One global "test messages" switch in config.json. Scenes saved by older versions carry a
	// per-source "preview": the first one set by hand turns the switch on, once.
	void testMessagesSwitchAndLegacyPreview()
	{
		QJsonObject cfg;
		QVERIFY(!testMessagesEnabled(cfg)); // never decided: off
		cfg.insert("testMessages", true);
		QVERIFY(testMessagesEnabled(cfg));
		cfg.insert("testMessages", false);
		QVERIFY(!testMessagesEnabled(cfg));

		QJsonObject fresh;
		QVERIFY(!adoptLegacyPreview(fresh, false)); // a source with preview off decides nothing
		QVERIFY(!fresh.contains("testMessages"));
		QVERIFY(adoptLegacyPreview(fresh, true));
		QVERIFY(testMessagesEnabled(fresh));
		QVERIFY(!adoptLegacyPreview(fresh, true)); // already decided: no change

		QJsonObject off{{"testMessages", false}};
		QVERIFY(!adoptLegacyPreview(off, true)); // the user's choice wins over old scenes
		QVERIFY(!testMessagesEnabled(off));
	}

	void twitchMessage()
	{
		const QString line = "@badge-info=subscriber/8;badges=broadcaster/1,subscriber/6;color=#0D4200;"
				     "display-name=Mi\\sCanal;emotes=25:0-4,11-15;id=abc-1 "
				     ":micanal!micanal@micanal.tmi.twitch.tv PRIVMSG #micanal :Kappa hola Kappa";
		twitch::IrcMessage irc = twitch::parseIrc(line);
		QCOMPARE(irc.command, QString("PRIVMSG"));
		QCOMPARE(irc.params, QStringList({"#micanal", "Kappa hola Kappa"}));
		QJsonObject m = twitch::toMessage(irc, "micanal");
		QCOMPARE(m["author"].toString(), QString("Mi Canal"));
		QCOMPARE(m["badges"].toArray(), QJsonArray({"owner", "subscriber"}));
		QJsonArray parts = m["parts"].toArray();
		QCOMPARE(parts.size(), 3);
		QCOMPARE(parts[0].toObject()["type"].toString(), QString("emote"));
		QCOMPARE(parts[1].toObject()["text"].toString(), QString(" hola "));
		QCOMPARE(m["id"].toString(), QString("abc-1"));
	}

	void twitchBadgeImagesRepliesAndFirst()
	{
		const twitch::BadgeSet global = twitch::parseBadgeSet(QJsonArray{
			QJsonObject{{"setID", "moderator"}, {"version", "1"}, {"title", "Moderator"}, {"imageURL", "https://cdn/mod"}},
			QJsonObject{{"setID", "subscriber"}, {"version", "12"}, {"title", "1-Year Sub"}, {"imageURL", "https://cdn/gsub"}},
			QJsonObject{{"setID", "miami-chain"}, {"version", "1"}, {"title", "Miami Chain"}, {"imageURL", "https://cdn/miami"}},
			QJsonObject{{"setID", "bad"}, {"version", "1"}, {"title", "x"}, {"imageURL", "http://insecure"}},
		});
		QCOMPARE(global.size(), qsizetype(3));
		// El canal manda sobre las globales (su propia insignia de suscriptor).
		const twitch::BadgeSet channel = twitch::parseBadgeSet(QJsonArray{
			QJsonObject{{"setID", "subscriber"}, {"version", "12"}, {"title", "Sub del canal"}, {"imageURL", "https://cdn/csub"}}});
		const QJsonArray images = twitch::badgeImages("moderator/1,subscriber/12,miami-chain/1,unknown/1", channel, global);
		QCOMPARE(images.size(), qsizetype(3));
		QCOMPARE(images[0].toObject()["role"].toString(), QString("moderator"));
		QCOMPARE(images[1].toObject()["url"].toString(), QString("https://cdn/csub"));
		QCOMPARE(images[1].toObject()["role"].toString(), QString("subscriber"));
		QVERIFY(!images[2].toObject().contains("role")); // de evento: sin rol

		// Respuesta: el "@autor " del principio sobra (se ve en la línea de la respuesta).
		// Un GIF de GIPHY: el texto entre corchetes pasa a ser la imagen.
		const QJsonObject gif = twitch::toMessage(
			twitch::parseIrc(
				"@display-name=Page6atr;emotes=;gifs=0-30|f5XoT6Bf0Vj8RqEP5p|https://media0.giphy.com/media/"
				"f5XoT6Bf0Vj8RqEP5p/giphy.gif?cid=095d&ep=v1_gifs_search&rid=giphy.gif&ct=g;id=g1 "
				":page6atr!page6atr@page6atr.tmi.twitch.tv PRIVMSG #c :[The Best Crown GIF by TV Land]"),
			"c");
		QCOMPARE(gif["parts"].toArray().size(), 1);
		QCOMPARE(gif["parts"][0]["type"].toString(), QString("emote"));
		QVERIFY(gif["parts"][0]["gif"].toBool());
		QCOMPARE(gif["parts"][0]["name"].toString(), QString("[The Best Crown GIF by TV Land]"));
		QVERIFY(gif["parts"][0]["url"].toString().startsWith("https://media0.giphy.com/media/f5XoT6Bf0Vj8RqEP5p/"));
		// Una dirección que no es de GIPHY se queda como texto.
		const QJsonObject fake = twitch::toMessage(
			twitch::parseIrc("@display-name=X;emotes=;gifs=0-4|a|https://evil.example/giphy.com/a.gif;id=g2 "
					     ":x!x@x.tmi.twitch.tv PRIVMSG #c :[GIF]"),
			"c");
		QCOMPARE(fake["parts"][0]["type"].toString(), QString("text"));
		const QJsonObject reply = twitch::toMessage(
			twitch::parseIrc("@badges=moderator/1;display-name=Leo;first-msg=1;id=r1;reply-parent-display-name=Ana;"
					 "reply-parent-msg-body=¿qué\\sjuego\\ses?;reply-parent-user-login=ana "
					 ":leo!leo@leo.tmi.twitch.tv PRIVMSG #c :@ana es GTA"),
			"c", &channel, &global);
		QCOMPARE(reply["reply"].toObject()["author"].toString(), QString("Ana"));
		QCOMPARE(reply["reply"].toObject()["text"].toString(), QString::fromUtf8("¿qué juego es?"));
		QCOMPARE(reply["parts"].toArray()[0].toObject()["text"].toString(), QString("es GTA"));
		QVERIFY(reply["first"].toBool());
		QCOMPARE(reply["badgeImages"].toArray().size(), qsizetype(1));
		// Sin conjuntos de insignias no hay imágenes; sin respuesta ni primer mensaje, nada de eso.
		const QJsonObject plain = twitch::toMessage(twitch::parseIrc("@badges=moderator/1 :u!u@u PRIVMSG #c :hola"), "c");
		QVERIFY(!plain.contains("badgeImages") && !plain.contains("reply") && !plain.contains("first"));

		// Anuncio: su color.
		const QJsonObject announce = twitch::toMessage(
			twitch::parseIrc("@display-name=Mod;msg-id=announcement;msg-param-color=GREEN;system-msg= "
					 ":tmi.twitch.tv USERNOTICE #c :aviso"),
			"c");
		QCOMPARE(announce["accent"].toString(), QString("#00db84"));
		QCOMPARE(twitch::announcementColor("PRIMARY"), QString("#9146ff"));

		QCOMPARE(twitch::roomModes({{"subs-only", "1"}, {"followers-only", "10"}, {"slow", "30"}, {"emote-only", "0"}}),
			 QStringList({"subs", "followers:10", "slow:30"}));
		QCOMPARE(twitch::roomModes({{"followers-only", "-1"}, {"slow", "0"}}), QStringList());
	}

	void profilePictures()
	{
		// YouTube la manda con el mensaje: la miniatura más grande.
		const QJsonObject yt = youtube::toMessage(
			QJsonObject{{"addChatItemAction",
				     QJsonObject{{"item",
						  QJsonObject{{"liveChatTextMessageRenderer",
							       QJsonObject{{"id", "y1"},
									   {"authorName", QJsonObject{{"simpleText", "Ana"}}},
									   {"authorPhoto",
									    QJsonObject{{"thumbnails",
											 QJsonArray{QJsonObject{{"url", "https://yt/s32"}},
												    QJsonObject{{"url", "https://yt/s64"}}}}}},
									   {"message",
									    QJsonObject{{"runs", QJsonArray{QJsonObject{{"text", "hola"}}}}}}}}}}}}},
			"@c");
		QCOMPARE(yt["avatar"].toString(), QString("https://yt/s64"));
		QVERIFY(avatarKey(yt).isEmpty()); // ya la trae: nada que consultar

		// Starvios: la de la cuenta de Google vale; una dirección cualquiera, no.
		QJsonObject row = chatRow("m9", "hola");
		row.insert("profiles", QJsonObject{{"username", "ana"}, {"avatar_url", "https://lh3.googleusercontent.com/a/x=s96-c"}});
		QCOMPARE(starvios::toMessage(row, "c")["avatar"].toString(), QString("https://lh3.googleusercontent.com/a/x=s96-c"));
		row.insert("profiles", QJsonObject{{"username", "ana"}, {"avatar_url", "https://evil.example/a.png"}});
		QVERIFY(!starvios::toMessage(row, "c").contains("avatar"));

		// Twitch y Kick: se consulta aparte, por id o por slug.
		const QJsonObject tw = twitch::toMessage(
			twitch::parseIrc("@display-name=Ana;user-id=55;id=t1 :ana!ana@ana.tmi.twitch.tv PRIVMSG #c :hola"), "c");
		QCOMPARE(avatarKey(tw), QString("twitch:55"));
		const QJsonObject kk = kick::toMessage(
			QJsonObject{{"id", "k1"}, {"content", "hola"},
				    {"sender", QJsonObject{{"id", 7}, {"username", "Ana_Test"}, {"identity", QJsonObject{}}}}},
			"c", {});
		QCOMPARE(avatarKey(kk), QString("kick:ana-test"));
		QJsonObject odd = kk;
		odd.insert("login", "../x");
		QVERIFY(avatarKey(odd).isEmpty());
		QJsonObject demo = tw;
		demo.insert("channel", "demo");
		QVERIFY(avatarKey(demo).isEmpty());

		const QHash<QString, QString> found = twitch::avatarsFromGql(QJsonObject{
			{"data", QJsonObject{{"users", QJsonArray{QJsonObject{{"id", "55"}, {"profileImageURL", "https://cdn/a.png"}},
								  QJsonValue::Null,
								  QJsonObject{{"id", "56"}, {"profileImageURL", "javascript:x"}}}}}}});
		QCOMPARE(found.size(), 1);
		QCOMPARE(found.value("55"), QString("https://cdn/a.png"));
	}

	void kickBadgesRepliesAndEvents()
	{
		const kick::SubscriberBadges subs = kick::parseSubscriberBadges(QJsonArray{
			QJsonObject{{"months", 6}, {"badge_image", QJsonObject{{"src", "https://files.kick.com/sub6.png"}}}},
			QJsonObject{{"months", 1}, {"badge_image", QJsonObject{{"src", "https://files.kick.com/sub1.png"}}}},
		});
		QCOMPARE(subs.first().first, 1);
		const QJsonObject data = QJsonDocument::fromJson(fixture(20))
						 .object();
		const QJsonObject m = kick::toMessage(data, "c", subs);
		const QJsonArray images = m["badgeImages"].toArray();
		QCOMPARE(images.size(), qsizetype(3));
		QCOMPARE(images[0].toObject()["url"].toString(), QString("https://files.kick.com/sub6.png")); // 8 meses → la de 6
		QCOMPARE(images[0].toObject()["role"].toString(), QString("subscriber"));
		QCOMPARE(images[1].toObject()["title"].toString(), QString("level 24"));
		QCOMPARE(m["reply"].toObject()["author"].toString(), QString("Ana"));
		QCOMPARE(m["reply"].toObject()["text"].toString(), QString("hola hey"));

		const QJsonObject reward = kick::toEventMessage(
			"RewardRedeemedEvent",
			QJsonObject{{"reward_title", "Hidratarse"}, {"username", "Eva"}, {"user_id", 9},
				    {"user_input", "ya"}, {"reward_background_color", "#FFC466"}},
			"c");
		QCOMPARE(reward["kind"].toString(), QString("highlight"));
		QCOMPARE(reward["author"].toString(), QString("Eva"));
		QCOMPARE(reward["system"].toString(), QString("Eva redeemed Hidratarse"));
		QCOMPARE(reward["accent"].toString(), QString("#ffc466"));
		QCOMPARE(reward["parts"].toArray()[0].toObject()["text"].toString(), QString("ya"));

		const QJsonObject kicks = kick::toEventMessage(
			"KicksGifted",
			QJsonDocument::fromJson(fixture(21)).object(),
			"c");
		QCOMPARE(kicks["amount"].toString(), QString("10 KICKS"));
		QCOMPARE(kicks["system"].toString(), QString("Beto sent Hype"));
		QCOMPARE(kicks["id"].toString(), QString("g1"));
		QVERIFY(kick::toEventMessage("App\\Events\\Nada", {}, "c").isEmpty());
		QCOMPARE(kick::toEventMessage("App\\Events\\GiftedSubscriptionsEvent",
					      QJsonObject{{"gifter_username", "Rey"}, {"gifted_usernames", QJsonArray{"a", "b", "c"}}}, "c")["system"]
				 .toString(),
			 QString("Rey gifted 3 subs"));

		const QJsonObject prediction = kick::toPrediction(QJsonDocument::fromJson(fixture(22)).object());
		QVERIFY(chat::isChatEvent(prediction));
		QCOMPARE(prediction["kind"].toString(), QString("prediction"));
		QCOMPARE(prediction["options"].toArray()[0].toObject()["percent"].toDouble(), 75.0);
		QVERIFY(!prediction["closed"].toBool());
		QVERIFY(kick::toPrediction(QJsonObject{{"prediction", QJsonObject{{"id", "p1"}, {"state", "CANCELLED"}}}})["remove"].toBool());
		QVERIFY(kick::toPrediction({}).isEmpty());
	}

	void youtubeBadgesPollsAndPinned()
	{
		const QJsonObject action = QJsonDocument::fromJson(fixture(23))
					   .object();
		const QJsonObject m = youtube::toMessage(action, "@c");
		QCOMPARE(m["badges"].toArray(), (QJsonArray{"member", "moderator"}));
		QCOMPARE(m["badgeImages"].toArray().size(), qsizetype(1));
		QCOMPARE(m["badgeImages"].toArray()[0].toObject()["url"].toString(), QString("https://yt3.ggpht.com/a=s32"));
		QCOMPARE(m["badgeImages"].toArray()[0].toObject()["role"].toString(), QString("member"));

		const QJsonObject poll = youtube::toChatEvent(QJsonDocument::fromJson(fixture(24))
							      .object(),
						      "@c");
		QCOMPARE(poll["type"].toString(), QString("poll"));
		QCOMPARE(poll["title"].toString(), QString::fromUtf8("¿Qué vemos?"));
		QCOMPARE(poll["total"].toString(), QString("1149 votos"));
		QCOMPARE(poll["options"].toArray()[0].toObject()["percent"].toDouble(), 39.0);
		QCOMPARE(poll["options"].toArray()[1].toObject()["percent"].toDouble(), 61.0);
		QVERIFY(youtube::toChatEvent(QJsonObject{{"closeLiveChatActionPanelAction", QJsonObject{}}}, "@c")["remove"].toBool());

		const QJsonObject banner{{"addBannerToLiveChatCommand",
					  QJsonObject{{"bannerRenderer",
						       QJsonObject{{"liveChatBannerRenderer",
								    QJsonObject{{"bannerType", "LIVE_CHAT_BANNER_TYPE_PINNED_MESSAGE"},
										{"contents", action["addChatItemAction"].toObject()["item"]}}}}}}}};
		const QJsonObject pinned = youtube::toChatEvent(banner, "@c");
		QCOMPARE(pinned["type"].toString(), QString("pinned"));
		QCOMPARE(pinned["message"].toObject()["author"].toString(), QString("Marta"));
		QVERIFY(youtube::toChatEvent(QJsonObject{{"removeBannerForLiveChatCommand", QJsonObject{}}}, "@c")["remove"].toBool());
		QVERIFY(youtube::toChatEvent(QJsonObject{{"otraCosa", QJsonObject{}}}, "@c").isEmpty());

		const QString page = QStringLiteral("<script>window[\"ytInitialData\"] = %1;</script>")
					     .arg(QString::fromUtf8(QJsonDocument(QJsonObject{
						     {"x", QJsonObject{{"liveChatBannerRenderer", banner["addBannerToLiveChatCommand"]
											   .toObject()["bannerRenderer"]
											   .toObject()["liveChatBannerRenderer"]}}}})
										.toJson(QJsonDocument::Compact)));
		QCOMPARE(youtube::eventsFromPage(page, "@c").size(), qsizetype(1));
	}

	void starviosBadgesRepliesAndPolls()
	{
		const QJsonObject row = QJsonDocument::fromJson(fixture(25)).object();
		const QJsonObject m = starvios::toMessage(row, "c");
		QCOMPARE(m["badgeImages"].toArray().size(), qsizetype(2));
		QVERIFY(m["badgeImages"].toArray()[0].toObject()["url"].toString().startsWith("https://starvios.com/__l5e/"));
		QCOMPARE(m["reply"].toObject()["author"].toString(), QString("Ana"));
		QCOMPARE(m["reply"].toObject()["text"].toString(), QString::fromUtf8("¿vamos?"));

		const qint64 now = QDateTime(QDate(2026, 11, 30), QTime(12, 0), Qt::UTC).toMSecsSinceEpoch();
		const QJsonObject poll = starvios::interactiveEvent(
			QJsonDocument::fromJson(fixture(26)).object(),
			now);
		QCOMPARE(poll["kind"].toString(), QString("poll"));
		QCOMPARE(poll["options"].toArray()[0].toObject()["percent"].toDouble(), 75.0);
		QVERIFY(!poll["closed"].toBool());
		const QJsonObject ended = starvios::interactiveEvent(
			QJsonDocument::fromJson(fixture(27)).object(),
			now);
		QVERIFY(ended["closed"].toBool());
		const QJsonObject prediction = starvios::interactiveEvent(
			QJsonDocument::fromJson(fixture(28)).object(),
			now);
		QCOMPARE(prediction["kind"].toString(), QString("prediction"));
		QCOMPARE(prediction["options"].toArray()[1].toObject()["percent"].toDouble(), 75.0);
		QVERIFY(prediction["closed"].toBool());
		QVERIFY(starvios::interactiveEvent(QJsonObject{{"poll", QJsonValue::Null}, {"prediction", QJsonValue::Null}}, now)["remove"]
				.toBool());
	}

	void thirdPartyEmotes()
	{
		const emotes::Map seven = emotes::parse7tv(QJsonObject{{"emote_set", QJsonObject{{"emotes", QJsonArray{
			QJsonObject{{"id", "01FCY771D800007PQ2DF3GDTN6"}, {"name", "KEKW"}},
			QJsonObject{{"id", "../x"}, {"name", "Malo"}},
			QJsonObject{{"id", "01FCY771D800007PQ2DF3GDTN7"}, {"name", "con espacio"}}}}}}});
		QCOMPARE(seven.size(), qsizetype(1));
		QCOMPARE(seven.value("KEKW"), QString("https://cdn.7tv.app/emote/01FCY771D800007PQ2DF3GDTN6/2x.webp"));

		const QJsonArray list{QJsonObject{{"id", "54fa8f1401e468494b85b537"}, {"code", ":tf:"}},
				      QJsonObject{{"id", "no-hex"}, {"code", "Malo"}}};
		QCOMPARE(emotes::parseBttv(list).value(":tf:"), QString("https://cdn.betterttv.net/emote/54fa8f1401e468494b85b537/2x"));
		QCOMPARE(emotes::parseBttv(list).size(), qsizetype(1));
		QCOMPARE(emotes::parseBttv(QJsonObject{{"channelEmotes", list}, {"sharedEmotes", QJsonArray{}}}).size(), qsizetype(1));

		const QJsonObject emote{{"name", "ZrehplaR"}, {"urls", QJsonObject{{"1", "https://cdn.frankerfacez.com/emote/9/1"},
										 {"2", "https://cdn.frankerfacez.com/emote/9/2"}}}};
		const QJsonObject other{{"name", "Fuera"}, {"urls", QJsonObject{{"1", "https://evil.example/1"}}}};
		const QJsonObject ffz{{"default_sets", QJsonArray{3}},
				      {"sets", QJsonObject{{"3", QJsonObject{{"emoticons", QJsonArray{emote, other}}}},
							   {"99", QJsonObject{{"emoticons", QJsonArray{QJsonObject{
										   {"name", "Oculto"},
										   {"urls", QJsonObject{{"1", "https://cdn.frankerfacez.com/emote/1/1"}}}}}}}}}}};
		const emotes::Map franker = emotes::parseFfz(ffz);
		QCOMPARE(franker.size(), qsizetype(1)); // solo los conjuntos por defecto y solo su CDN
		QCOMPARE(franker.value("ZrehplaR"), QString("https://cdn.frankerfacez.com/emote/9/2"));

		// Palabras enteras y con mayúsculas exactas; los emotes de la plataforma no se tocan.
		const QJsonArray parts{textPart("jaja KEKW  kekw KEKW! "), emotePart("https://x/e", "Kappa"), textPart("KEKW")};
		const QJsonArray out = emotes::apply(parts, seven);
		QCOMPARE(out.size(), qsizetype(5));
		QCOMPARE(out[0].toObject()["text"].toString(), QString("jaja "));
		QCOMPARE(out[1].toObject()["type"].toString(), QString("emote"));
		QCOMPARE(out[1].toObject()["name"].toString(), QString("KEKW"));
		QCOMPARE(out[2].toObject()["text"].toString(), QString("  kekw KEKW! "));
		QCOMPARE(out[3].toObject()["name"].toString(), QString("Kappa"));
		QCOMPARE(out[4].toObject()["url"].toString(), seven.value("KEKW"));
		QCOMPARE(emotes::apply(parts, {}), parts);
	}

	void twitchUnicodeAndAction()
	{
		// El emoji ocupa 2 unidades UTF-16 pero 1 punto de código: Kappa empieza en 2.
		twitch::IrcMessage irc = twitch::parseIrc(QString::fromUtf8("@emotes=25:2-6 :u!u@u PRIVMSG #c :\x01"
									    "ACTION 😀 Kappa\x01"));
		QJsonObject m = twitch::toMessage(irc, "c");
		QVERIFY(m["action"].toBool());
		QJsonArray parts = m["parts"].toArray();
		QCOMPARE(parts.size(), 2);
		QCOMPARE(parts[0].toObject()["text"].toString(), QString::fromUtf8("😀 "));
		QCOMPARE(parts[1].toObject()["name"].toString(), QString("Kappa"));
	}

	void twitchUserNoticeAndPing()
	{
		QJsonObject m = twitch::toMessage(
			twitch::parseIrc(
				"@display-name=Fan;msg-id=resub;system-msg=Fan\\ssubscribed\\sfor\\s3\\smonths "
				":tmi.twitch.tv USERNOTICE #c :gracias!"),
			"c");
		QCOMPARE(m["kind"].toString(), QString("highlight"));
		QCOMPARE(m["system"].toString(), QString("Fan subscribed for 3 months"));
		QCOMPARE(twitch::parseIrc("PING :tmi.twitch.tv").params, QStringList({"tmi.twitch.tv"}));
		QVERIFY(twitch::toMessage(twitch::parseIrc(":tmi.twitch.tv 366 justinfan #c :End"), "c").isEmpty());
	}

	void twitchEvents()
	{
		auto irc = [](const char *line) {
			return twitch::toMessage(twitch::parseIrc(line), "c");
		};
		QJsonObject bits = irc("@bits=100;display-name=Ana :ana!ana@ana PRIVMSG #c :Cheer100 hola");
		QCOMPARE(bits["kind"].toString(), QString("highlight"));
		QCOMPARE(bits["amount"].toString(), QString("100 bits"));
		QCOMPARE(bits["system"].toString(), QString("Ana cheered 100 bits"));

		QJsonObject reward = irc("@custom-reward-id=r1;display-name=Ana :ana!ana@ana PRIVMSG #c :pon esta");
		QCOMPARE(reward["system"].toString(), QString("Ana redeemed a reward"));
		QCOMPARE(irc("@msg-id=highlighted-message;display-name=Ana :ana!ana@ana PRIVMSG #c :mira")["system"]
				 .toString(),
			 QString("Ana highlighted their message"));

		QCOMPARE(irc("@display-name=Fan;msg-id=resub;msg-param-cumulative-months=5;system-msg=x "
			     ":tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Fan subscribed for 5 months"));
		QCOMPARE(irc("@display-name=Fan;msg-id=sub;msg-param-cumulative-months=1;system-msg=x "
			     ":tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Fan subscribed"));
		QCOMPARE(irc("@display-name=Fan;msg-id=subgift;msg-param-recipient-display-name=Bo;system-msg=x "
			     ":tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Fan gifted a sub to Bo"));
		// Los regalos sueltos de una tanda no se repiten.
		QVERIFY(irc("@display-name=Fan;msg-id=subgift;msg-param-community-gift-id=9;"
			    "msg-param-recipient-display-name=Bo :tmi.twitch.tv USERNOTICE #c")
				.isEmpty());
		QCOMPARE(irc("@display-name=Fan;msg-id=submysterygift;msg-param-mass-gift-count=5;system-msg=x "
			     ":tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Fan gifted 5 subs"));
		QCOMPARE(irc("@login=ananonymousgifter;display-name=AnAnonymousGifter;msg-id=submysterygift;"
			     "msg-param-mass-gift-count=3;system-msg=x :tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Anonymous gifted 3 subs"));
		QCOMPARE(irc("@display-name=Raider;msg-id=raid;msg-param-displayName=Raider;msg-param-viewerCount=42;"
			     "system-msg=x :tmi.twitch.tv USERNOTICE #c")["system"]
				 .toString(),
			 QString("Raider is raiding with 42 viewers"));
	}

	void twitchMoreEvents()
	{
		auto irc = [](const QString &tags) {
			return twitch::toMessage(twitch::parseIrc("@" + tags + " :tmi.twitch.tv USERNOTICE #c"), "c");
		};
		QCOMPARE(irc("display-name=Fan;msg-id=sub;msg-param-cumulative-months=1;msg-param-sub-plan=Prime;system-msg=x")
				 ["amount"].toString(),
			 QString("Prime"));
		QCOMPARE(irc("display-name=Fan;msg-id=resub;msg-param-cumulative-months=4;msg-param-sub-plan=3000;system-msg=x")
				 ["amount"].toString(),
			 QString("Tier 3"));
		QCOMPARE(irc("display-name=Fan;msg-id=giftpaidupgrade;msg-param-sender-name=Bo;system-msg=x")["system"].toString(),
			 QString("Fan is continuing the gift sub they got from Bo"));
		QCOMPARE(irc("display-name=Fan;msg-id=anongiftpaidupgrade;system-msg=x")["system"].toString(),
			 QString("Fan is continuing the gift sub they got"));
		QCOMPARE(irc("display-name=Fan;msg-id=primepaidupgrade;system-msg=x")["system"].toString(),
			 QString("Fan converted from Prime to a paid sub"));
		QCOMPARE(irc("display-name=Fan;msg-id=communitypayforward;system-msg=x")["system"].toString(),
			 QString("Fan is paying it forward to the community"));
		QCOMPARE(irc("display-name=Fan;msg-id=standardpayforward;msg-param-prior-gifter-display-name=Bo;system-msg=x")
				 ["system"].toString(),
			 QString("Fan is paying forward the gift from Bo"));
		QCOMPARE(irc("display-name=Fan;msg-id=bitsbadgetier;msg-param-threshold=1000;system-msg=x")["system"].toString(),
			 QString("Fan unlocked the 1000 bits badge"));
		QCOMPARE(irc("display-name=Fan;msg-id=viewermilestone;msg-param-category=watch-streak;msg-param-value=7;system-msg=x")
				 ["system"].toString(),
			 QString("Fan watched 7 streams in a row"));
		const QJsonObject charity = irc("display-name=Fan;msg-id=charitydonation;msg-param-donation-amount=500;"
						"msg-param-exponent=2;msg-param-donation-currency=USD;msg-param-charity-name=Cruz\\sRoja;system-msg=x");
		QCOMPARE(charity["system"].toString(), QString("Fan donated to Cruz Roja"));
		QCOMPARE(charity["amount"].toString(), QString("5.00 USD"));
		// Uno desconocido sigue con el texto de Twitch.
		QCOMPARE(irc("display-name=Fan;msg-id=nuevo;system-msg=Algo\\snuevo")["system"].toString(), QString("Algo nuevo"));

		auto hype = [](const char *type, int level) {
			return twitch::eventSubMessage(
				QJsonObject{{"metadata", QJsonObject{{"message_type", "notification"}, {"message_id", "h"}}},
					    {"payload", QJsonObject{{"subscription", QJsonObject{{"type", type}}},
								    {"event", QJsonObject{{"id", "t1"},
											  {"broadcaster_user_name", "LaLeyenda115"},
											  {"level", level},
											  {"total", 1500}}}}}},
				"laleyenda115");
		};
		QCOMPARE(hype("channel.hype_train.begin", 1)["system"].toString(), QString("A Hype Train started! Level 1"));
		QCOMPARE(hype("channel.hype_train.end", 3)["system"].toString(), QString("The Hype Train ended at level 3"));
		QCOMPARE(hype("channel.hype_train.end", 3)["amount"].toString(), QString("1500 pts"));
	}

	void tiktokRoomViewers()
	{
		using tiktok::ProtoWriter;
		QCOMPARE(tiktok::roomViewers(ProtoWriter().bytes(2, "x").varint(3, 87).data()), 87);
		QCOMPARE(tiktok::roomViewers(ProtoWriter().varint(3, 0).data()), 0);
		QCOMPARE(tiktok::roomViewers(QByteArray()), -1);
	}

	void twitchEventSub()
	{
		auto notification = [](const char *type, const QJsonObject &event) {
			return QJsonObject{
				{"metadata", QJsonObject{{"message_type", "notification"}, {"message_id", "m1"}}},
				{"payload",
				 QJsonObject{{"subscription", QJsonObject{{"type", type}}}, {"event", event}}}};
		};
		QJsonObject follow = twitch::eventSubMessage(
			notification("channel.follow", {{"user_id", "7"}, {"user_name", "Ana"}, {"user_login", "ana"}}),
			"c");
		QCOMPARE(follow["system"].toString(), QString("Ana followed you"));
		QCOMPARE(follow["authorId"].toString(), QString("7"));

		QJsonObject redeem = twitch::eventSubMessage(
			notification("channel.channel_points_custom_reward_redemption.add",
				     {{"id", "r1"},
				      {"user_name", "Bo"},
				      {"user_input", "hola"},
				      {"reward", QJsonObject{{"title", "Hidratarse"}, {"cost", 500}}}}),
			"c");
		QCOMPARE(redeem["system"].toString(), QString("Bo redeemed Hidratarse"));
		QCOMPARE(redeem["amount"].toString(), QString("500 pts"));
		QCOMPARE(redeem["parts"].toArray().at(0).toObject()["text"].toString(), QString("hola"));

		QJsonObject unlock = twitch::eventSubMessage(
			notification("channel.channel_points_automatic_reward_redemption.add",
				     {{"user_name", "Cy"},
				      {"reward",
				       QJsonObject{{"type", "random_sub_emote_unlock"}, {"channel_points", 240}}}}),
			"c");
		QCOMPARE(unlock["system"].toString(), QString("Cy unlocked an emote"));
		// Destacar mensaje ya llega por IRC.
		QVERIFY(twitch::eventSubMessage(
				notification("channel.channel_points_automatic_reward_redemption.add",
					     {{"user_name", "Cy"},
					      {"reward", QJsonObject{{"type", "send_highlighted_message"}}}}),
				"c")
				.isEmpty());
		QVERIFY(twitch::eventSubMessage(
				QJsonObject{{"metadata", QJsonObject{{"message_type", "session_keepalive"}}}}, "c")
				.isEmpty());

		twitch::TokenInfo t = twitch::parseValidate(
			QJsonObject{{"client_id", "abc"},
				    {"user_id", "7"},
				    {"login", "ana"},
				    {"scopes", QJsonArray{"moderator:read:followers", "channel:read:redemptions"}}});
		QCOMPARE(t.clientId, QString("abc"));

		// Renovación: Twitch y TwitchTokenGenerator dan los mismos campos; success=false es fallo.
		twitch::RefreshResult r = twitch::parseRefresh(QJsonObject{
			{"success", true}, {"access_token", "new"}, {"refresh_token", "r2"}, {"expires_in", 14000}});
		QCOMPARE(r.accessToken, QString("new"));
		QCOMPARE(r.refreshToken, QString("r2"));
		QCOMPARE(r.expiresIn, 14000);
		QCOMPARE(twitch::parseRefresh(QJsonObject{{"access_token", "tw"}, {"refresh_token", "r3"}}).accessToken,
			 QString("tw"));
		QVERIFY(twitch::parseRefresh(QJsonObject{{"success", false}, {"message", "bad"}}).accessToken.isEmpty());
		QVERIFY(t.scopes.contains("channel:read:redemptions"));
	}

	void twitchCommands()
	{
		using twitch::Command;
		Command c = twitch::parseCommand("  hola chat  ");
		QCOMPARE(c.kind, Command::Chat);
		QCOMPARE(c.text, QString("hola chat"));
		QCOMPARE(twitch::parseCommand("!discord").kind, Command::Chat);

		c = twitch::parseCommand("/ban @Troll spam de enlaces");
		QCOMPARE(c.kind, Command::Ban);
		QCOMPARE(c.user, QString("troll"));
		QCOMPARE(c.reason, QString("spam de enlaces"));

		c = twitch::parseCommand("/timeout troll 1h por pesado");
		QCOMPARE(c.kind, Command::Timeout);
		QCOMPARE(c.seconds, 3600);
		QCOMPARE(c.reason, QString("por pesado"));
		c = twitch::parseCommand("/to troll");
		QCOMPARE(c.seconds, 600);
		c = twitch::parseCommand("/timeout troll 90");
		QCOMPARE(c.seconds, 90);
		QCOMPARE(twitch::parseCommand("/untimeout troll").kind, Command::Unban);
		QCOMPARE(twitch::parseCommand("/unban troll").kind, Command::Unban);

		c = twitch::parseCommand("/ban");
		QCOMPARE(c.kind, Command::Invalid);
		QCOMPARE(chat::translate(c.error), QString("Missing the user: /ban user"));
		c = twitch::parseCommand("/me baila");
		QCOMPARE(c.kind, Command::Invalid);
		QCOMPARE(chat::translate(c.error), QString("/me is not available here. Use /ban, /timeout or /unban."));
		QCOMPARE(twitch::parseCommand("   ").kind, Command::Invalid);

		QCOMPARE(twitch::parseDuration("10m"), 600);
		QCOMPARE(twitch::parseDuration("2D"), 172800);
		QCOMPARE(twitch::parseDuration("99w"), 1209600); // tope de Twitch
		QCOMPARE(twitch::parseDuration("motivo"), 0);
		QCOMPARE(twitch::formatDuration(60), QString("1 min"));
		QCOMPARE(twitch::formatDuration(3600), QString("1 h"));
		QCOMPARE(twitch::formatDuration(86400), QString("1 d"));
		QCOMPARE(twitch::requiredScope(Command::Chat), QString("user:write:chat"));
		QCOMPARE(twitch::requiredScope(Command::Timeout), QString("moderator:manage:banned_users"));
		QCOMPARE(twitch::requiredScope(Command::Delete), QString("moderator:manage:chat_messages"));
	}

	void twitchModeration()
	{
		// CLEARMSG: one message by the IRC id that PRIVMSG stored as the message id.
		QJsonObject msg = twitch::toMessage(
			twitch::parseIrc("@display-name=Ronni;id=abc-1;user-id=42 :ronni!ronni@ronni.tmi.twitch.tv "
					 "PRIVMSG #dallas :hola"),
			"dallas");
		QCOMPARE(msg["id"].toString(), QString("abc-1"));
		QCOMPARE(msg["authorId"].toString(), QString("42"));
		msg.insert("source", "twitch:dallas");

		QJsonObject d = twitch::toDeletion(
			twitch::parseIrc("@login=ronni;room-id=;target-msg-id=abc-1;tmi-sent-ts=1642720582342 "
					 ":tmi.twitch.tv CLEARMSG #dallas :hola"));
		QVERIFY(isDeletion(d));
		QCOMPARE(d["platform"].toString(), QString("twitch"));
		QCOMPARE(d["id"].toString(), QString("abc-1"));
		d.insert("source", "twitch:dallas");
		QVERIFY(deletionMatches(d, msg));

		// CLEARCHAT with a user: ban or timeout, matched by target-user-id.
		QJsonObject ban = twitch::toDeletion(twitch::parseIrc("@ban-duration=350;room-id=1;target-user-id=42;tmi-sent-ts=1 "
								      ":tmi.twitch.tv CLEARCHAT #dallas :ronni"));
		QCOMPARE(ban["authorId"].toString(), QString("42"));
		QCOMPARE(ban["author"].toString(), QString("ronni"));
		QVERIFY(!ban["all"].toBool());
		ban.insert("source", "twitch:dallas");
		QVERIFY(deletionMatches(ban, msg));
		QJsonObject other = msg;
		other.insert("authorId", "43");
		QVERIFY(!deletionMatches(ban, other));

		// CLEARCHAT without a user: the whole channel, and only that channel.
		QJsonObject clear = twitch::toDeletion(
			twitch::parseIrc("@room-id=1;tmi-sent-ts=1 :tmi.twitch.tv CLEARCHAT #dallas"));
		QVERIFY(clear["all"].toBool());
		clear.insert("source", "twitch:dallas");
		QVERIFY(deletionMatches(clear, msg));
		QJsonObject elsewhere = msg;
		elsewhere.insert("source", "twitch:otro");
		QVERIFY(!deletionMatches(clear, elsewhere));
		QVERIFY(!deletionMatches(d, elsewhere));

		// Chat lines are not deletions and vice versa.
		QVERIFY(twitch::toDeletion(twitch::parseIrc(":u!u@u PRIVMSG #c :hola")).isEmpty());
		QVERIFY(twitch::toMessage(twitch::parseIrc(":tmi.twitch.tv CLEARCHAT #c"), "c").isEmpty());
	}

	void deletionByAuthorName()
	{
		// Without a user id on either side, the author name is compared case-insensitively.
		QJsonObject m = makeMessage("kick", "canal", "Pepe", QJsonArray{textPart("hola")});
		m.insert("source", "kick:canal");
		QJsonObject d = deleteAuthor("kick", QString(), "pepe");
		d.insert("source", "kick:canal");
		QVERIFY(deletionMatches(d, m));
		d.insert("platform", "twitch");
		QVERIFY(!deletionMatches(d, m));
		QVERIFY(!deletionMatches(QJsonObject{{"source", "kick:canal"}, {"platform", "kick"}}, m));
	}

	void localModeration()
	{
		// "Hide message" and "Hide user" from the dock reuse the moderation path, scoped to
		// the message's own source.
		QJsonObject m = makeMessage("demo", "canal", "Pepe", QJsonArray{textPart("hola")});
		m.insert("source", "demo:canal");
		const QJsonObject hide = hideMessage(m);
		QVERIFY(isDeletion(hide));
		QCOMPARE(hide["source"].toString(), QString("demo:canal"));
		QCOMPARE(hide["id"].toString(), m["id"].toString());
		QVERIFY(deletionMatches(hide, m));
		QJsonObject sibling = makeMessage("demo", "canal", "Pepe", QJsonArray{textPart("otra")});
		sibling.insert("source", "demo:canal");
		QVERIFY(!deletionMatches(hide, sibling));

		const QJsonObject user = hideAuthor(m);
		QVERIFY(isDeletion(user));
		QVERIFY(deletionMatches(user, sibling));
		QJsonObject elsewhere = sibling;
		elsewhere.insert("source", "demo:otro");
		QVERIFY(!deletionMatches(user, elsewhere));

		// Without a source or id there is nothing safe to target.
		QJsonObject loose = m;
		loose.remove("source");
		QVERIFY(hideMessage(loose).isEmpty());
		QVERIFY(hideAuthor(loose).isEmpty());
		loose = m;
		loose.remove("id");
		QVERIFY(hideMessage(loose).isEmpty());
	}

	void plainTextCopy()
	{
		const QJsonObject m = makeMessage("twitch", "c", "Ana",
						  QJsonArray{textPart("hola "), emotePart("https://e/1", "Kappa"),
							     textPart(" <b>ok</b>")});
		QCOMPARE(messageText(m), QString("hola Kappa <b>ok</b>"));
		QCOMPARE(plainText(m), QString("Ana: hola Kappa <b>ok</b>"));
		MessageOptions me;
		me.action = true;
		QCOMPARE(plainText(makeMessage("twitch", "c", "Ana", QJsonArray{textPart("baila")}, me)),
			 QString("Ana baila"));
		MessageOptions sub;
		sub.system = "se suscribió";
		QCOMPARE(plainText(makeMessage("twitch", "c", "Ana", QJsonArray{}, sub)), QString("Ana: se suscribió"));
	}

	void searchMatching()
	{
		MessageOptions o;
		o.system = "Se suscribió";
		const QJsonObject m = makeMessage("youtube", "c", "José Pérez",
						  QJsonArray{textPart("¡Qué GRAN canción! "), emotePart("https://e/1", "PogChamp")},
						  o);
		QVERIFY(matchesSearch(m, ""));
		QVERIFY(matchesSearch(m, "   "));
		QVERIFY(matchesSearch(m, "jose"));          // author, without accents
		QVERIFY(matchesSearch(m, "CANCION"));       // text, case and accents folded
		QVERIFY(matchesSearch(m, "pogchamp"));      // emote name
		QVERIFY(matchesSearch(m, "suscribio"));     // system line
		QVERIFY(matchesSearch(m, "perez gran"));    // every word, anywhere
		QVERIFY(!matchesSearch(m, "perez adios"));
		QVERIFY(!matchesSearch(m, "maria"));
	}

	void kickModeration()
	{
		QJsonObject msg = kick::toMessage(QJsonDocument::fromJson(fixture(15)).object(), "canal");
		QCOMPARE(msg["id"].toString(), QString("k-msg-1"));
		QCOMPARE(msg["authorId"].toString(), QString("777"));
		msg.insert("source", "kick:canal");

		const QJsonObject deleted = QJsonDocument::fromJson(fixture(16)).object();
		QJsonObject d = kick::toDeletion(deleted["event"].toString(), deleted["data"].toObject());
		QCOMPARE(d["id"].toString(), QString("k-msg-1"));
		d.insert("source", "kick:canal");
		QVERIFY(deletionMatches(d, msg));

		const QJsonObject banned = QJsonDocument::fromJson(fixture(17)).object();
		QJsonObject ban = kick::toDeletion(banned["event"].toString(),
						   QJsonDocument::fromJson(banned["data"].toString().toUtf8()).object());
		QCOMPARE(ban["authorId"].toString(), QString("777"));
		QCOMPARE(ban["author"].toString(), QString("Pepe"));
		ban.insert("source", "kick:canal");
		QVERIFY(deletionMatches(ban, msg));

		QJsonObject clear = kick::toDeletion("App\\Events\\ChatroomClearEvent", QJsonObject{{"id", "evt-3"}});
		QVERIFY(clear["all"].toBool());
		clear.insert("source", "kick:otro");
		QVERIFY(!deletionMatches(clear, msg));

		QVERIFY(kick::toDeletion("App\\Events\\ChatMessageEvent", QJsonObject()).isEmpty());
		QVERIFY(kick::toDeletion("App\\Events\\MessageDeletedEvent", QJsonObject()).isEmpty());
	}

	void youtubeModeration()
	{
		QJsonObject msg = youtube::toMessage(QJsonDocument::fromJson(fixture(18)).object(), "@canal");
		QCOMPARE(msg["authorId"].toString(), QString("UCabc"));
		msg.insert("source", "youtube:@canal");

		const QJsonArray actions = QJsonDocument::fromJson(fixture(19)).array();
		QCOMPARE(actions.size(), 5);
		for (int i = 0; i < 4; ++i) {
			QJsonObject d = youtube::toDeletion(actions[i].toObject());
			QCOMPARE(d["platform"].toString(), QString("youtube"));
			d.insert("source", "youtube:@canal");
			QVERIFY2(deletionMatches(d, msg), qPrintable(QString::number(i)));
			d.insert("source", "youtube:@otro");
			QVERIFY(!deletionMatches(d, msg));
		}
		QCOMPARE(youtube::toDeletion(actions[0].toObject())["id"].toString(), QString("yt-msg-1"));
		QCOMPARE(youtube::toDeletion(actions[1].toObject())["authorId"].toString(), QString("UCabc"));
		QVERIFY(youtube::toDeletion(actions[4].toObject()).isEmpty());
		QVERIFY(youtube::toMessage(actions[0].toObject(), "@canal").isEmpty());
	}

	void starviosModeration()
	{
		const QJsonObject row{{"id", "m1"}, {"user_id", "u1"}, {"body", "hola"}, {"is_deleted", true}};
		QJsonObject d = starvios::toDeletion(QJsonObject{{"op", "UPDATE"}, {"msg", row}});
		QCOMPARE(d["platform"].toString(), QString("starvios"));
		QCOMPARE(d["id"].toString(), QString("m1"));
		QCOMPARE(starvios::toDeletion(QJsonObject{{"op", "DELETE"}, {"msg", QJsonObject{{"id", "m1"}}}})["id"]
				 .toString(),
			 QString("m1"));
		// An edit that does not delete, a new row or a row without id is not a deletion.
		QJsonObject edited = row;
		edited.insert("is_deleted", false);
		QVERIFY(starvios::toDeletion(QJsonObject{{"op", "UPDATE"}, {"msg", edited}}).isEmpty());
		QVERIFY(starvios::toDeletion(QJsonObject{{"op", "INSERT"}, {"msg", row}}).isEmpty());
		QVERIFY(starvios::toDeletion(QJsonObject{{"op", "DELETE"}, {"msg", QJsonObject()}}).isEmpty());
	}

	void filterFold()
	{
		QCOMPARE(foldText(QString::fromUtf8("ÁrbOL Pingüino ñandú")), QString::fromUtf8("arbol pinguino nandu"));
	}

	void filterHiddenUsers()
	{
		const FilterRules rules = FilterRules::defaults();
		QVERIFY(rules.hideCommands);
		QVERIFY(rules.blockedWords.isEmpty());
		QVERIFY(isFiltered(makeMessage("twitch", "c", "nightbot", QJsonArray{textPart("hola")}), rules));
		QVERIFY(isFiltered(makeMessage("kick", "c", "BotRix", QJsonArray{textPart("hola")}), rules));
		QVERIFY(!isFiltered(makeMessage("twitch", "c", "Nightbotito", QJsonArray{textPart("hola")}), rules));
		FilterRules accents;
		accents.hiddenUsers = {QString::fromUtf8("  José  ")};
		QVERIFY(isFiltered(makeMessage("youtube", "c", "jose", QJsonArray{textPart("hola")}), accents));
	}

	void filterCommands()
	{
		FilterRules rules;
		QVERIFY(isFiltered(makeMessage("twitch", "c", "ana", QJsonArray{textPart("!discord")}), rules));
		QVERIFY(isFiltered(makeMessage("twitch", "c", "ana", QJsonArray{textPart("  !so @pepe")}), rules));
		QVERIFY(!isFiltered(makeMessage("twitch", "c", "ana", QJsonArray{textPart("hola !discord")}), rules));
		QVERIFY(!isFiltered(makeMessage("twitch", "c", "ana", QJsonArray{textPart("!")}), rules));
		// A sub or a donation with a "!" message is still shown.
		MessageOptions highlight;
		highlight.kind = "highlight";
		QVERIFY(!isFiltered(makeMessage("youtube", "c", "ana", QJsonArray{textPart("!gracias")}, highlight),
				    rules));
		rules.hideCommands = false;
		QVERIFY(!isFiltered(makeMessage("twitch", "c", "ana", QJsonArray{textPart("!discord")}), rules));
	}

	void filterBlockedWords()
	{
		FilterRules rules;
		rules.blockedWords = {QString::fromUtf8("Tonto"), QString::fromUtf8("mala palabra"), "  "};
		auto text = [](const char *t) {
			return makeMessage("twitch", "c", "ana", QJsonArray{textPart(QString::fromUtf8(t))});
		};
		QVERIFY(isFiltered(text("eres un TONTO."), rules));
		QVERIFY(isFiltered(text("tóntó"), rules));
		QVERIFY(isFiltered(text("una Mala  palabra no, mala palabra si"), rules));
		QVERIFY(!isFiltered(text("tontería"), rules));
		QVERIFY(!isFiltered(text("atonto"), rules));
		QVERIFY(!isFiltered(text("hola"), rules));
		// Text split by an emote is still checked as a whole.
		QVERIFY(isFiltered(makeMessage("twitch", "c", "ana",
					       QJsonArray{textPart("hey "), emotePart("https://e/1.png", "Kappa"),
							  textPart(" tonto")}),
				   rules));
	}

	void filterJson()
	{
		FilterRules missing = FilterRules::fromJson(QJsonObject());
		QCOMPARE(missing.hiddenUsers, defaultHiddenUsers());
		QVERIFY(missing.hideCommands);
		FilterRules r;
		r.hiddenUsers = {"x"};
		r.hideCommands = false;
		r.blockedWords = {"y"};
		const FilterRules back = FilterRules::fromJson(r.toJson());
		QCOMPARE(back.hiddenUsers, QStringList{"x"});
		QVERIFY(!back.hideCommands);
		QCOMPARE(back.blockedWords, QStringList{"y"});
		// An empty list saved by the user stays empty (no bots hidden).
		r.hiddenUsers.clear();
		QVERIFY(FilterRules::fromJson(r.toJson()).hiddenUsers.isEmpty());
	}

	void kickMessage()
	{
		QJsonArray parts = kick::splitContent("hola [emote:37226:KEKW] que tal");
		QCOMPARE(parts.size(), 3);
		QCOMPARE(parts[1].toObject()["url"].toString(),
			 QString("https://files.kick.com/emotes/37226/fullsize"));
		QJsonObject data = QJsonDocument::fromJson(fixture(0)).object();
		QJsonObject m = kick::toMessage(data, "canal");
		QCOMPARE(m["author"].toString(), QString("pepe"));
		QCOMPARE(m["color"].toString(), QString("#FF0000"));
		QCOMPARE(m["badges"].toArray(), QJsonArray({"moderator", "vip"}));
	}

	void youtubeMessage()
	{
		QJsonObject action = QJsonDocument::fromJson(fixture(1)).object();
		QJsonObject m = youtube::toMessage(action, "@canal");
		QCOMPARE(m["author"].toString(), QString("Ana"));
		QCOMPARE(m["amount"].toString(), QString("$5.00"));
		QCOMPARE(m["kind"].toString(), QString("highlight"));
		QCOMPARE(m["badges"].toArray(), QJsonArray({"moderator"}));
		QJsonArray parts = m["parts"].toArray();
		QCOMPARE(parts[1].toObject()["text"].toString(), QString::fromUtf8("😀"));
		QCOMPARE(parts[2].toObject()["type"].toString(), QString("emote"));
		// Super Chat colors (ARGB integers) and how long YouTube pins that tier.
		const QJsonObject paid = m["paid"].toObject();
		QCOMPARE(paid["header"].toString(), QString("#00bfa5"));
		QCOMPARE(paid["body"].toString(), QString("#1de9b6"));
		QCOMPARE(paid["headerText"].toString(), QString("#000000"));
		QCOMPARE(paid["pin"].toInt(), 120);
		QVERIFY(!m.contains("sticker"));

		const QJsonObject stickerAction = QJsonDocument::fromJson(
			"{\"addChatItemAction\":{\"item\":{\"liveChatPaidStickerRenderer\":{\"id\":\"s1\","
			"\"authorName\":{\"simpleText\":\"Sofi\"},\"purchaseAmountText\":{\"simpleText\":\"$10.00\"},"
			"\"moneyChipBackgroundColor\":4294947584,\"backgroundColor\":4294953512,"
			"\"sticker\":{\"thumbnails\":[{\"url\":\"//lh3.googleusercontent.com/a=s72\"},"
			"{\"url\":\"//lh3.googleusercontent.com/a=s144\"}]}}}}}").object();
		const QJsonObject sticker = youtube::toMessage(stickerAction, "@canal");
		QCOMPARE(sticker["sticker"].toString(), QString("https://lh3.googleusercontent.com/a=s144"));
		QCOMPARE(sticker["paid"].toObject()["body"].toString(), QString("#ffca28"));
		QCOMPARE(sticker["paid"].toObject()["pin"].toInt(), 300);
		// Without colors (format change) it stays a plain highlight.
		const QJsonObject plain = youtube::toMessage(QJsonDocument::fromJson(
			"{\"addChatItemAction\":{\"item\":{\"liveChatPaidMessageRenderer\":{\"id\":\"p\","
			"\"authorName\":{\"simpleText\":\"X\"},\"purchaseAmountText\":{\"simpleText\":\"$1\"}}}}}").object(), "@c");
		QVERIFY(!plain.contains("paid"));
		QCOMPARE(plain["amount"].toString(), QString("$1"));

		// Super Chats YouTube already has pinned when connecting: only those with time left, with
		// the seconds left as the pin time, marked so they are pinned but not listed or read aloud.
		const QString page = QStringLiteral(
			"<script>window[\"ytInitialData\"] = {\"a\":{\"ticker\":{\"items\":["
			"{\"liveChatTickerPaidMessageItemRenderer\":{\"id\":\"t1\",\"durationSec\":67,\"fullDurationSec\":300,"
			"\"showItemEndpoint\":{\"showLiveChatItemEndpoint\":{\"renderer\":{\"liveChatPaidMessageRenderer\":{"
			"\"id\":\"t1\",\"authorName\":{\"simpleText\":\"@byron\"},\"purchaseAmountText\":{\"simpleText\":\"ARS 100.00\"},"
			"\"headerBackgroundColor\":4294947584,\"bodyBackgroundColor\":4294953512,"
			"\"message\":{\"runs\":[{\"text\":\"hola\"}]}}}}}}},"
			"{\"liveChatTickerPaidMessageItemRenderer\":{\"id\":\"t2\",\"durationSec\":0,"
			"\"showItemEndpoint\":{\"showLiveChatItemEndpoint\":{\"renderer\":{\"liveChatPaidMessageRenderer\":{"
			"\"id\":\"t2\",\"authorName\":{\"simpleText\":\"x\"},\"bodyBackgroundColor\":4294953512}}}}}}]}}};</script>");
		const QJsonArray pinned = youtube::pinnedFromPage(page, "@canal");
		QCOMPARE(pinned.size(), qsizetype(1));
		const QJsonObject first = pinned[0].toObject();
		QCOMPARE(first["id"].toString(), QString("t1"));
		QCOMPARE(first["amount"].toString(), QString("ARS 100.00"));
		QCOMPARE(first["paid"].toObject()["pin"].toInt(), 67);
		QVERIFY(first["pinned"].toBool());
		QVERIFY(first["recovered"].toBool());
		QVERIFY(youtube::pinnedFromPage("<html>nothing</html>", "@c").isEmpty());

		int timeout = 0;
		QJsonObject lc = QJsonDocument::fromJson(fixture(2)).object();
		QCOMPARE(youtube::nextContinuation(lc, timeout), QString("abc"));
		QCOMPARE(timeout, 4000);
	}

	void youtubePolling()
	{
		// "Chat en vivo" (todos los mensajes) antes que "Chat destacado", que es el que viene elegido.
		const QString page = QStringLiteral(
			"<script>var a = {\"continuation\":\"primera\"};</script>"
			"<script>window[\"ytInitialData\"] = {\"contents\":{\"header\":{\"sortFilterSubMenuRenderer\":{"
			"\"subMenuItems\":[{\"title\":\"Top chat\",\"selected\":true,\"continuation\":{"
			"\"reloadContinuationData\":{\"continuation\":\"destacado\"}}},{\"title\":\"Live chat\","
			"\"selected\":false,\"continuation\":{\"reloadContinuationData\":{\"continuation\":\"todo\"}}}"
			"]}}}};</script>");
		QCOMPARE(youtube::firstContinuation(page), QString("todo"));
		// Sin menú: la primera continuación de la página, como antes.
		QCOMPARE(youtube::firstContinuation("x {\"continuation\":\"primera\"} y"), QString("primera"));
		QVERIFY(youtube::firstContinuation("nada").isEmpty());

		// Con mensajes, cada 2 s aunque YouTube pida 10; sin mensajes se espacia hasta 5 s.
		QCOMPARE(youtube::pollDelay(10000, 0), 2000);
		QCOMPARE(youtube::pollDelay(10000, 2), 4000);
		QCOMPARE(youtube::pollDelay(10000, 50), 5000);
		QCOMPARE(youtube::pollDelay(1500, 3), 1500);
		QCOMPARE(youtube::pollDelay(0, 0), 1000);

		youtube::SeenIds seen;
		QVERIFY(seen.add("a"));
		QVERIFY(!seen.add("a"));
		QVERIFY(seen.add(""));
		QVERIFY(seen.add(""));
		for (int i = 0; i < 700; ++i)
			seen.add(QString::number(i));
		QVERIFY(seen.add("a")); // los más antiguos se olvidan
		QVERIFY(!seen.add("699"));
	}

	void youtubeLivePage()
	{
		const QString live = fixture(3);
		QCOMPARE(youtube::liveVideoFromPage(live), QString("dQw4w9WgXcQ"));
		QVERIFY(youtube::liveVideoFromPage(fixture(4)).isEmpty());
	}
	void youtubeViewers()
	{
		QCOMPARE(youtube::viewersFromPage(fixture(5)), 1234);
		QCOMPARE(youtube::viewersFromPage(fixture(6)), 1234);
		QCOMPARE(youtube::viewersFromPage(fixture(7)), -1); // vídeo grabado
		QCOMPARE(youtube::viewersFromPage("nada"), -1);
	}

	void tiktokFetchResult()
	{
		using tiktok::ProtoWriter;
		const QByteArray user = ProtoWriter().bytes(3, "Ana 🌸").bytes(38, "ana.tok").data();
		const QByteArray chatMsg = ProtoWriter()
						   .bytes(2, user)
						   .bytes(3, "hola desde TikTok")
						   .bytes(18, ProtoWriter().varint(5, 1).data())
						   .data();
		const QByteArray gift = ProtoWriter()
						.bytes(15, ProtoWriter().varint(11, 1).varint(12, 1).bytes(16, "Rosa").data())
						.varint(5, 5)
						.bytes(7, user)
						.data();
		const QByteArray giftEnd = gift + ProtoWriter().varint(9, 1).data();
		auto event = [](const char *method, const QByteArray &payload) {
			return ProtoWriter().bytes(1, method).bytes(2, payload).data();
		};
		const QByteArray data = ProtoWriter()
						.bytes(1, event("WebcastChatMessage", chatMsg))
						.bytes(1, event("WebcastGiftMessage", gift))
						.bytes(1, event("WebcastGiftMessage", giftEnd))
						.bytes(1, event("WebcastMemberMessage", "x"))
						.bytes(5, "ext")
						.bytes(7, ProtoWriter().bytes(1, "cursor").bytes(2, "c1").data())
						.varint(9, 1)
						.bytes(10, "wss://webcast/ws")
						.data();

		tiktok::FetchResult r = tiktok::parseFetchResult(data);
		QCOMPARE(r.events.size(), 4);
		QCOMPARE(r.internalExt, QString("ext"));
		QCOMPARE(r.pushServer, QString("wss://webcast/ws"));
		QVERIFY(r.needAck);
		QCOMPARE(r.routeParams.size(), 1);
		QCOMPARE(r.routeParams[0].first, QString("cursor"));

		QJsonObject m = tiktok::toMessage(r.events[0], "@canal");
		QCOMPARE(m["platform"].toString(), QString("tiktok"));
		QCOMPARE(m["author"].toString(), QString::fromUtf8("Ana 🌸"));
		QCOMPARE(m["parts"].toArray()[0].toObject()["text"].toString(), QString("hola desde TikTok"));
		QCOMPARE(m["badges"].toArray(), QJsonArray({"moderator"}));
		QVERIFY(tiktok::toMessage(r.events[1], "@canal").isEmpty()); // regalo en racha
		QJsonObject g = tiktok::toMessage(r.events[2], "@canal");
		QCOMPARE(g["kind"].toString(), QString("highlight"));
		QCOMPARE(g["system"].toString(), QString::fromUtf8("Ana 🌸 sent 5× Rosa"));
		QCOMPARE(g["systemKey"].toString(), QString("Event.Gift"));
		QCOMPARE(g["amount"].toString(), QString::fromUtf8("5 💎"));
		QVERIFY(tiktok::toMessage(r.events[3], "@canal").isEmpty());

		// Datos truncados o basura: no debe colgarse ni salirse del búfer.
		for (int cut = 0; cut < data.size(); ++cut)
			tiktok::parseFetchResult(QByteArrayView(data).first(cut));
		tiktok::parseFetchResult(QByteArray("\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff\xff", 11));
	}

	void tiktokFollow()
	{
		using tiktok::ProtoWriter;
		const QByteArray user = ProtoWriter().bytes(3, "Ana 🌸").bytes(38, "ana.tok").data();
		auto details = [](const char *displayType) {
			return ProtoWriter().bytes(8, ProtoWriter().bytes(1, displayType).data()).data();
		};
		auto social = [](const QByteArray &payload) { return tiktok::Event{"WebcastSocialMessage", payload}; };

		QJsonObject f = tiktok::toMessage(
			social(ProtoWriter().bytes(1, details("pm_mt_msg_viewer_follow")).bytes(2, user).data()), "@canal");
		QCOMPARE(f["kind"].toString(), QString("highlight"));
		QCOMPARE(f["systemKey"].toString(), QString("Event.Follow"));
		QCOMPARE(f["system"].toString(), QString::fromUtf8("Ana 🌸 followed you"));
		QCOMPARE(f["authorId"].toString(), QString("ana.tok"));

		// Sin displayType: acción 1 = seguir.
		QCOMPARE(tiktok::toMessage(social(ProtoWriter().bytes(2, user).varint(4, 1).data()), "@canal")["systemKey"]
				 .toString(),
			 QString("Event.Follow"));
		// Compartir no se anuncia.
		QVERIFY(tiktok::toMessage(
				social(ProtoWriter().bytes(1, details("pm_mt_msg_viewer_share")).bytes(2, user).varint(4, 3).data()),
				"@canal")
				.isEmpty());
		QVERIFY(tiktok::toMessage(social(ProtoWriter().bytes(2, user).varint(4, 3).data()), "@canal").isEmpty());
		// Sin usuario no hay nada que leer.
		QVERIFY(tiktok::toMessage(social(ProtoWriter().varint(4, 1).data()), "@canal").isEmpty());
	}

	void tiktokSubAndChest()
	{
		using tiktok::ProtoWriter;
		const QByteArray user = ProtoWriter().bytes(3, "Ana").bytes(38, "ana.tok").data();
		QJsonObject sub = tiktok::toMessage(tiktok::Event{"WebcastSubNotifyMessage",
								  ProtoWriter().bytes(2, user).varint(4, 3).data()},
						    "@c");
		QCOMPARE(sub["kind"].toString(), QString("highlight"));
		QCOMPARE(sub["system"].toString(), QString("Ana subscribed for 3 months"));
		QJsonObject first = tiktok::toMessage(tiktok::Event{"WebcastSubNotifyMessage",
								    ProtoWriter().bytes(2, user).varint(4, 1).data()},
						      "@c");
		QCOMPARE(first["system"].toString(), QString("Ana subscribed"));

		const QByteArray info = ProtoWriter().bytes(1, "env1").bytes(4, "Luis").varint(5, 500).data();
		QJsonObject chest = tiktok::toMessage(
			tiktok::Event{"WebcastEnvelopeMessage", ProtoWriter().bytes(2, info).data()}, "@c");
		QCOMPARE(chest["system"].toString(), QString("Luis sent a treasure chest"));
		QCOMPARE(chest["amount"].toString(), QString::fromUtf8("500 💎"));
		QJsonObject anon = tiktok::toMessage(tiktok::Event{"WebcastEnvelopeMessage", QByteArray()}, "@c");
		QCOMPARE(anon["system"].toString(), QString("Someone sent a treasure chest"));
	}

	void tiktokRoom()
	{
		QString room;
		LiveResult r = tiktok::parseRoom(
			QJsonDocument::fromJson("{\"data\":{\"user\":{\"roomId\":\"7311\"},\"liveRoom\":{\"status\":2,"
						"\"liveRoomStats\":{\"userCount\":321}}}}")
				.object(),
			room);
		QCOMPARE(room, QString("7311"));
		QCOMPARE(r.live, 1);
		QCOMPARE(r.viewers, 321);
		r = tiktok::parseRoom(QJsonDocument::fromJson("{\"data\":{\"user\":{\"roomId\":\"7311\"},"
							      "\"liveRoom\":{\"status\":4}}}")
					      .object(),
				      room);
		QCOMPARE(r.live, 0);
		QCOMPARE(r.viewers, -1);
	}
	void links()
	{
		QCOMPARE(linkifyHtml("hola <b>"), QString("hola &lt;b&gt;"));
		QCOMPARE(linkifyHtml("mira https://kick.com/canal."),
			 QString("mira <a href=\"https://kick.com/canal\">https://kick.com/canal</a>."));
		QCOMPARE(linkifyHtml("(www.youtube.com/@x)"),
			 QString("(<a href=\"https://www.youtube.com/@x\">www.youtube.com/@x</a>)"));
		QCOMPARE(linkifyHtml("https://es.wikipedia.org/wiki/OBS_(software)"),
			 QString("<a href=\"https://es.wikipedia.org/wiki/OBS_(software)\">"
				 "https://es.wikipedia.org/wiki/OBS_(software)</a>"));
		QCOMPARE(linkifyHtml("a&b http://x.io/?a=1&b=2", "#00f"),
			 QString("a&amp;b <a href=\"http://x.io/?a=1&amp;b=2\" style=\"color:#00f;\">"
				 "http://x.io/?a=1&amp;b=2</a>"));
		QVERIFY(!linkifyHtml("javascript:alert(1) ftp://x").contains("<a"));
	}
	void profiles()
	{
		Profile y = youtube::profileFromPage(fixture(8));
		QCOMPARE(y.name, QString("Alejo & Tech"));
		QCOMPARE(y.avatar, QString("https://yt3.googleusercontent.com/abc123=s88-c-k-c0x00ffffff-no-rp"));
		Profile v = youtube::profileFromPage(fixture(9));
		QCOMPARE(v.name, QString("Mi Canal"));
		QCOMPARE(v.avatar, QString("https://yt3.ggpht.com/xyz=s88-c-k-c0x00ffffff-no-rp"));

		Profile t = twitch::profileFromGql(QJsonDocument::fromJson(
			"{\"data\":{\"user\":{\"displayName\":\"MiCanal\",\"profileImageURL\":\"https://static-cdn.jtvnw.net/a.png\"}}}").object());
		QCOMPARE(t.name, QString("MiCanal"));
		QCOMPARE(t.avatar, QString("https://static-cdn.jtvnw.net/a.png"));

		Profile k = kick::profileFromChannel(QJsonDocument::fromJson(
			"{\"user\":{\"username\":\"alejoxcode\",\"profile_pic\":\"https://files.kick.com/p.webp\"}}").object());
		QCOMPARE(k.name, QString("alejoxcode"));
		QCOMPARE(k.avatar, QString("https://files.kick.com/p.webp"));

		Profile tt = tiktok::profileFromRoom(QJsonDocument::fromJson(
			"{\"data\":{\"user\":{\"nickname\":\"Alejo\",\"avatarThumb\":\"https://p16.tiktokcdn.com/a.jpeg\"}}}").object());
		QCOMPARE(tt.name, QString("Alejo"));
		QCOMPARE(tt.avatar, QString("https://p16.tiktokcdn.com/a.jpeg"));
	}
	void updates()
	{
		QVERIFY(isNewerVersion("v2.0.2", "2.0.1"));
		QVERIFY(isNewerVersion("2.0.10", "2.0.9"));
		QVERIFY(isNewerVersion("2.1", "2.0.9"));
		QVERIFY(!isNewerVersion("v2.0.1", "2.0.1"));
		QVERIFY(!isNewerVersion("2.0.0", "2.0.1"));
		QVERIFY(!isNewerVersion("", "2.0.1"));
		const QJsonObject json = QJsonDocument::fromJson(
			"{\"tag_name\":\"v2.0.2\",\"html_url\":\"https://github.com/r/releases/tag/v2.0.2\",\"assets\":["
			"{\"name\":\"obs-multichat-2.0.2-macos.zip\",\"browser_download_url\":\"https://d/mac.zip\"},"
			"{\"name\":\"obs-multichat-2.0.2-windows-x64.zip\",\"browser_download_url\":\"https://d/win.zip\"}]}").object();
		Release r = parseLatestRelease(json, "-windows-x64.zip");
		QCOMPARE(r.version, QString("2.0.2"));
		QCOMPARE(r.url, QString("https://d/win.zip"));
		QCOMPARE(parseLatestRelease(json, "-linux.zip").url, QString("https://github.com/r/releases/tag/v2.0.2"));
		QJsonObject draft = json;
		draft.insert("prerelease", true);
		QVERIFY(parseLatestRelease(draft, "-macos.zip").version.isEmpty());

		// Las novedades de la Release, en el idioma de OBS.
		QJsonObject withNotes = json;
		withNotes.insert("body", "### Español\n- Chat **más rápido**\n- Menos <cortes>\n\n### English\n- Faster chat\n");
		const QString notes = parseLatestRelease(withNotes, "-macos.zip").notes;
		QCOMPARE(notesHtml(notes, true),
			 QString::fromUtf8("<ul style=\"margin-left:14px; -qt-list-indent:0;\"><li>Chat <b>más rápido</b></li><li>Menos &lt;cortes&gt;</li></ul>"));
		QCOMPARE(notesHtml(notes, false), QString("<ul style=\"margin-left:14px; -qt-list-indent:0;\"><li>Faster chat</li></ul>"));
		QCOMPARE(notesHtml("### English\n- Only this", true), QString("<ul style=\"margin-left:14px; -qt-list-indent:0;\"><li>Only this</li></ul>"));
		QCOMPARE(notesHtml("* a\n- b", true), QString("<ul style=\"margin-left:14px; -qt-list-indent:0;\"><li>a</li><li>b</li></ul>"));
		QVERIFY(notesHtml("**Full Changelog**: https://x/compare/a...b", true).isEmpty());
		QVERIFY(notesHtml("", false).isEmpty());

		// Sin la API (403 por su límite): la versión sale de adónde redirige /releases/latest.
		const Release direct = releaseFromTagUrl("https://github.com/alejox/multi-chat/releases/tag/v2.5.4\n",
							 "alejox/multi-chat", "-macos.zip");
		QCOMPARE(direct.version, QString("2.5.4"));
		QCOMPARE(direct.assetName, QString("obs-multichat-2.5.4-macos.zip"));
		QCOMPARE(direct.url,
			 QString("https://github.com/alejox/multi-chat/releases/download/v2.5.4/obs-multichat-2.5.4-macos.zip"));
		QCOMPARE(direct.sumsUrl, QString("https://github.com/alejox/multi-chat/releases/download/v2.5.4/SHA256SUMS"));
		QVERIFY(direct.sha256.isEmpty()); // se comprueba con SHA256SUMS
		for (const char *bad : {"https://github.com/alejox/multi-chat/releases", "https://github.com/otro/repo/releases/tag/v9.9.9",
					"https://github.com/alejox/multi-chat/releases/tag/v2.6.0-beta.1",
					"https://evil.example/alejox/multi-chat/releases/tag/v9.9.9", ""})
			QVERIFY2(releaseFromTagUrl(bad, "alejox/multi-chat", "-macos.zip").version.isEmpty(), bad);
		const QString changelog = "# Changelog\n\n## 2.5.4\n\n### Español\n\n- Uno\n\n### English\n\n- One\n\n## 2.5.3\n\n- Otro\n";
		QCOMPARE(changelogSection(changelog, "2.5.4"), QString::fromUtf8("### Español\n\n- Uno\n\n### English\n\n- One"));
		QCOMPARE(notesHtml(changelogSection(changelog, "2.5.4"), true), notesHtml("- Uno", true));
		QVERIFY(changelogSection(changelog, "9.9.9").isEmpty());
	}

	void textsFillArgumentsInOnePass()
	{
		QCOMPARE(fillArgs("%1 sent %2%3", {"a%2b", QString::fromUtf8("5× "), "Rose"}),
			 QString::fromUtf8("a%2b sent 5× Rose"));
		QCOMPARE(fillArgs("%2 then %1, %3 stays, 100%", {"x", "y"}), QString("y then x, %3 stays, 100%"));
		QCOMPARE(fillArgs("%10 %1", {"a", "b", "c", "d", "e", "f", "g", "h", "i", "j"}), QString("j a"));
	}

	void textsTranslateWithEnglishFallback()
	{
		const Text raid{"Event.Raid", {"Ana", "12"}};
		QCOMPARE(translate(raid), QString("Ana is raiding with 12 viewers"));
		const Translator spanish = [](const QString &key) {
			return key == "Event.Raid" ? QString::fromUtf8("%1 está haciendo una raid con %2 espectadores")
						   : key; // obs_module_text returns the key when it is missing
		};
		QCOMPARE(translate(raid, spanish), QString::fromUtf8("Ana está haciendo una raid con 12 espectadores"));
		const Text closed{"Error.Closed", {"Kick"}};
		QCOMPARE(translate(closed, spanish), QString("Kick closed the connection"));
		QCOMPARE(translate(Text::raw("as is %1"), spanish), QString("as is %1"));
		const Text missing{"Missing.Key", {}};
		QCOMPARE(translate(missing), QString("Missing.Key"));
		QVERIFY(Text::raw("").isEmpty());
		const Text ended{"Error.LiveEnded", {}};
		QVERIFY(!ended.isEmpty());
	}

	void messagesCarryTranslatableSystemAndAuthor()
	{
		MessageOptions o;
		o.systemText = Text{"Event.GiftSubAnonymousTo", {"beto"}};
		o.authorKey = "Author.Anonymous";
		QJsonObject m = makeMessage("starvios", "c", "Anonymous", QJsonArray{}, o);
		QCOMPARE(m["systemKey"].toString(), QString("Event.GiftSubAnonymousTo"));
		QCOMPARE(m["systemArgs"].toArray(), QJsonArray({"beto"}));
		QCOMPARE(m["system"].toString(), QString("Anonymous gifted a sub to beto"));
		const Translator spanish = [](const QString &key) -> QString {
			if (key == "Event.GiftSubAnonymousTo")
				return QString::fromUtf8("Anónimo regaló una suscripción a %1");
			if (key == "Author.Anonymous")
				return QString::fromUtf8("Anónimo");
			return {};
		};
		localizeMessage(m, spanish);
		QCOMPARE(m["author"].toString(), QString::fromUtf8("Anónimo"));
		QCOMPARE(m["system"].toString(), QString::fromUtf8("Anónimo regaló una suscripción a beto"));

		QJsonObject plain = makeMessage("twitch", "c", "Fan", QJsonArray{}, MessageOptions{});
		const QJsonObject before = plain;
		localizeMessage(plain, spanish);
		QCOMPARE(plain, before);
	}

	void featuredDurationFollowsTheLength()
	{
		// Same rule featured.html used: base + per character, capped. Emotes count as two.
		QJsonObject m = makeMessage("twitch", "c", "Ana", QJsonArray{textPart("hola"), emotePart("https://e/1", "Kappa")});
		QCOMPARE(featuredTextLength(m), 6);
		m.insert("system", "Ana subscribed");
		QCOMPARE(featuredTextLength(m), 6 + 14);
		QCOMPARE(featuredTextLength(QJsonObject{}), 0);

		FeaturedHidePolicy p{true, 8, 60, 30};
		QCOMPARE(featuredDurationMs(0, p), 8000);
		QCOMPARE(featuredDurationMs(100, p), 14000);
		QCOMPARE(featuredDurationMs(100000, p), 30000); // capped by hideMax
		p.enabled = false;
		QCOMPARE(featuredDurationMs(10, p), -1); // never hides on its own
		QCOMPARE(featuredDurationMs(10, FeaturedHidePolicy{true, 0, 0, 0}), 0);

		// Several featured sources: the shortest enabled one wins; none enabled → never.
		QList<FeaturedHidePolicy> none;
		QCOMPARE(featuredDurationMs(10, none), -1);
		QList<FeaturedHidePolicy> mixed{{false, 1, 0, 1}, {true, 20, 0, 60}, {true, 5, 100, 60}};
		QCOMPARE(featuredDurationMs(10, mixed), 6000);
	}

	void localeFilesHaveEveryText()
	{
		const QHash<QString, QString> en = readLocale("en-US.ini");
		const QHash<QString, QString> es = readLocale("es-ES.ini");
		QVERIFY(!en.isEmpty());
		QVERIFY(!englishTexts().isEmpty());
		for (auto it = englishTexts().cbegin(); it != englishTexts().cend(); ++it) {
			QVERIFY2(en.value(it.key()) == it.value(), qPrintable("en-US.ini differs: " + it.key()));
			QVERIFY2(!es.value(it.key()).isEmpty(), qPrintable("es-ES.ini lacks: " + it.key()));
		}
	}

	// Both locales carry the same keys (nothing untranslated) and every key is used by the
	// plugin: by its full name, through a prefix built at run time ("Status." + status) or
	// with a trailing number ("Overlay.Sample" + i).
	void localeFilesHaveTheSameKeysAndNoOrphans()
	{
		const QHash<QString, QString> en = readLocale("en-US.ini");
		const QHash<QString, QString> es = readLocale("es-ES.ini");
		QVERIFY(!en.isEmpty());
		QVERIFY(!es.isEmpty());
		for (auto it = en.cbegin(); it != en.cend(); ++it) {
			QVERIFY2(es.contains(it.key()), qPrintable("es-ES.ini lacks: " + it.key()));
			QVERIFY2(!es.value(it.key()).trimmed().isEmpty(), qPrintable("es-ES.ini is empty: " + it.key()));
			QVERIFY2(!it.value().trimmed().isEmpty(), qPrintable("en-US.ini is empty: " + it.key()));
		}
		for (auto it = es.cbegin(); it != es.cend(); ++it)
			QVERIFY2(en.contains(it.key()), qPrintable("en-US.ini lacks: " + it.key()));

		QString code;
		QDirIterator files(QStringLiteral(MULTICHAT_SRC_DIR), {"*.cpp", "*.hpp", "*.mm", "*.c", "*.c.in"},
				   QDir::Files, QDirIterator::Subdirectories);
		while (files.hasNext()) {
			QFile file(files.next());
			if (file.open(QIODevice::ReadOnly))
				code += QString::fromUtf8(file.readAll());
		}
		QVERIFY(!code.isEmpty());
		const auto used = [&code](const QString &key) {
			if (code.contains('"' + key + '"'))
				return true;
			for (qsizetype dot = key.indexOf('.'); dot > 0; dot = key.indexOf('.', dot + 1))
				if (code.contains('"' + key.left(dot + 1) + '"'))
					return true;
			QString stem = key;
			while (!stem.isEmpty() && stem.back().isDigit())
				stem.chop(1);
			return stem != key && code.contains('"' + stem + '"');
		};
		for (auto it = en.cbegin(); it != en.cend(); ++it)
			QVERIFY2(used(it.key()), qPrintable("locale key is not used by the plugin: " + it.key()));
	}

	void releaseChecksums()
	{
		const QString macHash = "9a53e71b9c2e8624b2227f078982001a0fc1f2b06cffeb094720b82774380ebb";
		const QJsonObject json = QJsonDocument::fromJson(
			"{\"tag_name\":\"v2.0.2\",\"html_url\":\"https://github.com/r/releases/tag/v2.0.2\",\"assets\":["
			"{\"name\":\"obs-multichat-2.0.2-macos.zip\",\"browser_download_url\":\"https://d/mac.zip\","
			"\"digest\":\"SHA256:9A53E71B9C2E8624B2227F078982001A0FC1F2B06CFFEB094720B82774380EBB\"},"
			"{\"name\":\"obs-multichat-2.0.2-windows-x64.zip\",\"browser_download_url\":\"https://d/win.zip\","
			"\"digest\":\"sha1:abc\"},"
			"{\"name\":\"SHA256SUMS\",\"browser_download_url\":\"https://d/sums\"}]}").object();
		const Release mac = parseLatestRelease(json, "-macos.zip");
		QCOMPARE(mac.sha256, macHash);
		QCOMPARE(mac.assetName, QString("obs-multichat-2.0.2-macos.zip"));
		QCOMPARE(mac.sumsUrl, QString("https://d/sums"));
		QVERIFY(parseLatestRelease(json, "-windows-x64.zip").sha256.isEmpty()); // not a SHA-256 digest

		QCOMPARE(sha256FromDigest("sha256:" + macHash), macHash);
		QVERIFY(sha256FromDigest("sha256:" + macHash.left(63)).isEmpty());
		QVERIFY(sha256FromDigest("sha256:" + macHash.left(63) + "g").isEmpty());
		QVERIFY(sha256FromDigest(macHash).isEmpty());

		const QByteArray sums = "# comment\r\n"
					"0000000000000000000000000000000000000000000000000000000000000000  other.zip\r\n"
					"9A53E71B9C2E8624B2227F078982001A0FC1F2B06CFFEB094720B82774380EBB *obs-multichat-2.0.2-macos.zip\r\n"
					"bad line obs-multichat-2.0.2-linux-x86_64.tar.gz\n";
		QCOMPARE(sha256FromSums(sums, "obs-multichat-2.0.2-macos.zip"), macHash);
		QVERIFY(sha256FromSums(sums, "obs-multichat-2.0.2-linux-x86_64.tar.gz").isEmpty());
		QVERIFY(sha256FromSums(sums, "macos.zip").isEmpty()); // whole names only
		QVERIFY(sha256FromSums("", "x").isEmpty());

		const QString abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
		QVERIFY(verifySha256(QByteArray("abc"), abc));
		QVERIFY(verifySha256(QByteArray("abc"), abc.toUpper()));
		QVERIFY(!verifySha256(QByteArray("abd"), abc));
		QVERIFY(!verifySha256(QByteArray("abc"), QString()));

		QTemporaryFile file;
		QVERIFY(file.open());
		file.write("abc");
		file.flush();
		QCOMPARE(sha256OfFile(file.fileName()), abc);
		QVERIFY(sha256OfFile(file.fileName() + ".missing").isEmpty());
	}

	void profileLookupFailuresAreNotMissingChannels()
	{
		QVERIFY(isLookupFailure(0));   // DNS, timeout, no connection
		QVERIFY(isLookupFailure(403)); // blocked (Kick behind Cloudflare)
		QVERIFY(isLookupFailure(408));
		QVERIFY(isLookupFailure(429));
		QVERIFY(isLookupFailure(500));
		QVERIFY(isLookupFailure(503));
		QVERIFY(!isLookupFailure(200));
		QVERIFY(!isLookupFailure(404)); // the platform says it does not exist
		QVERIFY(!isLookupFailure(410));
		QVERIFY(!Profile{}.failed);
	}
};

QTEST_GUILESS_MAIN(ChatTest)
#include "test-chat.moc"
