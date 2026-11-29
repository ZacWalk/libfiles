// This file is part of libfiles.
// Copyright 2026  Zac Walker
// SPDX-License-Identifier: MPL-2.0

// Purpose: Encoding a WebP with libwebp - lossless, or lossy from packed pixels or straight from NV12
// planes - its ICC profile, EXIF and XMP muxed in, and reading how one was compressed, so that it can be
// written again as it was. Moved from Diffractor's files_webp.cpp.

#include "libfiles/encode.h"
#include "encode_internal.h"
#include "pixels_internal.h"

#include <extras/extras.h>
#include <webp/encode.h>
#include <webp/mux.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace libfiles
{
	using namespace encode_detail;

	namespace
	{
		std::string s_fail_next_webp_chunk;

		// VP8 encodes YCbCr 4:2:0, so libwebp converts any ARGB picture it is given back to planes before
		// it starts. An NV12 image already is those planes, and handing them over directly skips both
		// that conversion and the one a JPEG decode did to produce packed pixels in the first place.
		//
		// The one thing that does not carry over is range. libwebp's YUV is limited-range BT.601 and VP8
		// signals no range at all, so every decoder applies the limited-range inverse - a full-range
		// source handed over untouched comes back with crushed blacks and blown highlights.
		bool import_nv12(WebPPicture& picture, const image_view& image)
		{
			picture.use_argb = 0;
			picture.colorspace = WEBP_YUV420;

			if (!WebPPictureAlloc(&picture)) return false;

			const auto full_range = !image.limited_range;

			// 219 of 256 luma codes and 224 chroma codes, offset to 16. Rounded in floating point because
			// integer division truncates toward zero, which biases the whole lower half of the chroma range
			// by a code. Built once rather than per sample - a thumbnail is far more pixels than entries.
			std::array<std::uint8_t, 256> luma_map{};
			std::array<std::uint8_t, 256> chroma_map{};

			for (auto i = 0; i < 256; ++i)
			{
				luma_map[i] = full_range ? static_cast<std::uint8_t>(
											   std::clamp(16 + std::lround(i * 219.0 / 255.0), 16L, 235L))
				                         : static_cast<std::uint8_t>(i);
				chroma_map[i] = full_range ? static_cast<std::uint8_t>(
												 std::clamp(128 + std::lround((i - 128) * 224.0 / 255.0), 16L, 240L))
				                           : static_cast<std::uint8_t>(i);
			}

			const auto chroma_plane = detail::chroma_of(image);

			for (auto y = 0; y < image.height; ++y)
			{
				const auto* const src = detail::row_of(image, y);
				auto* const dst = picture.y + static_cast<std::ptrdiff_t>(picture.y_stride) * y;

				for (auto x = 0; x < image.width; ++x) dst[x] = luma_map[src[x]];
			}

			// NV12 interleaves U and V; libwebp wants them apart, so the de-interleave rides along with
			// the range map rather than costing a pass of its own.
			const auto chroma_width = image.width / 2;
			const auto chroma_height = image.height / 2;

			for (auto y = 0; y < chroma_height; ++y)
			{
				const auto* const src = chroma_plane.pixels + chroma_plane.stride * y;
				auto* const dst_u = picture.u + static_cast<std::ptrdiff_t>(picture.uv_stride) * y;
				auto* const dst_v = picture.v + static_cast<std::ptrdiff_t>(picture.uv_stride) * y;

				for (auto x = 0; x < chroma_width; ++x)
				{
					dst_u[x] = chroma_map[src[x * 2]];
					dst_v[x] = chroma_map[src[x * 2 + 1]];
				}
			}

			return true;
		}
	}

	void test_hooks::fail_next_webp_chunk(const std::string_view fourcc)
	{
		s_fail_next_webp_chunk = fourcc;
	}

	result<encoded> encode_webp(const image_view& image, const embedded_metadata& metadata, const webp_options& options)
	{
		// A WebP says nothing of PQ or HLG, so a signal written as it is would show as SDR, washed out.
		if (metadata.hdr)
			return {error::unsupported, "a WebP cannot hold an HDR picture's signal: map it to SDR first"};

		// Lossless is an ARGB codec; there is no planar form of it. And one chroma pair per 2x2 luma
		// block: an odd side would leave libwebp's last chroma column unwritten.
		const auto planar = image.format == pixel_format::nv12 && !options.lossless &&
		                    ((image.width | image.height) & 1) == 0;

		if (!planar && image.format != pixel_format::bgrx8 && image.format != pixel_format::bgra8)
		{
			return {error::unsupported,
			        "a WebP is written from bgrx8 or bgra8 pixels, or lossily from nv12 of even width and height"};
		}

		if (!image.valid()) return {error::invalid_argument, "the view holds no picture to encode"};

		const std::unique_ptr<WebPMux, decltype(&WebPMuxDelete)> mux(WebPMuxNew(), &WebPMuxDelete);
		if (!mux) return {error::resource_limit, "libwebp could not make a mux"};

		encoded out;
		auto failure = error::none;
		std::string message;
		const auto fail = [&failure, &message](const error kind, std::string text)
		{
			if (failure != error::none) return;
			failure = kind;
			message = std::move(text);
		};

		std::vector<std::uint8_t> rotate_exif;
		const auto orientation = image.orientation;
		const auto use_alpha = image.format == pixel_format::bgra8;

		WebPPicture picture;
		WebPPictureInit(&picture);

		picture.width = image.width;
		picture.height = image.height;

		bool ok;

		if (planar)
		{
			ok = import_nv12(picture, image);
		}
		else
		{
			picture.use_argb = true;
			ok = use_alpha ? WebPPictureImportBGRA(&picture, image.pixels, static_cast<int>(image.stride)) != 0
			               : WebPPictureImportBGRX(&picture, image.pixels, static_cast<int>(image.stride)) != 0;
		}

		if (!ok) fail(error::resource_limit, "libwebp could not take the picture");

		if (ok)
		{
			WebPMemoryWriter memory_writer;
			WebPMemoryWriterInit(&memory_writer);

			WebPConfig config;
			WebPConfigInit(&config);

			if (options.lossless)
			{
				if (options.method >= 0)
				{
					config.lossless = true;
					config.quality = static_cast<float>(options.quality);
					config.method = options.method;
				}
				else
				{
					WebPConfigLosslessPreset(&config, 7);
				}

				config.thread_level = 1;
			}
			else
			{
				// A thumbnail is a rebuildable cache entry written for every indexed item, so it takes a
				// much cheaper search than a file the user asked to save.
				config.thread_level = options.fast ? 0 : 1;
				config.lossless = false;
				config.quality = static_cast<float>(options.quality);
				config.method = options.method >= 0 ? options.method : options.fast ? 2 : 6;
				config.use_sharp_yuv = options.fast ? 0 : 1;
				// https://groups.google.com/a/webmproject.org/forum/#!topic/webp-discuss/7dV1qXrdQ2Y
				config.alpha_quality = options.lossy_alpha ? options.quality : 100;
			}

			config.exact = options.exact ? 1 : 0;

			const auto valid_config = WebPValidateConfig(&config) != 0;

			if (!valid_config) fail(error::invalid_argument, "libwebp rejected the encoder configuration");

			picture.writer = WebPMemoryWrite;
			picture.custom_ptr = &memory_writer;

			const int success = valid_config && WebPEncode(&config, &picture);

			if (valid_config && !success)
			{
				fail(picture.error_code == VP8_ENC_ERROR_OUT_OF_MEMORY ? error::resource_limit : error::codec_failed,
				     std::format("webp encode failed with error {}", static_cast<int>(picture.error_code)));
			}

			if (success)
			{
				WebPData image_data = {memory_writer.mem, memory_writer.size};
				const WebPMuxError img_err = WebPMuxSetImage(mux.get(), &image_data, 0);

				if (img_err != WEBP_MUX_OK)
					fail(error::codec_failed,
					     std::format("webp image insertion failed with error {}", static_cast<int>(img_err)));

				if (img_err == WEBP_MUX_OK)
				{
					auto metadata_ok = true;
					const auto set_chunk = [&mux, &metadata_ok, &fail](const char fourcc[5], const WebPData& chunk_data)
					{
						if (s_fail_next_webp_chunk == fourcc)
						{
							s_fail_next_webp_chunk.clear();
							fail(error::codec_failed,
							     std::format("webp {} chunk insertion failed by test hook", fourcc));
							metadata_ok = false;
							return;
						}

						const auto err = WebPMuxSetChunk(mux.get(), fourcc, &chunk_data, 0);
						if (err != WEBP_MUX_OK)
						{
							fail(error::codec_failed, std::format("webp {} chunk insertion failed with error {}",
							                                      fourcc, static_cast<int>(err)));
							metadata_ok = false;
						}
					};

					if (!metadata.icc.empty())
					{
						WebPData chunk_data;
						chunk_data.bytes = metadata.icc.data();
						chunk_data.size = metadata.icc.size();
						set_chunk("ICCP", chunk_data);
					}

					if (!metadata.exif.empty())
					{
						const auto exif_skip = is_exif_signature(metadata.exif) ? exif_signature.size() : 0u;
						WebPData chunk_data;
						chunk_data.bytes = metadata.exif.data() + exif_skip;
						chunk_data.size = metadata.exif.size() - exif_skip;
						set_chunk("EXIF", chunk_data);
					}
					else if (orientation != 1)
					{
						rotate_exif = orientation_exif(orientation);
						const auto exif_skip = is_exif_signature(rotate_exif) ? exif_signature.size() : 0u;
						WebPData chunk_data;
						chunk_data.bytes = rotate_exif.data() + exif_skip;
						chunk_data.size = rotate_exif.size() - exif_skip;
						set_chunk("EXIF", chunk_data);
					}

					if (!metadata.xmp.empty())
					{
						WebPData chunk_data;
						chunk_data.bytes = metadata.xmp.data();
						chunk_data.size = metadata.xmp.size();
						set_chunk("XMP ", chunk_data);
					}

					if (metadata_ok)
					{
						WebPData output_data;
						WebPDataInit(&output_data);

						const WebPMuxError err = WebPMuxAssemble(mux.get(), &output_data);

						if (err == WEBP_MUX_OK)
						{
							out.data.assign(output_data.bytes, output_data.bytes + output_data.size);
							WebPDataClear(&output_data);
						}
						else
						{
							fail(error::codec_failed,
							     std::format("webp assembly failed with error {}", static_cast<int>(err)));
						}
					}
				}
			}

			WebPMemoryWriterClear(&memory_writer);
		}

		WebPPictureFree(&picture);

		if (failure != error::none) return {failure, std::move(message)};
		return out;
	}
	std::optional<webp_compression> read_webp_compression(const std::span<const std::uint8_t> webp)
	{
		// 101 says lossless, and a negative answer an animation or a header that cannot be read.
		const auto estimate = VP8EstimateQuality(webp.data(), webp.size());
		if (estimate < 0 || estimate > 101) return std::nullopt;
		if (estimate == 101) return webp_compression{.lossless = true, .quality = 100};
		return webp_compression{.lossless = false, .quality = estimate};
	}
}
