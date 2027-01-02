#pragma once
// Decides when a connected A2DP sink that receives no audio needs a repair.
// Pure logic, no Windows dependency, so it can be unit tested (tests/AudioStallPolicyTests.cpp).
//
// Background (docs/research/2026-09-12-bt-interrupt-no-sound.md): on Windows 11 the Bluetooth
// driver can keep the capture pin running while handing no samples to the audio engine. The
// phone streams, the connection looks fine, and nothing is heard.

#include <cstdint>
#include <cwctype>
#include <optional>
#include <string>
#include <string_view>

namespace apc::stall
{
	struct Config
	{
		float peakThreshold = 0.00001F;   // capture peak above this counts as audio
		// Streaming without any audio for this long = stalled. A healthy start brings audio
		// ~170 ms after the jack (iPhone); a kick on a slower start only costs ~0.2 s of silence.
		uint64_t silenceToKickMs = 350;
		uint64_t kickGapMs = 500;         // minimum time between two kicks (audio returns ~175 ms after one)
		uint64_t reopenGapMs = 10000;     // minimum time between the last kick and a reopen
		int maxKicks = 2;                 // session mute/unmute kicks before reopening
		uint64_t quietResetMs = 30000;    // a stop this long is a real pause: repairs start over
		bool reopenAllowed = true;        // false when the parent reopened this device recently
	};

	struct Sample
	{
		uint64_t nowMs = 0;
		std::optional<bool> streaming;  // jack state of the bridge pin; nullopt if unreadable
		float peak = 0.0F;              // capture endpoint peak
		bool userMuted = false;         // the loopback session was muted by someone else
	};

	enum class Action
	{
		None,
		Kick,    // mute then unmute the loopback session
		Reopen,  // close the connection and let the parent open it again
		GiveUp,  // nothing more to try in this streaming episode
	};

	struct Decision
	{
		Action action = Action::None;
		bool episodeStarted = false;  // the phone started streaming
		bool audioArrived = false;    // first audio of this episode
		bool fullHold = false;        // Kick: hold the mute for its full length
	};

	// The audio service's loopback session for an A2DP sink has an identifier ending in
	// "%b{<capture endpoint GUID>}". Ordinary app sessions end in "%b{00000000-...}".
	std::optional<std::wstring> EndpointGuidFromSessionId(std::wstring_view sessionId);
	// The capture endpoint is hidden from enumeration but can be opened by this id.
	std::wstring CaptureEndpointId(std::wstring_view endpointGuid);
	// True if the device id the capture endpoint is connected to (IConnector::GetDeviceIdConnectedTo,
	// e.g. a path ending in the device id, like "{2}.<device id in lower case>") names the AudioPlaybackConnection device id.
	bool IsConnectedToDevice(std::wstring_view connectedTo, std::wstring_view deviceId);

	class Policy
	{
	public:
		explicit Policy(Config config = {});
		Decision Observe(const Sample& sample);
		// The kick returned by the last Observe is over: gaps count from here.
		void KickFinished(uint64_t nowMs);

		// Audio flowed in the current streaming episode.
		bool HeardAudio() const;
		int Kicks() const;
		uint64_t EpisodeStartMs() const;
		uint64_t LastKickMs() const;

	private:
		Config m_config;
		bool m_inEpisode = false;
		bool m_heardAudio = false;
		bool m_done = false;  // reopen or give-up already decided in this episode
		int m_kicks = 0;
		uint64_t m_episodeStartMs = 0;
		uint64_t m_silentSinceMs = 0;
		uint64_t m_lastKickMs = 0;
		uint64_t m_stoppedAtMs = 0;
	};

	inline Policy::Policy(Config config) : m_config(config) {}

	inline Decision Policy::Observe(const Sample& sample)
	{
		Decision decision;

		// An unreadable jack or a source that stopped streaming ends the episode: a
		// paused or suspended phone is never repaired.
		if (!sample.streaming.value_or(false))
		{
			if (m_inEpisode)
			{
				m_inEpisode = false;
				m_stoppedAtMs = sample.nowMs;
			}
			return decision;
		}

		if (!m_inEpisode)
		{
			// The repair ladder starts over only after audio flowed or after a real pause. A
			// short drop of the jack during a stall (a kick can cause one) keeps the count, so
			// a stalled sink is never kicked in a loop.
			if (m_heardAudio || sample.nowMs - m_stoppedAtMs >= m_config.quietResetMs)
			{
				m_kicks = 0;
				m_done = false;
			}
			m_inEpisode = true;
			m_episodeStartMs = sample.nowMs;
			m_silentSinceMs = sample.nowMs;
			m_heardAudio = false;
			decision.episodeStarted = true;
		}

		if (sample.peak > m_config.peakThreshold)
		{
			// Once audio flowed in this episode, later silence is content (a pause tail,
			// a quiet passage), not a stall.
			decision.audioArrived = !m_heardAudio;
			m_heardAudio = true;
			return decision;
		}

		if (m_heardAudio || m_done)
		{
			return decision;
		}

		if (sample.userMuted)
		{
			// Never touch a session someone else muted; count the silence again once unmuted.
			m_silentSinceMs = sample.nowMs;
			return decision;
		}

		if (sample.nowMs - m_silentSinceMs < m_config.silenceToKickMs)
		{
			return decision;
		}
		const auto gapMs = m_kicks < m_config.maxKicks ? m_config.kickGapMs : m_config.reopenGapMs;
		if (m_kicks > 0 && sample.nowMs - m_lastKickMs < gapMs)
		{
			return decision;
		}

		if (m_kicks < m_config.maxKicks)
		{
			++m_kicks;
			m_lastKickMs = sample.nowMs;
			decision.action = Action::Kick;
			// The first kick is as short as possible; if it did not help, hold the next ones.
			decision.fullHold = m_kicks > 1;
		}
		else
		{
			m_done = true;
			decision.action = m_config.reopenAllowed ? Action::Reopen : Action::GiveUp;
		}
		return decision;
	}

	inline void Policy::KickFinished(uint64_t nowMs) { m_lastKickMs = nowMs; }
	inline bool Policy::HeardAudio() const { return m_inEpisode && m_heardAudio; }
	inline int Policy::Kicks() const { return m_kicks; }
	inline uint64_t Policy::EpisodeStartMs() const { return m_episodeStartMs; }
	inline uint64_t Policy::LastKickMs() const { return m_lastKickMs; }

	inline std::optional<std::wstring> EndpointGuidFromSessionId(std::wstring_view sessionId)
	{
		const auto marker = sessionId.rfind(L"%b");
		if (marker == std::wstring_view::npos)
		{
			return std::nullopt;
		}
		const auto guid = sessionId.substr(marker + 2);
		if (guid.size() != 38 || guid.front() != L'{' || guid.back() != L'}' ||
			guid == L"{00000000-0000-0000-0000-000000000000}")
		{
			return std::nullopt;
		}
		return std::wstring(guid);
	}

	inline std::wstring CaptureEndpointId(std::wstring_view endpointGuid)
	{
		return L"{0.0.1.00000000}." + std::wstring(endpointGuid);
	}

	inline bool IsConnectedToDevice(std::wstring_view connectedTo, std::wstring_view deviceId)
	{
		if (deviceId.empty() || connectedTo.size() < deviceId.size())
		{
			return false;
		}
		const auto tail = connectedTo.substr(connectedTo.size() - deviceId.size());
		for (size_t i = 0; i < tail.size(); ++i)
		{
			if (towlower(tail[i]) != towlower(deviceId[i]))
			{
				return false;
			}
		}
		return true;
	}
}
