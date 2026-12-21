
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

using Clock = std::chrono::high_resolution_clock;

// Audio is muted by launching with --mute or with BLENDY_MUTE set to anything
// other than "0" (handy for IDE launch configurations).
static bool should_mute_audio(int argc, char* argv[])
{
	for (int i = 1; i < argc; i++) {
		if (std::strcmp(argv[i], "--mute") == 0) {
			return true;
		}
	}
	const char* mute_env = SDL_getenv("BLENDY_MUTE");
	return mute_env != nullptr && mute_env[0] != '\0' && std::strcmp(mute_env, "0") != 0;
}

// Entry point
int main(int argc, char* argv[])
{
	// Global systems
	WorldSystem world;
	RenderSystem renderer;
	PhysicsSystem physics;
	AISystem ai;

	// Initializing window
	GLFWwindow* window = world.create_window(should_mute_audio(argc, argv));
	if (!window) {
		// Time to read the error message
		printf("Press any key to exit");
		getchar();
		return EXIT_FAILURE;
	}

	// initialize the main systems
	renderer.init(window);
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
