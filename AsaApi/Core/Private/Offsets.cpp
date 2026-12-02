#include "Offsets.h"
#include "Logger/Logger.h"
#include "PluginManager/EssentialPlugins.h"
#include <Psapi.h>
#pragma comment(lib, "Psapi.lib")
#include <filesystem>
#include <fstream>
#include <json.hpp>
#include <string.h>
#include <Tools.h>

namespace
{
	bool PathPartEquals(const std::filesystem::path& part, const std::string& expected)
	{
		return _stricmp(part.string().c_str(), expected.c_str()) == 0;
	}

	bool IsPluginModule(const std::filesystem::path& modulePath)
	{
		const std::filesystem::path pluginDir = modulePath.parent_path();

		// a plugin still inside Plugin_Init is not in loaded_plugins_ yet, so match on the path instead
		return PathPartEquals(modulePath.stem(), pluginDir.filename().string())
			&& PathPartEquals(pluginDir.parent_path().filename(), "Plugins");
	}

	std::filesystem::path ModulePath(HMODULE hModule)
	{
		char path[MAX_PATH]{};
		GetModuleFileNameA(hModule, path, MAX_PATH);

		return std::filesystem::path(path);
	}

	struct OffsetRequester
	{
		std::filesystem::path plugin_dll_path;
		std::string plugin_name;
		bool resolved_any = false;
		bool clean_unwind_to_loader = false;
	};

	OffsetRequester FindOffsetRequester(const std::string& loadingPlugin)
	{
		constexpr int maxFrames = 64;
		void* stack[maxFrames]{};

		const USHORT frames = CaptureStackBackTrace(1, maxFrames, stack, nullptr);

		OffsetRequester requester;

		HMODULE self = nullptr;
		GetModuleHandleExA(
			GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
			reinterpret_cast<LPCSTR>(&FindOffsetRequester),
			&self);

		// throwing may only unwind AsaApi frames and the loading plugin's own frames
		bool cleanSoFar = true;

		for (USHORT i = 0; i < frames; ++i)
		{
			HMODULE module = nullptr;
			if (!GetModuleHandleExA(
				GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
				reinterpret_cast<LPCSTR>(stack[i]),
				&module))
			{
				cleanSoFar = false;
				continue;
			}

			requester.resolved_any = true;

			const std::filesystem::path modulePath = ModulePath(module);
			if (!IsPluginModule(modulePath))
			{
				if (module != self)
					cleanSoFar = false;
				continue;
			}

			if (requester.plugin_name.empty())
			{
				requester.plugin_dll_path = modulePath;
				requester.plugin_name = modulePath.stem().string();

				if (loadingPlugin.empty())
					break;
			}

			if (_stricmp(modulePath.stem().string().c_str(), loadingPlugin.c_str()) == 0)
				requester.clean_unwind_to_loader = cleanSoFar;
			else
				cleanSoFar = false;
		}

		return requester;
	}

	std::string DescribeRequester(const OffsetRequester& requester)
	{
		if (!requester.plugin_name.empty())
			return "plugin " + requester.plugin_name;

		if (!requester.resolved_any)
			return "<unknown>";

		return "AsaApi itself (no plugin on the call stack)";
	}

	std::string DescribeOffsetRequester()
	{
		return DescribeRequester(FindOffsetRequester(API::EssentialPlugins::CurrentLoadingPlugin()));
	}

	void LogMissingSymbol(const std::string& name, API::EssentialPlugins::SymbolKind kind, const std::string& requester, const std::string& outcome = "")
	{
		const char* what = kind == API::EssentialPlugins::SymbolKind::BitField ? "bitfield address" : "offset";

		if (outcome.empty())
			Log::GetLog()->critical("Failed to get the {} of '{}'.\nRequested by: {}", what, name, requester);
		else
			Log::GetLog()->critical("Failed to get the {} of '{}'.\nRequested by: {}\n{}", what, name, requester, outcome);
	}

	void HandleMissingSymbol(const std::string& name, API::EssentialPlugins::SymbolKind kind)
	{
		const std::string& loadingPlugin = API::EssentialPlugins::CurrentLoadingPlugin();
		const OffsetRequester requester = FindOffsetRequester(loadingPlugin);
		const std::string description = DescribeRequester(requester);

		if (requester.clean_unwind_to_loader && !API::EssentialPlugins::IsEssential(loadingPlugin))
		{
			LogMissingSymbol(name, kind, description, "Skipping plugin " + loadingPlugin + " (not in EssentialPlugins)");
			API::EssentialPlugins::NoteLoadFailure(name, kind);
			Log::GetLog()->flush();

			throw std::runtime_error("missing " + std::string(API::EssentialPlugins::SymbolKindName(kind)) + " '" + name + "'");
		}

		if (!requester.plugin_name.empty() && !API::EssentialPlugins::IsEssential(requester.plugin_name))
		{
			const std::string outcome = API::EssentialPlugins::QuarantineAfterCrash(requester.plugin_dll_path, name, kind);
			LogMissingSymbol(name, kind, description, outcome);
		}
		else
		{
			LogMissingSymbol(name, kind, description);

			if (!requester.plugin_name.empty())
				API::EssentialPlugins::SendCrashWebhook(requester.plugin_name, name, kind);
		}

		Log::GetLog()->flush();
		Sleep(10000);
		throw;
	}
} // namespace

namespace API
{
	Offsets::Offsets()
	{
		try
		{
			const std::string config_path = AsaApi::Tools::GetCurrentDir() + "/config.json";
			std::ifstream f(config_path);
			if (f.is_open())
			{
				nlohmann::json cfg;
				f >> cfg;
				hooks_do_not_throw_ = cfg["settings"].value("HooksDoNotThrow", false);
			}
		}
		catch (...) {}

		module_base_ = data_base_ = reinterpret_cast<DWORD64>(GetModuleHandle(nullptr));

		const auto dos_header = reinterpret_cast<PIMAGE_DOS_HEADER>(module_base_);
		const auto nt_headers = reinterpret_cast<PIMAGE_NT_HEADERS>(module_base_ + dos_header->e_lfanew);

		// get base of .data section
		const auto section_count = nt_headers->FileHeader.NumberOfSections;
		const auto first_section = IMAGE_FIRST_SECTION(nt_headers);
		const auto end_section = first_section + section_count;

		const auto data_section_header = std::find_if(first_section, end_section, [](_IMAGE_SECTION_HEADER hdr)
			{
				auto name = std::string(reinterpret_cast<char*>(hdr.Name), 8);
				name.erase(std::remove(name.begin(), name.end(), '\0'), name.end());

				return name == ".data";
			});

		if (data_section_header == end_section)
		{
			Log::GetLog()->error("Failed to get the base of the .data section.");
			throw;
		}
	}

	Offsets& Offsets::Get()
	{
		static Offsets instance;
		return instance;
	}

	void Offsets::Init(std::unordered_map<std::string, intptr_t>&& offsets_dump,
		std::unordered_map<std::string, BitField>&& bitfields_dump)
	{
		offsets_dump_.swap(offsets_dump);
		bitfields_dump_.swap(bitfields_dump);
	}

	// Every field accessor and native call in every plugin comes through these functions, so each
	// does a single hash lookup: find() once, rather than contains() followed by operator[], which
	// hashed the (typically 80-character) name twice. HandleMissingSymbol never returns.

	DWORD64 Offsets::GetAddress(const void* base, const std::string& name)
	{
		const auto it = offsets_dump_.find(name);
		if (it == offsets_dump_.end())
			HandleMissingSymbol(name, EssentialPlugins::SymbolKind::Offset);

		return reinterpret_cast<DWORD64>(base) + static_cast<DWORD64>(it->second);
	}

	LPVOID Offsets::GetAddress(const std::string& name)
	{
		const auto it = offsets_dump_.find(name);
		if (it == offsets_dump_.end())
		{
			if (hooks_do_not_throw_)
			{
				LogMissingSymbol(name, EssentialPlugins::SymbolKind::Offset, DescribeOffsetRequester());
				Log::GetLog()->flush();
				return nullptr;
			}

			HandleMissingSymbol(name, EssentialPlugins::SymbolKind::Offset);
		}

		return reinterpret_cast<LPVOID>(module_base_ + static_cast<DWORD64>(it->second));
	}

	LPVOID Offsets::GetDataAddress(const std::string& name)
	{
		const auto it = offsets_dump_.find(name);
		if (it == offsets_dump_.end())
		{
			if (hooks_do_not_throw_)
			{
				LogMissingSymbol(name, EssentialPlugins::SymbolKind::Offset, DescribeOffsetRequester());
				Log::GetLog()->flush();
				return nullptr;
			}

			HandleMissingSymbol(name, EssentialPlugins::SymbolKind::Offset);
		}

		return reinterpret_cast<LPVOID>(data_base_ + static_cast<DWORD64>(it->second));
	}

	BitField Offsets::GetBitField(const void* base, const std::string& name)
	{
		return GetBitFieldInternal(base, name);
	}

	BitField Offsets::GetBitField(LPVOID base, const std::string& name)
	{
		return GetBitFieldInternal(base, name);
	}

	bool Offsets::HasOffset(const std::string& name) const noexcept
	{
		return offsets_dump_.contains(name);
	}

	bool Offsets::HasBitField(const std::string& name) const noexcept
	{
		return bitfields_dump_.contains(name);
	}

	BitField Offsets::GetBitFieldInternal(const void* base, const std::string& name)
	{
		const auto it = bitfields_dump_.find(name);
		if (it == bitfields_dump_.end())
			HandleMissingSymbol(name, EssentialPlugins::SymbolKind::BitField);

		const BitField& bf = it->second;
		auto cf = BitField();
		cf.bit_position = bf.bit_position;
		cf.length = bf.length;
		cf.num_bits = bf.num_bits;
		cf.offset = reinterpret_cast<DWORD64>(base) + static_cast<DWORD64>(bf.offset);

		return cf;
	}
} // namespace API
