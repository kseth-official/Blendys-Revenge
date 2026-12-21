
#define GL3W_IMPLEMENTATION
#include <gl3w.h>

// stlib
#include <chrono>
#include <cstring>

// internal
#include "physics_system.hpp"
#include "render_system.hpp"
#include "world_system.hpp"
#include "ai_system.hpp"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

using Clock = std::chrono::high_resolution_clock;

// A launch option is enabled by its command-line flag, or by its environment
// variable set to anything other than empty or "0" (handy for IDE launch
// configurations).
static bool launch_option_enabled(int argc, char* argv[], const char* flag, const char* env_name)
{
	for (int i = 1; i < argc; i++) {
		if (std::strcmp(argv[i], flag) == 0) {
			return true;
		}
	}
	const char* env_value = SDL_getenv(env_name);
	return env_value != nullptr && env_value[0] != '\0' && std::strcmp(env_value, "0") != 0;
}

// Shows a hidden window minimized without taking focus from other applications.
static void show_window_minimized(GLFWwindow* window)
{
#ifdef _WIN32
	ShowWindow(glfwGetWin32Window(window), SW_SHOWMINNOACTIVE);
#else
	glfwIconifyWindow(window);
#endif
}

// Minimizes the console window that was opened for the game. A console shared
// with the shell that launched the game belongs to the user and is left alone.
static void minimize_owned_console()
{
#ifdef _WIN32
	HWND console = GetConsoleWindow();
	DWORD attached_process_ids[2];
	if (console != nullptr && GetConsoleProcessList(attached_process_ids, 2) == 1) {
		ShowWindow(console, SW_MINIMIZE);
	}
#endif
}

// Entry point
int main(int argc, char* argv[])
{
	const bool mute_audio = launch_option_enabled(argc, argv, "--mute", "BLENDY_MUTE");
	const bool start_minimized = launch_option_enabled(argc, argv, "--minimized", "BLENDY_MINIMIZED");
	if (start_minimized) {
		minimize_owned_console();
	}

	// Global systems
	WorldSystem world;
	RenderSystem renderer;
	PhysicsSystem physics;
	AISystem ai;

	// Texture decoding needs no GL context, so it overlaps window and audio setup.
	renderer.start_texture_decoding();

	// Initializing window
	GLFWwindow* window = world.create_window(mute_audio, start_minimized);
	if (!window) {
		// Time to read the error message
		printf("Press any key to exit");
		getchar();
		return EXIT_FAILURE;
	}

	// initialize the main systems
	renderer.init(window);
	// The renderer sizes its off-screen framebuffer from the window, and a
	// minimized window reports 0x0, so it may only be minimized afterwards.
	if (start_minimized) {
		show_window_minimized(window);
	}
	//renderer.initializeFonts(window);
	world.init(&renderer);
	ai.init(&renderer);
	// variable timestep loop
	auto t = Clock::now();
	while (!world.is_over()) {
		// Processes system messages, if this wasn't present the window would become unresponsive
		glfwPollEvents();
		if (glfwGetWindowAttrib(window, GLFW_ICONIFIED)) {
			world.window_minimized_callback();
		}
		else {
			world.window_unminimized_callback();
		}

		// Calculating elapsed times in milliseconds from the previous iteration
		auto now = Clock::now();
		float elapsed_ms =
			(float)(std::chrono::duration_cast<std::chrono::microseconds>(now - t)).count() / 1000;
		t = now;
		if (!registry.is_pause) {
			physics.step(elapsed_ms);
			world.handle_collisions();
			ai.step(elapsed_ms);
			world.step(elapsed_ms);
		}
		world.render_cursor();
		renderer.draw();
	}

	return EXIT_SUCCESS;
}
