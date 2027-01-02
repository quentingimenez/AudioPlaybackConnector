#pragma once
// Why a connection ended, for the log: the worker's exit codes, their names, and what the audio
// was doing just before the end. Pure logic, unit tested (tests/AudioStallPolicyTests.cpp).

#include <windows.h>
#include <cstdint>
#include <optional>
#include <string>

#include "AudioStallPolicy.hpp"

// worker 用行程結束碼把結果帶回父行程。結束碼與 HRESULT 同樣是 32 位元，
// 所以協定就直接定成「結束碼是一個 HRESULT」：能對應到友善訊息的少數幾種原因
// 用下面的自訂值，其餘一律原封不動帶回真正的 HRESULT，父行程才有辦法顯示
// 「裝置被占用」這類具體原因，而不是一律 Unknown error。
//
// 自訂值設了 customer-defined bit (0x20000000)，系統 HRESULT 不會用這個位元，
// 因此不可能和真正的錯誤碼相撞。
/**/
// 曾經連上，之後正常結束（未細分原因）
constexpr HRESULT APC_S_CLOSED = S_OK;
// 曾經連上的 worker 是「為什麼」結束的。三種理由以前都回傳 APC_S_CLOSED，分不出來，
// 於是「使用者按了斷線」和「連線被系統關掉」在父行程眼中一模一樣。這幾個是自訂的
// 成功碼（severity 0 + customer bit），SUCCEEDED() 為真，不會被當成錯誤。
/**/
// 連線被對方或系統關閉
constexpr HRESULT APC_S_REMOTE_CLOSED = static_cast<HRESULT>(0x20000001);
constexpr HRESULT APC_S_STOPPED = static_cast<HRESULT>(0x20000002);      // 父行程要求停止
constexpr HRESULT APC_S_PARENT_GONE = static_cast<HRESULT>(0x20000003);  // 父行程不見了
constexpr HRESULT APC_E_CREATE_FAILED = static_cast<HRESULT>(0xA0000001);     // TryCreateFromId 回傳 null
constexpr HRESULT APC_E_REQUEST_TIMED_OUT = static_cast<HRESULT>(0xA0000002);
constexpr HRESULT APC_E_DENIED_BY_SYSTEM = static_cast<HRESULT>(0xA0000003);
// The connection was open but its sink received no audio while the phone streamed, and the
// watchdog's session kicks did not bring it back (WatchAudioStream). The parent opens the
// connection again. 0xA0000004 was the removed APC_E_ENDPOINT_NOT_ACTIVE: not reused.
// See docs/research/2026-09-12-bt-interrupt-no-sound.md.
constexpr HRESULT APC_E_AUDIO_STALLED = static_cast<HRESULT>(0xA0000005);

namespace apc
{
	// Name of a worker exit code in the log.
	inline std::wstring ExitReason(uint32_t exitCode)
	{
		switch (static_cast<HRESULT>(exitCode))
		{
		case APC_S_CLOSED:            return L"terminated by the app";
		case APC_S_REMOTE_CLOSED:     return L"closed by the phone, a lost link or Windows";
		case APC_S_STOPPED:           return L"stopped by the app";
		case APC_S_PARENT_GONE:       return L"main process gone";
		case APC_E_CREATE_FAILED:     return L"could not create the connection";
		case APC_E_REQUEST_TIMED_OUT: return L"open timed out";
		case APC_E_DENIED_BY_SYSTEM:  return L"open denied by Windows";
		case APC_E_AUDIO_STALLED:     return L"audio stalled, reopen";
		default:                      break;
		}
		// 0xCxxxxxxx is an NTSTATUS error: an unhandled exception ended the process.
		return (exitCode >> 28) == 0xC ? L"worker crashed" : L"error";
	}

	// Remembers what was last seen on an open connection. Windows gives no reason for a closed
	// connection, but silence is a hint when streaming is still 1: a lost radio link should leave
	// seconds of it before the end. With streaming=0 the phone had simply stopped playing.
	class ConnectionTrace
	{
	public:
		explicit ConnectionTrace(uint64_t openedMs) : m_openedMs(openedMs) {}

		void Observe(const stall::Sample& sample)
		{
			m_last = sample;
			if (sample.peak > stall::Config{}.peakThreshold)
			{
				m_lastAudioMs = sample.nowMs;
			}
		}

		std::wstring Describe(uint64_t nowMs) const
		{
			std::wstring text = L"open for " + std::to_wstring(nowMs - m_openedMs) + L" ms, streaming=";
			if (!m_last)
			{
				text += L"never read";
			}
			else
			{
				text += !m_last->streaming ? L"unreadable" : *m_last->streaming ? L"1" : L"0";
				text += L" (read " + std::to_wstring(nowMs - m_last->nowMs) + L" ms before)";
			}
			text += L", last audio ";
			text += m_lastAudioMs ? std::to_wstring(nowMs - *m_lastAudioMs) + L" ms before" : L"never";
			return text;
		}

	private:
		uint64_t m_openedMs;
		std::optional<stall::Sample> m_last;
		std::optional<uint64_t> m_lastAudioMs;
	};
}
