#pragma once

#include <libpsutil.h>

#include <memory>
#include <string>

#include <gnf.h>

#include <png_dec.h>
#include <png_enc.h>

#include <jpeg_dec.h>
#include <jpeg_enc.h>

#include <video_out.h>

class render_context;

class texture : public sce::Gnm::Texture
{
public:
	texture() :
		initialized(false),
		should_use_cache(false),
		pixels(nullptr),
		resource_handle(0)
	{ }
	// loads texture from file or link.
	texture(const std::string& path, bool should_use_cache = false);
	// creates empty texture with width & height.
	texture(const void* data, int width, int height, sce::Gnm::DataFormat format = sce::Gnm::kDataFormatR8G8B8A8Unorm);

	~texture();

	operator bool() const { return initialized; }

	void register_resource(std::string name);

	bool decode_png(const std::string& file);
	bool decode_jpeg(const std::string& file);
	bool decode_gnf(const std::string& file);

	bool decode(const std::string& file);

	bool encode_png(const std::string& file);
	bool encode_jpeg(const std::string& file);
	bool encode_gnf(const std::string& file);

	bool create(const std::string& file, bool should_use_cache = false);
	bool create(int width, int height, bool tiled = true);
	bool create_from_data(const void* data, int width, int height, sce::Gnm::DataFormat format = sce::Gnm::kDataFormatR8G8B8A8Unorm, bool tiled = false);

	static inline psutil::memory::direct_memory_allocator* allocator;
private:
	// A 2D texture in linear layout: decoders write straight into its memory, with
	// no untiled copy on the heap and no tiling pass.
	bool init_linear(uint32_t width, uint32_t height, sce::Gnm::DataFormat format);

	// Memory from `allocator` that the texture owns, shared by its copies (the
	// render context keeps one of each texture it creates) and freed with the last.
	void* allocate_owned(const sce::Gnm::SizeAlign& size_align);
	void  release_owned();

	bool initialized = false;
	sce::Gnm::DataFormat format;
	std::string file_path;
	bool should_use_cache = false;
	void* pixels = nullptr;
	std::shared_ptr<void> memory;
	sce::Gnm::ResourceHandle resource_handle = 0;

	static inline int texture_count = 0;
	static constexpr const char* texture_cache_path = "/data/libpsrender/cache/textures";
};
