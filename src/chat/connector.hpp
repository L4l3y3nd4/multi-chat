#pragma once

// Conector de chat: un hilo que mantiene la conexión con una plataforma y reconecta solo.

#include "../net/net.hpp"
#include "message.hpp"

#include <QJsonObject>
#include <QString>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace chat {

// Un chat configurado por el usuario ("twitch:micanal").
struct SourceInfo {
	QString key;             // twitch:micanal (en minúsculas)
	QString platform;        // twitch | youtube | kick | tiktok | starvios | demo
	QString channel;         // micanal · @micanal · id del vídeo
	QString extra;           // Kick: id del chatroom · YouTube: id del directo
	bool videoFixed = false; // YouTube: el usuario indicó un directo concreto
	QString token;           // Twitch: token OAuth opcional (seguidores y canjes por EventSub)
	QString refreshToken;    // Twitch: para renovar `token` cuando caduca
	QString clientId, clientSecret; // Twitch: app propia (renueva con Twitch); vacío = TwitchTokenGenerator
	// Twitch: el conector renovó el token; guardar el nuevo par (llamado desde su hilo).
	std::function<void(const QString &token, const QString &refreshToken)> onTokens;
};

// Throw this inside session() to report an error to the user. what() is the English text; the
// UI shows text() translated.
struct ChatError : std::runtime_error {
	explicit ChatError(Text text) : std::runtime_error(translate(text).toStdString()), text_(std::move(text)) {}
	const Text &text() const { return text_; }

private:
	Text text_;
};

class Connector : public std::enable_shared_from_this<Connector> {
public:
	using PostFn = std::function<void(QJsonObject)>;
	// detail is translated on the main thread (see chat::translate).
	using ReportFn = std::function<void(const QString &status, const Text &detail)>;

	Connector(SourceInfo source, PostFn post, ReportFn report);
	virtual ~Connector();

	void start();
	// No bloquea: pide parar y corta la conexión. Luego hay que llamar a join().
	void stop();
	bool finished() const { return done_; }
	void join();

protected:
	virtual void session() = 0;

	bool stopped() const { return stopping_; }
	// Espera interrumpible. Devuelve true si se pidió parar.
	bool wait(int ms);
	// Registra el WebSocket activo para que stop() pueda cortarlo.
	void setSocket(std::shared_ptr<net::WebSocket> ws);
	std::shared_ptr<net::WebSocket> openSocket(const std::string &url, const net::Headers &headers = {});

	SourceInfo source_;
	PostFn post_;
	ReportFn report_;

private:
	void run();

	std::thread thread_;
	std::atomic<bool> stopping_{false};
	std::atomic<bool> done_{false};
	std::mutex mutex_;
	std::condition_variable cv_;
	std::shared_ptr<net::WebSocket> ws_;
};

} // namespace chat
