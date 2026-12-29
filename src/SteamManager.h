#pragma once
#include "ofMain.h"
#pragma pack(push, 1)
#include "NetworkData.h"
#pragma pack(pop)
#include "steam/steam_api.h"
#include <cstdint>
#include <queue>
#include <vector>

class SteamManager {
public:
	struct IncomingPacket {
		std::vector<char> data;
		HSteamNetConnection conn = k_HSteamNetConnection_Invalid;
		uint64_t senderSteamID = 0;
	};

	// --- NEW STRUCTS ---
	struct LobbyInfo {
		CSteamID lobbyID;
		std::string name;
		int numPlayers;
		int maxPlayers;
		int activePlayers = 0;
		bool matchStarted = false;
	};

	struct LeaderboardEntry {
		int rank;
		std::string name;
		int score;
		uint64_t steamID = 0;
	};

	SteamManager();
	~SteamManager();

	void setup();
	void update();

	void cleanup();
	void shutdownAPI();

	// Lobby / Match helpers
	void setMatchStarted();
	bool isMatchStarted() const;
	void setLobbySeed(uint32_t seed);
	uint32_t getLobbySeed() const;

	// Connection Logic
	bool createLobby(bool isPublic = true);
	void openFriendOverlay();
	void leaveLobby();
	bool hasLobbyBeenCreated() const { return m_lobbyCreationSucceeded; }
	bool hasLobbyCreationFailed() const { return m_lobbyCreationFailed; }
	void clearLobbyFlags() {
		m_lobbyCreationSucceeded = false;
		m_lobbyCreationFailed = false;
	}
	void setLobbyActivePlayerCount(int count);
	void markLastClientAsSpectator();
	void markConnectionAsSpectator(HSteamNetConnection conn);
	bool sendPacketToConnection(HSteamNetConnection conn, const void * data, uint32_t size);
	bool sendPacketToSpectators(const void * data, uint32_t size);
	HSteamNetConnection findConnectionForSteamID(uint64_t steamID64) const;
	// Data Logic
	bool sendPacket(const void * data, uint32_t size);

	// State Getters
	bool isHost() const;
	bool isConnected() const;
	bool hasOpponent() const;

	// Player Info
	std::string getLocalPlayerName() const;
	std::string getOpponentName() const;
	CSteamID getOpponentSteamID() const;
	CSteamID getLocalSteamID() const;
	CSteamID getLobbyID() const { return m_LobbyID; }
	bool getAvatarImage(const CSteamID & id, ofImage & outImage, int size = 64) const;

	// Connection Flags
	bool checkAndClearDisconnectFlag();
	bool checkAndClearReconnectFlag();
	bool checkAndClearPendingExternalJoin();
	bool opponentDisconnected = false;
	bool opponentReconnected = false;

	// Packet Queue for ofApp
	std::queue<IncomingPacket> packetQueue;

	// --- NEW PUBLIC FUNCTIONS ---
	void refreshLobbies(bool force = false);
	std::vector<LobbyInfo> getLobbyList();
	void joinLobbyByID(CSteamID lobbyID);

	void fetchLeaderboard();
	std::vector<LeaderboardEntry> getLeaderboardEntries();
	void becomeHost();
	CSteamID getLobbyOwner() const;
	bool isLocalLobbyOwner() const;

	// Elo Getters/Setters & Secure LeaverBuster
	int getLocalElo();
	void setLocalElo(int elo);
	bool areStatsLoaded() const { return m_bStatsLoaded; }
	void armLeaverBuster(int oppElo);
	void disarmLeaverBuster();
	int checkLeaverBuster();
	void updateRichPresence(const std::string & presenceText);

	// XP & Level Progression System
	struct XPGainResult {
		int xpEarned = 0;
		int oldXP = 0;
		int newXP = 0;
		int oldLevel = 1;
		int newLevel = 1;
		int xpRequiredForNext = 1000;
		bool leveledUp = false;
	};

	int getLocalXP();
	int getLocalLevel();
	int getUserLevel(uint64_t steamID64);
	void requestUserStats(uint64_t steamID64);
	XPGainResult addXP(int amount);
	int getXPRequiredForLevel(int level);

private:
	int m_cachedXP = -1;
	int m_cachedLevel = -1;
	void loadLocalProgressionBackup();
	void saveLocalProgressionBackup(int xp, int level);

	bool m_lobbyCreationSucceeded = false;
	bool m_lobbyCreationFailed = false;
	bool m_pendingLobbyIsPublic = true;
	bool m_hadPeerDisconnect = false;
	bool m_bPendingExternalJoin = false;
	bool m_bRequestingLobbies = false;
	float m_lastLobbyListReqTime = -100.0f;
	int m_pendingActivePlayerCount = 1;

	// ELO
	bool m_bStatsLoaded = false;

	CSteamID m_OpponentID;
	uint32_t m_nextSeq = 1;
	bool m_bInitialized;
	bool m_bIsHost;

	// Steam Identifiers
	CSteamID m_LobbyID;
	CSteamID m_LocalID;

	// Networking API Handles
	HSteamListenSocket m_hListenSocket;
	HSteamNetConnection m_hConnection;

	std::vector<LobbyInfo> currentLobbies;
	std::vector<LeaderboardEntry> currentLeaderboard;
	SteamLeaderboard_t currentLeaderboardHandle;

	// -------------------------------------------------------------
	// FLAT C CALLBACK TARGETS
	// All STEAM_CALLBACK and CCallResult macros have been removed.
	// These are now just standard C++ functions called by our Manual Dispatch router!
	// -------------------------------------------------------------
	void onUserStatsReceived(UserStatsReceived_t * pCallback);
	void OnGameLobbyJoinRequested(GameLobbyJoinRequested_t * pCallback);
	void OnGameJoinRequested(GameRichPresenceJoinRequested_t * pCallback);
	void OnNetConnectionStatusChanged(SteamNetConnectionStatusChangedCallback_t * pInfo);

	void OnLobbyMatchList(LobbyMatchList_t * pCallback, bool bIOFailure);
	void OnLeaderboardFindResult(LeaderboardFindResult_t * pCallback, bool bIOFailure);
	void OnLeaderboardScoresDownloaded(LeaderboardScoresDownloaded_t * pCallback, bool bIOFailure);
	void OnLobbyCreated(LobbyCreated_t * pCallback, bool bIOFailure);
	void OnLobbyEnter(LobbyEnter_t * pCallback, bool bIOFailure);

	void closeConnection();
};