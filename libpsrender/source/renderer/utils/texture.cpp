#include "texture.h"

// SDK stubs this file calls; linked only when this object is (see libpsutil.h).
#pragma comment(lib, "libSceGnf.a")
#pragma comment(lib, "libSceGpuAddress.a")
#pragma comment(lib, "libScePngDec_stub_weak.a")
#pragma comment(lib, "libSceJpegDec_stub_weak.a")
#pragma comment(lib, "libSceSysmodule_stub_weak.a")

#include <regex>
#include <libsysmodule.h>
#include <new>

// Textures live in the render context's garlic pool. Images are decoded straight into
// that memory in linear layout: no full-size untiled copy on the heap (4 MB for a
// 1024x1024 image), which a game that leaves little C heap cannot spare, and no tiling
// pass. The heap only ever holds the compressed file and the decoder's own state.

namespace
{
	// The name the GPU debugger shows. Only built when one is attached.
	void register_with_pa(texture& t, const char* what, const std::string& detail, int index)
	{
		if (!sce::Gnm::isUserPaEnabled())
			return;
		t.register_resource(fmt::format("texture_{}_{}_{}", what, detail, index));
	}

	bool is_link(const std::string& path)
	{
		return path.compare(0, 7, "http://") == 0 || path.compare(0, 8, "https://") == 0;
	}
}

texture::texture(const std::string& file, bool should_use_cache)
{
	if (!create(file, should_use_cache))
		LOG_ERROR("Failed to create texture from file: %s\n", file.data());

	if (initialized)
		register_with_pa(*this, "file", file, texture_count);
	texture_count++;
}

texture::texture(const void* data, int width, int height, sce::Gnm::DataFormat format)
{
	if (!create_from_data(data, width, height, format))
		LOG_ERROR("Failed to create texture from data(%p) with %dx%d\n", data, width, height);

	if (initialized)
		register_with_pa(*this, "data", fmt::format("{}x{}", width, height), texture_count);
	texture_count++;
}

texture::~texture()
{
	// Copies share the registration and the memory; the last one lets both go.
	const bool last = !memory || memory.use_count() == 1;
	if (last && resource_handle && sce::Gnm::isUserPaEnabled())
		sce::Gnm::unregisterResource(resource_handle);
}

void texture::register_resource(std::string name)
{
	if(!sce::Gnm::isUserPaEnabled())
	{
		return;
	}

	sce::Gnm::registerResource(&resource_handle, texture::allocator->owner_handle, getBaseAddress(), getSizeAlign().m_size, name.data(), sce::Gnm::kResourceTypeTextureBaseAddress, 0);
}

void* texture::allocate_owned(const sce::Gnm::SizeAlign& size_align)
{
	release_owned();

	psutil::memory::direct_memory_allocator* a = allocator;
	void* p = a ? a->allocate(size_align.m_size, size_align.m_align) : nullptr;
	if (!p)
		return nullptr;

	// The deleter remembers the allocator it came from, and frees only while that is
	// still the live one: textures can outlive the render context (a plugin releasing
	// its images after the renderer shut down), and then the pool took them with it.
	memory = std::shared_ptr<void>(p, [a](void* q)
	{
		if (texture::allocator == a)
			a->free(q);
	});
	return p;
}

void texture::release_owned()
{
	memory.reset();
	pixels = nullptr;
	setBaseAddress(nullptr);
	initialized = false;
}

bool texture::init_linear(uint32_t width, uint32_t height, sce::Gnm::DataFormat fmt)
{
	sce::Gnm::TextureSpec spec;
	spec.init();
	spec.m_textureType  = sce::Gnm::kTextureType2d;
	spec.m_width        = width;
	spec.m_height       = height;
	spec.m_depth        = 1;
	spec.m_pitch        = 0;
	spec.m_numMipLevels = 1;
	spec.m_numSlices    = 1;
	spec.m_format       = fmt;
	spec.m_tileModeHint = sce::Gnm::kTileModeDisplay_LinearAligned;
	spec.m_minGpuMode   = sce::Gnm::getGpuMode();
	spec.m_numFragments = sce::Gnm::kNumFragments1;

	format = fmt;
	return init(&spec) == SCE_GNM_OK;
}

bool texture::decode_png(const std::string& file)
{
	std::vector<uint8_t> png;
	if (!psutil::filesystem::read_file(file, png) || png.empty())
		return false;

	ScePngDecParseParam parse{};
	parse.pngMemAddr = png.data();
	parse.pngMemSize = png.size();

	ScePngDecImageInfo info{};
	if (scePngDecParseHeader(&parse, &info) < 0)
		return false;

	if (!init_linear(info.imageWidth, info.imageHeight, sce::Gnm::kDataFormatR8G8B8A8UnormSrgb))
		return false;

	const sce::Gnm::SizeAlign sa = getSizeAlign();
	void* image = allocate_owned(sa);
	if (!image)
		return false;

	ScePngDecCreateParam create{};
	create.thisSize      = sizeof(create);
	create.attribute     = info.bitDepth >> 4;
	create.maxImageWidth = info.imageWidth;

	const int32_t decoder_size = scePngDecQueryMemorySize(&create);
	std::unique_ptr<uint8_t[]> decoder(decoder_size > 0 ? new (std::nothrow) uint8_t[decoder_size] : nullptr);
	ScePngDecHandle handle;
	if (!decoder || scePngDecCreate(&create, decoder.get(), decoder_size, &handle) < 0)
	{
		release_owned();
		return false;
	}

	// Straight into the texture, one row per pitch.
	ScePngDecDecodeParam decode{};
	decode.pngMemAddr   = png.data();
	decode.pngMemSize   = png.size();
	decode.imageMemAddr = image;
	decode.imageMemSize = sa.m_size;
	decode.imagePitch   = getPitch() * 4;
	decode.pixelFormat  = SCE_PNG_DEC_PIXEL_FORMAT_R8G8B8A8;
	decode.alphaValue   = 255;

	const int32_t ret = scePngDecDecode(handle, &decode, nullptr);
	scePngDecDelete(handle);
	if (ret < 0)
	{
		release_owned();
		return false;
	}

	setBaseAddress(image);
	initialized = true;
	pixels = image;
	return true;
}

bool texture::decode_jpeg(const std::string& file)
{
	std::vector<uint8_t> jpeg;
	if (!psutil::filesystem::read_file(file, jpeg) || jpeg.empty())
		return false;

	SceJpegDecParseParam parse{};
	parse.jpegMemAddr = jpeg.data();
	parse.jpegMemSize = jpeg.size();
	parse.decodeMode  = SCE_JPEG_DEC_DECODE_MODE_NORMAL;
	parse.downScale   = 1;

	SceJpegDecImageInfo info{};
	if (sceJpegDecParseHeader(&parse, &info) < 0 || info.colorSpace == SCE_JPEG_DEC_COLOR_SPACE_UNKNOWN)
		return false;

	if (!init_linear(info.outputImageWidth, info.outputImageHeight, sce::Gnm::kDataFormatR8G8B8A8UnormSrgb))
		return false;

	const sce::Gnm::SizeAlign sa = getSizeAlign();
	void* image = allocate_owned(sa);
	if (!image)
		return false;

	// Only progressive JPEGs need it.
	std::unique_ptr<uint8_t[]> coefficients;
	if (info.coefficientMemSize > 0)
	{
		coefficients.reset(new (std::nothrow) uint8_t[info.coefficientMemSize]);
		if (!coefficients)
		{
			release_owned();
			return false;
		}
	}

	SceJpegDecCreateParam create{};
	create.thisSize      = sizeof(create);
	create.attribute     = info.suitableCscAttribute;
	create.maxImageWidth = info.outputImageWidth;

	const int32_t decoder_size = sceJpegDecQueryMemorySize(&create);
	std::unique_ptr<uint8_t[]> decoder(decoder_size > 0 ? new (std::nothrow) uint8_t[decoder_size] : nullptr);
	SceJpegDecHandle handle;
	if (!decoder || sceJpegDecCreate(&create, decoder.get(), decoder_size, &handle) < 0)
	{
		release_owned();
		return false;
	}

	SceJpegDecDecodeParam decode{};
	decode.jpegMemAddr        = jpeg.data();
	decode.jpegMemSize        = jpeg.size();
	decode.imageMemAddr       = image;
	decode.imageMemSize       = sa.m_size;
	decode.decodeMode         = parse.decodeMode;
	decode.downScale          = parse.downScale;
	decode.pixelFormat        = SCE_JPEG_DEC_PIXEL_FORMAT_R8G8B8A8;
	decode.imagePitch         = getPitch() * 4;
	decode.alphaValue         = 255;
	decode.coefficientMemAddr = coefficients.get();
	decode.coefficientMemSize = info.coefficientMemSize;

	const int32_t ret = sceJpegDecDecode(handle, &decode, nullptr);
	sceJpegDecDelete(handle);
	if (ret < 0)
	{
		release_owned();
		return false;
	}

	setBaseAddress(image);
	initialized = true;
	pixels = image;
	return true;
}

bool texture::decode_gnf(const std::string& file)
{
	struct GnfHeader : public sce::Gnf::Header
	{
		uint8_t	 m_version;
		uint8_t  m_count;
		uint8_t  m_alignment;
		uint8_t  m_unused;
		uint32_t m_streamSize;
	} header{};
	int index = 0;

	psutil::file fs(file, "rb");
	if (!fs.is_open())
	{
		LOG_ERROR("Failed to open file %s\n", file.c_str());
		return false;
	}

	size_t file_size = fs.get_size();
	if (file_size < sizeof(GnfHeader))
	{
		LOG_ERROR("File is too small to be a GNF\n");
		return false;
	}

	fs.read(&header, sizeof(GnfHeader), 1);
	if(header.m_magicNumber != sce::Gnf::kMagic)
	{
		LOG_ERROR("Invalid magic number\n");
		return false;
	}

	// The descriptor only: the rest of this object (its strings, its memory) is ours.
	fs.seek(sizeof(sce::Gnm::Texture) * index, 1);
	fs.read(reinterpret_cast<char*>(static_cast<sce::Gnm::Texture*>(this)), sizeof(sce::Gnm::Texture));
	fs.seek(sizeof(sce::Gnm::Texture) * (header.m_count - (index + 1)), 1);

	void* texture_buffer = allocate_owned(getSizeAlign());
	if (!texture_buffer)
	{
		LOG_ERROR("Failed to allocate texture buffer\n");
		return false;
	}

	int32_t data_offset = header.m_contentsSize + sizeof(sce::Gnf::Header);
	fs.seek(data_offset, 0);
	fs.read(static_cast<char*>(texture_buffer), getSizeAlign().m_size);
	setBaseAddress(texture_buffer);

	fs.close();

	format = getDataFormat();

	initialized = true;
	pixels = texture_buffer;

	return true;
}

bool texture::decode(const std::string& file)
{
	if (psutil::string::ends_with(file, ".png"))
		return decode_png(file);

	if (psutil::string::ends_with(file, ".jpg") || psutil::string::ends_with(file, ".jpeg"))
		return decode_jpeg(file);

	if (psutil::string::ends_with(file, ".gnf"))
		return decode_gnf(file);

	LOG_ERROR("Unsupported file format\n");
	return false;
}

bool texture::encode_png(const std::string& file)
{
	return false;
}

bool texture::encode_jpeg(const std::string& file)
{
	return false;
}

bool texture::encode_gnf(const std::string& file)
{
	return false;
}

bool texture::create(const std::string& path, bool should_use_cache)
{
	// make sure png dec & jpeg dec is loaded
	if (sceSysmoduleIsLoaded(SCE_SYSMODULE_PNG_DEC) != SCE_OK)
	{
		if (sceSysmoduleLoadModule(SCE_SYSMODULE_PNG_DEC) != SCE_OK)
		{
			LOG_ERROR("Failed to load PNG dec\n");
			return false;
		}
	}

	if (sceSysmoduleIsLoaded(SCE_SYSMODULE_JPEG_DEC) != SCE_OK)
	{
		if (sceSysmoduleLoadModule(SCE_SYSMODULE_JPEG_DEC) != SCE_OK)
		{
			LOG_ERROR("Failed to load JPEG dec\n");
			return false;
		}
	}

	if (allocator == nullptr)
	{
		LOG_ERROR("Allocator is not set, are you sure you have created the render context?\n");
		return false;
	}

	this->should_use_cache = should_use_cache;

	if (is_link(path))
	{
		// Downloads go to the cache folder, which only links need.
		if (!psutil::filesystem::exists(texture_cache_path) &&
		    !psutil::filesystem::create_directory(texture_cache_path, true))
		{
			LOG_ERROR("Failed to create texture cache directory\n");
			return false;
		}

		const size_t last_slash = path.find_last_of('/');
		std::string full_file_path = psutil::string::format("%s/%s", texture_cache_path, path.substr(last_slash + 1).c_str());

		if (should_use_cache)
		{
			if (psutil::filesystem::exists(full_file_path))
			{
				file_path = full_file_path;

				auto result = decode(full_file_path);
				if (!result)
				{
					LOG_ERROR("Failed to decode texture from cache: %s\n", full_file_path.data());
				}

				return result;
			}
		}

		auto response = psutil::http::download(path, full_file_path);

		std::string original_file = full_file_path;
		if (response.success)
		{
			// check if the content type is an image.
			if (psutil::string::contains(response.response_headers["Content-Type"], "image/png"))
			{
				if(!psutil::string::ends_with(full_file_path, ".png"))
					full_file_path.append(".png");

				psutil::filesystem::rename_file(original_file, full_file_path);

				return decode_png(full_file_path);
			}
			else if (psutil::string::contains(response.response_headers["Content-Type"], "image/jpeg"))
			{
				if (!psutil::string::ends_with(full_file_path, ".jpg") && !psutil::string::ends_with(full_file_path, ".jpeg"))
					full_file_path.append(".jpg");

				psutil::filesystem::rename_file(original_file, full_file_path);

				return decode_jpeg(full_file_path);
			}

			auto result = decode(full_file_path);
			if (!result)
			{
				LOG_ERROR("Failed to decode texture from link: %s\n", path.data());
			}

			file_path = full_file_path;
			return result;
		}
	}

	auto result = decode(path);
	if (!result)
	{
		LOG_ERROR("Failed to decode texture from file: %s\n", path.data());
	}

	file_path = path;

	return result;
}

bool texture::create_from_data(const void* data, int width, int height, sce::Gnm::DataFormat format, bool tiled)
{
	sce::Gnm::TextureSpec spec;
	spec.init();
	spec.m_textureType  = sce::Gnm::kTextureType2d;
	spec.m_width        = width;
	spec.m_height       = height;
	spec.m_depth        = 1;
	spec.m_pitch        = 0;
	spec.m_numMipLevels = 1;
	spec.m_numSlices    = 1;
	spec.m_format       = format;
	spec.m_tileModeHint = tiled ? sce::Gnm::kTileModeThin_2dThin : sce::Gnm::kTileModeDisplay_LinearAligned;
	spec.m_minGpuMode   = sce::Gnm::getGpuMode();
	spec.m_numFragments = sce::Gnm::kNumFragments1;

	this->format = format;

	if (init(&spec) != SCE_GNM_OK)
		return false;

	// Sized and aligned as the GPU lays it out, not width*height*4.
	void* texture_buffer = allocate_owned(getSizeAlign());
	if (!texture_buffer)
	{
		LOG_ERROR("Failed to allocate texture buffer\n");
		return false;
	}

	if (data)
	{
		if (tiled)
		{
			// From the caller's tightly packed rows into the tiled layout.
			sce::GpuAddress::TilingParameters tp;
			if (tp.initFromTexture(this, 0, 0) != SCE_OK ||
			    sce::GpuAddress::tileSurface(texture_buffer, data, &tp) != SCE_OK)
			{
				release_owned();
				return false;
			}
		}
		else
		{
			// Row by row: the texture's pitch is padded.
			const uint32_t bytes = format.getBitsPerElement() / 8;
			const size_t   row   = (size_t)width * bytes;
			const size_t   pitch = (size_t)getPitch() * bytes;
			for (int y = 0; y < height; y++)
				memcpy(static_cast<uint8_t*>(texture_buffer) + y * pitch, static_cast<const uint8_t*>(data) + y * row, row);
		}
	}

	setBaseAddress(texture_buffer);
	initialized = true;
	this->pixels = texture_buffer;

	return true;
}
