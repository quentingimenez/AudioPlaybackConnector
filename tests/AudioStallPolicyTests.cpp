// Unit tests for AudioStallPolicy.hpp and WorkerExit.hpp. Built and run by tools/verify.ps1.
#include "../AudioStallPolicy.hpp"
#include "../WorkerExit.hpp"

#include <cstdio>
#include <functional>
#include <string>
#include <vector>

using namespace apc::stall;

namespace
{
	int g_failures = 0;
	std::string g_current;

	void Check(bool condition, const char* expression, int line)
	{
		if (!condition)
		{
			++g_failures;
			std::printf("FAIL %s (line %d): %s\n", g_current.c_str(), line, expression);
		}
	}

#define CHECK(x) Check((x), #x, __LINE__)

	constexpr float Loud = 0.05F;
	constexpr float Silent = 0.0F;

	// Round timings for the tests of the rules; the shipped timings have their own tests.
	Config SlowConfig()
	{
		Config config;
		config.silenceToKickMs = 3000;
		config.kickGapMs = 10000;
		config.reopenGapMs = 10000;
		return config;
	}

	// Feeds samples every 500 ms from `fromMs` (inclusive) to `toMs` (exclusive) and returns
	// every non-None action with the time it was returned.
	struct Step
	{
		uint64_t atMs;
		Decision decision;
	};

	std::vector<Step> Run(Policy& policy, uint64_t fromMs, uint64_t toMs, std::optional<bool> streaming, float peak, bool userMuted = false)
	{
		std::vector<Step> steps;
		for (uint64_t t = fromMs; t < toMs; t += 500)
		{
			const auto decision = policy.Observe({ t, streaming, peak, userMuted });
			if (decision.action != Action::None || decision.episodeStarted || decision.audioArrived)
			{
				steps.push_back({ t, decision });
			}
		}
		return steps;
	}

	std::vector<Step> Actions(const std::vector<Step>& steps)
	{
		std::vector<Step> out;
		for (const auto& s : steps)
		{
			if (s.decision.action != Action::None)
			{
				out.push_back(s);
			}
		}
		return out;
	}

	void HealthyPlaybackNeverRepairs()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 60000, true, Loud)).empty());
	}

	void PauseWithSilentTailNeverRepairs()
	{
		// iOS keeps streaming silence for several seconds after a pause, then suspends.
		Policy policy(SlowConfig());
		auto steps = Run(policy, 0, 10000, true, Loud);
		auto tail = Run(policy, 10000, 25000, true, Silent);
		auto paused = Run(policy, 25000, 300000, false, Silent);
		CHECK(Actions(steps).empty());
		CHECK(Actions(tail).empty());
		CHECK(Actions(paused).empty());
	}

	void SuspendedSourceNeverRepairs()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 600000, false, Silent)).empty());
	}

	void StallKicksAfterThreeSecondsOfSilence()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 4000, true, Silent));
		CHECK(actions.size() == 1);
		CHECK(!actions.empty() && actions[0].decision.action == Action::Kick);
		CHECK(!actions.empty() && actions[0].atMs == 3000);
		CHECK(policy.Kicks() == 1);
	}

	void NoKickBeforeThreeSeconds()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 3000, true, Silent)).empty());
	}

	void SecondKickWaitsForTheGap()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 13000, true, Silent));
		CHECK(actions.size() == 1); // kick at 3000, the next one not before 13000
		auto later = Actions(Run(policy, 13000, 13500, true, Silent));
		CHECK(later.size() == 1 && later[0].decision.action == Action::Kick);
		CHECK(policy.Kicks() == 2);
	}

	void ReopenAfterTwoFailedKicks()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 24000, true, Silent));
		CHECK(actions.size() == 3);
		CHECK(actions.size() == 3 && actions[0].decision.action == Action::Kick);
		CHECK(actions.size() == 3 && actions[1].decision.action == Action::Kick);
		CHECK(actions.size() == 3 && actions[2].decision.action == Action::Reopen);
		CHECK(actions.size() == 3 && actions[2].atMs == 23000);
	}

	void GiveUpOnceWhenReopenNotAllowed()
	{
		Config config = SlowConfig();
		config.reopenAllowed = false;
		Policy policy(config);
		auto actions = Actions(Run(policy, 0, 120000, true, Silent));
		CHECK(actions.size() == 3);
		CHECK(actions.size() == 3 && actions[2].decision.action == Action::GiveUp);
	}

	void NothingAfterReopen()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 120000, true, Silent));
		CHECK(actions.size() == 3);
		CHECK(!actions.empty() && actions.back().decision.action == Action::Reopen);
	}

	void AudioAfterKickStopsRepairs()
	{
		Policy policy(SlowConfig());
		auto first = Actions(Run(policy, 0, 4000, true, Silent));
		CHECK(first.size() == 1);
		auto steps = Run(policy, 4000, 6000, true, Loud);
		CHECK(!steps.empty() && steps[0].decision.audioArrived);
		CHECK(Actions(Run(policy, 6000, 120000, true, Silent)).empty());
	}

	void UnreadableJackNeverRepairs()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 120000, std::nullopt, Silent)).empty());
	}

	void UnreadableJackEndsTheEpisode()
	{
		Policy policy(SlowConfig());
		Run(policy, 0, 2500, true, Silent);
		Run(policy, 2500, 3500, std::nullopt, Silent);
		// streaming again: a new episode, so the 3 s count restarts
		auto actions = Actions(Run(policy, 3500, 6000, true, Silent));
		CHECK(actions.empty());
	}

	void UserMutedSessionIsLeftAlone()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 120000, true, Silent, true)).empty());
	}

	void UnmuteRestartsTheSilenceCount()
	{
		Policy policy(SlowConfig());
		Run(policy, 0, 10000, true, Silent, true);
		auto actions = Actions(Run(policy, 10000, 12500, true, Silent));
		CHECK(actions.empty());
		auto later = Actions(Run(policy, 12500, 13500, true, Silent));
		CHECK(later.size() == 1 && later[0].decision.action == Action::Kick);
	}

	void NewEpisodeAfterLongStandbyIsWatched()
	{
		// played fine, then a long pause (stream suspended), then play again into a stalled pin
		Policy policy(SlowConfig());
		Run(policy, 0, 10000, true, Loud);
		Run(policy, 10000, 3600000, false, Silent);
		auto steps = Run(policy, 3600000, 3604000, true, Silent);
		CHECK(!steps.empty() && steps[0].decision.episodeStarted);
		auto actions = Actions(steps);
		CHECK(actions.size() == 1 && actions[0].decision.action == Action::Kick);
		CHECK(policy.EpisodeStartMs() == 3600000);
	}

	void NewEpisodeAfterARealPauseResetsKicks()
	{
		Policy policy(SlowConfig());
		Run(policy, 0, 14000, true, Silent); // two kicks
		CHECK(policy.Kicks() == 2);
		Run(policy, 14000, 44000, false, Silent);
		Run(policy, 44000, 44500, true, Silent);
		CHECK(policy.Kicks() == 0);
	}

	void NewEpisodeAfterAudioResetsKicks()
	{
		Policy policy(SlowConfig());
		Run(policy, 0, 4000, true, Silent); // one kick
		Run(policy, 4000, 5000, true, Loud);
		Run(policy, 5000, 6000, false, Silent);
		Run(policy, 6000, 6500, true, Silent);
		CHECK(policy.Kicks() == 0);
	}

	void JackFlapDuringAStallKeepsTheLadder()
	{
		// A kick may make the jack drop for a moment; that is not a new start of playback.
		Policy policy(SlowConfig());
		Run(policy, 0, 3500, true, Silent);         // kick 1 at 3000
		Run(policy, 3500, 4500, false, Silent);     // jack drops briefly
		auto actions = Actions(Run(policy, 4500, 24000, true, Silent));
		CHECK(actions.size() == 2);
		CHECK(actions.size() == 2 && actions[0].decision.action == Action::Kick && actions[0].atMs == 13000);
		CHECK(actions.size() == 2 && actions[1].decision.action == Action::Reopen);
	}

	void JackFlapAfterReopenStaysQuiet()
	{
		Config config = SlowConfig();
		config.reopenAllowed = false;
		Policy policy(config);
		Run(policy, 0, 24000, true, Silent);        // kick, kick, give up
		Run(policy, 24000, 25000, std::nullopt, Silent);
		CHECK(Actions(Run(policy, 25000, 60000, true, Silent)).empty());
	}

	void EpisodeStartIsReportedOnce()
	{
		Policy policy(SlowConfig());
		auto steps = Run(policy, 0, 5000, true, Loud);
		int starts = 0;
		int arrivals = 0;
		for (const auto& s : steps)
		{
			starts += s.decision.episodeStarted ? 1 : 0;
			arrivals += s.decision.audioArrived ? 1 : 0;
		}
		CHECK(starts == 1);
		CHECK(arrivals == 1);
	}

	void PeakAtThresholdIsSilence()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 4000, true, Config{}.peakThreshold));
		CHECK(actions.size() == 1);
	}

	void EndpointGuidFromLoopbackSessionId()
	{
		const std::wstring id = LR"({0.0.0.00000000}.{fedcba98-7654-3210-fedc-ba9876543210}|\Device\HarddiskVolume3\Windows\System32\svchost.exe%b{01234567-89AB-CDEF-0123-456789ABCDEF})";
		auto guid = EndpointGuidFromSessionId(id);
		CHECK(guid.has_value() && *guid == L"{01234567-89AB-CDEF-0123-456789ABCDEF}");
	}

	void NoEndpointGuidForOrdinarySessions()
	{
		CHECK(!EndpointGuidFromSessionId(LR"({0.0.0.00000000}.{fedcba98-7654-3210-fedc-ba9876543210}|\Device\x\brave.exe%b{00000000-0000-0000-0000-000000000000})").has_value());
		CHECK(!EndpointGuidFromSessionId(L"{0.0.0.00000000}.{fedcba98-7654-3210-fedc-ba9876543210}|#").has_value());
		CHECK(!EndpointGuidFromSessionId(L"").has_value());
		CHECK(!EndpointGuidFromSessionId(L"x%b{01234567-89AB-CDEF-0123-456789ABCDEF}trailing").has_value());
		CHECK(!EndpointGuidFromSessionId(L"x%b01234567-89AB-CDEF-0123-456789ABCDEF00").has_value());
	}

	void UsesTheLastMarker()
	{
		auto guid = EndpointGuidFromSessionId(L"a%b{11111111-1111-1111-1111-111111111111}|b%b{22222222-2222-2222-2222-222222222222}");
		CHECK(guid.has_value() && *guid == L"{22222222-2222-2222-2222-222222222222}");
	}

	void CaptureEndpointIdIsBuiltFromTheGuid()
	{
		CHECK(CaptureEndpointId(L"{01234567-89AB-CDEF-0123-456789ABCDEF}") == L"{0.0.1.00000000}.{01234567-89AB-CDEF-0123-456789ABCDEF}");
	}

	void ConnectedDeviceMatchesIgnoringCaseAndPrefix()
	{
		const std::wstring deviceId = LR"(\\?\BTHENUM#{0000110a-0000-1000-8000-00805f9b34fb}_VID&0001004c_PID&7612#c&1a2b3c4d&0&A1B2C3D4E5F6_C00000000#{6994ad04-93ef-11d0-a3cc-00a0c9223196}\SNK)";
		const std::wstring connected = LR"({2}.\\?\bthenum#{0000110a-0000-1000-8000-00805f9b34fb}_vid&0001004c_pid&7612#c&1a2b3c4d&0&a1b2c3d4e5f6_c00000000#{6994ad04-93ef-11d0-a3cc-00a0c9223196}\snk)";
		CHECK(IsConnectedToDevice(connected, deviceId));
		CHECK(!IsConnectedToDevice(connected, LR"(\\?\BTHENUM#other\SNK)"));
		CHECK(!IsConnectedToDevice(L"snk", deviceId));
		CHECK(!IsConnectedToDevice(connected, L""));
	}

	void JackFlapKeepsTheLadderAtRealUptimes()
	{
		// Same as JackFlapDuringAStallKeepsTheLadder, with clock values like GetTickCount64()
		// gives after days of uptime.
		constexpr uint64_t t0 = 500000000;
		Policy policy(SlowConfig());
		Run(policy, t0, t0 + 3500, true, Silent);
		Run(policy, t0 + 3500, t0 + 4500, false, Silent);
		auto actions = Actions(Run(policy, t0 + 4500, t0 + 24000, true, Silent));
		CHECK(actions.size() == 2);
		CHECK(actions.size() == 2 && actions[0].atMs == t0 + 13000);
	}

	void GiveUpIsReArmedAfterARealPause()
	{
		Config config = SlowConfig();
		config.reopenAllowed = false;
		Policy policy(config);
		Run(policy, 0, 24000, true, Silent);        // kick, kick, give up
		Run(policy, 24000, 60000, false, Silent);   // real pause
		auto actions = Actions(Run(policy, 60000, 64000, true, Silent));
		CHECK(actions.size() == 1 && actions[0].decision.action == Action::Kick);
	}

	void EndpointGuidNeedsBothBraces()
	{
		CHECK(!EndpointGuidFromSessionId(L"x%b{01234567-89AB-CDEF-0123-456789ABCDEF0").has_value());
		CHECK(!EndpointGuidFromSessionId(L"x%b001234567-89AB-CDEF-0123-456789ABCDEF}").has_value());
	}

	void ConnectedDeviceMatchesItself()
	{
		CHECK(IsConnectedToDevice(L"BTHENUM#x#SNK", L"bthenum#X#snk"));
	}

	// Shipped timings, sampled as the worker does (every 50 ms while no audio was heard).
	uint64_t FirstActionMs(Policy& policy, uint64_t fromMs, uint64_t toMs, Action action)
	{
		for (uint64_t t = fromMs; t < toMs; t += 50)
		{
			if (policy.Observe({ t, true, Silent, false }).action == action)
			{
				return t;
			}
		}
		return 0;
	}

	void ShippedTimingsKickWellUnderASecond()
	{
		// A healthy start brings audio ~170 ms after the jack. The kick (50 ms) and the restart of
		// the pin (~175 ms) come on top, and the total must stay under 1 s.
		Policy policy;
		const auto kick = FirstActionMs(policy, 1000, 5000, Action::Kick);
		CHECK(kick >= 1300);
		CHECK(kick <= 1500);
	}

	void FirstKickIsShortSecondIsFull()
	{
		Policy policy(SlowConfig());
		auto actions = Actions(Run(policy, 0, 14000, true, Silent));
		CHECK(actions.size() == 2);
		CHECK(actions.size() == 2 && !actions[0].decision.fullHold);
		CHECK(actions.size() == 2 && actions[1].decision.fullHold);
	}

	void ShippedSecondKickFollowsQuickly()
	{
		Policy policy;
		const auto first = FirstActionMs(policy, 1000, 5000, Action::Kick);
		policy.KickFinished(first + 50);
		const auto second = FirstActionMs(policy, first + 100, 20000, Action::Kick);
		CHECK(second == first + 550);
	}

	void GapCountsFromTheEndOfTheKick()
	{
		Policy policy(SlowConfig());
		CHECK(Actions(Run(policy, 0, 3500, true, Silent)).size() == 1);
		policy.KickFinished(5000);
		auto actions = Actions(Run(policy, 5000, 16000, true, Silent));
		CHECK(actions.size() == 1);
		CHECK(!actions.empty() && actions[0].atMs == 15000);
	}

	void ReopenWaitsLongerThanAKick()
	{
		// Reopening drops the connection, so a phone that streams silence for a few seconds
		// must not trigger it.
		Policy policy;
		const auto first = FirstActionMs(policy, 1000, 5000, Action::Kick);
		const auto second = FirstActionMs(policy, first + 50, 20000, Action::Kick);
		policy.KickFinished(second + 1000);
		const auto reopen = FirstActionMs(policy, second + 1050, 60000, Action::Reopen);
		CHECK(reopen == second + 11000);
	}

	void HeardAudioFollowsTheEpisode()
	{
		Policy policy;
		CHECK(!policy.HeardAudio());
		policy.Observe({ 1000, true, Silent, false });
		CHECK(!policy.HeardAudio());
		policy.Observe({ 1050, true, Loud, false });
		CHECK(policy.HeardAudio());
		policy.Observe({ 1100, true, Silent, false });
		CHECK(policy.HeardAudio());
		policy.Observe({ 1150, false, Silent, false });
		CHECK(!policy.HeardAudio());
		policy.Observe({ 1200, true, Silent, false });
		CHECK(!policy.HeardAudio());
	}

	void LastKickTimeIsRecorded()
	{
		Policy policy(SlowConfig());
		Run(policy, 0, 4000, true, Silent);
		CHECK(policy.LastKickMs() == 3000);
	}

	void ExitReasonsAreNamed()
	{
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_S_REMOTE_CLOSED)) == L"closed by the phone, a lost link or Windows");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_S_STOPPED)) == L"stopped by the app");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_S_CLOSED)) == L"terminated by the app");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_S_PARENT_GONE)) == L"main process gone");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_E_AUDIO_STALLED)) == L"audio stalled, reopen");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_E_CREATE_FAILED)) == L"could not create the connection");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_E_REQUEST_TIMED_OUT)) == L"open timed out");
		CHECK(apc::ExitReason(static_cast<uint32_t>(APC_E_DENIED_BY_SYSTEM)) == L"open denied by Windows");
	}

	void CrashesAndOtherErrorsAreToldApart()
	{
		CHECK(apc::ExitReason(0xC0000005) == L"worker crashed");
		CHECK(apc::ExitReason(0xC0000409) == L"worker crashed");
		CHECK(apc::ExitReason(0x80004005) == L"error");
		CHECK(apc::ExitReason(0xA00000FF) == L"error");
	}

	void TraceWithoutSamplesSaysSo()
	{
		apc::ConnectionTrace trace(1000);
		CHECK(trace.Describe(4500) == L"open for 3500 ms, streaming=never read, last audio never");
	}

	void TraceReportsTheLastAudioAndStreamingState()
	{
		apc::ConnectionTrace trace(1000);
		trace.Observe({ 2000, true, Loud, false });
		trace.Observe({ 7000, true, Silent, false });
		CHECK(trace.Describe(7040) == L"open for 6040 ms, streaming=1 (read 40 ms before), last audio 5040 ms before");
		trace.Observe({ 7100, false, Silent, false });
		CHECK(trace.Describe(7200) == L"open for 6200 ms, streaming=0 (read 100 ms before), last audio 5200 ms before");
		trace.Observe({ 7300, std::nullopt, Silent, false });
		CHECK(trace.Describe(7300) == L"open for 6300 ms, streaming=unreadable (read 0 ms before), last audio 5300 ms before");
		trace.Observe({ 7400, true, Loud, false });
		CHECK(trace.Describe(7450) == L"open for 6450 ms, streaming=1 (read 50 ms before), last audio 50 ms before");
	}

	void TraceTreatsThresholdAsSilence()
	{
		apc::ConnectionTrace trace(0);
		trace.Observe({ 50, true, Config{}.peakThreshold, false });
		CHECK(trace.Describe(50) == L"open for 50 ms, streaming=1 (read 0 ms before), last audio never");
	}
}

int main()
{
	const std::vector<std::pair<const char*, std::function<void()>>> tests = {
		{ "HealthyPlaybackNeverRepairs", HealthyPlaybackNeverRepairs },
		{ "PauseWithSilentTailNeverRepairs", PauseWithSilentTailNeverRepairs },
		{ "SuspendedSourceNeverRepairs", SuspendedSourceNeverRepairs },
		{ "StallKicksAfterThreeSecondsOfSilence", StallKicksAfterThreeSecondsOfSilence },
		{ "NoKickBeforeThreeSeconds", NoKickBeforeThreeSeconds },
		{ "SecondKickWaitsForTheGap", SecondKickWaitsForTheGap },
		{ "ReopenAfterTwoFailedKicks", ReopenAfterTwoFailedKicks },
		{ "GiveUpOnceWhenReopenNotAllowed", GiveUpOnceWhenReopenNotAllowed },
		{ "NothingAfterReopen", NothingAfterReopen },
		{ "AudioAfterKickStopsRepairs", AudioAfterKickStopsRepairs },
		{ "UnreadableJackNeverRepairs", UnreadableJackNeverRepairs },
		{ "UnreadableJackEndsTheEpisode", UnreadableJackEndsTheEpisode },
		{ "UserMutedSessionIsLeftAlone", UserMutedSessionIsLeftAlone },
		{ "UnmuteRestartsTheSilenceCount", UnmuteRestartsTheSilenceCount },
		{ "NewEpisodeAfterLongStandbyIsWatched", NewEpisodeAfterLongStandbyIsWatched },
		{ "NewEpisodeAfterARealPauseResetsKicks", NewEpisodeAfterARealPauseResetsKicks },
		{ "NewEpisodeAfterAudioResetsKicks", NewEpisodeAfterAudioResetsKicks },
		{ "JackFlapDuringAStallKeepsTheLadder", JackFlapDuringAStallKeepsTheLadder },
		{ "JackFlapAfterReopenStaysQuiet", JackFlapAfterReopenStaysQuiet },
		{ "EpisodeStartIsReportedOnce", EpisodeStartIsReportedOnce },
		{ "PeakAtThresholdIsSilence", PeakAtThresholdIsSilence },
		{ "LastKickTimeIsRecorded", LastKickTimeIsRecorded },
		{ "ShippedTimingsKickWellUnderASecond", ShippedTimingsKickWellUnderASecond },
		{ "FirstKickIsShortSecondIsFull", FirstKickIsShortSecondIsFull },
		{ "ShippedSecondKickFollowsQuickly", ShippedSecondKickFollowsQuickly },
		{ "GapCountsFromTheEndOfTheKick", GapCountsFromTheEndOfTheKick },
		{ "ReopenWaitsLongerThanAKick", ReopenWaitsLongerThanAKick },
		{ "HeardAudioFollowsTheEpisode", HeardAudioFollowsTheEpisode },
		{ "JackFlapKeepsTheLadderAtRealUptimes", JackFlapKeepsTheLadderAtRealUptimes },
		{ "GiveUpIsReArmedAfterARealPause", GiveUpIsReArmedAfterARealPause },
		{ "EndpointGuidNeedsBothBraces", EndpointGuidNeedsBothBraces },
		{ "ConnectedDeviceMatchesItself", ConnectedDeviceMatchesItself },
		{ "EndpointGuidFromLoopbackSessionId", EndpointGuidFromLoopbackSessionId },
		{ "NoEndpointGuidForOrdinarySessions", NoEndpointGuidForOrdinarySessions },
		{ "UsesTheLastMarker", UsesTheLastMarker },
		{ "CaptureEndpointIdIsBuiltFromTheGuid", CaptureEndpointIdIsBuiltFromTheGuid },
		{ "ConnectedDeviceMatchesIgnoringCaseAndPrefix", ConnectedDeviceMatchesIgnoringCaseAndPrefix },
		{ "ExitReasonsAreNamed", ExitReasonsAreNamed },
		{ "CrashesAndOtherErrorsAreToldApart", CrashesAndOtherErrorsAreToldApart },
		{ "TraceWithoutSamplesSaysSo", TraceWithoutSamplesSaysSo },
		{ "TraceReportsTheLastAudioAndStreamingState", TraceReportsTheLastAudioAndStreamingState },
		{ "TraceTreatsThresholdAsSilence", TraceTreatsThresholdAsSilence },
	};
	for (const auto& [name, test] : tests)
	{
		g_current = name;
		const int before = g_failures;
		test();
		std::printf("%s %s\n", g_failures == before ? "ok  " : "FAIL", name);
	}
	std::printf("%d failure(s)\n", g_failures);
	return g_failures == 0 ? 0 : 1;
}
