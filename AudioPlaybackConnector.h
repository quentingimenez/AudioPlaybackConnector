#pragma once

#include "resource.h"

using namespace winrt::Windows::Data::Json;
using namespace winrt::Windows::Devices::Bluetooth;
using namespace winrt::Windows::Devices::Enumeration;
using namespace winrt::Windows::Foundation;
using namespace winrt::Windows::Media::Audio;
using namespace winrt::Windows::UI::Xaml;
using namespace winrt::Windows::UI::Xaml::Controls;
using namespace winrt::Windows::UI::Xaml::Hosting;
using namespace winrt::Windows::UI::Notifications;
using namespace winrt::Windows::Data::Xml::Dom;
namespace fs = std::filesystem;

// 連線狀態一律在 UI 執行緒（訊息迴圈）上異動；WinRT 回呼與執行緒池回呼
// 都只負責 PostMessage 把 token 送回來，不碰任何共用狀態。
constexpr UINT WM_NOTIFYICON = WM_APP + 1;
constexpr UINT WM_CONNECTDEVICE = WM_APP + 2;
constexpr UINT WM_DEVICESELECTED = WM_APP + 3;
constexpr UINT WM_DISCONNECTDEVICE = WM_APP + 4;
constexpr UINT WM_WORKERCONNECTED = WM_APP + 5;
constexpr UINT WM_WORKEREXITED = WM_APP + 6;
constexpr UINT WM_CLEARSTALESTATUS = WM_APP + 7;
constexpr UINT WM_SHOWPICKER = WM_APP + 8; // 外部要求叫出裝置清單（--show 中繼過來的）
constexpr UINT WM_PROXIMITYCHANGED = WM_APP + 9; // 設備靠近（IsConnected 翻轉）觸發重連
constexpr UINT WM_CONNECTFAILED = WM_APP + 10; // 裝置 id 解析失敗（重試路徑）上報 UI

// 通知被點擊時要做什麼。不是每則通知都該有動作：純粹告知結果的通知（例如連帶斷線
// 說明）點下去跳出裝置清單並不合理，那和它講的事情無關。
enum class ToastActivation
{
	None,       // 點擊只會關閉通知
	ShowPicker, // 點擊叫出裝置清單
};

// 點擊通知走的通訊協定。ShowPicker 的 XML 用 launch="audioplaybackconnector:show"，
// 這裡的機碼要跟那個配對，否則點下去只會得到「無法開啟連結」。
constexpr PCWSTR PROTOCOL_KEY = L"Software\\Classes\\audioplaybackconnector";
constexpr PCWSTR PROTOCOL_COMMAND_KEY = L"Software\\Classes\\audioplaybackconnector\\shell\\open\\command";

HANDLE g_hMutex = nullptr;
HINSTANCE g_hInst;
HWND g_hWnd;
HWND g_hWndXaml;
Canvas g_xamlCanvas = nullptr;
Flyout g_xamlFlyout = nullptr;
MenuFlyout g_xamlMenu = nullptr;
FocusState g_menuFocusState = FocusState::Unfocused;
DevicePicker g_devicePicker = nullptr;

// 每條連線都跑在自己的 worker 行程裡。這不是為了容錯，而是 Windows 的硬限制：
// Windows_Media_Devices.dll 的 BluetoothA2dpPlaybackConnection::Start 會去註冊一個
// 模組全域的 TraceLogging provider，而 TraceLogging 對「已註冊」的 provider 會呼叫
// __fastfail(FAST_FAIL_INVALID_ARG) 直接砍掉行程。因此同一個行程裡不可能同時存在
// 兩條 AudioPlaybackConnection；行程隔離是唯一的解法（與 AppUserModelID 無關，
// 也不需要把 exe 複製成不同檔名）。連線拆除時 provider 會反註冊，所以一個 worker
// 服務完一條連線就結束即可。
enum class ConnectionState
{
	Connecting, // worker 已啟動，尚未回報連線成功
	Connected,  // worker 已回報連線成功
	Stopping,   // 使用者要求斷線，等待 worker 結束
};

// 一個裝置的連線狀態。g_audioPlaybackConnections 只能在 UI 執行緒上讀寫。
struct ConnectionEntry
{
	DeviceInformation device{ nullptr };
	uint64_t token = 0; // 用來丟棄「進行中但已被取代」的連線嘗試
	ConnectionState state = ConnectionState::Connecting;
};

// Worker exit codes and the log text for a connection that ended.
#include "WorkerExit.hpp"

// RegisterWaitForSingleObject 取得的 handle 不是用 CloseHandle 釋放的，wil 也只包了
// 新版 threadpool 的 PTP_WAIT，所以這裡自己補一個。UnregisterWaitEx 一定要傳
// INVALID_HANDLE_VALUE：那會等到進行中的回呼跑完才返回，這是「釋放 WorkerContext
// 之前不會有回呼還握著它」的唯一保證。只能在 UI 執行緒上解構（在回呼自己裡面呼叫
// 這個會死鎖）。
inline void UnregisterWaitBlocking(HANDLE waitHandle) noexcept
{
	UnregisterWaitEx(waitHandle, INVALID_HANDLE_VALUE);
}
using unique_registered_wait = wil::unique_any<HANDLE, decltype(&UnregisterWaitBlocking), UnregisterWaitBlocking>;

// 一個 worker 行程的所有 handle。只能在 UI 執行緒上建立與銷毀；
// 執行緒池回呼只讀 token 然後 PostMessage。
struct WorkerContext
{
	std::wstring deviceId;
	uint64_t token = 0;

	// 宣告順序是清理順序的一部分，不要重排：成員以宣告的相反順序解構，
	// 因此下面三個等待註冊一定先被解除（並等回呼結束），才輪到上面的 handle
	// 被關閉。反過來的話，回呼可能正拿著已經關掉的 handle。
	wil::unique_handle process;
	wil::unique_handle stopEvent;      // 父 -> 子：請正常結束
	wil::unique_handle connectedEvent; // 子 -> 父：連線已開啟
	unique_registered_wait connectedWait;
	unique_registered_wait processWait;
	unique_registered_wait stopTimeoutWait;
};

// C++/WinRT 的投影型別刻意刪除了 operator new，無法直接放到堆積上，
// 所以跨執行緒傳遞 DeviceInformation 時要包一層。
struct DevicePayload
{
	DeviceInformation device{ nullptr };
	explicit DevicePayload(const DeviceInformation& value) : device(value) {}
};

// worker 事件通知。必須帶 token：同一個裝置可能已經被斷開又重連，
// 舊 worker 遲來的通知不可以動到新的項目。
struct WorkerEventPayload
{
	uint64_t token = 0;
};

std::unordered_map<std::wstring, ConnectionEntry> g_audioPlaybackConnections;
std::unordered_map<std::wstring, int> g_connectAttempts; // deviceId -> 連續暫時性失敗次數
std::unordered_map<uint64_t, std::unique_ptr<WorkerContext>> g_workers;
uint64_t g_nextConnectToken = 1;
HANDLE g_hJob = nullptr; // KILL_ON_JOB_CLOSE：父行程一消失，worker 一律跟著死
std::string g_notifyIconSvg;
HICON g_hTrayIcon = nullptr;
NOTIFYICONDATAW g_nid = {
	.cbSize = sizeof(g_nid),
	.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_SHOWTIP,
	.uCallbackMessage = WM_NOTIFYICON,
	.uVersion = NOTIFYICON_VERSION_4
};
NOTIFYICONIDENTIFIER g_niid = {
	.cbSize = sizeof(g_niid)
};
UINT WM_TASKBAR_CREATED = 0;
bool g_reconnect = false;
bool g_showNotification = true;
std::vector<std::wstring> g_lastDevices;
CheckBox g_exitReconnectCheckbox = nullptr;

/* 系統的 A2DP sink 只有一份，拆掉任何一條連線就會把它整個關掉，其他裝置一起斷。
*  這是平台限制，繞不過去（三種拆除方式都試過，見 RunWorkerProcess 的說明）。
*  能做的只有事後補救：使用者主動斷開某台之後，若其他「原本連著」的裝置在短時間內
*  被連帶關掉，就自動把它們接回來。使用者感受到的是那幾台中斷幾秒後自己恢復。 */
bool g_autoReconnectOthers = true;
// 連帶斷線的說明只跳一次，之後永久記住已經說過了。
bool g_cascadeExplained = false;

/* 使用者主動斷線的當下，把「當時確實連著的其他裝置」逐一登記成連帶斷線候選，
*  記上各自的到期時間。之後只有登記過而且還沒過期的裝置被 APC_S_REMOTE_CLOSED
*  斷掉時才自動接回，且取用後立即移除（一次性），所以接不上也不會無限重試。
*
*  用「逐台登記」而不是單一時間戳，是為了避開一個誤判：使用者斷開 A 之後、時間窗
*  還沒過就手動接上 C，這時 C 若因為走遠而斷線，單一時間戳會把它誤認成被連累的而
*  自動接回。逐台登記則不會，因為 C 在 A 被斷的那一刻根本還沒連上。
*  這個做法參考自 N0ahTM/AudioPlaybackConnector2（MIT），該專案獨立遇到並解決了
*  同一個平台限制。 */
std::unordered_map<std::wstring, uint64_t> g_cascadeCandidates; // deviceId -> 到期時刻
// 他們用 5 秒；這裡放寬到 10 秒。逐台登記加上一次性取用之後，窗開長一點不會有誤判
// 成本，而先前量到服務端回收最長要 5 秒，5 秒的窗會太邊緣。
constexpr uint64_t CASCADE_WINDOW_MS = 10000;
// 等 sink 拆乾淨再重連，太快接上去會直接失敗。這個值同樣取自上述專案的實測值。
constexpr UINT_PTR TIMER_AUTORECONNECT = 1;
constexpr UINT AUTORECONNECT_DELAY_MS = 2500;

// Audio watchdog in the worker (WatchAudioStream, AudioStallPolicy.hpp).
// Every millisecond until the kick is heard as delay when the stall hits, so sample fast until
// audio was heard (one sample costs ~0.2 ms), then slowly. The thresholds are in Config.
constexpr DWORD WATCHDOG_SAMPLE_MS = 50;
constexpr DWORD WATCHDOG_SAMPLE_HEARD_MS = 250;
// The sink's session appears shortly after the connection opens: look for it often at first.
constexpr uint64_t WATCHDOG_BIND_FAST_MS = 250;
constexpr uint64_t WATCHDOG_BIND_FAST_FOR_MS = 10000;
constexpr uint64_t WATCHDOG_BIND_RETRY_MS = 2000;
// The audio service stops the session's stream ~1.5 ms after the mute (measured), which pauses
// the capture pin. The first kick ends once that is seen, but not before the minimum; the next
// ones hold the mute for the full time.
constexpr DWORD WATCHDOG_KICK_MIN_MS = 50;
constexpr DWORD WATCHDOG_KICK_PROBE_MS = 10;
constexpr DWORD WATCHDOG_KICK_MAX_MS = 1000;
// A device reopened for silence gets no second automatic reopen within this time.
constexpr uint64_t STALL_REOPEN_COOLDOWN_MS = 120000;
std::unordered_map<std::wstring, uint64_t> g_lastStallReopen; // deviceId -> GetTickCount64()
// 待重连队列：带 DeviceInformation，解析失败时 UI 才能给出可重试的错误显示
struct PendingReconnect
{
	std::wstring deviceId;
	DeviceInformation device{ nullptr };
	// Queued by the "Auto reconnect" option: dropped if that option is off when the timer fires.
	bool onlyWhileAutoReconnect = false;
};
struct ConnectFailedPayload
{
	DeviceInformation device{ nullptr };
	HRESULT hr = E_FAIL;
};
std::vector<PendingReconnect> g_pendingAutoReconnect;

/* 設備靠近自動重連（參考 Windows 動態鎖的思路）。Classic Bluetooth 的 RSSI 沒有
*  開放的桌面 API（查詢式 inquiry 要阻塞 5-10 秒且吃電，內核 IOCTL 需要管理員），
*  LE 的 RawSignalStrengthInDBm 只有廣播監視器能拿到而手機平時不廣播，所以「距離
*  探測 + 滯回」這條路在純原生約束下走不通；能做的是鏈路級替代：監視
*  BluetoothDevice 的 IsConnected。設備走遠系統自己會斷鏈路，本選項補的是
*  「回來（IsConnected 翻 true）就自動把會話接回去」。
*  細節與取捨見 docs/design/2026-09-12-approach-reconnect.md。 */
bool g_autoReconnectOnApproach = false;
DeviceWatcher g_proximityWatcher{ nullptr };
winrt::event_token g_proximityUpdatedToken{};
winrt::event_token g_proximityAddedToken{};
// AEP 的 IsConnected 屬性。回調在線程池上，只打包 PostMessage，不碰別的狀態。
struct ProximityPayload
{
	std::wstring aepId;
	bool connected = false;
};

#include "Util.hpp"
#include "FnvHash.hpp"
#include "I18n.hpp"
#include "SettingsUtil.hpp"
#include "Direct2DSvg.hpp"
