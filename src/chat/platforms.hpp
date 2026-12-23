#pragma once

// Conectores y funciones de cada plataforma. Las funciones de parseo son puras para poder
// probarlas sin red (tests/).

#include "connector.hpp"

#include <QByteArray>
#include <QByteArrayView>
#include <QHash>
#include <QList>
#include <QPair>
#include <QSet>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <vector>

namespace chat {

// Estado en vivo: 1 en vivo, 0 offline, -1 no se sabe.
struct LiveResult {
	int live = -1;
	int viewers = -1; // espectadores ahora mismo, -1 si no se sabe
	QString videoId;  // YouTube: directo encontrado
};

// Busca el directo activo / consulta si el canal está en vivo. Bloquea (red).
LiveResult checkLive(const SourceInfo &source);

// Nombre visible y foto de perfil de un canal (vacíos si no se pudo saber).
struct Profile {
	QString name;
	QString avatar; // URL https de la imagen
	bool failed = false; // the lookup failed (network, server, blocked): unknown, not missing
};
// True if an HTTP status (0 = no response) means the lookup failed rather than "not found".
bool isLookupFailure(int status);
// Consulta el perfil del canal. Bloquea (red).
Profile fetchProfile(const SourceInfo &source);

// A made-up support message to try the overlays and the voice without a real one. `index` picks
// the kind in turn: Super Chat, bits, subscription, Kicks, gifted subs and raid.
QJsonObject testSupportMessage(int index, const QString &channel);

std::shared_ptr<Connector> createConnector(const SourceInfo &source, Connector::PostFn post,
					   Connector::ReportFn report);

// Why an entry is not valid. The UI translates it with entryErrorKey(); `arg` in parseEntry is the
// offending text (the whole entry, the platform word or the user name).
enum class EntryError {
	None,
	Empty,
	Format,
	Platform,
	TwitchUser,
	KickUser,
	TikTokUser,
	StarviosUser,
	YouTubeUrl,
	StarviosUrl,
};
// "Entry.Error.<Name>" in data/locale; nullptr for None. The text has a %1 for `arg`.
const char *entryErrorKey(EntryError error);

// Interpreta "twitch:canal", "youtube:@canal", "kick:canal", "tiktok:@usuario", "starvios:usuario", "demo:demo" o una URL.
// Devuelve false y rellena `error` si no es válida.
bool parseEntry(const QString &entry, SourceInfo &out, EntryError &error, QString &arg);
// Same, with an untranslated English explanation (logs and tests).
bool parseEntry(const QString &entry, SourceInfo &out, QString &error);

// Text typed in the settings dialog as an entry: kept as is when it is a URL or starts with a
// platform word and ":", otherwise prefixed with `platform`. Empty for blank text.
QString entryFromInput(const QString &text, const QString &platform);
// Platform to preselect from the name of OBS's streaming service (Settings → Stream): "Twitch",
// "YouTube - RTMPS", "Kick", "TikTok LIVE"... Anything else (custom servers, multistream services)
// gives "twitch".
QString platformForService(const QString &service);
// The test chat ("demo:demo", added by the "test messages" option).
inline bool isDemo(const SourceInfo &source)
{
	return source.platform == QLatin1String("demo");
}

// A configured chat. Paused chats (enabled = false) stay in the list but are not connected.
struct ChatEntry {
	QString entry;
	bool enabled = true;
	bool operator==(const ChatEntry &other) const { return entry == other.entry && enabled == other.enabled; }
	bool operator!=(const ChatEntry &other) const { return !(*this == other); }
};
// config.json: "chats" holds the entries in the user's order (strings, as earlier versions wrote
// them; objects {"entry", "enabled"} are also read) and "disabled" the paused ones. Missing
// "enabled" means enabled. Writing only touches those two keys, and drops "disabled" when empty.
QList<ChatEntry> chatEntriesFromJson(const QJsonObject &config);
void chatEntriesToJson(const QList<ChatEntry> &entries, QJsonObject &config);

struct EntryProblem {
	EntryError code = EntryError::None;
	QString arg;
};
// The chats to connect: enabled, valid, without repeats, in the user's order, with the test chat
// last when `demo`. `errors` lists the invalid entries (paused ones included).
struct SourcePlan {
	std::vector<SourceInfo> sources;
	QList<EntryProblem> errors;
};
SourcePlan planSources(const QList<ChatEntry> &entries, bool demo);

// The global "test messages" switch ("testMessages" in config.json): the test chat in the dock
// and the sample messages of every on-screen source. Missing = never decided = off.
bool testMessagesEnabled(const QJsonObject &config);
// Migration from the per-source "preview" of older scenes: a source whose preview was turned on
// by hand turns the switch on, but only while nobody decided yet. Returns true when it changed.
bool adoptLegacyPreview(QJsonObject &config, bool legacyPreview);

namespace twitch {
struct IrcMessage {
	QHash<QString, QString> tags;
	QString prefix;
	QString command;
	QStringList params;
};
IrcMessage parseIrc(const QString &line);
QJsonArray splitEmotes(const QString &body, const QString &emotesTag);
// Badge pictures by "set/version" ("subscriber/12" → {url, title}).
using BadgeSet = QHash<QString, QJsonObject>;
// From GQL's [{setID, version, title, imageURL}] (global badges or a channel's broadcastBadges).
BadgeSet parseBadgeSet(const QJsonArray &badges);
// The badge pictures of a "badges" tag ("moderator/1,subscriber/12"): the channel's own first,
// then Twitch's. Roles (broadcaster, moderator, vip, subscriber, founder, staff) are marked.
QJsonArray badgeImages(const QString &tag, const BadgeSet &channel, const BadgeSet &global);
// The chat modes of a ROOMSTATE (see roomStateEvent): subs, emotes, followers:<min>, slow:<s>.
QStringList roomModes(const QHash<QString, QString> &tags);
// The colour of an announcement (msg-param-color: PRIMARY, BLUE, GREEN, ORANGE, PURPLE).
QString announcementColor(const QString &name);
// Devuelve un objeto vacío si la línea no es un mensaje de chat. With badge sets, the message
// carries the badge pictures.
QJsonObject toMessage(const IrcMessage &msg, const QString &channel, const BadgeSet *channelBadges = nullptr,
		      const BadgeSet *globalBadges = nullptr);
// CLEARMSG / CLEARCHAT as a moderation event (see message.hpp); empty for anything else.
QJsonObject toDeletion(const IrcMessage &msg);
LiveResult checkLive(const QString &channel);
// En la respuesta de GQL a {user{displayName profileImageURL}}.
Profile profileFromGql(const QJsonObject &response);
Profile fetchProfile(const QString &channel);
// EventSub: a "notification" message (channel.follow, channel points redemptions) as a chat
// message; empty for anything else.
QJsonObject eventSubMessage(const QJsonObject &message, const QString &channel);
// Respuesta de https://id.twitch.tv/oauth2/validate.
struct TokenInfo {
	QString clientId, userId, login;
	QStringList scopes;
};
TokenInfo parseValidate(const QJsonObject &response);
// Respuesta de la renovación (Twitch /oauth2/token o TwitchTokenGenerator /api/v2/tokens/refresh).
struct RefreshResult {
	QString accessToken, refreshToken;
	int expiresIn = 0;
};
RefreshResult parseRefresh(const QJsonObject &response);
// Pide un token nuevo con el refresh token: con la app propia (id y secreto) directamente en
// Twitch; si no, con TwitchTokenGenerator. accessToken vacío = falló. Hace red.
RefreshResult refreshAccessToken(const QString &refreshToken, const QString &clientId, const QString &clientSecret);

// Lo que se escribe en la caja de chat del panel: texto normal o /ban, /unban (/untimeout),
// /timeout (/to) usuario [duración] [motivo]. Delete solo llega desde el menú de un mensaje.
struct Command {
	enum Kind { Chat, Ban, Unban, Timeout, Delete, Invalid } kind = Invalid;
	QString user;   // en minúsculas, sin @
	QString text;   // Chat
	QString reason; // Ban, Timeout
	int seconds = 0; // Timeout
	Text error;      // Invalid
};
Command parseCommand(const QString &input);
// "600", "10m", "1h", "1d", "1w" en segundos (de 1 s a 2 semanas); 0 si no es una duración.
int parseDuration(const QString &text);
QString formatDuration(int seconds);
// Permiso del token que necesita cada acción.
QString requiredScope(Command::Kind kind);

struct ActionAuth {
	QString token, refreshToken, clientId, clientSecret;
};
struct ActionResult {
	bool ok = false;
	Text message; // vacío = nada que decir (mensaje enviado)
	QString newToken, newRefreshToken; // si hubo que renovar el token
};
// Ejecuta la acción en el canal con la API de Twitch (bloquea: hacerlo fuera del hilo de la
// interfaz). userId/messageId: del mensaje del menú, para no tener que buscarlos.
ActionResult runAction(const ActionAuth &auth, const QString &channel, const Command &cmd,
		       const QString &userId = {}, const QString &messageId = {});
// Profile pictures of chatters by user id, in one request (up to 100 ids). `ok` is false when the
// request failed; an id missing from the result has no picture or does not exist.
QHash<QString, QString> avatarsFromGql(const QJsonObject &response);
QHash<QString, QString> fetchAvatars(const QStringList &userIds, bool *ok = nullptr);
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report);
} // namespace twitch

namespace kick {
QJsonArray splitContent(const QString &content);
// The channel's subscriber badges (/api/v2/channels → subscriber_badges): months → picture.
using SubscriberBadges = QList<QPair<int, QString>>;
SubscriberBadges parseSubscriberBadges(const QJsonArray &badges);
// ChatMessageEvent (and the message inside PinnedMessageCreatedEvent) as a chat message.
QJsonObject toMessage(const QJsonObject &data, const QString &channel, const SubscriberBadges &subscriberBadges = {});
// RewardRedeemedEvent, KicksGifted, SubscriptionEvent, GiftedSubscriptionsEvent and StreamHostEvent
// as a highlighted message; empty for any other event.
QJsonObject toEventMessage(const QString &event, const QJsonObject &data, const QString &channel);
// PredictionUpdated as a poll event (see message.hpp); empty if it is not one.
QJsonObject toPrediction(const QJsonObject &data);
// Pusher events MessageDeletedEvent, UserBannedEvent and ChatroomClearEvent as a moderation event
// (see message.hpp); empty for any other event.
QJsonObject toDeletion(const QString &event, const QJsonObject &data);
LiveResult checkLive(const QString &channel);
// En la respuesta de /api/v2/channels/<canal>.
Profile profileFromChannel(const QJsonObject &channel);
Profile fetchProfile(const QString &channel);
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report);
} // namespace kick

namespace youtube {
QJsonObject toMessage(const QJsonObject &action, const QString &channel);
// markChatItemAsDeletedAction, markChatItemsByAuthorAsDeletedAction, removeChatItemAction and
// removeChatItemByAuthorAction as a moderation event (see message.hpp); empty for other actions.
QJsonObject toDeletion(const QJsonObject &action);
// Polls (show/update/close) and the pinned message (add/remove banner) as chat events (see
// message.hpp); empty for other actions.
QJsonObject toChatEvent(const QJsonObject &action, const QString &channel);
// In the HTML of the chat page: the poll and the pinned message already there, as chat events.
QJsonArray eventsFromPage(const QString &html, const QString &channel);
// In the HTML of the chat page: the Super Chats YouTube has pinned right now, as messages with
// paid.pin = seconds left, "pinned" (on screen they are only pinned) and "recovered" (not read aloud).
QJsonArray pinnedFromPage(const QString &html, const QString &channel);
// In the HTML of the chat page: the continuation to start reading from. Prefers "Live chat" (every
// message) over the default "Top chat" (filtered); falls back to the first one in the page.
QString firstContinuation(const QString &html);
// How long to wait before the next poll (ms): 2 s while messages keep coming, up to 5 s after
// several empty polls, never more than what YouTube asked for.
int pollDelay(int timeoutMs, int emptyPolls);
// The last message ids seen, to not repeat messages after a reconnection.
class SeenIds {
public:
	// false if the id was already there. An empty id always counts as new.
	bool add(const QString &id);

private:
	static constexpr int kMax = 600;
	QSet<QString> set_;
	QStringList order_;
};
// Siguiente continuación del chat y cuánto esperar (ms).
QString nextContinuation(const QJsonObject &liveChatContinuation, int &timeoutMs);
// Busca el id del vídeo en una URL (watch?v=, youtu.be/, /live/).
QString parseVideoId(const QString &value);
// En el HTML de /@canal/live: id del directo si está en vivo.
QString liveVideoFromPage(const QString &html);
// En el HTML de un directo: espectadores ahora mismo, o -1.
int viewersFromPage(const QString &html);
LiveResult checkLive(const SourceInfo &source);
// En el HTML de la página del canal o de un vídeo.
Profile profileFromPage(const QString &html);
Profile fetchProfile(const SourceInfo &source);
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report);
} // namespace youtube

namespace tiktok {
// Espectadores de un WebcastRoomUserSeqMessage; -1 si no viene.
int roomViewers(QByteArrayView data);
// Lector mínimo de protobuf (formato binario de TikTok LIVE).
class Proto {
public:
	explicit Proto(QByteArrayView data) : data_(data) {}
	// Avanza al siguiente campo. Devuelve false al terminar o si los datos no son válidos.
	bool next();
	int field() const { return field_; }
	quint64 varint() const { return varint_; }
	QByteArrayView bytes() const { return bytes_; }
	QString string() const { return QString::fromUtf8(bytes_); }

private:
	bool readVarint(quint64 &out);

	QByteArrayView data_;
	qsizetype pos_ = 0;
	int field_ = 0;
	quint64 varint_ = 0;
	QByteArrayView bytes_;
};

// Escritor mínimo de protobuf para los mensajes que enviamos.
class ProtoWriter {
public:
	ProtoWriter &varint(int field, quint64 value);
	ProtoWriter &bytes(int field, QByteArrayView value);
	QByteArray data() const { return out_; }

private:
	void raw(quint64 value);
	QByteArray out_;
};

// Un mensaje del directo (método + contenido protobuf).
struct Event {
	QString method;
	QByteArray payload;
};

struct FetchResult {
	QList<Event> events;
	QString internalExt;
	QString pushServer;
	QList<QPair<QString, QString>> routeParams;
	bool needAck = false;
};
FetchResult parseFetchResult(QByteArrayView data);

// Devuelve un objeto vacío si el evento no se muestra en el chat.
QJsonObject toMessage(const Event &event, const QString &channel);
// En la respuesta de /api-live/user/room/: id de la sala, si está en vivo y espectadores.
LiveResult parseRoom(const QJsonObject &response, QString &roomId);
// En la misma respuesta: nombre y foto del usuario.
Profile profileFromRoom(const QJsonObject &response);
Profile fetchProfile(const QString &channel);
LiveResult checkLive(const QString &channel);
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report);
} // namespace tiktok

namespace starvios {
// chat_interactive_state ({poll, prediction}) as a poll event, or its removal when there is none.
QJsonObject interactiveEvent(const QJsonObject &state, qint64 nowMs);
// Una trama de Supabase Realtime. Por el mismo socket llegan tramas de control en texto JSON
// ([join_ref, ref, topic, event, payload]) y difusiones binarias con los mensajes del chat.
struct Frame {
	enum class Type {
		Invalid,   // datos mal formados
		Ignored,   // bien formada, pero de un tipo que aquí no interesa
		Control,   // texto: event es phx_reply, phx_error, phx_close...
		Broadcast, // binaria: event es el de la difusión ("msg"), payload su contenido JSON
	};
	Type type = Type::Invalid;
	QString ref;
	QString topic;
	QString event;
	QJsonObject payload;
};
// Decide el formato mirando el contenido: los backends de net:: no distinguen texto de binario.
Frame decodeFrame(QByteArrayView data);
// A "postgres_changes" event of the live_chat_messages table (payload.data: type, record) in the
// shape of the page's "msg" broadcast ({op, msg}); empty for anything else.
QJsonObject broadcastFromChange(const QJsonObject &payload);

// Emotes de la plataforma: código en minúsculas → URL de la imagen.
using EmoteMap = QHash<QString, QString>;
// En la respuesta de /api/public/emotes. Descarta las entradas con un código o una ruta sospechosos.
EmoteMap parseEmoteCatalog(const QJsonObject &response);
// Separa el texto de los :código: conocidos, como hace la página. Los enlaces quedan intactos.
QJsonArray splitBody(const QString &body, const EmoteMap &emotes);

// Nombre visible de una fila de live_chat_messages: display_name o username; vacío si no trae perfil.
QString authorOf(const QJsonObject &row);
// Convierte una fila en un mensaje. Devuelve un objeto vacío si no hay nada que mostrar (sin id,
// borrada, vacía). ownerId es el id del canal: su dueño lleva insignia aunque la fila no la traiga.
QJsonObject toMessage(const QJsonObject &row, const QString &channel, const QString &ownerId = {},
		      const EmoteMap &emotes = {}, bool recovered = false);

// A broadcast payload {op, msg} that deletes an already shown row (op DELETE, or UPDATE with
// is_deleted) as a moderation event (see message.hpp); empty otherwise.
QJsonObject toDeletion(const QJsonObject &payload);

// En la respuesta de /api/public/discovery. Rellena los ids solo si el directo está en vivo.
LiveResult parseDiscovery(const QJsonObject &response, QString &streamId, QString &channelId);
Profile profileFromDiscovery(const QJsonObject &response);
// En la respuesta de live_viewer_counts: espectadores de ese directo, o -1.
int viewersFromCounts(const QJsonArray &rows, const QString &streamId);

// Para recuperarse si Starvios cambia su clave pública: la ruta de /assets/client-*.js en el HTML
// de la portada, y la clave y la URL del proyecto dentro de ese módulo.
QString clientScriptFromHtml(const QString &html);
bool credentialsFromScript(const QString &script, QString &key, QString &projectUrl);

LiveResult checkLive(const QString &channel);
Profile fetchProfile(const QString &channel);

// Tiempos de la sesión; las pruebas los acortan.
struct Timing {
	int joinTimeoutMs = 15000;
	int heartbeatMs = 25000;
	int discoveryMs = 60000; // comprueba si el directo sigue siendo el mismo
	int offlineMs = 30000;   // sin directo: cada cuánto se vuelve a preguntar
};
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report,
				  Timing timing = {});
// Olvida la clave recuperada y los emotes. Solo para las pruebas: ese estado es de todo el proceso.
void resetSharedState();
} // namespace starvios

namespace demo {
std::shared_ptr<Connector> create(const SourceInfo &source, Connector::PostFn post, Connector::ReportFn report);
} // namespace demo

} // namespace chat

#include <QMetaType>
Q_DECLARE_METATYPE(chat::twitch::Command)
