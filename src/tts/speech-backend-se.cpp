// The synthesizer the voice source uses: StreamElements voices ("se:…") are fetched from
// StreamElements; everything else, and any StreamElements request that fails, goes to the
// system synthesizer (speech-backend-win/mac/linux).

#include "speech-backend-se.hpp"
#include "streamelements-voice.hpp"
#include "../net/net.hpp"

#include <atomic>
#include <list>
#include <mutex>
#include <thread>

namespace tts {

namespace {

class RoutingBackend : public SpeechBackend {
public:
	RoutingBackend() : system_(createSpeechBackend()) {}

	~RoutingBackend() override
	{
		++generation_->value;
		std::lock_guard<std::mutex> lock(threadsMutex_);
		for (Worker &w : workers_)
			if (w.thread.joinable())
				w.thread.join(); // como mucho lo que tarde la petición (8 s)
	}

	void speak(const SpeechRequest &request, PcmCallback onPcm, DoneCallback onDone) override
	{
		const QString key = streamelements::key();
		if (!streamelements::isVoice(request.voiceId) || key.isEmpty()) {
			speakSystem(request, std::move(onPcm), std::move(onDone));
			return;
		}
		reap();
		const uint64_t generation = ++generation_->value;
		auto gen = generation_;
		auto system = system_;
		const std::string url = streamelements::speechUrl(streamelements::voiceName(request.voiceId), request.text, key);
		std::lock_guard<std::mutex> lock(threadsMutex_);
		workers_.emplace_back();
		Worker &w = workers_.back();
		auto finished = w.finished;
		w.thread = std::thread([url, request, onPcm, onDone, gen, generation, system, finished] {
			const net::Response res = net::get(url, {}, 8000);
			PcmBuffer pcm;
			if (res.ok())
				pcm = streamelements::decodeMp3(res.body);
			if (gen->value == generation) {
				if (!pcm.samples.empty()) {
					onPcm(std::move(pcm));
					onDone();
				} else if (system) {
					// StreamElements no respondió o cambió: se lee con la voz del sistema.
					SpeechRequest fallback = request;
					fallback.voiceId.clear();
					system->speak(fallback, onPcm, onDone);
				} else {
					onDone();
				}
			}
			*finished = true;
		});
	}

	void stop() override
	{
		++generation_->value;
		if (system_)
			system_->stop();
	}

private:
	struct Generation {
		std::atomic<uint64_t> value{0};
	};
	struct Worker {
		std::thread thread;
		std::shared_ptr<std::atomic<bool>> finished = std::make_shared<std::atomic<bool>>(false);
	};

	void speakSystem(const SpeechRequest &request, PcmCallback onPcm, DoneCallback onDone)
	{
		SpeechRequest r = request;
		if (streamelements::isVoice(r.voiceId))
			r.voiceId.clear(); // sin clave de StreamElements: la voz del sistema
		if (system_)
			system_->speak(r, std::move(onPcm), std::move(onDone));
		else
			onDone();
	}

	// Recoge los hilos que ya terminaron.
	void reap()
	{
		std::lock_guard<std::mutex> lock(threadsMutex_);
		for (auto it = workers_.begin(); it != workers_.end();) {
			if (*it->finished) {
				it->thread.join();
				it = workers_.erase(it);
			} else {
				++it;
			}
		}
	}

	std::shared_ptr<SpeechBackend> system_;
	std::shared_ptr<Generation> generation_ = std::make_shared<Generation>();
	std::mutex threadsMutex_;
	std::list<Worker> workers_;
};

} // namespace

std::unique_ptr<SpeechBackend> createVoiceBackend()
{
	return std::make_unique<RoutingBackend>();
}

} // namespace tts
