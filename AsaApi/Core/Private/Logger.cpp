#include <Logger/Logger.h>

#include <fstream>

#include <Tools.h>
#include <json.hpp>

#include "ApiConfig.h"

std::string GetLogName()
{
	static std::string log_name("-1");
	if (log_name == "-1")
	{
		log_name = AsaApi::Config::Value(AsaApi::Config::Settings(), "StaticLogPath", "");
	}

	return log_name;
}

std::vector<spdlog::sink_ptr>& GetLogSinks()
{
	static std::vector<spdlog::sink_ptr> sinks{
		std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>(),
		std::make_shared<spdlog::sinks::rotating_file_sink_mt>(
			!GetLogName().empty()
				? GetLogName()
				: spdlog::sinks::default_daily_file_name_calculator::
				calc_filename(
					API::Tools::GetCurrentDir() + "/logs/ArkApi_" + std::to_string(GetCurrentProcessId()) + ".log"),
			1024 * 1024, 5)
	};

	return sinks;
}
