#pragma once
// Windows side of the stalled-audio watchdog: finds the A2DP sink's capture endpoint and the
// audio service's loopback session for one AudioPlaybackConnection, samples them, and kicks the
// session (mute, then unmute) when AudioStallPolicy asks for it. Runs in the worker process.
// See AudioStallPolicy.hpp and docs/research/2026-09-12-bt-interrupt-no-sound.md.

#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <endpointvolume.h>
#include <devicetopology.h>
#include <wil/com.h>
#include <optional>

#include "AudioStallPolicy.hpp"

namespace apc::stall
{
	struct Binding
	{
		std::wstring captureId;
		wil::com_ptr<IMMDevice> capture;
		wil::com_ptr<IAudioMeterInformation> meter;
		wil::com_ptr<IAudioSessionControl> session;
		wil::com_ptr<ISimpleAudioVolume> volume;
	};

	// The capture endpoint is hidden from EnumAudioEndpoints on Windows 11, so it is found through
	// the loopback session the audio service plays it with: its identifier ends in
	// "%b{endpoint GUID}". The endpoint is kept only if it is connected to `deviceId`.
	inline std::optional<Binding> FindBinding(std::wstring_view deviceId)
	{
		auto enumerator = wil::CoCreateInstanceNoThrow<MMDeviceEnumerator, IMMDeviceEnumerator>();
		if (!enumerator)
		{
			return std::nullopt;
		}
		wil::com_ptr<IMMDeviceCollection> renders;
		if (FAILED(enumerator->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, renders.put())))
		{
			return std::nullopt;
		}
		UINT renderCount = 0;
		renders->GetCount(&renderCount);
		for (UINT i = 0; i < renderCount; ++i)
		{
			wil::com_ptr<IMMDevice> render;
			wil::com_ptr<IAudioSessionManager2> manager;
			wil::com_ptr<IAudioSessionEnumerator> sessions;
			if (FAILED(renders->Item(i, render.put())) ||
				FAILED(render->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, manager.put_void())) ||
				FAILED(manager->GetSessionEnumerator(sessions.put())))
			{
				continue;
			}
			int sessionCount = 0;
			sessions->GetCount(&sessionCount);
			for (int j = 0; j < sessionCount; ++j)
			{
				wil::com_ptr<IAudioSessionControl> session;
				if (FAILED(sessions->GetSession(j, session.put())))
				{
					continue;
				}
				auto session2 = session.try_query<IAudioSessionControl2>();
				wil::unique_cotaskmem_string sessionId;
				if (!session2 || FAILED(session2->GetSessionIdentifier(&sessionId)) || !sessionId)
				{
					continue;
				}
				const auto guid = EndpointGuidFromSessionId(sessionId.get());
				if (!guid)
				{
					continue;
				}

				Binding binding;
				binding.captureId = CaptureEndpointId(*guid);
				wil::com_ptr<IDeviceTopology> topology;
				wil::com_ptr<IConnector> connector;
				wil::unique_cotaskmem_string connectedTo;
				if (FAILED(enumerator->GetDevice(binding.captureId.c_str(), binding.capture.put())) ||
					FAILED(binding.capture->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.put_void())) ||
					FAILED(topology->GetConnector(0, connector.put())) ||
					FAILED(connector->GetDeviceIdConnectedTo(&connectedTo)) || !connectedTo ||
					!IsConnectedToDevice(connectedTo.get(), deviceId))
				{
					continue;
				}
				if (FAILED(binding.capture->Activate(__uuidof(IAudioMeterInformation), CLSCTX_ALL, nullptr, binding.meter.put_void())))
				{
					continue;
				}
				binding.volume = session.try_query<ISimpleAudioVolume>();
				if (!binding.volume)
				{
					continue;
				}
				binding.session = std::move(session);
				return binding;
			}
		}
		return std::nullopt;
	}

	// True while the phone keeps its audio stream open (AVDTP started), playing or not, from the KS
	// jack description of the bridge
	// pin. The topology objects are activated anew on every call: a cached IKsJackDescription
	// keeps returning the value it had when it was activated (measured).
	inline std::optional<bool> ReadStreamOpen(IMMDevice* capture)
	{
		wil::com_ptr<IDeviceTopology> topology;
		wil::com_ptr<IConnector> connector;
		wil::com_ptr<IConnector> bridge;
		wil::com_ptr<IKsJackDescription> jack;
		KSJACK_DESCRIPTION description{};
		if (FAILED(capture->Activate(__uuidof(IDeviceTopology), CLSCTX_ALL, nullptr, topology.put_void())) ||
			FAILED(topology->GetConnector(0, connector.put())) ||
			FAILED(connector->GetConnectedTo(bridge.put())))
		{
			return std::nullopt;
		}
		auto part = bridge.try_query<IPart>();
		if (!part ||
			FAILED(part->Activate(CLSCTX_ALL, __uuidof(IKsJackDescription), jack.put_void())) ||
			FAILED(jack->GetJackDescription(0, &description)))
		{
			return std::nullopt;
		}
		return description.IsConnected != FALSE;
	}

	// Capture peak, or nullopt when the endpoint is gone.
	inline std::optional<float> ReadPeak(IAudioMeterInformation* meter)
	{
		float peak = 0.0F;
		if (FAILED(meter->GetPeakValue(&peak)))
		{
			return std::nullopt;
		}
		return peak;
	}

	// False when the session expired (default output changed, sink torn down): bind again.
	inline bool IsSessionAlive(IAudioSessionControl* session)
	{
		AudioSessionState state = AudioSessionStateExpired;
		return SUCCEEDED(session->GetState(&state)) && state != AudioSessionStateExpired;
	}

	// False once the audio service stopped the session's stream, which is what a mute does.
	inline bool IsSessionActive(IAudioSessionControl* session)
	{
		AudioSessionState state = AudioSessionStateInactive;
		return SUCCEEDED(session->GetState(&state)) && state == AudioSessionStateActive;
	}

	inline std::optional<bool> ReadMute(ISimpleAudioVolume* volume)
	{
		BOOL muted = FALSE;
		if (FAILED(volume->GetMute(&muted)))
		{
			return std::nullopt;
		}
		return muted != FALSE;
	}
}
