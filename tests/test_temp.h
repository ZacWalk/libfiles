// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Per-run unique temporary folder helper for tests: creates an exclusive folder under the system temp
// directory, removes it on destruction even if a test fails, and sweeps stale folders left by crashed runs.

#pragma once

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace test_temp
{
	inline constexpr std::string_view folder_prefix = "libfiles-test-";

	inline std::uint64_t current_process_id() noexcept
	{
#ifdef _WIN32
		return static_cast<std::uint64_t>(_getpid());
#else
		return static_cast<std::uint64_t>(getpid());
#endif
	}

	inline bool is_run_folder_name(const std::string_view name) noexcept
	{
		if (!name.starts_with(folder_prefix)) return false;
		const auto rest = name.substr(folder_prefix.size());
		if (rest.empty()) return false;
		auto saw_digit = false;
		for (const char c : rest)
		{
			if (c >= '0' && c <= '9')
			{
				saw_digit = true;
			}
			else if (c != '-')
			{
				return false;
			}
		}
		return saw_digit;
	}

	inline void sweep_stale_folders(const std::filesystem::path& base,
	                                const std::chrono::hours max_age = std::chrono::hours(24)) noexcept
	{
		namespace fs = std::filesystem;
		const auto cutoff = fs::file_time_type::clock::now() - max_age;

		std::error_code ec;
		for (fs::directory_iterator it(base, ec), end; !ec && it != end; it.increment(ec))
		{
			std::error_code item_ec;
			const auto name = it->path().filename().string();
			if (!is_run_folder_name(name) || it->is_symlink(item_ec) || !it->is_directory(item_ec)) continue;
			const auto modified = it->last_write_time(item_ec);
			if (!item_ec && modified < cutoff) fs::remove_all(it->path(), item_ec);
		}
	}

	// Owns one unique temporary directory for a test and removes it on destruction.
	class temp_folder
	{
	public:
		explicit temp_folder(const std::filesystem::path& base = std::filesystem::temp_directory_path())
		{
			static std::atomic<std::uint64_t> counter{0};
			static const bool swept = [&base]
			{
				sweep_stale_folders(base);
				return true;
			}();
			(void)swept;

			std::error_code ec;
			std::filesystem::create_directories(base, ec);

			std::random_device rd;
			const auto pid = current_process_id();
			const auto stamp = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
															  std::chrono::steady_clock::now().time_since_epoch())
			                                                  .count());

			for (auto attempt = 0; attempt < 100; ++attempt)
			{
				const auto seq = counter.fetch_add(1, std::memory_order_relaxed);
				const auto token = (static_cast<std::uint64_t>(rd()) << 32) ^ static_cast<std::uint64_t>(rd());
				const auto name = std::string(folder_prefix) + std::to_string(pid) + "-" + std::to_string(stamp) + "-" +
				                  std::to_string(token) + "-" + std::to_string(seq);
				const auto candidate = base / name;

				ec.clear();
				if (std::filesystem::create_directory(candidate, ec) && !ec)
				{
					_path = candidate;
					return;
				}
			}

			throw std::runtime_error("failed to create a unique test temp folder");
		}

		~temp_folder()
		{
			if (!_path.empty())
			{
				std::error_code ec;
				std::filesystem::remove_all(_path, ec);
			}
		}

		temp_folder(const temp_folder&) = delete;
		temp_folder& operator=(const temp_folder&) = delete;
		temp_folder(temp_folder&&) = delete;
		temp_folder& operator=(temp_folder&&) = delete;

		const std::filesystem::path& path() const noexcept { return _path; }

		std::filesystem::path file(const std::string_view name) const { return _path / name; }

	private:
		std::filesystem::path _path;
	};
}
