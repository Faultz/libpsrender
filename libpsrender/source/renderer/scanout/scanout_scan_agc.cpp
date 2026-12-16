#include "scanout_scan_agc.h"

#include <cstddef>

// See scanout_scan_agc.h for what this finds and why.

namespace scanout_scan
{
	namespace
	{
		// fpd_sub.h's R5_G6_B5 isn't pulled in by video_out.h.
		constexpr uint64_t kPixelFormatR5G6B5 = 0x4800000622000000UL;

		// Largest segment read in one pass. A title's .data/.bss can be hundreds of MB; anything
		// bigger than this is skipped rather than read.
		constexpr size_t kMaxSegmentScan = 768ull * 1024 * 1024;

		// How far either side of an attribute anchor to look for its buffer table first.
		constexpr size_t kNearWindow = 0x1000;

		constexpr uintptr_t kMaxUserAddress = 0x10000000000ull; // 1 TB: above any app mapping

		struct region
		{
			uintptr_t start;
			size_t size;
			const char* module;
		};

		int collect_writable_segments(const char* label, int module_handle, region* out, int max)
		{
			SceKernelModuleInfo info{};
			info.size = sizeof(info);
			if (sceKernelGetModuleInfo(module_handle, &info) < 0)
				return 0;

			int n = 0;
			for (uint32_t i = 0; i < info.segmentCount && i < 4 && n < max; i++)
			{
				const auto& seg = info.segmentInfo[i];
				if (!seg.address || seg.size == 0)
					continue;
				if ((seg.prot & SCE_KERNEL_PROT_CPU_RW) == 0 || (seg.prot & SCE_KERNEL_PROT_CPU_EXEC))
					continue; // data segments only
				if (seg.size > kMaxSegmentScan)
				{
					LOG_WARNING("scanout scan: %s segment %u is %u MB, skipped\n", label, i, seg.size >> 20);
					continue;
				}
				out[n++] = { reinterpret_cast<uintptr_t>(seg.address), seg.size, label };
			}
			return n;
		}

		bool is_attribute(const SceVideoOutBufferAttribute2* a)
		{
			if (a->tilingMode != SCE_VIDEO_OUT_TILING_MODE_TILE && a->tilingMode != SCE_VIDEO_OUT_TILING_MODE_LINEAR)
				return false;
			if (a->aspectRatio != 0)
				return false;
			if (a->width < 640 || a->width > 7680 || (a->width & 1))
				return false;
			if (a->height < 360 || a->height > 4320)
				return false;
			if (a->pitchInPixel != 0 && (a->pitchInPixel < a->width || a->pitchInPixel > 8192))
				return false;
			return bytes_per_pixel(a->pixelFormat) != 0;
		}

		bool is_entry_shape(const SceVideoOutBuffers& e)
		{
			const auto data = reinterpret_cast<uintptr_t>(e.data);
			const auto meta = reinterpret_cast<uintptr_t>(e.metadata);
			return data != 0 && (data & 0xFF) == 0 && data < kMaxUserAddress &&
				(meta == 0 || ((meta & 0xFF) == 0 && meta < kMaxUserAddress)) &&
				e.reserved[0] == nullptr && e.reserved[1] == nullptr;
		}

		// The buffer must be mapped, GPU-accessible and at least `need` bytes long (possibly
		// across a few adjacent mappings).
		bool is_gpu_buffer(const void* data, size_t need)
		{
			uintptr_t at = reinterpret_cast<uintptr_t>(data);
			const uintptr_t end = at + need;
			for (int hop = 0; hop < 8 && at < end; hop++)
			{
				SceKernelVirtualQueryInfo info{};
				if (sceKernelVirtualQuery(reinterpret_cast<const void*>(at), 0, &info, sizeof(info)) != SCE_OK)
					return false;
				const auto start = reinterpret_cast<uintptr_t>(info.start);
				const auto stop = reinterpret_cast<uintptr_t>(info.end);
				if (start > at || stop <= at)
					return false;
				if ((info.protection & SCE_KERNEL_PROT_GPU_RW) == 0)
					return false;
				at = stop;
			}
			return at >= end;
		}

		// Longest run of valid table entries starting at `p` (0 if none).
		int read_table(const SceVideoOutBuffers* p, uintptr_t to, size_t need, SceVideoOutBuffers* out)
		{
			int n = 0;
			while (n < kMaxBuffers && reinterpret_cast<uintptr_t>(p + n + 1) <= to && is_entry_shape(p[n]))
			{
				for (int j = 0; j < n; j++)
					if (out[j].data == p[n].data)
						return n; // repeated pointer: the run is over
				if (!is_gpu_buffer(p[n].data, need))
					break;
				out[n] = p[n];
				n++;
			}
			return n;
		}

		struct table_hit
		{
			SceVideoOutBuffers buffers[kMaxBuffers];
			int32_t count = 0;
			uintptr_t address = 0;
		};

		// Best table in [from, to). Entries are 8-byte aligned (pointer members).
		bool find_table(uintptr_t from, uintptr_t to, size_t need, int min_count, table_hit& best)
		{
			from = (from + 7) & ~uintptr_t(7);
			if (to < from + sizeof(SceVideoOutBuffers))
				return false;

			bool found = false;
			for (uintptr_t at = from; at + sizeof(SceVideoOutBuffers) <= to; at += 8)
			{
				const auto* p = reinterpret_cast<const SceVideoOutBuffers*>(at);
				if (!is_entry_shape(*p))
					continue;

				SceVideoOutBuffers run[kMaxBuffers];
				int n = read_table(p, to, need, run);
				if (n >= min_count && n > best.count)
				{
					memcpy(best.buffers, run, sizeof(SceVideoOutBuffers) * n);
					best.count = n;
					best.address = at;
					found = true;
				}
				if (n > 0)
					at += sizeof(SceVideoOutBuffers) * n - 8; // don't re-report the tail of a run
			}
			return found;
		}

		struct anchor
		{
			SceVideoOutBufferAttribute2 attribute;
			uintptr_t address;
			const region* where;
		};

		int find_anchors(const region& r, anchor* out, int max, int n, bool verbose)
		{
			constexpr size_t kFormatOffset = offsetof(SceVideoOutBufferAttribute2, pixelFormat);
			const uintptr_t first = (r.start + kFormatOffset + 7) & ~uintptr_t(7);
			const uintptr_t last = r.start + r.size - (sizeof(SceVideoOutBufferAttribute2) - kFormatOffset);

			for (uintptr_t at = first; at <= last && n < max; at += 8)
			{
				const uint64_t v = *reinterpret_cast<const uint64_t*>(at);
				const uint8_t top = uint8_t(v >> 56);
				if (top != 0x80 && top != 0x81 && top != 0xC0 && top != 0x48)
					continue; // fast reject: every PIXEL_FORMAT2 value has one of these top bytes

				const auto* a = reinterpret_cast<const SceVideoOutBufferAttribute2*>(at - kFormatOffset);
				if (!is_attribute(a))
					continue;

				bool duplicate = false;
				for (int i = 0; i < n; i++)
					duplicate |= out[i].address == reinterpret_cast<uintptr_t>(a);
				if (duplicate)
					continue;

				out[n] = { *a, reinterpret_cast<uintptr_t>(a), &r };
				if (verbose)
					LOG_INFO("scanout scan: attribute in %s +0x%llx: %ux%u format 0x%016llx tiling %d\n", r.module,
						(unsigned long long)(out[n].address - r.start), a->width, a->height, (unsigned long long)a->pixelFormat, a->tilingMode);
				n++;
			}
			return n;
		}

		// Diagnostic for when nothing matched: where in VideoOut's data the pixel-format
		// constants sit, with the words around them, so the private layout can be read off
		// the log.
		void dump_format_hits(const region* regions, int count)
		{
			int hits = 0;
			for (int i = 0; i < count && hits < 8; i++)
			{
				const region& r = regions[i];
				for (uintptr_t at = (r.start + 7) & ~uintptr_t(7); at + 8 <= r.start + r.size && hits < 8; at += 8)
				{
					if (bytes_per_pixel(*reinterpret_cast<const uint64_t*>(at)) == 0)
						continue;
					const uintptr_t lo = at - 0x40 < r.start ? r.start : at - 0x40;
					LOG_INFO("scanout scan: format constant in %s +0x%llx\n", r.module, (unsigned long long)(at - r.start));
					for (uintptr_t w = lo & ~uintptr_t(7); w + 32 <= at + 0x40 && w + 32 <= r.start + r.size; w += 32)
					{
						const auto* q = reinterpret_cast<const uint64_t*>(w);
						LOG_INFO("  +0x%llx: %016llx %016llx %016llx %016llx\n", (unsigned long long)(w - r.start),
							(unsigned long long)q[0], (unsigned long long)q[1], (unsigned long long)q[2], (unsigned long long)q[3]);
					}
					hits++;
				}
			}
			if (hits == 0)
				LOG_INFO("scanout scan: no pixel-format constants in %s data at all\n", count ? regions[0].module : "libSceVideoOut");
		}
	}

	uint32_t bytes_per_pixel(uint64_t f)
	{
		switch (f)
		{
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R8_G8_B8_A8_SRGB:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B8_G8_R8_A8_SRGB:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R10_G10_B10_A2:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B10_G10_R10_A2:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R10_G10_B10_A2_SRGB:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B10_G10_R10_A2_SRGB:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R10_G10_B10_A2_BT2100_PQ:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B10_G10_R10_A2_BT2100_PQ:
			return 4;
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R16_G16_B16_A16_FLOAT:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B16_G16_R16_A16_FLOAT:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_R16_G16_B16_A16_FLOAT_FOR_BT2100_PQ:
		case SCE_VIDEO_OUT_PIXEL_FORMAT2_B16_G16_R16_A16_FLOAT_FOR_BT2100_PQ:
			return 8;
		case kPixelFormatR5G6B5:
			return 2;
		default:
			return 0;
		}
	}

	bool find(result& out, bool verbose)
	{
		region regions[8];
		int count = 0;

		// libSceVideoOut first: its own copy is what every title has, wherever the title keeps
		// (or discards) the array it registered. Already loaded, so this just returns its handle.
		const int video_out = sceKernelLoadStartModule("libSceVideoOut.sprx", 0, nullptr, 0, nullptr, nullptr);
		const int video_out_first = count;
		if (video_out >= 0)
			count += collect_writable_segments("libSceVideoOut", video_out, regions + count, 8 - count);
		const int video_out_count = count - video_out_first;

		// Then the title itself (handle 0 is the main executable, as resolve::get_process_base uses).
		count += collect_writable_segments("eboot", 0, regions + count, 8 - count);

		anchor anchors[16];
		int anchor_count = 0;
		for (int i = 0; i < count; i++)
			anchor_count = find_anchors(regions[i], anchors, 16, anchor_count, verbose);

		for (int a = 0; a < anchor_count; a++)
		{
			const auto& attr = anchors[a].attribute;
			const size_t need = size_t(attr.width) * attr.height * bytes_per_pixel(attr.pixelFormat);

			table_hit hit;

			// Next to the anchor first (a struct holding both), accepting a single buffer there.
			const region& home = *anchors[a].where;
			const uintptr_t lo = anchors[a].address - home.start > kNearWindow ? anchors[a].address - kNearWindow : home.start;
			const uintptr_t hi = anchors[a].address + kNearWindow < home.start + home.size ? anchors[a].address + kNearWindow : home.start + home.size;
			const region* found_in = &home;
			if (!find_table(lo, hi, need, 1, hit))
			{
				// Then anywhere in the scanned modules, VideoOut's first; at least two buffers
				// so a lone GPU pointer elsewhere can't pass.
				for (int i = 0; i < count && hit.count == 0; i++)
				{
					if (find_table(regions[i].start, regions[i].start + regions[i].size, need, 2, hit))
						found_in = &regions[i];
				}
			}

			if (hit.count == 0)
			{
				if (verbose)
					LOG_INFO("scanout scan: no buffer table for the %ux%u attribute in %s\n", attr.width, attr.height, home.module);
				continue;
			}

			memcpy(out.buffers, hit.buffers, sizeof(SceVideoOutBuffers) * hit.count);
			out.count = hit.count;
			out.attribute = attr;
			out.source = found_in->module;
			out.table_address = hit.address;
			out.attribute_address = anchors[a].address;

			LOG_INFO("scanout scan: %d buffers %ux%u format 0x%016llx (table in %s, attribute in %s)\n", out.count,
				attr.width, attr.height, (unsigned long long)attr.pixelFormat, found_in->module, home.module);
			for (int i = 0; i < out.count; i++)
				LOG_INFO("scanout scan:   [%d] 0x%p\n", i, out.buffers[i].data);
			return true;
		}

		if (verbose)
		{
			LOG_INFO("scanout scan: nothing found (%d attribute candidates, %d regions)\n", anchor_count, count);
			if (video_out_count > 0)
				dump_format_hits(regions + video_out_first, video_out_count);
		}
		return false;
	}
}
