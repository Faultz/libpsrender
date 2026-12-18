#include "stdafx.h"
#include <libpsrender.h> // links libpsrender.a, libpsutil.a and their dependencies

// We need to provide an export to force the expected stub library to be generated
__declspec (dllexport) void dummy()
{
}

extern "C" {
	__declspec(dllexport) void* _ZTINSt8ios_base7failureE = nullptr;
	__declspec(dllexport) void* _ZTVSt5ctypeIcE = nullptr;
	__declspec(dllexport) void* _ZTISt8bad_cast = nullptr;
}


extern "C"
{
	int __cdecl module_start(size_t argc, const void* args)
	{
		psutil::thread t([](void*) {
			auto res = MH_Initialize();
			if (res != MH_OK)
			{
				LOG_ERROR("failed to initialize minhook: %d\n", res);
				return;
			}

			psrender::config cfg;
			// PM4 render-target discovery is the default. The overlay is always drawn after the
			// game's frame and before that frame's flip on the GPU (no flags needed, vsync on or off).
			cfg.features = psrender::imgui;
			cfg.on_frame = [](int flipIndex) {

				auto& r = psrender::renderer::get();
				if (r.begin_frame(flipIndex))
				{
					r.update_frame();

					static bool menu_init = false;
					if (!menu_init)
					{
						//mod_menu::initialize();
						menu_init = true;
					}

					//mod_menu::render();

					static bool pressed = false;
					bool touched = (psutil::pad::current_pad_data.touchData.touchNum == 2);

					static bool open = true; // open by default
					if (touched && !pressed)
					{
						pressed = true;
						open = !open;
					}
					else if (!touched)
					{
						pressed = false;
					}

					// Test window: text, font atlas, widgets and clip rects.
					if (open)
					{
						static int s_clicks = 0;
						static bool s_check = true;
						static float s_slider = 0.5f;

						ImGui::GetStyle().FontScaleMain = 2.0f;
						ImGui::SetNextWindowPos(ImVec2(200.0f, 200.0f), ImGuiCond_FirstUseEver);
						ImGui::SetNextWindowSize(ImVec2(700.0f, 450.0f), ImGuiCond_FirstUseEver);

						if (ImGui::Begin("libpsrender test"))
						{
							ImGui::Text("Hello from AGC");
							ImGui::Text("Frame %d, %.1f FPS", ImGui::GetFrameCount(), ImGui::GetIO().Framerate);
							ImGui::Separator();

							ImGui::Checkbox("Checkbox", &s_check);
							ImGui::SliderFloat("Slider", &s_slider, 0.0f, 1.0f);

							if (ImGui::Button("Button"))
								s_clicks++;

							ImGui::SameLine();
							ImGui::Text("clicked %d", s_clicks);
							ImGui::TextColored(ImVec4(0.2f, 1.0f, 0.2f, 1.0f), "Green text");
						}
						ImGui::End();
					}

					r.end_frame();
				}
				};

			psrender::renderer::get().init(cfg);

			psutil::pad::initialize(psutil::pad::state::read, true, [](ScePadData* pad, int num) {

#ifdef __PROSPERO__
				ImGui_ImplProspero_Data* bd = ImGui_ImplProspero_GetBackendData();
#else
				ImGui_ImplOrbis_Data* bd = ImGui_ImplOrbis_GetBackendData();
#endif
				if (bd)
					memcpy(&bd->m_sce_pad, &pad[num - 1], sizeof(ScePadData));	// newest sample

				for (int i = 0; i < num; i++)
				{

				}
				});

			psutil::pad::initialize(psutil::pad::state::read_state, false, [](ScePadData* pad, int num) {

#ifdef __PROSPERO__
				ImGui_ImplProspero_Data* bd = ImGui_ImplProspero_GetBackendData();
#else
				ImGui_ImplOrbis_Data* bd = ImGui_ImplOrbis_GetBackendData();
#endif
				if (bd)
					memcpy(&bd->m_sce_pad, &pad[num - 1], sizeof(ScePadData));	// newest sample

				for (int i = 0; i < num; i++)
				{
				}
				});

			}, "init");

		t.join();

		return SCE_OK;
	}

	int __cdecl module_stop(size_t argc, const void* args)
	{
		psutil::thread t([](void*) {
			// Stop the pad thread first: its callback writes into the ImGui backend data that
			// renderer shutdown destroys.
			psutil::pad::finalize();

			psrender::renderer::get().shutdown();

			MH_Uninitialize();
			}, "release");

		t.join();

		return SCE_OK;
	}
}