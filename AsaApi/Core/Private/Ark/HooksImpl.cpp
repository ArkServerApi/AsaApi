#include "HooksImpl.h"

#include "ApiUtils.h"
#include "../Commands.h"
#include "../Hooks.h"
#include "../PluginManager/PluginManager.h"
#include "../IBaseApi.h"
#include "../UE/ClassCacheState.h"
#include <../Private/Ark/Globals.h>
#include "Containers/UnrealString.h"
#include "HAL/UnrealMemory.h"
#include <Logger/Logger.h>
#include <shellapi.h>
#include <fstream>
#include <json.hpp>
#include <initializer_list>
#include <Tools.h>
#include "../Offsets.h"

//temp predefines
struct AShooterGameMode;
struct AShooterPlayerController;
struct APlayerController;
struct RCONClientConnection;
struct AGameState;
struct UWorld;
struct UShooterCheatManager;
struct RCONPacket;
struct URCONServer;
struct APawn;
struct AController;
//temp predefines end

namespace AsaApi
{
	DECLARE_HOOK(StaticExit, void);

	void Hook_StaticExit()
	{
		detail::ShutdownClassCache();
		StaticExit_original();
	}
	// Hooks declaration
	DECLARE_HOOK(UEngine_Init, void, DWORD64, DWORD64);
	DECLARE_HOOK(UWorld_Tick, void, DWORD64, DWORD64, float);
	DECLARE_HOOK(AShooterGameMode_InitGame, void, AShooterGameMode*, FString*, FString*, FString*);
	DECLARE_HOOK(AShooterPlayerController_ServerSendChatMessage_Impl, void, AShooterPlayerController*, FString*, int, int);
	DECLARE_HOOK(AShooterPlayerController_ConsoleCommand, FString*, AShooterPlayerController*, FString*, FString*, bool);
	DECLARE_HOOK(RCONClientConnection_ProcessRCONPacket, void, RCONClientConnection*, RCONPacket*, UWorld*);
	DECLARE_HOOK(AGameState_DefaultTimer, void, AGameState*);
	DECLARE_HOOK(AShooterGameMode_BeginPlay, void, AShooterGameMode*);
	DECLARE_HOOK(URCONServer_Init, bool, URCONServer*, FString*, unsigned int, UShooterCheatManager*);
	DECLARE_HOOK(AShooterPlayerController_OnPossess, void, AShooterPlayerController*, APawn*);
	DECLARE_HOOK(AShooterGameMode_Logout, void, AShooterGameMode*, AController*);
	DECLARE_HOOK(UShooterCheatManager_Broadcast, void, UShooterCheatManager*, FString*);
	DECLARE_HOOK(AShooterGameMode_HandleNewPlayer_Implementation, bool, AShooterGameMode*, AShooterPlayerController*, UPrimalPlayerData*, AShooterCharacter*, bool);

	namespace
	{
		constexpr const char* kChatHook = "AShooterPlayerController.ServerSendChatMessage_Implementation(FString&,EChatSendMode::Type,int)";
		constexpr const char* kConsoleCommandHook = "AShooterPlayerController.ConsoleCommand(FString&,bool)";
		constexpr const char* kOnPossessHook = "AShooterPlayerController.OnPossess(APawn*)";

		// settings.SkipMissingOptionalHooks in config.json, off by default
		bool SkipMissingOptionalHooksEnabled()
		{
			try
			{
				std::ifstream file(AsaApi::Tools::GetCurrentDir() + "/config.json");
				if (!file.is_open())
					return false;

				nlohmann::json config;
				file >> config;
				return config.value("settings", nlohmann::json::object()).value("SkipMissingOptionalHooks", false);
			}
			catch (const std::exception& error)
			{
				Log::GetLog()->warn("Could not read settings.SkipMissingOptionalHooks from config.json, using false: {}", error.what());
				return false;
			}
		}

		// The API keeps working without an optional hook, only lost_feature goes away. runtime_offsets are the
		// offsets the detour needs besides the hooked function, so the hook is only set when its detour cannot
		// run into a missing offset later. False only with SkipMissingOptionalHooks on and an offset missing
		// from the cache; otherwise the hook is set as before, and a missing offset still ends the process.
		bool CanSetOptionalHook(bool skip_missing, const char* target, std::initializer_list<const char*> runtime_offsets, const char* lost_feature)
		{
			if (!skip_missing)
				return true;

			std::string missing = API::Offsets::Get().HasOffset(target) ? "" : target;
			for (const char* key : runtime_offsets)
				if (!API::Offsets::Get().HasOffset(key))
					missing += (missing.empty() ? "" : ", ") + std::string(key);

			if (missing.empty())
				return true;

			Log::GetLog()->error("Skipping optional hook {} (missing: {}). Disabled until the cache has it: {}", target, missing, lost_feature);
			return false;
		}
	} // namespace

	void InitHooks()
	{
		auto& hooks = API::game_api->GetHooks();
		const bool skip_missing = SkipMissingOptionalHooksEnabled();
		hooks->SetHook("Global.StaticExit()", &Hook_StaticExit, &StaticExit_original);
		hooks->SetHook("UEngine.Init(IEngineLoop*)", &Hook_UEngine_Init, &UEngine_Init_original);
		hooks->SetHook("UWorld.Tick(ELevelTick,float)", &Hook_UWorld_Tick, &UWorld_Tick_original);
		hooks->SetHook("AShooterGameMode.InitGame(FString&,FString&,FString&)", &Hook_AShooterGameMode_InitGame, &AShooterGameMode_InitGame_original);
		if (CanSetOptionalHook(skip_missing, kChatHook, { "AShooterPlayerController.LastChatMessageTime", "UWorld.TimeSeconds" },
			"chat commands and OnChatMessage callbacks"))
			hooks->SetHook(kChatHook, &Hook_AShooterPlayerController_ServerSendChatMessage_Impl, &AShooterPlayerController_ServerSendChatMessage_Impl_original);
		if (CanSetOptionalHook(skip_missing, kConsoleCommandHook, { "APlayerController.Player", "UPlayer.ConsoleCommand(FString&,bool)" },
			"console commands of players, including RunHiddenCommand and plugins.load/unload from the console (RCON keeps them)"))
			hooks->SetHook(kConsoleCommandHook, &Hook_AShooterPlayerController_ConsoleCommand, &AShooterPlayerController_ConsoleCommand_original);
		hooks->SetHook("RCONClientConnection.ProcessRCONPacket(RCONPacket&,UWorld*)", &Hook_RCONClientConnection_ProcessRCONPacket, &RCONClientConnection_ProcessRCONPacket_original);
		hooks->SetHook("AGameState.DefaultTimer()", &Hook_AGameState_DefaultTimer, &AGameState_DefaultTimer_original);
		hooks->SetHook("AShooterGameMode.BeginPlay()", &Hook_AShooterGameMode_BeginPlay, &AShooterGameMode_BeginPlay_original);
		hooks->SetHook("URCONServer.Init(FString,int,UShooterCheatManager*)", &Hook_URCONServer_Init, &URCONServer_Init_original);
		// HandleNewPlayer_Implementation still records the player controller on login
		if (CanSetOptionalHook(skip_missing, kOnPossessHook, { "AShooterPlayerController.GetUniqueNetIdAsString()" },
			"updating the player controller list on possess"))
			hooks->SetHook(kOnPossessHook, &Hook_AShooterPlayerController_OnPossess, &AShooterPlayerController_OnPossess_original);
		hooks->SetHook("AShooterGameMode.Logout(AController*)", &Hook_AShooterGameMode_Logout, &AShooterGameMode_Logout_original);
		hooks->SetHook("UShooterCheatManager.Broadcast(FString&)", &Hook_UShooterCheatManager_Broadcast, &UShooterCheatManager_Broadcast_original);
		hooks->SetHook("AShooterGameMode.HandleNewPlayer_Implementation(AShooterPlayerController*,UPrimalPlayerData*,AShooterCharacter*,bool)", &Hook_AShooterGameMode_HandleNewPlayer_Implementation, &AShooterGameMode_HandleNewPlayer_Implementation_original);

		Log::GetLog()->info("Initialized hooks\n");
	}

	std::uint32_t GenerateServerId(uint32_t originalFallbackNumber)
	{
		constexpr std::uint32_t MinId = 100'000'000;
		constexpr std::uint64_t IdCount = 900'000'000ULL;
		constexpr std::uint64_t RandomValueCount = 1ULL << 32;
		constexpr std::uint64_t AcceptLimit = (RandomValueCount / IdCount) * IdCount;

		while (true)
		{
			std::uint32_t randomValue = 0;

			const NTSTATUS status = BCryptGenRandom(
				nullptr,
				reinterpret_cast<PUCHAR>(&randomValue),
				sizeof(randomValue),
				BCRYPT_USE_SYSTEM_PREFERRED_RNG
			);

			if (!BCRYPT_SUCCESS(status))
				return originalFallbackNumber; // Fallback to the original number if random generation fails

			if (static_cast<std::uint64_t>(randomValue) < AcceptLimit)
				return MinId + static_cast<std::uint32_t>(static_cast<std::uint64_t>(randomValue) % IdCount);
		}
	}

	// Hooks

	void Hook_UEngine_Init(DWORD64 _this, DWORD64 InEngineLoop)
	{
		UEngine_Init_original(_this, InEngineLoop);

		Log::GetLog()->info("UGameEngine::Init was called");
		Log::GetLog()->info("Loading plugins..\n");

		API::PluginManager::Get().LoadAllPlugins();

		dynamic_cast<API::IBaseApi&>(*API::game_api).RegisterCommands();
	}

	void Hook_UWorld_Tick(DWORD64 world, DWORD64 tick_type, float delta_seconds)
	{
		Commands* command = dynamic_cast<Commands*>(API::game_api->GetCommands().get());
		if (command)
			command->CheckOnTickCallbacks(delta_seconds);

		UWorld_Tick_original(world, tick_type, delta_seconds);
	}

	void Hook_AShooterGameMode_InitGame(AShooterGameMode* a_shooter_game_mode, FString* map_name, FString* options, FString* error_message)
	{
		Log::GetLog()->info("AShooterGameMode::InitGame was called");
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetShooterGameMode(a_shooter_game_mode);
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetWorld(a_shooter_game_mode->GetWorld());

		AShooterGameMode_InitGame_original(a_shooter_game_mode, map_name, options, error_message);

		const auto& actors = AsaApi::GetApiUtils().GetWorld()->PersistentLevelField().Get()->ActorsField();
		for (auto actor : actors)
		{
			FString bp = AsaApi::GetApiUtils().GetBlueprint(actor);
			if (bp.Equals("Blueprint'/Script/ShooterGame.PrimalPersistentWorldData'"))
			{
				if (actor->TargetingTeamField() == 0)
					actor->TargetingTeamField() = GenerateServerId(a_shooter_game_mode->ServerIDField()); // Use the original ServerIDField as a fallback if random generation fails

				a_shooter_game_mode->MyServerIdField() = FString(std::to_string(actor->TargetingTeamField()));
				a_shooter_game_mode->ServerIDField() = actor->TargetingTeamField();
				Log::GetLog()->info("SERVER ID: {}", actor->TargetingTeamField());

				break;
			}
		}

		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).CheckMessagingManagersRequirements();
	}

	void Hook_AShooterPlayerController_ServerSendChatMessage_Impl(AShooterPlayerController* player_controller, FString* message, int mode, int senderPlatform)
	{
		const long double last_chat_time = player_controller->LastChatMessageTimeField();
		const long double now_time = AsaApi::GetApiUtils().GetWorld()->TimeSecondsField();

		const auto spam_check = now_time - last_chat_time < 1.0;
		if (last_chat_time > 0 && spam_check)
			return;

		player_controller->LastChatMessageTimeField() = now_time;

		const auto command_executed = dynamic_cast<AsaApi::Commands&>(*API::game_api->GetCommands()).CheckChatCommands(player_controller, message, mode, senderPlatform);

		const auto prevent_default = dynamic_cast<AsaApi::Commands&>(*API::game_api->GetCommands()).CheckOnChatMessageCallbacks(player_controller, message, mode, senderPlatform, spam_check, command_executed);

		if (command_executed || prevent_default)
			return;

		AShooterPlayerController_ServerSendChatMessage_Impl_original(player_controller, message, mode, senderPlatform);
	}

	FString* Hook_AShooterPlayerController_ConsoleCommand(AShooterPlayerController* _this, FString* result, FString* Command, bool bWriteToLog)
	{
		if (dynamic_cast<Commands&>(*API::game_api->GetCommands()).CheckConsoleCommands(_this, Command, bWriteToLog))
			Command->Empty();

		if (HideCommand)
			return _this->PlayerField().Get()->ConsoleCommand(result, Command, false);
		else
			return AShooterPlayerController_ConsoleCommand_original(_this, result, Command, bWriteToLog);
	}

	void Hook_RCONClientConnection_ProcessRCONPacket(RCONClientConnection* _this, RCONPacket* packet, UWorld* in_world)
	{
		if (_this->IsAuthenticatedField())
		{
			if (dynamic_cast<Commands&>(*API::game_api->GetCommands()).CheckRconCommands(_this, packet, in_world))
				return;
		}

		RCONClientConnection_ProcessRCONPacket_original(_this, packet, in_world);
	}

	void Hook_AGameState_DefaultTimer(AGameState* _this)
	{
		Commands* command = dynamic_cast<Commands*>(API::game_api->GetCommands().get());
		if (command)
			command->CheckOnTimerCallbacks();

		API::PluginManager::DetectPluginChangesTimerCallback(); // We call this here to avoid UnknownModule crashes

		AGameState_DefaultTimer_original(_this);
	}

	void Hook_AShooterGameMode_BeginPlay(AShooterGameMode* _AShooterGameMode)
	{
		AShooterGameMode_BeginPlay_original(_AShooterGameMode);
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetStatus(ServerStatus::Ready);

		std::uint64_t mask = 0;

		LPWSTR* argv;
		int argc;
		int i;
		FString affinity = "";

		argv = CommandLineToArgvW(GetCommandLineW(), &argc);
		if (NULL != argv)
		{
			for (i = 0; i < argc; i++)
			{
				FString arg(argv[i]);
				FString param = "-affinity=";
				if (arg.Contains(param))
				{
					if (arg.RemoveFromStart(param))
					{
						affinity = arg;
						break;
					}
				}
			}

			LocalFree(argv);
		}

		if (affinity.IsEmpty())
			return;

		TArray<FString> parsed;
		affinity.ParseIntoArray(parsed, L",", true);
		for (const FString& token : parsed)
		{
			try
			{
				int coreIndex = std::stoi(token.ToString());

				if (coreIndex >= 0 && coreIndex < 64)
					mask |= (1ULL << coreIndex);
				else
					Log::GetLog()->warn("Warning: core index {} is out of valid range 0..63", coreIndex);
			}
			catch (const std::exception&)
			{
				Log::GetLog()->warn("Warning: invalid core index \"{}\"", token.ToString());
			}
		}

		if (mask != 0)
		{
			SetProcessAffinityMask(GetCurrentProcess(), mask);
			Log::GetLog()->info("Set process affinity mask to 0x{:016X}", mask);
		}
	}

	bool Hook_URCONServer_Init(URCONServer* _this, FString* Password, unsigned int InPort, UShooterCheatManager* SCheatManager)
	{
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetCheatManager(SCheatManager);

		return URCONServer_Init_original(_this, Password, InPort, SCheatManager);
	}

	void  Hook_AShooterPlayerController_OnPossess(AShooterPlayerController* _this, APawn* inPawn)
	{
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetPlayerController(_this);

		AShooterPlayerController_OnPossess_original(_this, inPawn);
	}

	void  Hook_AShooterGameMode_Logout(AShooterGameMode* _this, AController* Exiting)
	{
		AShooterPlayerController* Exiting_SPC = static_cast<AShooterPlayerController*>(Exiting);
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).RemovePlayerController(Exiting_SPC);

		AShooterGameMode_Logout_original(_this, Exiting);
	}

	void Hook_UShooterCheatManager_Broadcast(UShooterCheatManager* _this, FString* msg)
	{
		if (!_this->MyPCField())
		{
			if (AsaApi::GetApiUtils().GetWorld()->GetFirstPlayerController())
				AsaApi::GetApiUtils().GetShooterGameMode()->SendServerChatMessage(msg, FColorList::Yellow, false, -1, -1, AsaApi::IApiUtils::GetEOSIDFromController(AsaApi::GetApiUtils().GetWorld()->GetFirstPlayerController()));
		}
		else
			return UShooterCheatManager_Broadcast_original(_this, msg);
	}

	bool Hook_AShooterGameMode_HandleNewPlayer_Implementation(AShooterGameMode* _this, AShooterPlayerController* NewPlayer, UPrimalPlayerData* PlayerData, AShooterCharacter* PlayerCharacter, bool bIsFromLogin)
	{
		dynamic_cast<ApiUtils&>(*API::game_api->GetApiUtils()).SetPlayerController(NewPlayer);

		return AShooterGameMode_HandleNewPlayer_Implementation_original(_this, NewPlayer, PlayerData, PlayerCharacter, bIsFromLogin);
	}
} // namespace AsaApi
