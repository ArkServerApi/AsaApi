#pragma once

// config.json, read once and shared by every part of the API.
//
// A missing, unreadable or malformed file, a missing "settings" block, or a value of the wrong type
// must never stop the server from starting: every lookup here falls back to the caller's default, and
// what went wrong is kept in LoadProblem() so it can be logged once the logger exists.
//
// All of the API's settings are read during startup, so reading the file once does not change when
// any setting takes effect.

#include <fstream>
#include <string>
#include <utility>

#include <json.hpp>
#include <Tools.h>

namespace AsaApi::Config
{
	struct LoadResult
	{
		nlohmann::json root = nlohmann::json::object();
		// Empty when config.json was read without trouble.
		std::string problem;
		// True when the file exists but could not be used; false when it is simply missing.
		bool is_error = false;
	};

	inline const LoadResult& Load()
	{
		// Function-local static: initialised once, thread-safe, one instance in AsaApi.dll.
		static const LoadResult result = []
		{
			LoadResult loaded;
			const std::string path = AsaApi::Tools::GetCurrentDir() + "/config.json";

			std::ifstream file{ path };
			if (!file.is_open())
			{
				loaded.problem = "config.json not found at " + path + " - using default settings";
				return loaded;
			}

			try
			{
				nlohmann::json parsed = nlohmann::json::parse(file);
				if (parsed.is_object())
				{
					const auto settings = parsed.find("settings");
					if (settings == parsed.end())
						loaded.problem = "config.json has no \"settings\" block - using default settings";
					else if (!settings->is_object())
						loaded.problem = "\"settings\" in config.json is not an object - using default settings";

					loaded.root = std::move(parsed);
				}
				else
				{
					loaded.problem = "config.json does not contain a JSON object - using default settings";
					loaded.is_error = true;
				}
			}
			catch (const std::exception& e)
			{
				loaded.problem = std::string("config.json could not be read - using default settings. ") + e.what();
				loaded.is_error = true;
			}

			return loaded;
		}();

		return result;
	}

	// The whole file; an empty object when it could not be read.
	inline const nlohmann::json& Root()
	{
		return Load().root;
	}

	// What went wrong while reading config.json, or an empty string.
	inline const std::string& LoadProblem()
	{
		return Load().problem;
	}

	inline bool LoadFailed()
	{
		return Load().is_error;
	}

	// The named member if it is an object, otherwise an empty object.
	inline const nlohmann::json& Object(const nlohmann::json& parent, const char* key)
	{
		static const nlohmann::json empty = nlohmann::json::object();
		if (!parent.is_object())
			return empty;

		const auto it = parent.find(key);
		return it != parent.end() && it->is_object() ? *it : empty;
	}

	// The "settings" block; an empty object when it is missing or not an object.
	inline const nlohmann::json& Settings()
	{
		return Object(Root(), "settings");
	}

	// parent[key] converted to T, or the default when the key is missing or has the wrong type.
	template <typename T>
	T Value(const nlohmann::json& parent, const char* key, T default_value)
	{
		if (!parent.is_object())
			return default_value;

		try
		{
			return parent.value(key, default_value);
		}
		catch (const std::exception&)
		{
			return default_value;
		}
	}

	// String overload, so a string literal default returns an owning std::string.
	inline std::string Value(const nlohmann::json& parent, const char* key, const char* default_value)
	{
		return Value<std::string>(parent, key, std::string(default_value));
	}
} // namespace AsaApi::Config
