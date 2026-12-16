#include "debug_overlay.h"

#include <algorithm>
#include <cstdio>
#include <vector>
#include <kernel.h>

#include "imgui/imgui.h"

namespace psrender::debug_overlay
{
	void draw_perf(debug_context_base& ctx, int frame_index)
	{
		auto  last_frame_time = ctx.last_frame_time;
		auto  current_time    = sceKernelGetProcessTime();
		float delta_time      = static_cast<float>(current_time - last_frame_time);
		ctx.last_frame_time   = current_time;

		// sceKernelGetProcessTime() is in microseconds.
		float frame_time = delta_time / 1000.0f;               // ms
		float fps        = frame_time > 0.0f ? 1000.0f / frame_time : 0.0f;

		// Roll the new sample into the history ring (allocated to 120 in create()).
		auto& history = ctx.frame_fps_history;
		if (!history.empty())
		{
			history.erase(history.begin());
			history.push_back(fps);
		}

		// Collect the valid samples (ignoring the leading zero-fill from before the buffer
		// has seen a full window of frames) so we can derive stats and a 1% low.
		std::vector<float> valid;
		valid.reserve(history.size());
		for (float sample : history)
			if (sample > 0.0f)
				valid.push_back(sample);

		float fps_min = 0.0f, fps_max = 0.0f, fps_avg = 0.0f, fps_1low = 0.0f;
		const int samples = static_cast<int>(valid.size());
		if (samples > 0)
		{
			for (float sample : valid)
			{
				if (sample < fps_min || fps_min == 0.0f) fps_min = sample;
				if (sample > fps_max)                    fps_max = sample;
				fps_avg += sample;
			}
			fps_avg /= static_cast<float>(samples);

			// 1% low: average of the worst 1% of frames (at least one sample). This catches
			// stutter that a plain min/avg hides.
			std::sort(valid.begin(), valid.end());
			int low_count = samples / 100;
			if (low_count < 1) low_count = 1;
			for (int i = 0; i < low_count; i++)
				fps_1low += valid[i];
			fps_1low /= static_cast<float>(low_count);
		}

		ImGui::Text("Framerate: %.2f", ImGui::GetIO().Framerate);
		ImGui::Text("Frame Time: %.2f ms", frame_time);

		// Tint the live FPS by how healthy it is (green >= 55, amber >= 30, red below).
		ImVec4 fps_color = fps >= 55.0f ? ImVec4(0.35f, 0.85f, 0.35f, 1.0f)
		                 : fps >= 30.0f ? ImVec4(0.95f, 0.75f, 0.20f, 1.0f)
		                                : ImVec4(0.90f, 0.35f, 0.35f, 1.0f);
		ImGui::TextColored(fps_color, "FPS: %.1f", fps);

		ImGui::Text("Frame Index: %d", frame_index);

		if (samples > 0)
		{
			ImGui::Text("FPS min/avg/max: %.0f / %.0f / %.0f", fps_min, fps_avg, fps_max);

			// 1% low in amber — it's the number that reflects felt smoothness.
			ImGui::TextColored(ImVec4(0.95f, 0.75f, 0.20f, 1.0f), "1%% low: %.0f FPS", fps_1low);

			// Frame time is the inverse of FPS, so best/worst frame times come from the
			// max/min FPS respectively.
			float ft_best  = fps_max > 0.0f ? 1000.0f / fps_max : 0.0f;
			float ft_avg   = fps_avg > 0.0f ? 1000.0f / fps_avg : 0.0f;
			float ft_worst = fps_min > 0.0f ? 1000.0f / fps_min : 0.0f;
			ImGui::Text("Frame ms best/avg/worst: %.2f / %.2f / %.2f", ft_best, ft_avg, ft_worst);

			// A little headroom above the peak so the line isn't clamped to the top edge.
			float plot_max = fps_max > 0.0f ? fps_max * 1.15f : 60.0f;
			char  overlay[32];
			snprintf(overlay, sizeof(overlay), "%.0f FPS", fps);

			ImGui::PlotLines("##fps_history",
				history.data(), static_cast<int>(history.size()),
				0, overlay, 0.0f, plot_max, ImVec2(0.0f, 48.0f));
		}
	}
}
