// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: How libfiles says a call failed. No call throws for what a file holds, for a stream or a codec that
// fails, or for a request it cannot meet: only std::bad_alloc escapes, and whatever a caller's own stream, sink or
// callback throws. Each call that can fail says why in what it answers - a result<T>, the value or an error and a
// message, where it answers one thing; and where it answers several at once - an image decoded though its file was
// cut short, and the codec's warnings - a struct of its own, whose flags say what happened and whose message says
// why. The one exception is reader's byte accessors (reader.h), the tools libfiles' parsers are written with, which
// throw read_error past the end of a file; every libfiles call that takes a reader catches it.

#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

namespace libfiles
{
	// Why a call failed, for an application to act on; describe() says it in words.
	enum class error : std::uint8_t
	{
		none = 0,
		// A format, a pixel format, a layout or an option this build does not read or write.
		unsupported,
		// What the data holds breaks its format's rules.
		malformed,
		// The data ends before what it describes.
		truncated,
		// More than the format can hold: a metadata block past its marker's limit, a packet past its padding.
		too_large,
		// More memory than the caller's budget, or the machine, allows.
		resource_limit,
		// The caller's sink refused.
		refused,
		// The caller asked to stop.
		cancelled,
		// The stream did not give the bytes asked of it.
		read_failed,
		// The stream did not take a write, a resize or a flush.
		write_failed,
		// The file is not the one the work was planned from.
		changed,
		// The call was given what it cannot take: a view with no pixels, a plan made by hand that overlaps itself.
		invalid_argument,
		// A codec failed for a reason of its own, which the message gives.
		codec_failed,
	};

	// A sentence in English saying what an error means, for a log or a message.
	const char* describe(error e) noexcept;

	// A value, or the error that says why there is none, with a message where the codec or the file has more to
	// say. value() of a failure is a default T, so a caller that ignores the error still reads a valid object.
	template <class T = void> class [[nodiscard]] result
	{
	public:
		result(T value) : _value(std::move(value)) {}
		result(const libfiles::error e, std::string message = {}) : _error(e), _message(std::move(message)) {}

		bool has_value() const noexcept { return _error == libfiles::error::none; }
		explicit operator bool() const noexcept { return has_value(); }
		libfiles::error error() const noexcept { return _error; }

		// Why, in English, for a log: the codec's or the file's own words, else describe(error()). Empty on success.
		std::string_view message() const noexcept
		{
			return _message.empty() && _error != libfiles::error::none ? std::string_view(describe(_error))
			                                                           : std::string_view(_message);
		}

		T& value() & noexcept { return _value; }
		const T& value() const& noexcept { return _value; }
		T&& value() && noexcept { return std::move(_value); }

		T& operator*() & noexcept { return _value; }
		const T& operator*() const& noexcept { return _value; }
		T&& operator*() && noexcept { return std::move(_value); }
		T* operator->() noexcept { return &_value; }
		const T* operator->() const noexcept { return &_value; }

	private:
		T _value{};
		libfiles::error _error = libfiles::error::none;
		std::string _message;
	};

	// What a call that only acts answers: success, or why it failed.
	template <> class [[nodiscard]] result<void>
	{
	public:
		result() noexcept = default;
		result(const libfiles::error e, std::string message = {}) : _error(e), _message(std::move(message)) {}

		bool has_value() const noexcept { return _error == libfiles::error::none; }
		explicit operator bool() const noexcept { return has_value(); }
		libfiles::error error() const noexcept { return _error; }

		std::string_view message() const noexcept
		{
			return _message.empty() && _error != libfiles::error::none ? std::string_view(describe(_error))
			                                                           : std::string_view(_message);
		}

	private:
		libfiles::error _error = libfiles::error::none;
		std::string _message;
	};
}
