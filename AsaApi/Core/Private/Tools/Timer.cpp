#include "Timer.h"

#include "../IBaseApi.h"

#include <Timer.h>

#include <Logger/Logger.h>

#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <thread>

namespace
{
	// An async recurring timer: it runs on its own thread, so it can't sit in timer_funcs_. Kept here rather
	// than in Timer.h so the public header's layout doesn't change.
	struct AsyncTimer
	{
		FString identifier;
		FString moduleName;

		std::mutex mutex;
		std::condition_variable wake;
		bool cancelled = false; // set by UnloadTimer / UnloadAllTimers / plugin unload; guarded by mutex
		bool done = false;      // the thread has released the plugin's callback; guarded by mutex
		std::thread::id worker; // guarded by mutex
	};

	std::mutex async_timers_mutex;
	std::vector<std::shared_ptr<AsyncTimer>> async_timers;

	void FinishAsyncTimer(const std::shared_ptr<AsyncTimer>& timer)
	{
		{
			std::lock_guard<std::mutex> lock(timer->mutex);
			timer->done = true;
		}
		timer->wake.notify_all();

		std::lock_guard<std::mutex> lock(async_timers_mutex);
		std::erase(async_timers, timer);
	}

	template <typename Predicate>
	void CancelAsyncTimers(Predicate matches)
	{
		std::lock_guard<std::mutex> lock(async_timers_mutex);
		for (const auto& timer : async_timers)
		{
			if (!matches(*timer))
				continue;

			{
				std::lock_guard<std::mutex> timer_lock(timer->mutex);
				timer->cancelled = true;
			}
			timer->wake.notify_all();
		}
	}
} // namespace

namespace API
{
	Timer::Timer()
	{
		game_api->GetCommands()->AddOnTimerCallback("API.TimerUpdate", std::bind(&Timer::Update, this));
	}

	Timer::~Timer()
	{
		game_api->GetCommands()->RemoveOnTimerCallback("API.TimerUpdate");
	}

	Timer& Timer::Get()
	{
		static Timer instance;
		return instance;
	}

	void Timer::DelayExecuteInternal(const std::function<void()>& callback, int delay_seconds, const FString& identifier, const FString& moduleName)
	{
		const auto now = std::chrono::system_clock::now();
		const auto exec_time = now + std::chrono::seconds(delay_seconds);

		timer_funcs_.emplace_back(std::make_shared<TimerFunc>(exec_time, callback, true, 1, 0, identifier, moduleName));
	}

	void Timer::RecurringExecuteInternal(const std::function<void()>& callback, int execution_interval,
		int execution_counter, bool async, const FString& identifier, const FString& moduleName)
	{
		if (async)
		{
			// Registered so UnloadTimer, UnloadAllTimers and plugin unload can stop it. Before, the thread had
			// no identifier or module, couldn't be stopped, and kept calling into the plugin after it was freed.
			auto timer = std::make_shared<AsyncTimer>();
			timer->identifier = identifier;
			timer->moduleName = moduleName;
			{
				std::lock_guard<std::mutex> lock(async_timers_mutex);
				async_timers.push_back(timer);
			}

			try
			{
				Log::GetLog()->info("Async timer '{}' started by {} (every {} s)", identifier.ToString(), moduleName.ToString(),
					execution_interval);

				std::thread([timer, callback = std::function<void()>(callback), execution_interval, execution_counter]() mutable
					{
						{
							std::lock_guard<std::mutex> lock(timer->mutex);
							timer->worker = std::this_thread::get_id();
						}

						while (execution_counter == -1 || execution_counter > 0)
						{
							{
								std::lock_guard<std::mutex> lock(timer->mutex);
								if (timer->cancelled)
									break;
							}

							try
							{
								callback();
							}
							catch (const std::exception& error)
							{
								Log::GetLog()->error("Async timer '{}' threw: {}", timer->identifier.ToString(), error.what());
							}
							catch (...)
							{
								Log::GetLog()->error("Async timer '{}' threw an unknown exception", timer->identifier.ToString());
							}

							if (execution_counter > 0 && --execution_counter == 0)
								break;

							std::unique_lock<std::mutex> lock(timer->mutex);
							if (timer->wake.wait_for(lock, std::chrono::seconds(execution_interval), [&timer] { return timer->cancelled; }))
								break;
						}

						// Release the callback and its captures before allowing the owning DLL to unload.
						callback = nullptr;
						FinishAsyncTimer(timer);
					}).detach();
			}
			catch (...)
			{
				// Thread startup can fail after registration. A waiter must not be left waiting on that entry.
				FinishAsyncTimer(timer);
				throw;
			}
		}
		else
		{
			const auto now = std::chrono::system_clock::now();
			timer_funcs_.emplace_back(
				std::make_shared<TimerFunc>(now, callback, false, execution_counter, execution_interval, identifier, moduleName));
		}
	}

	void Timer::UnloadTimerInternal(const FString& identifier)
	{
		CancelAsyncTimers([&identifier](const AsyncTimer& timer) { return timer.identifier.Equals(identifier); });

		timer_funcs_.erase(std::remove_if(timer_funcs_.begin(), timer_funcs_.end(), 
			[&](const auto& data)
			{
				return data->identifier.Equals(identifier);
			}), timer_funcs_.end());
	}

	void Timer::UnloadTimersFromModule(const FString& moduleName)
	{
		CancelAsyncTimers([&moduleName](const AsyncTimer& timer) { return timer.moduleName.Equals(moduleName); });

		timer_funcs_.erase(std::remove_if(timer_funcs_.begin(), timer_funcs_.end(),
			[&](const auto& data)
			{
				return data->moduleName.Equals(moduleName);
			}), timer_funcs_.end());
	}

	bool Timer::WaitForAsyncTimers(const FString& moduleName, std::chrono::milliseconds timeout)
	{
		const auto deadline = std::chrono::steady_clock::now() + timeout;
		for (;;)
		{
			std::vector<std::shared_ptr<AsyncTimer>> pending;
			{
				std::lock_guard<std::mutex> lock(async_timers_mutex);
				for (const auto& timer : async_timers)
				{
					if (!timer->moduleName.Equals(moduleName))
						continue;

					std::lock_guard<std::mutex> timer_lock(timer->mutex);
					if (timer->done)
						continue;

					timer->cancelled = true;
					timer->wake.notify_all();
					pending.push_back(timer);
				}
			}

			if (pending.empty())
				return true;

			for (const auto& timer : pending)
			{
				std::unique_lock<std::mutex> lock(timer->mutex);
				if (timer->worker == std::this_thread::get_id())
					return false;

				if (!timer->wake.wait_until(lock, deadline, [&timer] { return timer->done; }))
					return false;
			}
			// A running callback can register another timer before it exits. Drain it within the same deadline.
			if (std::chrono::steady_clock::now() >= deadline)
				return false;
		}
	}

	void Timer::Update()
	{
		if (timer_funcs_.empty())
		{
			return;
		}

		const auto now = std::chrono::system_clock::now();

		bool remove = false;
		const auto timer_funcs = timer_funcs_;
		for (const auto& data : timer_funcs)
		{
			if (data == nullptr) continue;

			if (now >= data->next_time)
			{
				if (data->exec_once)
				{
					remove = true;
				}
				else
				{
					if (data->execution_counter > 0)
					{
						--data->execution_counter;
					}
					else if (data->execution_counter != -1)
					{
						remove = true;
						continue;
					}

					data->next_time = now + std::chrono::seconds(data->execution_interval);
				}

				data->callback();
			}
		}

		if (remove)
		{
			timer_funcs_.erase(std::remove_if(timer_funcs_.begin(), timer_funcs_.end(), [&now](const auto& data)
				{
					return (now >= data->next_time && data->exec_once) ||
						(!data->exec_once && data->execution_counter == 0);
				}), timer_funcs_.end());
		}
	}
} // namespace API
