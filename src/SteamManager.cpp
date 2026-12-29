#include "SteamManager.h"
#include <algorithm>
#include <unordered_map>

#ifndef S_CALLTYPE
	#ifdef _WIN32
		#define S_CALLTYPE __cdecl
	#else
		#define S_CALLTYPE
	#endif
#endif

// Define the safe Flat C API functions manually to avoid MinGW C++ VTable/Stack alignment crashes
#pragma pack(push, 8)
extern "C" {
uint64_t S_CALLTYPE SteamAPI_ISteamUser_GetSteamID(intptr_t instancePtr);

uint32_t S_CALLTYPE SteamAPI_ISteamUser_GetAuthSessionTicket(intptr_t instancePtr, void * pTicket, int cbMaxTicket, uint32_t * pcbTicket, void * pIdentityRemote);
void S_CALLTYPE SteamAPI_ISteamUser_CancelAuthTicket(intptr_t instancePtr, uint32_t hAuthTicket);
void S_CALLTYPE SteamAPI_ISteamUser_EndAuthSession(intptr_t instancePtr, uint64_t steamID);

uint64_t S_CALLTYPE SteamAPI_ISteamMatchmaking_CreateLobby(intptr_t instancePtr, int eLobbyType, int cMaxMembers);
void S_CALLTYPE SteamAPI_ISteamMatchmaking_LeaveLobby(intptr_t instancePtr, uint64_t steamIDLobby);
uint64_t S_CALLTYPE SteamAPI_ISteamMatchmaking_GetLobbyOwner(intptr_t instancePtr, uint64_t steamIDLobby);
bool S_CALLTYPE SteamAPI_ISteamMatchmaking_SetLobbyData(intptr_t instancePtr, uint64_t steamIDLobby, const char * pchKey, const char * pchValue);
const char * S_CALLTYPE SteamAPI_ISteamMatchmaking_GetLobbyData(intptr_t instancePtr, uint64_t steamIDLobby, const char * pchKey);
uint64_t S_CALLTYPE SteamAPI_ISteamMatchmaking_JoinLobby(intptr_t instancePtr, uint64_t steamIDLobby);
void S_CALLTYPE SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter(intptr_t instancePtr, int cMaxResults);
void S_CALLTYPE SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(intptr_t instancePtr, const char * pchKeyToMatch, const char * pchValueToMatch, int eComparisonType);
void S_CALLTYPE SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter(intptr_t instancePtr, int eLobbyDistanceFilter);
uint64_t S_CALLTYPE SteamAPI_ISteamMatchmaking_RequestLobbyList(intptr_t instancePtr);
uint64_t S_CALLTYPE SteamAPI_ISteamMatchmaking_GetLobbyByIndex(intptr_t instancePtr, int iLobby);
int S_CALLTYPE SteamAPI_ISteamMatchmaking_GetNumLobbyMembers(intptr_t instancePtr, uint64_t steamIDLobby);
int S_CALLTYPE SteamAPI_ISteamMatchmaking_GetLobbyMemberLimit(intptr_t instancePtr, uint64_t steamIDLobby);

const char * S_CALLTYPE SteamAPI_ISteamFriends_GetPersonaName(intptr_t instancePtr);
const char * S_CALLTYPE SteamAPI_ISteamFriends_GetFriendPersonaName(intptr_t instancePtr, uint64_t steamIDFriend);
int S_CALLTYPE SteamAPI_ISteamFriends_GetSmallFriendAvatar(intptr_t instancePtr, uint64_t steamIDFriend);
int S_CALLTYPE SteamAPI_ISteamFriends_GetMediumFriendAvatar(intptr_t instancePtr, uint64_t steamIDFriend);
int S_CALLTYPE SteamAPI_ISteamFriends_GetLargeFriendAvatar(intptr_t instancePtr, uint64_t steamIDFriend);
bool S_CALLTYPE SteamAPI_ISteamFriends_RequestUserInformation(intptr_t instancePtr, uint64_t steamIDUser, bool bRequireNameOnly);
void S_CALLTYPE SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog(intptr_t instancePtr, uint64_t steamIDLobby);
bool S_CALLTYPE SteamAPI_ISteamFriends_SetRichPresence(intptr_t instancePtr, const char * pchKey, const char * pchValue);

uint64_t S_CALLTYPE SteamAPI_ISteamUserStats_RequestUserStats(intptr_t instancePtr, uint64_t steamIDUser);
uint64_t S_CALLTYPE SteamAPI_ISteamUserStats_FindLeaderboard(intptr_t instancePtr, const char * pchLeaderboardName);
uint64_t S_CALLTYPE SteamAPI_ISteamUserStats_DownloadLeaderboardEntries(intptr_t instancePtr, uint64_t hSteamLeaderboard, int eLeaderboardDataRequest, int nRangeStart, int nRangeEnd);
bool S_CALLTYPE SteamAPI_ISteamUserStats_GetDownloadedLeaderboardEntry(intptr_t instancePtr, uint64_t hSteamLeaderboardEntries, int index, void * pLeaderboardEntry, int32_t * pDetails, int cDetailsMax);
bool S_CALLTYPE SteamAPI_ISteamUserStats_GetStatInt32(intptr_t instancePtr, const char * pchName, int32_t * pData);
bool S_CALLTYPE SteamAPI_ISteamUserStats_SetStatInt32(intptr_t instancePtr, const char * pchName, int32_t nData);
bool S_CALLTYPE SteamAPI_ISteamUserStats_StoreStats(intptr_t instancePtr);
uint64_t S_CALLTYPE SteamAPI_ISteamUserStats_UploadLeaderboardScore(intptr_t instancePtr, uint64_t hSteamLeaderboard, int eLeaderboardUploadScoreMethod, int32_t nScore, const int32_t * pScoreDetails, int cScoreDetailsCount);

int S_CALLTYPE SteamAPI_ISteamApps_GetLaunchCommandLine(intptr_t instancePtr, char * pszCommandLine, int cubCommandLine);

bool S_CALLTYPE SteamAPI_ISteamUtils_GetImageSize(intptr_t instancePtr, int iImage, uint32_t * pnWidth, uint32_t * pnHeight);
bool S_CALLTYPE SteamAPI_ISteamUtils_GetImageRGBA(intptr_t instancePtr, int iImage, uint8_t * pubDest, int nDestBufferSize);

// --- CRITICAL FIX: Safe Networking Flat API ---
void S_CALLTYPE SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess(intptr_t instancePtr);
HSteamListenSocket S_CALLTYPE SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P(intptr_t instancePtr, int nLocalVirtualPort, int nOptions, const void * pOptions);
HSteamNetConnection S_CALLTYPE SteamAPI_ISteamNetworkingSockets_ConnectP2P(intptr_t instancePtr, const void * pIdentityRemote, int nRemoteVirtualPort, int nOptions, const void * pOptions);
int S_CALLTYPE SteamAPI_ISteamNetworkingSockets_SendMessageToConnection(intptr_t instancePtr, HSteamNetConnection hConn, const void * pData, uint32_t cbData, int nSendFlags, int64_t * pOutMessageNumber);
int S_CALLTYPE SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection(intptr_t instancePtr, HSteamNetConnection hConn, SteamNetworkingMessage_t ** ppOutMessages, int nMaxMessages);
int S_CALLTYPE SteamAPI_ISteamNetworkingSockets_AcceptConnection(intptr_t instancePtr, HSteamNetConnection hConn);
bool S_CALLTYPE SteamAPI_ISteamNetworkingSockets_CloseConnection(intptr_t instancePtr, HSteamNetConnection hPeer, int nReason, const char * pszDebug, bool bEnableLinger);
bool S_CALLTYPE SteamAPI_ISteamNetworkingSockets_CloseListenSocket(intptr_t instancePtr, HSteamListenSocket hSocket);

bool S_CALLTYPE SteamAPI_ISteamNetworkingSockets_GetConnectionInfo(intptr_t instancePtr, HSteamNetConnection hConn, SteamNetConnectionInfo_t * pInfo);

// --- CRITICAL FIX: Safe message memory release ---
void S_CALLTYPE SteamAPI_SteamNetworkingMessage_t_Release(void * pMsg);
}
#pragma pack(pop)

#ifdef _WIN32
	#pragma comment(lib, "steam_api64.lib")
	#include <windows.h>
#endif
#include <fstream>
#include <vector>

extern bool g_isHostingLobby;
extern bool g_isConnectingToLobby;

std::vector<HSteamNetConnection> g_activeClientConnections;
std::vector<HSteamNetConnection> g_spectatorConnections;
bool g_isSpectator = false;

SteamManager::SteamManager()
	: m_bInitialized(false)
	, m_bIsHost(false)
	, m_hListenSocket(k_HSteamListenSocket_Invalid)
	, m_hConnection(k_HSteamNetConnection_Invalid) {
	m_bStatsLoaded = false;
	currentLeaderboardHandle = 0;
	m_cachedXP = -1;
	m_cachedLevel = 0;
	opponentDisconnected = false;
	opponentReconnected = false;
	m_hadPeerDisconnect = false;
	m_bPendingExternalJoin = false;
	m_bRequestingLobbies = false;
	m_lastLobbyListReqTime = -100.0f;
	m_pendingActivePlayerCount = 1;
	m_lobbyCreationFailed = false;
	m_lobbyCreationSucceeded = false;
}

SteamManager::~SteamManager() {
	cleanup();
}

void SteamManager::setup() {
#ifdef _WIN32
	char existingAppId[32] = { 0 };
	if (GetEnvironmentVariableA("SteamAppId", existingAppId, sizeof(existingAppId)) == 0) {
		std::ofstream appidFile("steam_appid.txt");
		if (appidFile.is_open()) {
			appidFile << "4329880";
			appidFile.close();
		}
		SetEnvironmentVariableA("SteamAppId", "4329880");
		SetEnvironmentVariableA("SteamGameId", "4329880");
	}
#else
	std::ofstream appidFile("steam_appid.txt");
	if (appidFile.is_open()) {
		appidFile << "4329880";
		appidFile.close();
	}
#endif

	if (SteamAPI_Init()) {
		m_bInitialized = true;
		SteamAPI_ManualDispatch_Init();

		if (!SteamAPI_IsSteamRunning()) {
			ofLogError("Steam") << "SteamAPI_Init() succeeded but SteamAPI_IsSteamRunning() is false.";
			m_bInitialized = false;
			SteamAPI_Shutdown();
			return;
		}

		if (!SteamUser()) {
			ofLogError("Steam") << "SteamUser() returned null.";
			m_bInitialized = false;
			SteamAPI_Shutdown();
			return;
		}

		m_LocalID = CSteamID((uint64)SteamAPI_ISteamUser_GetSteamID((intptr_t)SteamUser()));

		if (SteamNetworkingUtils()) {
			SteamAPI_ISteamNetworkingUtils_InitRelayNetworkAccess((intptr_t)SteamNetworkingUtils());
		}

		if (SteamUserStats()) {
			SteamAPI_ISteamUserStats_RequestUserStats((intptr_t)SteamUserStats(), m_LocalID.ConvertToUint64());
		}
		loadLocalProgressionBackup();

		ofLogNotice("Steam") << "Initialized. LocalID: " << m_LocalID.ConvertToUint64();

		if (SteamApps()) {
			char cmdLine[1024] = { 0 };
			SteamAPI_ISteamApps_GetLaunchCommandLine((intptr_t)SteamApps(), cmdLine, sizeof(cmdLine));
			std::string cmdStr(cmdLine);
			size_t pos = cmdStr.find("+connect_lobby");
			if (pos != std::string::npos) {
				std::string lobbyIdStr = cmdStr.substr(pos + 14);
				lobbyIdStr.erase(0, lobbyIdStr.find_first_not_of(" \t"));
				size_t endPos = lobbyIdStr.find_first_of(" \t");
				if (endPos != std::string::npos) lobbyIdStr.erase(endPos);

				try {
					uint64_t id = std::stoull(lobbyIdStr);
					if (id > 0) {
						m_bPendingExternalJoin = true;
						joinLobbyByID(CSteamID((uint64)id));
						g_isConnectingToLobby = true;
					}
				} catch (...) { }
			}
		}
	} else {
		ofLogError("Steam") << "Failed to init Steam API.";
	}
}

bool SteamManager::isConnected() const {
	return m_bInitialized;
}

bool SteamManager::hasOpponent() const {
	if (m_bIsHost) return !g_activeClientConnections.empty();
	if (m_hConnection == k_HSteamNetConnection_Invalid || !SteamNetworkingSockets()) return false;
	SteamNetConnectionInfo_t info;
	if (SteamAPI_ISteamNetworkingSockets_GetConnectionInfo((intptr_t)SteamNetworkingSockets(), m_hConnection, &info)) {
		return info.m_eState == k_ESteamNetworkingConnectionState_Connected;
	}
	return false;
}

void SteamManager::update() {
	if (!m_bInitialized) return;

	int32_t hPipe = SteamAPI_GetHSteamPipe();
	SteamAPI_ManualDispatch_RunFrame(hPipe);

	CallbackMsg_t callbackMsg;
	while (SteamAPI_ManualDispatch_GetNextCallback(hPipe, &callbackMsg)) {

		// 1. Check for Async Call Results (Lobby Creation, Leaderboards, etc)
		if (callbackMsg.m_iCallback == SteamAPICallCompleted_t::k_iCallback) {
			SteamAPICallCompleted_t * pCallCompleted = (SteamAPICallCompleted_t *)callbackMsg.m_pubParam;
			if (pCallCompleted && pCallCompleted->m_cubParam > 0) {
				void * pData = malloc(pCallCompleted->m_cubParam);
				bool bFailed = false;

				if (pData && SteamAPI_ManualDispatch_GetAPICallResult(hPipe, pCallCompleted->m_hAsyncCall, pData, pCallCompleted->m_cubParam, pCallCompleted->m_iCallback, &bFailed)) {
					switch (pCallCompleted->m_iCallback) {
					case LobbyCreated_t::k_iCallback:
						OnLobbyCreated((LobbyCreated_t *)pData, bFailed);
						break;
					case LobbyEnter_t::k_iCallback:
						OnLobbyEnter((LobbyEnter_t *)pData, bFailed);
						break;
					case LobbyMatchList_t::k_iCallback:
						OnLobbyMatchList((LobbyMatchList_t *)pData, bFailed);
						break;
					case LeaderboardFindResult_t::k_iCallback:
						OnLeaderboardFindResult((LeaderboardFindResult_t *)pData, bFailed);
						break;
					case LeaderboardScoresDownloaded_t::k_iCallback:
						OnLeaderboardScoresDownloaded((LeaderboardScoresDownloaded_t *)pData, bFailed);
						break;
					case UserStatsReceived_t::k_iCallback:
						if (!bFailed) onUserStatsReceived((UserStatsReceived_t *)pData);
						break;
					}
				}
				free(pData);
			}
		}
		// 2. Check for Standard Callbacks
		else {
			switch (callbackMsg.m_iCallback) {
			// LobbyCreated_t, LobbyEnter_t, and LobbyMatchList_t are already handled
			// via SteamAPICallCompleted_t above. Running them again here re-creates listen sockets
			// or tears down active ConnectP2P() attempts mid-handshake.
			case UserStatsReceived_t::k_iCallback:
				onUserStatsReceived((UserStatsReceived_t *)callbackMsg.m_pubParam);
				break;
			case GameLobbyJoinRequested_t::k_iCallback:
				OnGameLobbyJoinRequested((GameLobbyJoinRequested_t *)callbackMsg.m_pubParam);
				break;
			case GameRichPresenceJoinRequested_t::k_iCallback:
				OnGameJoinRequested((GameRichPresenceJoinRequested_t *)callbackMsg.m_pubParam);
				break;
			case SteamNetConnectionStatusChangedCallback_t::k_iCallback:
				OnNetConnectionStatusChanged((SteamNetConnectionStatusChangedCallback_t *)callbackMsg.m_pubParam);
				break;
			}
		}

		SteamAPI_ManualDispatch_FreeLastCallback(hPipe);
	}

	if (!m_bIsHost && m_LobbyID.IsValid() && m_hConnection == k_HSteamNetConnection_Invalid) {
		static float lastReconnectTime = 0.0f;
		if (ofGetElapsedTimef() - lastReconnectTime > 2.0f) {
			lastReconnectTime = ofGetElapsedTimef();
			if (SteamMatchmaking()) {
				CSteamID owner((uint64)SteamAPI_ISteamMatchmaking_GetLobbyOwner((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64()));
				if (owner.IsValid() && owner != m_LocalID && SteamNetworkingSockets()) {
					SteamNetworkingIdentity identity;
					memset(&identity, 0, sizeof(identity));
					identity.m_eType = k_ESteamNetworkingIdentityType_SteamID;
					identity.m_cbSize = sizeof(uint64);
					identity.SetSteamID64(owner.ConvertToUint64());

					HSteamNetConnection conn = SteamAPI_ISteamNetworkingSockets_ConnectP2P((intptr_t)SteamNetworkingSockets(), (const void *)&identity, 0, 0, nullptr);
					if (conn != k_HSteamNetConnection_Invalid) {
						m_hConnection = conn;
					}
				}
			}
		}
	}

	if (!SteamNetworkingSockets()) return;

	const int MAX_MSGS = 32;
	SteamNetworkingMessage_t * msgs[MAX_MSGS];

	if (m_hConnection != k_HSteamNetConnection_Invalid) {
		int numMsgs = SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection((intptr_t)SteamNetworkingSockets(), m_hConnection, msgs, MAX_MSGS);
	auto drainConnection = [&](HSteamNetConnection conn) {
		if (conn == k_HSteamNetConnection_Invalid) return;
		int numMsgs = SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection((intptr_t)SteamNetworkingSockets(), conn, msgs, MAX_MSGS);
		for (int i = 0; i < numMsgs; i++) {
			auto * msg = msgs[i];
			std::vector<char> buffer((char *)msg->m_pData, (char *)msg->m_pData + msg->m_cbSize);
			packetQueue.push(buffer);
			SteamAPI_SteamNetworkingMessage_t_Release(msg);
			if (msg && msg->m_pData && msg->m_cbSize > 0) {
				IncomingPacket pkt;
				pkt.data.assign((const char *)msg->m_pData, (const char *)msg->m_pData + msg->m_cbSize);
				pkt.conn = (msg->m_conn != k_HSteamNetConnection_Invalid) ? msg->m_conn : conn;
				pkt.senderSteamID = (uint64_t)msg->m_identityPeer.GetSteamID64();
				if (pkt.senderSteamID == 0) {
					SteamNetConnectionInfo_t cInfo;
					if (SteamAPI_ISteamNetworkingSockets_GetConnectionInfo((intptr_t)SteamNetworkingSockets(), pkt.conn, &cInfo)) {
						pkt.senderSteamID = (uint64_t)cInfo.m_identityRemote.GetSteamID64();
					}
				}
				packetQueue.push(std::move(pkt));
			}
			if (msg) SteamAPI_SteamNetworkingMessage_t_Release(msg);
		}
	};

	if (!m_bIsHost && m_hConnection != k_HSteamNetConnection_Invalid) {
		drainConnection(m_hConnection);
	}

	if (m_bIsHost) {
		for (auto conn : g_activeClientConnections) {
			int numMsgs = SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection((intptr_t)SteamNetworkingSockets(), conn, msgs, MAX_MSGS);
			for (int i = 0; i < numMsgs; i++) {
				auto * msg = msgs[i];
				std::vector<char> buffer((char *)msg->m_pData, (char *)msg->m_pData + msg->m_cbSize);
				packetQueue.push(buffer);
				SteamAPI_SteamNetworkingMessage_t_Release(msg);
			}
			drainConnection(conn);
		}
	}

	for (auto conn : g_spectatorConnections) {
		int numMsgs = SteamAPI_ISteamNetworkingSockets_ReceiveMessagesOnConnection((intptr_t)SteamNetworkingSockets(), conn, msgs, MAX_MSGS);
		for (int i = 0; i < numMsgs; i++) {
			auto * msg = msgs[i];
			std::vector<char> buffer((char *)msg->m_pData, (char *)msg->m_pData + msg->m_cbSize);
			packetQueue.push(buffer);
			SteamAPI_SteamNetworkingMessage_t_Release(msg);
		}
		drainConnection(conn);
	}
}

void SteamManager::cleanup() {
	leaveLobby();
	if (m_hListenSocket != k_HSteamListenSocket_Invalid && SteamNetworkingSockets()) {
		SteamAPI_ISteamNetworkingSockets_CloseListenSocket((intptr_t)SteamNetworkingSockets(), m_hListenSocket);
		m_hListenSocket = k_HSteamListenSocket_Invalid;
	}
	m_hListenSocket = k_HSteamListenSocket_Invalid;
}

void SteamManager::shutdownAPI() {
	if (m_bInitialized) {
		SteamAPI_Shutdown();
		m_bInitialized = false;
	}
}

bool SteamManager::createLobby(bool isPublic) {
	m_lobbyCreationFailed = false;
	m_lobbyCreationSucceeded = false;
	m_pendingLobbyIsPublic = isPublic;
	m_pendingActivePlayerCount = 1;
	m_hadPeerDisconnect = false;
	if (!m_bInitialized || !SteamAPI_IsSteamRunning() || !SteamMatchmaking()) {
		m_bIsHost = true;
		return true;
	}
	if (m_LobbyID.IsValid()) leaveLobby();

	m_pendingActivePlayerCount = 1;
	int lobbyType = isPublic ? k_ELobbyTypePublic : k_ELobbyTypePrivate;
	SteamAPI_ISteamMatchmaking_CreateLobby((intptr_t)SteamMatchmaking(), lobbyType, 32);
	m_bIsHost = true;
	return true;
}

void SteamManager::leaveLobby() {
	if (!m_bInitialized) {
		m_bIsHost = false;
		g_isHostingLobby = false;
		m_LobbyID = CSteamID();
		closeConnection();
		return;
	}
	if (m_bIsHost && m_LobbyID.IsValid() && SteamMatchmaking()) {
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "MageFightLobby", "Closed");
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "active_players", "0");
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started", "0");
		currentLobbies.erase(
			std::remove_if(currentLobbies.begin(), currentLobbies.end(),
				[&](const LobbyInfo & info) { return info.lobbyID == m_LobbyID; }),
			currentLobbies.end());
	}
	closeConnection();
	if (m_LobbyID.IsValid() && SteamMatchmaking()) {
		SteamAPI_ISteamMatchmaking_LeaveLobby((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64());
		m_LobbyID = CSteamID();
	}
	m_bIsHost = false;
	g_isHostingLobby = false;
}

void SteamManager::closeConnection() {
	opponentDisconnected = false;
	opponentReconnected = false;
	m_hadPeerDisconnect = false;
	m_lobbyCreationFailed = false;
	m_lobbyCreationSucceeded = false;
	m_bIsHost = false;
	g_isHostingLobby = false;

	if (!m_bInitialized) {
		m_hConnection = k_HSteamNetConnection_Invalid;
		m_hListenSocket = k_HSteamListenSocket_Invalid;
		m_OpponentID = CSteamID();
		g_activeClientConnections.clear();
		g_spectatorConnections.clear();
		g_isSpectator = false;
		while (!packetQueue.empty())
			packetQueue.pop();
		return;
	}

	if (SteamNetworkingSockets()) {
		if (m_hConnection != k_HSteamNetConnection_Invalid) {
			SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), m_hConnection, 0, "Closing", true);
		}
		for (auto conn : g_activeClientConnections)
			SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), conn, 0, "Closing", true);
		for (auto conn : g_spectatorConnections)
			SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), conn, 0, "Closing", true);
		if (m_hListenSocket != k_HSteamListenSocket_Invalid) {
			SteamAPI_ISteamNetworkingSockets_CloseListenSocket((intptr_t)SteamNetworkingSockets(), m_hListenSocket);
		}
	}

	m_hConnection = k_HSteamNetConnection_Invalid;
	m_hListenSocket = k_HSteamListenSocket_Invalid;
	g_activeClientConnections.clear();
	g_spectatorConnections.clear();
	g_isSpectator = false;
	m_OpponentID = CSteamID();
	while (!packetQueue.empty())
		packetQueue.pop();
}

bool SteamManager::sendPacket(const void * data, uint32_t size) {
	if (!m_bInitialized || !SteamNetworkingSockets()) return false;

	int64_t dummyOutMsgNum = 0;
	int sendFlags = 8; // k_nSteamNetworkingSend_Reliable

	if (!m_bIsHost && m_hConnection == k_HSteamNetConnection_Invalid) {
		if (m_LobbyID.IsValid() && SteamMatchmaking()) {
			CSteamID owner((uint64)SteamAPI_ISteamMatchmaking_GetLobbyOwner((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64()));
			if (owner.IsValid()) {
				SteamNetworkingIdentity identity;
				memset(&identity, 0, sizeof(identity));
				identity.m_eType = k_ESteamNetworkingIdentityType_SteamID;
				identity.m_cbSize = sizeof(uint64);
				identity.SetSteamID64(owner.ConvertToUint64());

				HSteamNetConnection conn = SteamAPI_ISteamNetworkingSockets_ConnectP2P((intptr_t)SteamNetworkingSockets(), (const void *)&identity, 0, 0, nullptr);
				if (conn != k_HSteamNetConnection_Invalid) {
					m_hConnection = conn;
				}
			}
		}
		if (m_hConnection == k_HSteamNetConnection_Invalid) return false;
	}

	if (m_bIsHost) {
		for (auto conn : g_activeClientConnections) {
			if (conn != k_HSteamNetConnection_Invalid) {
				SteamAPI_ISteamNetworkingSockets_SendMessageToConnection((intptr_t)SteamNetworkingSockets(), conn, data, size, sendFlags, &dummyOutMsgNum);
			}
		}
		for (auto conn : g_spectatorConnections) {
			if (conn != k_HSteamNetConnection_Invalid) {
				SteamAPI_ISteamNetworkingSockets_SendMessageToConnection((intptr_t)SteamNetworkingSockets(), conn, data, size, sendFlags, &dummyOutMsgNum);
			}
		}
		return true;
	} else {
		return SteamAPI_ISteamNetworkingSockets_SendMessageToConnection((intptr_t)SteamNetworkingSockets(), m_hConnection, data, size, sendFlags, &dummyOutMsgNum) == 1;
	}
}

bool SteamManager::isHost() const { return m_bIsHost; }

std::string SteamManager::getLocalPlayerName() const {
	if (!m_bInitialized || !SteamFriends()) return "Player";
	const char * name = SteamAPI_ISteamFriends_GetPersonaName((intptr_t)SteamFriends());
	return name ? std::string(name) : "Player";
}

std::string SteamManager::getOpponentName() const {
	if (!m_bInitialized || !SteamFriends() || !m_OpponentID.IsValid()) return "Opponent";
	const char * name = SteamAPI_ISteamFriends_GetFriendPersonaName((intptr_t)SteamFriends(), m_OpponentID.ConvertToUint64());
	return name ? std::string(name) : "Opponent";
}

CSteamID SteamManager::getOpponentSteamID() const { return m_OpponentID; }
CSteamID SteamManager::getLocalSteamID() const { return m_LocalID; }

static void logAvatarStep(const std::string & /*msg*/) {
	// Logging disabled in normal builds to avoid per-frame disk I/O stalls.
}

bool SteamManager::getAvatarImage(const CSteamID & id, ofImage & outImage, int size) const {
	if (!m_bInitialized || !SteamAPI_IsSteamRunning() || !SteamFriends() || !SteamUtils()) return false;
	if (!id.IsValid() || id.ConvertToUint64() == 0) return false;

	logAvatarStep("1. Calling GetFriendAvatar");
	int imageId = 0;
	uint64_t steamId64 = id.ConvertToUint64();
	if (size <= 32)
		imageId = SteamAPI_ISteamFriends_GetSmallFriendAvatar((intptr_t)SteamFriends(), steamId64);
	else if (size <= 64)
		imageId = SteamAPI_ISteamFriends_GetMediumFriendAvatar((intptr_t)SteamFriends(), steamId64);
	else
		imageId = SteamAPI_ISteamFriends_GetLargeFriendAvatar((intptr_t)SteamFriends(), steamId64);

	logAvatarStep("2. imageId=" + std::to_string(imageId));
	if (imageId <= 0) {
		if (steamId64 != m_LocalID.ConvertToUint64()) {
			SteamAPI_ISteamFriends_RequestUserInformation((intptr_t)SteamFriends(), steamId64, false);
		}
		return false;
	}
	uint32_t width = 0, height = 0;

	if (!SteamAPI_ISteamUtils_GetImageSize((intptr_t)SteamUtils(), imageId, &width, &height)) return false;
	logAvatarStep("3. size=" + std::to_string(width) + "x" + std::to_string(height));
	if (width == 0 || height == 0 || width > 4096 || height > 4096) return false;

	ofPixels pixels;
	pixels.allocate(width, height, OF_PIXELS_RGBA);
	if (!SteamAPI_ISteamUtils_GetImageRGBA((intptr_t)SteamUtils(), imageId, pixels.getData(), (int)(width * height * 4))) return false;
	logAvatarStep("4. Got RGBA pixels, updating outImage");

	outImage.clear();
	outImage.setUseTexture(true);
	outImage.setFromPixels(pixels);
	if (outImage.isAllocated() && !outImage.getTexture().isAllocated()) {
		outImage.update();
	}
	logAvatarStep("5. Done outImage");
	return outImage.isAllocated() && outImage.getTexture().isAllocated();
}

void SteamManager::openFriendOverlay() {
	if (m_bInitialized && m_LobbyID.IsValid() && SteamFriends()) {
		SteamAPI_ISteamFriends_ActivateGameOverlayInviteDialog((intptr_t)SteamFriends(), m_LobbyID.ConvertToUint64());
	}
}

void SteamManager::OnLobbyCreated(LobbyCreated_t * pCallback, bool bIOFailure) {
	if (!pCallback || bIOFailure || pCallback->m_eResult != k_EResultOK) {
		ofLogError("Steam") << "OnLobbyCreated failed: bIOFailure=" << bIOFailure
							<< " result=" << (pCallback ? pCallback->m_eResult : -1);
		m_bIsHost = false;
		g_isHostingLobby = false;
		m_LobbyID = CSteamID();
		m_lobbyCreationFailed = true;
		return;
	}

	m_LobbyID = CSteamID(pCallback->m_ulSteamIDLobby);
	m_bIsHost = true;
	g_isHostingLobby = true;
	m_lobbyCreationFailed = false;
	m_lobbyCreationSucceeded = true;

	if (!SteamMatchmaking()) return;

	static char nameBuffer[256];
	std::string lobbyName = getLocalPlayerName() + "'s Game";
	snprintf(nameBuffer, sizeof(nameBuffer), "%s", lobbyName.c_str());

	static char hostIdBuffer[64];
	snprintf(hostIdBuffer, sizeof(hostIdBuffer), "%llu", (unsigned long long)m_LocalID.ConvertToUint64());

	static char activeCountBuf[16];
	snprintf(activeCountBuf, sizeof(activeCountBuf), "%d", std::max(1, m_pendingActivePlayerCount));

	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "name", nameBuffer);
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "host_id", hostIdBuffer);
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "mode", m_pendingLobbyIsPublic ? "mp" : "private");
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "MageFightLobby", m_pendingLobbyIsPublic ? "Active" : "Private");
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started", "0");
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "active_players", "1");
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "active_players", activeCountBuf);

	if (SteamNetworkingSockets()) {
		if (m_hListenSocket != k_HSteamListenSocket_Invalid) {
			SteamAPI_ISteamNetworkingSockets_CloseListenSocket((intptr_t)SteamNetworkingSockets(), m_hListenSocket);
			m_hListenSocket = k_HSteamListenSocket_Invalid;
		}
		m_hListenSocket = SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P((intptr_t)SteamNetworkingSockets(), 0, 0, nullptr);
		ofLogNotice("Steam") << "OnLobbyCreated: lobbyID=" << m_LobbyID.ConvertToUint64()
							 << " listenSocket=" << m_hListenSocket;
	}
}

void SteamManager::OnLobbyEnter(LobbyEnter_t * pCallback, bool bIOFailure) {
	if (!pCallback || bIOFailure || pCallback->m_EChatRoomEnterResponse != k_EChatRoomEnterResponseSuccess) {
		ofLogError("Steam") << "OnLobbyEnter failed: bIOFailure=" << bIOFailure
							<< " response=" << (pCallback ? pCallback->m_EChatRoomEnterResponse : -1);
		g_isConnectingToLobby = false;
		g_isSpectator = false;
		m_LobbyID = CSteamID();
		return;
	}

	m_LobbyID = CSteamID(pCallback->m_ulSteamIDLobby);

	if (SteamMatchmaking()) {
		const char * matchStartedVal = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started");
		int members = SteamAPI_ISteamMatchmaking_GetNumLobbyMembers((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64());
		if ((matchStartedVal && std::string(matchStartedVal) == "1") || members > 4) {
			g_isSpectator = true;
		}
	}

	// If we are actually the host of this newly created lobby, stop here.
	CSteamID lobbyOwner = SteamMatchmaking() ? CSteamID((uint64)SteamAPI_ISteamMatchmaking_GetLobbyOwner((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64())) : CSteamID();
	if (lobbyOwner == m_LocalID) {
		m_bIsHost = true;
		g_isHostingLobby = true;
		ofLogNotice("Steam") << "OnLobbyEnter: Confirmed as Host for lobbyID=" << m_LobbyID.ConvertToUint64();
		return;
	}

	// We are a joining client/spectator: clear any stale host flags!
	m_bIsHost = false;
	g_isHostingLobby = false;

	if (!SteamMatchmaking() || !SteamNetworkingSockets()) return;
	const char * lobbyStatus = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "MageFightLobby");

	if (!lobbyStatus || std::string(lobbyStatus) != "Active" || !lobbyOwner.IsValid() || lobbyOwner.ConvertToUint64() == 0) {
		ofLogWarning("Steam") << "OnLobbyEnter: Invalid lobby or inactive status. Leaving lobby.";
	if ((lobbyStatus && std::string(lobbyStatus) == "Closed") || !lobbyOwner.IsValid() || lobbyOwner.ConvertToUint64() == 0) {
		ofLogWarning("Steam") << "OnLobbyEnter: Invalid lobby or closed status. Leaving lobby.";
		SteamAPI_ISteamMatchmaking_LeaveLobby((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64());
		currentLobbies.erase(
			std::remove_if(currentLobbies.begin(), currentLobbies.end(),
				[&](const LobbyInfo & info) { return info.lobbyID == m_LobbyID; }),
			currentLobbies.end());
		m_LobbyID = CSteamID();
		g_isConnectingToLobby = false;
		g_isSpectator = false;
		refreshLobbies();
		return;
	}

	// If we already have a connection to this owner in Connecting, FindingRoute, or Connected, don't drop and reconnect!
	if (m_hConnection != k_HSteamNetConnection_Invalid) {
		SteamNetConnectionInfo_t existingInfo;
		if (SteamAPI_ISteamNetworkingSockets_GetConnectionInfo((intptr_t)SteamNetworkingSockets(), m_hConnection, &existingInfo)) {
			if (existingInfo.m_identityRemote.GetSteamID64() == lobbyOwner.ConvertToUint64()
				&& (existingInfo.m_eState == k_ESteamNetworkingConnectionState_Connecting
					|| existingInfo.m_eState == k_ESteamNetworkingConnectionState_FindingRoute
					|| existingInfo.m_eState == k_ESteamNetworkingConnectionState_Connected)) {
				ofLogNotice("Steam") << "OnLobbyEnter: Already connecting/connected to owner="
									 << lobbyOwner.ConvertToUint64() << " (state=" << existingInfo.m_eState << "). Preserving connection.";
				return;
			}
		}
		SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), m_hConnection, 0, "Reconnecting", false);
		m_hConnection = k_HSteamNetConnection_Invalid;
	}

	opponentDisconnected = false;
	opponentReconnected = false;
	m_hadPeerDisconnect = false;

	SteamNetworkingIdentity identity;
	memset(&identity, 0, sizeof(identity));
	identity.m_eType = k_ESteamNetworkingIdentityType_SteamID;
	identity.m_cbSize = sizeof(uint64);
	identity.SetSteamID64(lobbyOwner.ConvertToUint64());

	m_hConnection = SteamAPI_ISteamNetworkingSockets_ConnectP2P((intptr_t)SteamNetworkingSockets(), (const void *)&identity, 0, 0, nullptr);
	ofLogNotice("Steam") << "OnLobbyEnter: ConnectP2P to owner=" << lobbyOwner.ConvertToUint64()
						 << " resulted in conn=" << m_hConnection;
}

void SteamManager::OnNetConnectionStatusChanged(SteamNetConnectionStatusChangedCallback_t * pInfo) {
	if (!pInfo) return;
	switch (pInfo->m_info.m_eState) {
	case k_ESteamNetworkingConnectionState_ClosedByPeer:
	case k_ESteamNetworkingConnectionState_ProblemDetectedLocally:
		ofLogWarning("Steam") << "NetConnection Closed/Problem: conn=" << pInfo->m_hConn
							  << " state=" << pInfo->m_info.m_eState
							  << " endReason=" << pInfo->m_info.m_eEndReason
							  << " debug=" << (pInfo->m_info.m_szEndDebug[0] ? pInfo->m_info.m_szEndDebug : "none");
		if (m_bIsHost) {
			auto removeConnection = [&](std::vector<HSteamNetConnection> & connections) {
				auto newEnd = std::remove(connections.begin(), connections.end(), pInfo->m_hConn);
				bool removed = (newEnd != connections.end());
				connections.erase(newEnd, connections.end());
				return removed;
			};

			bool removedClient = removeConnection(g_activeClientConnections);
			bool removedSpectator = removeConnection(g_spectatorConnections);
			if (removedClient) {
				opponentDisconnected = true;
				m_hadPeerDisconnect = true;
				if (g_activeClientConnections.empty()) {
					m_OpponentID = CSteamID();
				}
			}
			if (removedSpectator) {
				ofLogNotice("Steam") << "A spectator left the match.";
			}
		} else if (pInfo->m_hConn == m_hConnection) {
			opponentDisconnected = true;
			m_hadPeerDisconnect = true;
			m_hConnection = k_HSteamNetConnection_Invalid;
		}
		SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), pInfo->m_hConn, 0, nullptr, false);
		break;

	case k_ESteamNetworkingConnectionState_Connecting: {
		ofLogNotice("Steam") << "NetConnection Connecting... conn=" << pInfo->m_hConn
							 << " remote=" << pInfo->m_info.m_identityRemote.GetSteamID64()
							 << " listenSocket=" << m_hListenSocket;
		if (m_hListenSocket != k_HSteamListenSocket_Invalid) {
			int acceptRes = SteamAPI_ISteamNetworkingSockets_AcceptConnection((intptr_t)SteamNetworkingSockets(), pInfo->m_hConn);
			if (acceptRes == k_EResultOK) {
				ofLogNotice("Steam") << "Accepted Connection conn=" << pInfo->m_hConn;
			} else {
				ofLogError("Steam") << "AcceptConnection failed res=" << acceptRes;
				SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), pInfo->m_hConn, 0, nullptr, false);
			}
		} else {
			ofLogWarning("Steam") << "Ignored incoming Connecting event: m_hListenSocket is Invalid!";
		}
		break;
	}

	case k_ESteamNetworkingConnectionState_Connected: {
		uint64_t remoteID64 = pInfo->m_info.m_identityRemote.GetSteamID64();
		ofLogNotice("Steam") << "NetConnection Connected! conn=" << pInfo->m_hConn
							 << " remote=" << remoteID64
							 << " isHost=" << m_bIsHost;

		if (m_bIsHost) {
			if (remoteID64 != 0 && SteamNetworkingSockets()) {
				auto purgeStale = [&](std::vector<HSteamNetConnection> & list) {
					for (auto it = list.begin(); it != list.end();) {
						if (*it != pInfo->m_hConn) {
							SteamNetConnectionInfo_t cInfo;
							if (SteamAPI_ISteamNetworkingSockets_GetConnectionInfo((intptr_t)SteamNetworkingSockets(), *it, &cInfo)
								&& cInfo.m_identityRemote.GetSteamID64() == remoteID64) {
								SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), *it, 0, "Replaced", false);
								it = list.erase(it);
								continue;
							}
						}
						++it;
					}
				};
				purgeStale(g_activeClientConnections);
				purgeStale(g_spectatorConnections);
			}
			bool alreadySpectator = (std::find(g_spectatorConnections.begin(), g_spectatorConnections.end(), pInfo->m_hConn) != g_spectatorConnections.end());
			if (!alreadySpectator && std::find(g_activeClientConnections.begin(), g_activeClientConnections.end(), pInfo->m_hConn) == g_activeClientConnections.end()) {
				g_activeClientConnections.push_back(pInfo->m_hConn);
			}
			if (remoteID64 != 0) {
				m_OpponentID = CSteamID((uint64)remoteID64);
				if (opponentDisconnected) {
				if (!isMatchStarted() || !m_OpponentID.IsValid() || m_OpponentID.ConvertToUint64() == 0 || m_OpponentID.ConvertToUint64() == remoteID64) {
					m_OpponentID = CSteamID((uint64)remoteID64);
				}
				if (m_hadPeerDisconnect && (!m_OpponentID.IsValid() || m_OpponentID.ConvertToUint64() == 0 || m_OpponentID.ConvertToUint64() == remoteID64)) {
					opponentReconnected = true;
					m_hadPeerDisconnect = false;
					opponentDisconnected = false;
				}
			}
		} else {
			m_hConnection = pInfo->m_hConn;
			if (remoteID64 != 0) {
				m_OpponentID = CSteamID((uint64)remoteID64);
				if (opponentDisconnected) {
				if (m_hadPeerDisconnect || opponentDisconnected) {
					opponentReconnected = true;
					m_hadPeerDisconnect = false;
					opponentDisconnected = false;
				}
			}
		}
		break;
	}
	default:
		break;
	}
}

void SteamManager::OnGameLobbyJoinRequested(GameLobbyJoinRequested_t * pCallback) {
	if (!pCallback || !SteamMatchmaking()) return;
	m_bPendingExternalJoin = true;
	joinLobbyByID(pCallback->m_steamIDLobby);
}

void SteamManager::OnGameJoinRequested(GameRichPresenceJoinRequested_t * pCallback) {
	if (!pCallback || !SteamMatchmaking()) return;
	std::string cmd = pCallback->m_rgchConnect;
	size_t split = cmd.find("+connect_lobby ");
	size_t split = cmd.find("+connect_lobby");
	if (split != std::string::npos) {
		std::string lobbyIdStr = cmd.substr(split + 14);
		lobbyIdStr.erase(0, lobbyIdStr.find_first_not_of(" \t"));
		try {
			CSteamID id(std::stoull(cmd.substr(split + 15)));
			joinLobbyByID(id);
			uint64_t id = std::stoull(lobbyIdStr);
			if (id > 0) {
				m_bPendingExternalJoin = true;
				joinLobbyByID(CSteamID((uint64)id));
			}
		} catch (...) { }
	}
}

void SteamManager::setMatchStarted() {
	if (m_bInitialized && SteamAPI_IsSteamRunning() && SteamMatchmaking() && m_LobbyID.IsValid() && m_LobbyID.ConvertToUint64() != 0) {
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started", "1");
	}
}

bool SteamManager::isMatchStarted() const {
	if (!m_bInitialized || !SteamMatchmaking() || !m_LobbyID.IsValid() || m_LobbyID.ConvertToUint64() == 0) return false;
	const char * val = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started");
	if (!val) return false;
	return std::string(val) == "1";
}

void SteamManager::setLobbySeed(uint32_t seed) {
	if (m_bInitialized && SteamMatchmaking() && m_LobbyID.IsValid() && m_LobbyID.ConvertToUint64() != 0) {
		static char seedBuffer[64];
		snprintf(seedBuffer, sizeof(seedBuffer), "%u", seed);
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "seed", seedBuffer);
	}
}

uint32_t SteamManager::getLobbySeed() const {
	if (!m_bInitialized || !SteamMatchmaking() || !m_LobbyID.IsValid() || m_LobbyID.ConvertToUint64() == 0) return 0;
	const char * v = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "seed");
	if (!v || strlen(v) == 0) return 0;
	try {
		return (uint32_t)std::stoul(std::string(v));
	} catch (...) {
		return 0;
	}
}

bool SteamManager::checkAndClearDisconnectFlag() {
	bool result = opponentDisconnected;
	opponentDisconnected = false;
	return result;
}

bool SteamManager::checkAndClearReconnectFlag() {
	bool result = opponentReconnected;
	opponentReconnected = false;
	return result;
}

void SteamManager::refreshLobbies() {
	if (!SteamMatchmaking()) return;
bool SteamManager::checkAndClearPendingExternalJoin() {
	bool result = m_bPendingExternalJoin;
	m_bPendingExternalJoin = false;
	return result;
}

void SteamManager::refreshLobbies(bool force) {
	if (!m_bInitialized || !SteamMatchmaking()) return;
	float now = ofGetElapsedTimef();
	if (!force && m_bRequestingLobbies && (now - m_lastLobbyListReqTime < 5.0f)) return;
	m_bRequestingLobbies = true;
	m_lastLobbyListReqTime = now;
	SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter((intptr_t)SteamMatchmaking(), 50);
	SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter((intptr_t)SteamMatchmaking(), 3);
	SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter((intptr_t)SteamMatchmaking(), "MageFightLobby", "Active", 0);
	SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter((intptr_t)SteamMatchmaking(), k_ELobbyDistanceFilterWorldwide);
	SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter((intptr_t)SteamMatchmaking(), "MageFightLobby", "Active", k_ELobbyComparisonEqual);
	SteamAPI_ISteamMatchmaking_RequestLobbyList((intptr_t)SteamMatchmaking());
}

void SteamManager::OnLobbyMatchList(LobbyMatchList_t * pCallback, bool bIOFailure) {
	currentLobbies.clear();
	if (!pCallback || bIOFailure) return;
	m_bRequestingLobbies = false;
	if (!pCallback || bIOFailure || !SteamMatchmaking()) return;

	std::vector<LobbyInfo> nextLobbies;
	for (uint32_t i = 0; i < pCallback->m_nLobbiesMatching; i++) {
		CSteamID lobbyID((uint64)SteamAPI_ISteamMatchmaking_GetLobbyByIndex((intptr_t)SteamMatchmaking(), i));
		if (!lobbyID.IsValid() || lobbyID.ConvertToUint64() == 0) continue;
		if (m_LobbyID.IsValid() && lobbyID == m_LobbyID) continue;

		const char * status = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "MageFightLobby");
		if (!status || std::string(status) != "Active") continue;

		const char * mode = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "mode");
		if (mode && mode[0] && std::string(mode) != "mp") continue;

		int members = SteamAPI_ISteamMatchmaking_GetNumLobbyMembers((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64());
		if (members <= 0) continue;

		const char * activeStr = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "active_players");
		int parsedActive = (activeStr && activeStr[0]) ? std::atoi(activeStr) : members;
		if (activeStr && activeStr[0] && parsedActive <= 0) continue;
		if (members <= 0 && parsedActive <= 0) continue;
		if (members <= 0) members = parsedActive;

		CSteamID ownerID((uint64)SteamAPI_ISteamMatchmaking_GetLobbyOwner((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64()));
		if (!ownerID.IsValid() || ownerID.ConvertToUint64() == 0) continue;
		// NOTE: ISteamMatchmaking::GetLobbyOwner() returns 0 unless the local user is ALREADY
		// a member of the lobby. Never filter lobby search results with GetLobbyOwner()!
		uint64_t hostId64 = 0;
		const char * hostIdStr = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "host_id");
		if (hostIdStr && hostIdStr[0]) {
			try {
				hostId64 = std::stoull(hostIdStr);
			} catch (...) {
				hostId64 = 0;
			}
		}

		LobbyInfo info;
		info.lobbyID = lobbyID;
		const char * name = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "name");
		if (name && name[0]) {
			info.name = name;
		} else if (SteamFriends()) {
			const char * ownerName = SteamAPI_ISteamFriends_GetFriendPersonaName((intptr_t)SteamFriends(), ownerID.ConvertToUint64());
			info.name = (ownerName && ownerName[0]) ? (std::string(ownerName) + "'s Game") : "Mage Fight Match";
		} else if (hostId64 != 0 && SteamFriends()) {
			const char * ownerName = SteamAPI_ISteamFriends_GetFriendPersonaName((intptr_t)SteamFriends(), hostId64);
			if (ownerName && ownerName[0] && std::string(ownerName) != "[unknown]") {
				info.name = std::string(ownerName) + "'s Game";
			} else {
				SteamAPI_ISteamFriends_RequestUserInformation((intptr_t)SteamFriends(), hostId64, true);
				info.name = "Mage Fight Match";
			}
		} else {
			info.name = "Mage Fight Match";
		}
		info.numPlayers = members;
		info.maxPlayers = SteamAPI_ISteamMatchmaking_GetLobbyMemberLimit((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64());
		if (info.maxPlayers <= 0) info.maxPlayers = 4;
		const char * startedStr = SteamAPI_ISteamMatchmaking_GetLobbyData((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64(), "match_started");
		info.matchStarted = (startedStr && std::string(startedStr) == "1");
		info.activePlayers = std::min(members, std::max(1, parsedActive));
		currentLobbies.push_back(info);
		info.activePlayers = (activeStr && activeStr[0]) ? std::clamp(parsedActive, 1, 4) : std::clamp(members, 1, 4);
		nextLobbies.push_back(info);
	}
	currentLobbies.swap(nextLobbies);
}

std::vector<SteamManager::LobbyInfo> SteamManager::getLobbyList() { return currentLobbies; }

void SteamManager::joinLobbyByID(CSteamID lobbyID) {
	if (!SteamMatchmaking()) return;
	if (m_LobbyID.IsValid() && m_LobbyID != lobbyID) {
		leaveLobby();
	}
	m_bIsHost = false;
	g_isHostingLobby = false;
	g_isConnectingToLobby = true;
	SteamAPI_ISteamMatchmaking_JoinLobby((intptr_t)SteamMatchmaking(), lobbyID.ConvertToUint64());
}

void SteamManager::fetchLeaderboard() {
	if (!SteamUserStats()) return;
	SteamAPI_ISteamUserStats_FindLeaderboard((intptr_t)SteamUserStats(), "Global_Rankings");
}

void SteamManager::OnLeaderboardFindResult(LeaderboardFindResult_t * pCallback, bool bIOFailure) {
	if (pCallback && !bIOFailure && pCallback->m_bLeaderboardFound) {
		currentLeaderboardHandle = pCallback->m_hSteamLeaderboard;
		if (SteamUserStats()) {
			SteamAPI_ISteamUserStats_DownloadLeaderboardEntries((intptr_t)SteamUserStats(), currentLeaderboardHandle, k_ELeaderboardDataRequestGlobal, 0, 100);
		}
	}
}

void SteamManager::OnLeaderboardScoresDownloaded(LeaderboardScoresDownloaded_t * pCallback, bool bIOFailure) {
	currentLeaderboard.clear();
	if (!pCallback || bIOFailure) return;
	for (int index = 0; index < pCallback->m_cEntryCount; index++) {
		LeaderboardEntry_t leaderboardEntry;
		SteamAPI_ISteamUserStats_GetDownloadedLeaderboardEntry((intptr_t)SteamUserStats(), pCallback->m_hSteamLeaderboardEntries, index, &leaderboardEntry, NULL, 0);
		LeaderboardEntry entry;
		entry.rank = leaderboardEntry.m_nGlobalRank;
		entry.score = leaderboardEntry.m_nScore;
		entry.steamID = leaderboardEntry.m_steamIDUser.ConvertToUint64();
		const char * name = SteamAPI_ISteamFriends_GetFriendPersonaName((intptr_t)SteamFriends(), leaderboardEntry.m_steamIDUser.ConvertToUint64());
		entry.name = name ? name : "Unknown";
		currentLeaderboard.push_back(entry);
	}
}

std::vector<SteamManager::LeaderboardEntry> SteamManager::getLeaderboardEntries() { return currentLeaderboard; }

int SteamManager::getLocalElo() {
	if (!m_bInitialized || !m_bStatsLoaded || !SteamUserStats()) return -1;
	int32_t elo = 1000;
	if (!SteamAPI_ISteamUserStats_GetStatInt32((intptr_t)SteamUserStats(), "elo_rating", &elo)) {
		return -1;
	}
	return (int)elo;
}

void SteamManager::setLocalElo(int elo) {
	if (!m_bInitialized || !m_bStatsLoaded || !SteamUserStats()) return;
	if (elo <= 300) elo = 300;
	if (!SteamAPI_ISteamUserStats_SetStatInt32((intptr_t)SteamUserStats(), "elo_rating", elo)) return;
	SteamAPI_ISteamUserStats_StoreStats((intptr_t)SteamUserStats());
	if (currentLeaderboardHandle != 0) {
		SteamAPI_ISteamUserStats_UploadLeaderboardScore((intptr_t)SteamUserStats(), currentLeaderboardHandle, 2, elo, nullptr, 0);
	}
}

void SteamManager::armLeaverBuster(int oppElo) {
	if (!m_bInitialized || !m_bStatsLoaded || !SteamUserStats()) return;
	if (!SteamAPI_ISteamUserStats_SetStatInt32((intptr_t)SteamUserStats(), "leaver_opp_elo", oppElo)) return;
	SteamAPI_ISteamUserStats_StoreStats((intptr_t)SteamUserStats());
}

void SteamManager::disarmLeaverBuster() {
	if (!m_bInitialized || !m_bStatsLoaded || !SteamUserStats()) return;
	if (!SteamAPI_ISteamUserStats_SetStatInt32((intptr_t)SteamUserStats(), "leaver_opp_elo", 0)) return;
	SteamAPI_ISteamUserStats_StoreStats((intptr_t)SteamUserStats());
}

int SteamManager::checkLeaverBuster() {
	if (!m_bInitialized || !m_bStatsLoaded || !SteamUserStats()) return 0;
	int32_t oppElo = 0;
	if (!SteamAPI_ISteamUserStats_GetStatInt32((intptr_t)SteamUserStats(), "leaver_opp_elo", &oppElo)) return 0;
	return (int)oppElo;
}

void SteamManager::updateRichPresence(const std::string & presenceText) {
	if (!m_bInitialized || !SteamAPI_IsSteamRunning() || !SteamFriends()) return;
	char presenceBuffer[256] = { 0 };
	snprintf(presenceBuffer, sizeof(presenceBuffer), "%s", presenceText.c_str());
	SteamAPI_ISteamFriends_SetRichPresence((intptr_t)SteamFriends(), "status", presenceBuffer);
	SteamAPI_ISteamFriends_SetRichPresence((intptr_t)SteamFriends(), "steam_display", "#Status");
}

void SteamManager::onUserStatsReceived(UserStatsReceived_t * pCallback) {
	if (pCallback && pCallback->m_eResult == k_EResultOK) m_bStatsLoaded = true;
	if (pCallback && pCallback->m_eResult == k_EResultOK) {
		if (!m_LocalID.IsValid() || pCallback->m_steamIDUser.ConvertToUint64() == 0 || pCallback->m_steamIDUser == m_LocalID) {
			m_bStatsLoaded = true;
		}
	}
}

int SteamManager::getXPRequiredForLevel(int level) {
	if (level < 26) return 750;
	if (level < 51) return 1250;
	if (level < 76) return 2000;
	if (level < 101) return 3000;
	if (level < 126) return 4500;
	return 7000;
}

static std::string getMainGameProgressionPath() {
#ifdef _WIN32
	if (const char * appData = std::getenv("APPDATA")) {
		std::string dir = std::string(appData) + "/MageFight";
		ofDirectory d(dir);
		if (!d.exists()) d.create(true);
		return dir + "/progression.json";
	}
#endif
	std::string dataPath = ofToDataPath("", true);
	for (char & c : dataPath) {
		if (c == '\\') c = '/';
	}
	if (!dataPath.empty() && dataPath.back() == '/') {
		dataPath.pop_back();
	}
	size_t lastSlash = dataPath.find_last_of('/');
	if (lastSlash != std::string::npos) {
		dataPath = dataPath.substr(0, lastSlash);
	}
	return dataPath + "/progression.json";
}

void SteamManager::loadLocalProgressionBackup() {
	std::string path = getMainGameProgressionPath();
	if (ofFile(path).exists()) {
		try {
			ofJson j = ofLoadJson(path);
			m_cachedXP = j.value("xp", 0);
			m_cachedLevel = j.value("level", 1);
		} catch (...) {
			m_cachedXP = 0;
			m_cachedLevel = 1;
		}
	} else {
		m_cachedXP = 0;
		m_cachedLevel = 1;
	}
}

void SteamManager::saveLocalProgressionBackup(int xp, int level) {
	try {
		ofJson j;
		j["xp"] = xp;
		j["level"] = level;
		ofSaveJson(getMainGameProgressionPath(), j);
	} catch (...) { }
}

static std::unordered_map<uint64_t, int> s_userLevelCache;

void SteamManager::requestUserStats(uint64_t steamID64) {
	if (!m_bInitialized || !SteamUserStats() || steamID64 == 0) return;
	SteamAPI_ISteamUserStats_RequestUserStats((intptr_t)SteamUserStats(), steamID64);
}

int SteamManager::getUserLevel(uint64_t steamID64) {
	if (steamID64 == 0 || steamID64 == m_LocalID.ConvertToUint64()) {
		return getLocalLevel();
	}
	auto it = s_userLevelCache.find(steamID64);
	if (it != s_userLevelCache.end()) return it->second;
	requestUserStats(steamID64);
	return 1;
}

int SteamManager::getLocalXP() {
	if (m_bInitialized && SteamUserStats()) {
		int32_t xpVal = 0;
		if (SteamAPI_ISteamUserStats_GetStatInt32((intptr_t)SteamUserStats(), "player_xp", &xpVal)) {
			m_cachedXP = (int)xpVal;
			saveLocalProgressionBackup(m_cachedXP, m_cachedLevel);
			return m_cachedXP;
		}
	}
	if (m_cachedXP < 0) loadLocalProgressionBackup();
	return std::max(0, m_cachedXP);
}

int SteamManager::getLocalLevel() {
	if (m_bInitialized && SteamUserStats()) {
		int32_t lvlVal = 1;
		if (SteamAPI_ISteamUserStats_GetStatInt32((intptr_t)SteamUserStats(), "player_level", &lvlVal)) {
			m_cachedLevel = std::max(1, (int)lvlVal);
			saveLocalProgressionBackup(m_cachedXP, m_cachedLevel);
			return m_cachedLevel;
		}
	}
	if (m_cachedLevel < 1) loadLocalProgressionBackup();
	return std::max(1, m_cachedLevel);
}

SteamManager::XPGainResult SteamManager::addXP(int amount) {
	XPGainResult result;
	if (amount < 0) amount = 0;
	result.xpEarned = amount;

	int curXP = getLocalXP();
	int curLvl = getLocalLevel();

	result.oldXP = curXP;
	result.oldLevel = curLvl;
	curXP += amount;
	int req = getXPRequiredForLevel(curLvl);

	while (curXP >= req) {
		curXP -= req;
		curLvl++;
		result.leveledUp = true;
		req = getXPRequiredForLevel(curLvl);
	}

	result.newXP = curXP;
	result.newLevel = curLvl;
	result.xpRequiredForNext = req;

	m_cachedXP = curXP;
	m_cachedLevel = curLvl;

	if (m_bInitialized && m_bStatsLoaded && SteamUserStats()) {
		SteamAPI_ISteamUserStats_SetStatInt32((intptr_t)SteamUserStats(), "player_xp", curXP);
		SteamAPI_ISteamUserStats_SetStatInt32((intptr_t)SteamUserStats(), "player_level", curLvl);
		SteamAPI_ISteamUserStats_StoreStats((intptr_t)SteamUserStats());
	}

	saveLocalProgressionBackup(curXP, curLvl);
	return result;
}

void SteamManager::becomeHost() {
	m_bIsHost = true;
	g_isHostingLobby = true;
	if (m_hConnection != k_HSteamNetConnection_Invalid) {
		if (SteamNetworkingSockets()) {
			SteamAPI_ISteamNetworkingSockets_CloseConnection((intptr_t)SteamNetworkingSockets(), m_hConnection, 0, nullptr, false);
		}
		m_hConnection = k_HSteamNetConnection_Invalid;
	}
	if (m_hListenSocket == k_HSteamListenSocket_Invalid && SteamNetworkingSockets()) {
		m_hListenSocket = SteamAPI_ISteamNetworkingSockets_CreateListenSocketP2P((intptr_t)SteamNetworkingSockets(), 0, 0, nullptr);
	}
}

CSteamID SteamManager::getLobbyOwner() const {
	if (!m_bInitialized || !m_LobbyID.IsValid() || !SteamMatchmaking()) return CSteamID();
	return CSteamID((uint64)SteamAPI_ISteamMatchmaking_GetLobbyOwner((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64()));
}

bool SteamManager::isLocalLobbyOwner() const {
	return getLobbyOwner() == m_LocalID;
}

void SteamManager::markLastClientAsSpectator() {
	if (g_activeClientConnections.empty()) return;
	HSteamNetConnection conn = g_activeClientConnections.back();
	g_activeClientConnections.pop_back();
	if (std::find(g_spectatorConnections.begin(), g_spectatorConnections.end(), conn) == g_spectatorConnections.end()) {
		g_spectatorConnections.push_back(conn);
	}
	ofLogNotice("Steam") << "Moved connection to spectator pool. Spectators count: " << g_spectatorConnections.size();
}
bool SteamManager::sendPacketToConnection(HSteamNetConnection conn, const void * data, uint32_t size) {
	if (!m_bInitialized || !SteamNetworkingSockets() || conn == k_HSteamNetConnection_Invalid) return false;
	int64_t dummy = 0;
	return SteamAPI_ISteamNetworkingSockets_SendMessageToConnection(
			   (intptr_t)SteamNetworkingSockets(), conn, data, size, 8 /* reliable */, &dummy)
		== 1;
}

void SteamManager::setLobbyActivePlayerCount(int count) {
	if (count > 0) {
		m_pendingActivePlayerCount = count;
	}
	if (!m_bInitialized || !SteamMatchmaking() || !m_LobbyID.IsValid() || m_LobbyID.ConvertToUint64() == 0) return;
	if (count == -1) {
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "MageFightLobby", "Closed");
		currentLobbies.erase(
			std::remove_if(currentLobbies.begin(), currentLobbies.end(),
				[&](const LobbyInfo & info) { return info.lobbyID == m_LobbyID; }),
			currentLobbies.end());
		return;
	}
	if (count == -2) {
		SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "match_started", "0");
		if (m_bIsHost) {
			SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "MageFightLobby", m_pendingLobbyIsPublic ? "Active" : "Private");
		}
		return;
	}
	char buf[16] = { 0 };
	snprintf(buf, sizeof(buf), "%d", count);
	SteamAPI_ISteamMatchmaking_SetLobbyData((intptr_t)SteamMatchmaking(), m_LobbyID.ConvertToUint64(), "active_players", buf);
}

bool SteamManager::sendPacketToSpectators(const void * data, uint32_t size) {
	if (!m_bInitialized || !SteamNetworkingSockets() || !m_bIsHost) return false;
	bool anySent = false;
	for (auto conn : g_spectatorConnections) {
		if (conn != k_HSteamNetConnection_Invalid) {
			if (sendPacketToConnection(conn, data, size)) anySent = true;
		}
	}
	return anySent;
}

HSteamNetConnection SteamManager::findConnectionForSteamID(uint64_t steamID64) const {
	if (!SteamNetworkingSockets() || steamID64 == 0) return k_HSteamNetConnection_Invalid;
	auto checkList = [&](const std::vector<HSteamNetConnection> & conns) -> HSteamNetConnection {
		for (auto it = conns.rbegin(); it != conns.rend(); ++it) {
			SteamNetConnectionInfo_t info;
			if (SteamAPI_ISteamNetworkingSockets_GetConnectionInfo((intptr_t)SteamNetworkingSockets(), *it, &info)) {
				if (info.m_identityRemote.GetSteamID64() == steamID64) return *it;
			}
		}
		return k_HSteamNetConnection_Invalid;
	};
	HSteamNetConnection found = checkList(g_activeClientConnections);
	if (found != k_HSteamNetConnection_Invalid) return found;
	return checkList(g_spectatorConnections);
}
void SteamManager::markConnectionAsSpectator(HSteamNetConnection conn) {
	if (conn == k_HSteamNetConnection_Invalid) return;
	auto it = std::find(g_activeClientConnections.begin(), g_activeClientConnections.end(), conn);
	if (it != g_activeClientConnections.end()) {
		g_activeClientConnections.erase(it);
	}
	if (std::find(g_spectatorConnections.begin(), g_spectatorConnections.end(), conn) == g_spectatorConnections.end()) {
		g_spectatorConnections.push_back(conn);
	}
	ofLogNotice("Steam") << "Moved connection " << conn << " to spectator pool. Spectators count: " << g_spectatorConnections.size();
}