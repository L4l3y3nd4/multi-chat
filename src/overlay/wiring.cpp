// Shared state of the Multichat sources and what the chat manager sends to their pages.

#include "source-internal.hpp"
#include "../chat/message.hpp"
#include "../ui/avatar-cache.hpp"

#include <cmath>

namespace overlay_source {

// OBS puede crear y destruir fuentes desde otros hilos: el acceso a la lista va con candado.
// El candado solo cubre la lista (y lastSources): nunca se mantiene durante llamadas a OBS que
// toman los candados de escenas o fuentes, porque OBS llama a ov_destroy con esos candados
// tomados y se bloquearían mutuamente.
std::mutex sourcesMutex;
std::set<OverlaySource *> sources;
// Con OBS transmitiendo nunca se muestran los mensajes de ejemplo.
std::atomic<bool> streaming{false};
// ChatManager::testMessages(): the pages show sample messages while there is no chat.
std::atomic<bool> sampleMessages{false};

namespace {

void sendTo(obs_source_t *browser, const QJsonObject &payload)
{
	const QByteArray json = QJsonDocument(payload).toJson(QJsonDocument::Compact);
	calldata_t cd;
	calldata_init(&cd);
	calldata_set_string(&cd, "eventName", "multichat");
	calldata_set_string(&cd, "jsonString", json.constData());
	proc_handler_call(obs_source_get_proc_handler(browser), "javascript_event", &cd);
	calldata_free(&cd);
}

// La fuente de navegador propia de la ventana flotante (con una referencia), o nullptr.
obs_source_t *floatBrowserRef(OverlaySource *s, QString *layout = nullptr, double *scale = nullptr)
{
	std::lock_guard<std::mutex> lock(s->floatingMutex);
	if (layout)
		*layout = s->floatLayout;
	if (scale)
		*scale = s->floatScale;
	return s->floatBrowser ? obs_source_get_ref(s->floatBrowser) : nullptr;
}

} // namespace

// A la página de la fuente y, si la ventana flotante tiene la suya, también a esa.
void send(OverlaySource *s, const QJsonObject &payload)
{
	if (s->browser)
		sendTo(s->browser, payload);
	if (obs_source_t *own = floatBrowserRef(s)) {
		sendTo(own, payload);
		obs_source_release(own);
	}
}

// Últimos canales conocidos (live y espectadores), para las fuentes de espectadores.
// Va con sourcesMutex.
QJsonArray lastSources;

QJsonObject configOf(const OverlaySource *s)
{
	std::lock_guard<std::mutex> lock(s->mutex);
	return s->config;
}

// Último estado del destacado, para mandarlo a las fuentes nuevas y tras recargar la página.
// Se escribe en el hilo de la interfaz y se lee desde donde OBS cree las fuentes.
std::mutex featuredMutex;
QJsonObject featuredState{{"type", "featured"}, {"message", QJsonValue::Null}, {"at", 0}};

// The manager decides when the message hides (it sends an empty one); "at" tells the page
// apart two consecutive features of the same message.
void sendFeatured(OverlaySource *s)
{
	QJsonObject payload;
	{
		std::lock_guard<std::mutex> lock(featuredMutex);
		payload = featuredState;
	}
	send(s, payload);
}

// Alguna fuente de ese tipo tiene activada la foto de perfil. Sin ninguna, no se pide ninguna foto.
bool wantsAvatars(Kind kind)
{
	bool wanted = false;
	forEachSource([&](OverlaySource *s) {
		if (s->kind == kind && !wanted)
			wanted = configOf(s).value("avatars").toBool();
	});
	return wanted;
}

// El mensaje con la foto de su autor. En Twitch y Kick puede no saberse todavía: entonces lleva
// "akey", y cuando la foto llega la página recibe {type: "avatar", key, url}.
QJsonObject withAvatar(const QJsonObject &message)
{
	QJsonObject out = AvatarCache::instance().withAvatar(message);
	if (!out.contains("avatar")) {
		const QString key = chat::avatarKey(out);
		if (!key.isEmpty())
			out.insert("akey", key);
	}
	return out;
}

void sendAll(const QJsonObject &payload)
{
	forEachSource([&](OverlaySource *s) {
		if (s->kind == Kind::Chat)
			send(s, payload);
	});
}

// ---- Fuente de espectadores ----

// Viewers and clock boxes are measured on the UI thread (see requestMeasure).
void refresh(OverlaySource *s)
{
	requestMeasure(s);
}

void sendConfig(OverlaySource *s)
{
	QJsonObject config = configOf(s);
	config.insert("streaming", streaming.load());
	config.insert("sample", sampleMessages.load());
	if (s->browser)
		sendTo(s->browser, QJsonObject{{"type", "config"}, {"config", config}});
	sendFloatConfig(s);
}

QJsonObject floatConfig(OverlaySource *s, const QString &layout, double scale)
{
	QJsonObject config = configOf(s);
	config.insert("streaming", streaming.load());
	config.insert("sample", sampleMessages.load());
	// layout = "disposición|fecha y hora|estilo" (ver floating-window.cpp); "same" deja lo de la fuente.
	const QString ownLayout = layout.section('|', 0, 0), ownClock = layout.section('|', 1, 1);
	if (ownLayout != QLatin1String("same") && !ownLayout.isEmpty())
		config.insert("layout", ownLayout);
	if (ownClock != QLatin1String("same") && !ownClock.isEmpty())
		config.insert("clock", ownClock == QLatin1String("show"));
	// Chat limpio: sin el fondo de los mensajes ni el general, y sin el estilo de fondo.
	if (layout.section('|', 2, 2) == QLatin1String("clean")) {
		config.insert("background", false);
		config.insert("panel", false);
		config.insert("style", QStringLiteral("solid"));
	}
	if (scale != 1.0)
		config.insert("size", std::max(8, int(std::lround(config.value("size").toInt(22) * scale))));
	return config;
}

// La página de la ventana flotante recibe la misma configuración con su propia disposición.
void sendFloatConfig(OverlaySource *s)
{
	QString layout;
	double scale = 1.0;
	obs_source_t *own = floatBrowserRef(s, &layout, &scale);
	if (!own)
		return;
	sendTo(own, QJsonObject{{"type", "config"}, {"config", floatConfig(s, layout, scale)}});
	obs_source_release(own);
}

// Forwards the chat manager's events to the pages and resends the config every few seconds.
void connectManager()
{
	ChatManager &manager = ChatManager::instance();
	sampleMessages = manager.testMessages();
	QObject::connect(&manager, &ChatManager::testMessagesChanged, &manager, [](bool on) {
		sampleMessages = on;
		forEachSource([](OverlaySource *s) {
			sendConfig(s);
			refresh(s); // the viewers box shows or drops its sample numbers
		});
	});
	QObject::connect(&manager, &ChatManager::message, &manager,
			 [](const QJsonObject &m) {
				 sendAll(QJsonObject{{"type", "message"},
						     {"message", wantsAvatars(Kind::Chat) ? withAvatar(m) : m}});
			 });
	QObject::connect(&AvatarCache::instance(), &AvatarCache::ready, &manager,
			 [](const QString &key, const QString &url) {
				 sendAll(QJsonObject{{"type", "avatar"}, {"key", key}, {"url", url}});
				 // El destacado esperaba esa foto.
				 bool changed = false;
				 {
					 std::lock_guard<std::mutex> lock(featuredMutex);
					 QJsonObject m = featuredState.value("message").toObject();
					 if (m.value("akey").toString() == key) {
						 m.remove("akey");
						 m.insert("avatar", url);
						 featuredState.insert("message", m);
						 changed = true;
					 }
				 }
				 if (changed)
					 forEachSource([](OverlaySource *s) {
						 if (s->kind == Kind::Featured)
							 sendFeatured(s);
					 });
			 });
	QObject::connect(&manager, &ChatManager::cleared, &manager, [] { sendAll(QJsonObject{{"type", "clear"}}); });
	// Undo after clearing: the chat sources get the history back with their own event, not
	// through "message", so the voice source (which listens to ChatManager::message) does
	// not read them again. The page keeps at most its own limit anyway.
	QObject::connect(&manager, &ChatManager::restored, &manager, [] {
		const QJsonArray history = ChatManager::instance().history();
		QJsonArray recent;
		const bool avatars = wantsAvatars(Kind::Chat);
		for (qsizetype i = std::max<qsizetype>(0, history.size() - 50); i < history.size(); ++i)
			recent.append(avatars ? QJsonValue(withAvatar(history.at(i).toObject())) : history.at(i));
		sendAll(QJsonObject{{"type", "restore"}, {"messages", recent}});
	});
	// The deletion event already has type "delete", source and the ids to remove.
	QObject::connect(&manager, &ChatManager::deleted, &manager, [](const QJsonObject &d) { sendAll(d); });
	// Polls, pinned messages and chat modes: each change right away, and all of them with the
	// heartbeat below, for pages that reload.
	QObject::connect(&manager, &ChatManager::chatEvent, &manager,
			 [](const QJsonObject &e) { sendAll(QJsonObject{{"type", "event"}, {"event", e}}); });
	auto pushViewers = [] {
		const QJsonArray list = ChatManager::instance().state().value("sources").toArray();
		{
			std::lock_guard<std::mutex> lock(sourcesMutex);
			lastSources = list;
		}
		forEachSource([](OverlaySource *s) {
			if (s->kind == Kind::Viewers)
				refreshViewers(s);
		});
	};
	QObject::connect(&manager, &ChatManager::stateChanged, &manager, pushViewers);
	QObject::connect(&manager, &ChatManager::featuredChanged, &manager, [](const QJsonObject &plain) {
		const QJsonObject m = plain.isEmpty() || !wantsAvatars(Kind::Featured) ? plain : withAvatar(plain);
		{
			std::lock_guard<std::mutex> lock(featuredMutex);
			featuredState.insert("message", m.isEmpty() ? QJsonValue(QJsonValue::Null) : QJsonValue(m));
			featuredState.insert("at", ChatManager::instance().featuredAt());
		}
		forEachSource([](OverlaySource *s) {
			if (s->kind == Kind::Featured)
				sendFeatured(s);
		});
	});

	// La página puede recargarse (al cambiar el tamaño, al volver a la escena...):
	// le reenviamos la configuración cada pocos segundos.
	auto *heartbeat = new QTimer(&manager);
	heartbeat->setInterval(3000);
	QObject::connect(heartbeat, &QTimer::timeout, &manager, [] {
		forEachSource([](OverlaySource *s) {
			sendConfig(s);
			if (s->kind == Kind::Featured)
				sendFeatured(s);
		});
		sendAll(QJsonObject{{"type", "events"}, {"events", ChatManager::instance().chatEvents()}});
	});
	QObject::connect(heartbeat, &QTimer::timeout, &manager, pushViewers);
	// La cinta horizontal sigue al lienzo si cambia su resolución.
	QObject::connect(heartbeat, &QTimer::timeout, &manager, [] {
		forEachSource([](OverlaySource *s) {
			const QJsonObject config = configOf(s);
			if (fitsCanvas(s->kind, config) && s->width != tickerWidth(config)) {
				s->width = tickerWidth(config);
				resizeBrowser(s);
			}
		});
	});
	heartbeat->start();
}

} // namespace overlay_source
