#include <Logger/Logger.h>

#include <condition_variable>
#include <deque>
#include <fstream>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>

#include <Tools.h>
#include <json.hpp>

std::string GetLogName()
{
	static std::string log_name("-1");
	if (log_name == "-1")
	{
		const std::string config_path = AsaApi::Tools::GetCurrentDir() + "/config.json";
		std::ifstream file{config_path};
		if (!file.is_open())
		{
			log_name = "";
			return "";
		}

		nlohmann::json config;
		file >> config;
		file.close();

		log_name = config["settings"].value("StaticLogPath", "");
	}

	return log_name;
}

namespace
{
	// Console sink that hands each line to a background thread instead of writing it on the caller's thread.
	//
	// Writing to the Windows console costs ~100 us per line and, depending on what else uses the console,
	// single lines can take tens of milliseconds. Every plugin logger writes through this sink on the thread
	// that logs, usually the game thread. Here log() only copies the formatted line into a queue; a worker
	// thread writes it with the usual colours. Plugins hold the sink through the spdlog 0.16 `sink` interface
	// they already compile against, so nothing changes for them and no plugin needs rebuilding.
	//
	// The log file sink stays synchronous, so the file still has every line in order, including the last ones
	// before a crash. Console lines still queued when the process ends are not written.
	class AsyncConsoleSink final : public spdlog::sinks::sink
	{
	public:
		AsyncConsoleSink() : state_(std::make_shared<State>())
		{
			// Detached on purpose: the worker never has to be joined, so nothing waits for it at shutdown
			// or while the loader lock is held. It keeps the shared state alive on its own.
			std::thread(&AsyncConsoleSink::Run, state_).detach();
		}

		void log(const spdlog::details::log_msg& msg) override
		{
			{
				std::lock_guard<std::mutex> lock(state_->mutex);
				if (state_->queue.size() >= kMaxQueuedLines)
				{
					++state_->dropped;
					return;
				}
				state_->queue.emplace_back(msg.level, std::string(msg.formatted.data(), msg.formatted.size()));
			}
			state_->wake.notify_one();
		}

		// The console has nothing to flush; the worker writes each line as soon as it can.
		void flush() override {}

	private:
		// Beyond this the console has fallen far behind; further lines are dropped (and counted) rather than
		// letting the queue grow without limit. The log file is not affected.
		static constexpr size_t kMaxQueuedLines = 50000;

		struct State
		{
			std::mutex mutex;
			std::condition_variable wake;
			std::deque<std::pair<spdlog::level::level_enum, std::string>> queue;
			size_t dropped = 0;
		};

		static void Write(spdlog::sinks::wincolor_stdout_sink_st& console, spdlog::level::level_enum level, const std::string& text)
		{
			spdlog::details::log_msg msg;
			msg.level = level;
			msg.formatted << text;
			console.log(msg);
		}

		static void Run(std::shared_ptr<State> state)
		{
			spdlog::sinks::wincolor_stdout_sink_st console;
			std::deque<std::pair<spdlog::level::level_enum, std::string>> batch;
			for (;;)
			{
				size_t dropped = 0;
				{
					std::unique_lock<std::mutex> lock(state->mutex);
					state->wake.wait(lock, [&state] { return !state->queue.empty() || state->dropped != 0; });
					batch.swap(state->queue);
					std::swap(dropped, state->dropped);
				}

				try
				{
					for (const auto& [level, text] : batch)
						Write(console, level, text);
					if (dropped != 0)
						Write(console, spdlog::level::warn, "[AsaApi][warning] " + std::to_string(dropped)
							+ " console log lines were dropped because the console could not keep up; the log file has them all\n");
				}
				catch (...)
				{
					// A failed console write must never end the worker or the server.
				}
				batch.clear();
			}
		}

		std::shared_ptr<State> state_;
	};

	// settings.AsyncConsoleLog in config.json, default true. A missing or unreadable file keeps the default.
	bool AsyncConsoleLogEnabled()
	{
		try
		{
			std::ifstream file{AsaApi::Tools::GetCurrentDir() + "/config.json"};
			if (!file.is_open())
				return true;

			nlohmann::json config;
			file >> config;
			return config.value("settings", nlohmann::json::object()).value("AsyncConsoleLog", true);
		}
		catch (const std::exception&)
		{
			return true;
		}
	}

	spdlog::sink_ptr MakeConsoleSink()
	{
		// "AsyncConsoleLog": false in config.json's settings writes console lines on the calling thread, as before.
		if (AsyncConsoleLogEnabled())
		{
			try
			{
				return std::make_shared<AsyncConsoleSink>();
			}
			catch (const std::exception&)
			{
				// No worker thread could be started: fall back to writing on the calling thread.
			}
		}
		return std::make_shared<spdlog::sinks::wincolor_stdout_sink_mt>();
	}
} // namespace

std::vector<spdlog::sink_ptr>& GetLogSinks()
{
	static std::vector<spdlog::sink_ptr> sinks{
		MakeConsoleSink(),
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
