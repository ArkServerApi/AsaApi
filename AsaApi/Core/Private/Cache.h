#pragma once
#include <API/Base.h>
#include "Logger/Logger.h"

#include <unordered_map>
#include <unordered_set>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <algorithm>
#include <cstring>
#include <string>

namespace Cache
{
	std::string calculateSHA256(const std::filesystem::path& filename);

	bool saveToFile(const std::filesystem::path& filename, const std::string& content);

	std::string readFromFile(const std::filesystem::path& filename);

	// Reads a cache map written by serializeMap. Returns an empty map if the file is missing,
	// unreadable, malformed, holds a duplicate key, or holds no entries; when problem is given it
	// receives a message for the first three cases (a malformed file is reported only by the empty
	// result, as before).
	//
	// The file is read into memory in one call and parsed from there: reading it a few bytes at a
	// time through the stream was the slow part for a cache of several hundred thousand entries.
	template <typename T>
	std::unordered_map<std::string, T> readSerializedMap(const std::filesystem::path& filename, std::string* problem = nullptr)
	{
		std::unordered_map<std::string, T> data;
		std::error_code error;
		if (!std::filesystem::is_regular_file(filename, error) || error)
		{
			if (problem)
				*problem = "Cache map is missing or invalid: " + filename.string();
			return data;
		}

		const auto fileSize = std::filesystem::file_size(filename, error);
		if (error || fileSize == 0)
		{
			if (problem)
				*problem = "Cache map is empty or unreadable: " + filename.string();
			return data;
		}

		constexpr std::uintmax_t maxKeySize = 1024 * 1024;
		constexpr std::size_t maxEntryCount = 5'000'000;
		// Far above any real cache (97.18: 67 MB); stops a corrupt size from forcing a huge allocation.
		constexpr std::uintmax_t maxFileSize = 2ull * 1024 * 1024 * 1024;
		if (fileSize > maxFileSize)
			return data;

		std::ifstream file(filename, std::ios::binary);
		if (!file.is_open())
		{
			if (problem)
				*problem = "Error opening cache map for reading: " + filename.string();
			return data;
		}

		std::string buffer(static_cast<std::size_t>(fileSize), '\0');
		if (!file.read(buffer.data(), static_cast<std::streamsize>(buffer.size())))
			return {};
		file.close();

		// Real keys average about 80 bytes; guessing shorter reserves slightly more than needed,
		// which avoids rehashing the table while it fills.
		data.reserve((std::min)(maxEntryCount, static_cast<std::size_t>(fileSize / (sizeof(std::size_t) + 64 + sizeof(T))) + 1));

		const char* cursor = buffer.data();
		const char* const end = cursor + buffer.size();
		while (cursor < end)
		{
			std::size_t remaining = static_cast<std::size_t>(end - cursor);
			if (remaining < sizeof(std::size_t))
				return {};

			std::size_t keySize = 0;
			std::memcpy(&keySize, cursor, sizeof(keySize));
			cursor += sizeof(keySize);
			remaining -= sizeof(keySize);

			if (keySize == 0 || keySize > maxKeySize || keySize > remaining)
				return {};
			remaining -= keySize;
			if (remaining < sizeof(T))
				return {};

			std::string key(cursor, keySize);
			cursor += keySize;

			T value{};
			std::memcpy(&value, cursor, sizeof(T));
			cursor += sizeof(T);

			if (!data.emplace(std::move(key), value).second)
				return {};
			if (data.size() > maxEntryCount)
				return {};
		}

		return data;
	}

	template <typename T>
	bool validateSerializedMap(const std::filesystem::path& filename)
	{
		return !readSerializedMap<T>(filename).empty();
	}

	template <typename T>
	void serializeMap(const std::unordered_map<std::string, T>& data, const std::filesystem::path& filename)
	{
		std::ofstream file(filename, std::ios::binary | std::ios::trunc);
		if (!file.is_open())
		{
			Log::GetLog()->error("Error opening file for writing: " + filename.string());
			return;
		}

		for (const auto& entry : data)
		{
			std::size_t keySize = entry.first.size();
			file.write(reinterpret_cast<char*>(&keySize), sizeof(keySize));
			file.write(entry.first.data(), keySize);
			file.write(reinterpret_cast<const char*>(&entry.second), sizeof(T));
		}

		file.close();
	}

	template <typename T>
	std::unordered_map<std::string, T> deserializeMap(const std::filesystem::path& filename)
	{
		std::string problem;
		std::unordered_map<std::string, T> data = readSerializedMap<T>(filename, &problem);
		if (!problem.empty())
			Log::GetLog()->error(problem);
		return data;
	}

	void saveToFilePlain(const std::filesystem::path& filename, const std::unordered_map<std::string, intptr_t>& map);

	std::unordered_set<std::string> readFileIntoSet(const std::filesystem::path& filename);

	static const std::unordered_set<std::string> default_filters = {
		"$",
		"<",
		"Z_",
		"z_",
		"zlib",
		"xatlas",
		"_",
		"TSet",
		"TSQVisitor",
		"TReversePredicate",
		"TResourceArray",
		"TResizableCircularQueue",
		"TRenderThreadStruct",
		"TRenderResourcePool",
		"TRenderAssetUpdate",
		"TRemove",
		"TRHILambdaCommand",
		"TRDGLambdaPass",
		"TQueue",
		"TProperty",
		"TPrivateObjectPtr",
		"TPairInitializer",
		"TObjectPtr",
		"TMapBase",
		"TBase",
		"TArray",
		"SharedPointerInternals",
		"TSharedRef",
		"TSizedInlineAllocator",
		"TSparseArray",
		"TTypedElementList",
		"TUniquePtr",
		"TWeakPtr",
		"UE.",
		"UScriptStruct",
		"oo2::",
		"std::",
		"ogg",
		"oidn",
		"ngx",
		"curl",
		"dt",
		"cpp",
		"Vulkan",
		"USynth",
		"UUI",
		"TType",
		"UE.",
		"UE:",
		"TkDOP",
		"TStatic",
		"TSlateBaseNamedArgs",
		"TSharedFromThis",
		"TShaderRefBase",
		"TMeshProcessorShaders",
		"TMaterialCHS",
		"TGraphTask",
		"TDelegate",
		"TCommon",
		"STableRow",
		"SNotification",
		"Nanite",
		"Metasound",
		"IPCGAttributeAccessorT",
		"ITyped",
		"FWide",
		"FView",
		"FSource",
		"FShader",
		"FRig",
		"FRender",
		"FRecast",
		"FRDG",
		"FPixel",
		"FOpen",
		"FOnlineFriendsSpec",
		"FNiagara",
		"FNDI",
		"FMovie",
		"FLumen",
		"FD3D",
		"FComputeShaderUtils",
		"FCombine",
		"Eigen",
		"D3D",
		"Chaos",
		"Build",
		"BINK",
		"Aws",
		"Audio",
		"Add",
		"Algo",
		"PCG",
		"TInd",
		"TSha",
		"TSlate",
		"TWeakBase",
		"UWi",
		"TIndTSha",
		"TSlate",
		"TWeakBase",
		"UWin"
	};
}
