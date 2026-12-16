#include "wireframe.h"
#include "imgui/imgui.h"

namespace psrender::wireframe
{
	void draw_ui()
	{
		bool on = enabled.load(std::memory_order_relaxed);
		if (ImGui::Checkbox("Wireframe", &on))
			enabled.store(on, std::memory_order_relaxed);

		ImGui::Indent();

		ImGui::SliderInt("Min Index Count", &current_filter.min_index_count, 0, 2000);
		ImGui::SliderInt("Max Index Count", &current_filter.max_index_count, 1000, 500000);
		ImGui::SliderInt("First Draw",      &current_filter.first_draw,      0, 5000);
		ImGui::SliderInt("Last Draw",       &current_filter.last_draw,       0, 10000);

		ImGui::Text("Draws this frame: %d", draw_counter.load(std::memory_order_relaxed));

		ImGui::Unindent();
	}
}
