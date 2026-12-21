// internal
#include "render_system.hpp"

#include <algorithm>
#include <array>
#include <fstream>

#include "../ext/stb_image/stb_image.h"

// This creates circular header inclusion, that is quite bad.
#include "tiny_ecs_registry.hpp"

// stlib
#include <iostream>
#include <sstream>

#include "ai_system.hpp"
#include "ai_system.hpp"
#include "ai_system.hpp"
#include "ai_system.hpp"

// World initialization
bool RenderSystem::init(GLFWwindow* window_arg)
{
	this->window = window_arg;

	glfwMakeContextCurrent(window);
	glfwSwapInterval(1); // vsync

	// Load OpenGL function pointers
	const int is_fine = gl3w_init();
	assert(is_fine == 0);

	// Create a frame buffer
	frame_buffer = 0;
	glGenFramebuffers(1, &frame_buffer);
	glBindFramebuffer(GL_FRAMEBUFFER, frame_buffer);
	gl_has_errors();

	// For some high DPI displays (ex. Retina Display on Macbooks)
	// https://stackoverflow.com/questions/36672935/why-retina-screen-coordinate-value-is-twice-the-value-of-pixel-value
	int frame_buffer_width_px, frame_buffer_height_px;
	glfwGetFramebufferSize(window, &frame_buffer_width_px, &frame_buffer_height_px);  // Note, this will be 2x the resolution given to glfwCreateWindow on retina displays
	if (frame_buffer_width_px != window_width_px)
	{
		printf("WARNING: retina display! https://stackoverflow.com/questions/36672935/why-retina-screen-coordinate-value-is-twice-the-value-of-pixel-value\n");
		printf("glfwGetFramebufferSize = %d,%d\n", frame_buffer_width_px, frame_buffer_height_px);
		printf("window width_height = %d,%d\n", window_width_px, window_height_px);
	}

	// Hint: Ask your TA for how to setup pretty OpenGL error callbacks. 
	// This can not be done in mac os, so do not enable
	// it unless you are on Linux or Windows. You will need to change the window creation
	// code to use OpenGL 4.3 (not suported on mac) and add additional .h and .cpp
	// glDebugMessageCallback((GLDEBUGPROC)errorCallback, nullptr);

	

	// We are not really using VAO's but without at least one bound we will crash in
	// some systems.
	glGenVertexArrays(1, &dummy_vao);
	glBindVertexArray(dummy_vao);
	gl_has_errors();

	initScreenTexture();
    initializeGlTextures();
	initializeGlEffects();
	initializeGlGeometryBuffers();
	initializeParticleSystem();
	initializeFonts();

	return true;
}

static vec3 compute_average_opaque_color(const stbi_uc* data, int width, int height)
{
	if (!data || width <= 0 || height <= 0)
	{
		return vec3(1.f);
	}

	const int step_x = std::max(1, width / 128);
	const int step_y = std::max(1, height / 128);

	double r_sum = 0.0;
	double g_sum = 0.0;
	double b_sum = 0.0;
	size_t opaque_count = 0;

	for (int y = 0; y < height; y += step_y)
	{
		for (int x = 0; x < width; x += step_x)
		{
			const size_t idx = (static_cast<size_t>(y) * static_cast<size_t>(width) + static_cast<size_t>(x)) * 4;
			if (data[idx + 3] > 128)
			{
				r_sum += data[idx + 0];
				g_sum += data[idx + 1];
				b_sum += data[idx + 2];
				++opaque_count;
			}
		}
	}

	if (opaque_count == 0)
	{
		return vec3(1.f);
	}

	const double denom = static_cast<double>(opaque_count) * 255.0;
	return vec3(
		static_cast<float>(r_sum / denom),
		static_cast<float>(g_sum / denom),
		static_cast<float>(b_sum / denom)
	);
}

// Decoded pixels waiting for upload are capped so that decoding ahead of the
// GL thread cannot hold every texture (~0.5 GB of RGBA) in memory at once.
static constexpr size_t MAX_DECODED_TEXTURE_BYTES = 256u * 1024u * 1024u;
static constexpr unsigned MAX_TEXTURE_DECODE_THREADS = 8;

void RenderSystem::start_texture_decoding()
{
	if (!texture_decode_threads.empty() || !decoded_textures.empty()) {
		return;
	}
	decoded_textures.assign(texture_paths.size(), DecodedTexture());
	next_texture_to_decode = 0;
	decoded_texture_bytes = 0;
	texture_decode_cancelled = false;

	const unsigned hardware_threads = std::thread::hardware_concurrency();
	const unsigned worker_count = std::max(1u, std::min(MAX_TEXTURE_DECODE_THREADS, hardware_threads > 1 ? hardware_threads - 1 : 1u));
	for (unsigned i = 0; i < worker_count; i++) {
		texture_decode_threads.emplace_back(&RenderSystem::decode_textures_worker, this);
	}
}

// Textures are claimed in index order, so the texture the GL thread is waiting
// for has always been claimed and the byte cap cannot deadlock the upload.
void RenderSystem::decode_textures_worker()
{
	for (;;) {
		size_t index;
		{
			std::unique_lock<std::mutex> lock(texture_decode_mutex);
			texture_decode_cv.wait(lock, [this] {
				return texture_decode_cancelled || next_texture_to_decode >= texture_paths.size() || decoded_texture_bytes < MAX_DECODED_TEXTURE_BYTES;
			});
			if (texture_decode_cancelled || next_texture_to_decode >= texture_paths.size()) {
				return;
			}
			index = next_texture_to_decode++;
		}

		DecodedTexture decoded;
		decoded.pixels = stbi_load(texture_paths[index].c_str(), &decoded.size.x, &decoded.size.y, NULL, 4);
		decoded.average_color = compute_average_opaque_color(decoded.pixels, decoded.size.x, decoded.size.y);
		decoded.ready = true;
		{
			std::lock_guard<std::mutex> lock(texture_decode_mutex);
			if (decoded.pixels != NULL) {
				decoded_texture_bytes += static_cast<size_t>(decoded.size.x) * decoded.size.y * 4;
			}
			decoded_textures[index] = decoded;
		}
		texture_decode_cv.notify_all();
	}
}

void RenderSystem::stop_texture_decoding()
{
	{
		std::lock_guard<std::mutex> lock(texture_decode_mutex);
		texture_decode_cancelled = true;
	}
	texture_decode_cv.notify_all();
	for (std::thread& thread : texture_decode_threads) {
		thread.join();
	}
	texture_decode_threads.clear();
	for (DecodedTexture& decoded : decoded_textures) {
		stbi_image_free(decoded.pixels);
	}
	decoded_textures.clear();
	decoded_textures.shrink_to_fit();
	decoded_texture_bytes = 0;
}

void RenderSystem::initializeGlTextures()
{
	start_texture_decoding();
    glGenTextures((GLsizei)texture_gl_handles.size(), texture_gl_handles.data());

    for(uint i = 0; i < texture_paths.size(); i++)
    {
		DecodedTexture decoded;
		{
			std::unique_lock<std::mutex> lock(texture_decode_mutex);
			texture_decode_cv.wait(lock, [this, i] { return decoded_textures[i].ready; });
			decoded = decoded_textures[i];
		}

		if (decoded.pixels == NULL)
		{
			const std::string message = "Could not load the file " + texture_paths[i] + ".";
			fprintf(stderr, "%s", message.c_str());
			assert(false);
		}
		texture_dimensions[i] = decoded.size;
		texture_average_colors[i] = decoded.average_color;
		glBindTexture(GL_TEXTURE_2D, texture_gl_handles[i]);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, decoded.size.x, decoded.size.y, 0, GL_RGBA, GL_UNSIGNED_BYTE, decoded.pixels);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		gl_has_errors();
		stbi_image_free(decoded.pixels);

		{
			std::lock_guard<std::mutex> lock(texture_decode_mutex);
			if (decoded.pixels != NULL) {
				decoded_texture_bytes -= static_cast<size_t>(decoded.size.x) * decoded.size.y * 4;
			}
			decoded_textures[i].pixels = nullptr;
		}
		texture_decode_cv.notify_all();
    }

	stop_texture_decoding();
	gl_has_errors();
}

void RenderSystem::initializeGlEffects()
{
	for(uint i = 0; i < effect_paths.size(); i++)
	{
		const std::string vertex_shader_name = effect_paths[i] + ".vs.glsl";
		const std::string fragment_shader_name = effect_paths[i] + ".fs.glsl";

		bool is_valid = loadEffectFromFile(vertex_shader_name, fragment_shader_name, effects[i]);
		assert(is_valid && (GLuint)effects[i] != 0);
	}
}

// One could merge the following two functions as a template function...
template <class T>
void RenderSystem::bindVBOandIBO(GEOMETRY_BUFFER_ID gid, const std::vector<T>& vertices, const std::vector<uint16_t>& indices)
{
	glBindBuffer(GL_ARRAY_BUFFER, vertex_buffers[(uint)gid]);
	glBufferData(GL_ARRAY_BUFFER,
		sizeof(vertices[0]) * vertices.size(), vertices.data(), GL_STATIC_DRAW);
	gl_has_errors();

	glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, index_buffers[(uint)gid]);
	glBufferData(GL_ELEMENT_ARRAY_BUFFER,
		sizeof(indices[0]) * indices.size(), indices.data(), GL_STATIC_DRAW);
	gl_has_errors();
}

void RenderSystem::initializeGlMeshes()
{
	for (uint i = 0; i < mesh_paths.size(); i++)
	{
		// Initialize meshes
		GEOMETRY_BUFFER_ID geom_index = mesh_paths[i].first;
		std::string name = mesh_paths[i].second;
		Mesh::loadFromOBJFile(name, 
			meshes[(int)geom_index].vertices,
			meshes[(int)geom_index].vertex_indices,
			meshes[(int)geom_index].original_size);
	
		bindVBOandIBO(geom_index,
			meshes[(int)geom_index].vertices, 
			meshes[(int)geom_index].vertex_indices);
	}
}

void RenderSystem::initializeGlGeometryBuffers()
{
	// Vertex Buffer creation.
	glGenBuffers((GLsizei)vertex_buffers.size(), vertex_buffers.data());
	// Index Buffer creation.
	glGenBuffers((GLsizei)index_buffers.size(), index_buffers.data());

	// Index and Vertex buffer data initialization.
	initializeGlMeshes();

	//////////////////////////
	// Initialize sprite
	// The position corresponds to the center of the texture.
	std::vector<TexturedVertex> textured_vertices(4);
	textured_vertices[0].position = { -1.f/2, +1.f/2, 0.f };
	textured_vertices[1].position = { +1.f/2, +1.f/2, 0.f };
	textured_vertices[2].position = { +1.f/2, -1.f/2, 0.f };
	textured_vertices[3].position = { -1.f/2, -1.f/2, 0.f };
	textured_vertices[0].texcoord = { 0.f, 1.f };
	textured_vertices[1].texcoord = { 1.f, 1.f };
	textured_vertices[2].texcoord = { 1.f, 0.f };
	textured_vertices[3].texcoord = { 0.f, 0.f };

	// Counterclockwise as it's the default opengl front winding direction.
	const std::vector<uint16_t> textured_indices = { 0, 3, 1, 1, 3, 2 };
	bindVBOandIBO(GEOMETRY_BUFFER_ID::SPRITE, textured_vertices, textured_indices);

	////////////////////////
	// Initialize egg
	std::vector<ColoredVertex> egg_vertices;
	std::vector<uint16_t> egg_indices;
	constexpr float z = -0.1f;
	constexpr int NUM_TRIANGLES = 62;

	for (int i = 0; i < NUM_TRIANGLES; i++) {
		const float t = float(i) * M_PI * 2.f / float(NUM_TRIANGLES - 1);
		egg_vertices.push_back({});
		egg_vertices.back().position = { 0.5 * cos(t), 0.5 * sin(t), z };
		egg_vertices.back().color = { 0.8, 0.8, 0.8 };
	}
	egg_vertices.push_back({});
	egg_vertices.back().position = { 0, 0, 0 };
	egg_vertices.back().color = { 1, 1, 1 };
	for (int i = 0; i < NUM_TRIANGLES; i++) {
		egg_indices.push_back((uint16_t)i);
		egg_indices.push_back((uint16_t)((i + 1) % NUM_TRIANGLES));
		egg_indices.push_back((uint16_t)NUM_TRIANGLES);
	}
	int geom_index = (int)GEOMETRY_BUFFER_ID::EGG;
	meshes[geom_index].vertices = egg_vertices;
	meshes[geom_index].vertex_indices = egg_indices;
	bindVBOandIBO(GEOMETRY_BUFFER_ID::EGG, meshes[geom_index].vertices, meshes[geom_index].vertex_indices);

	//////////////////////////////////
	// Initialize debug line
	std::vector<ColoredVertex> line_vertices;
	std::vector<uint16_t> line_indices;

	constexpr float depth = 0.5f;
	constexpr vec3 red = { 0.8,0.1,0.1 };

	// Corner points
	line_vertices = {
		{{-0.5,-0.5, depth}, red},
		{{-0.5, 0.5, depth}, red},
		{{ 0.5, 0.5, depth}, red},
		{{ 0.5,-0.5, depth}, red},
	};

	// 0 = bottom left
	// 1 = top left
	// 2 = top right
	// 3 = bottom right

	// Two triangles
	line_indices = {0, 1, 3, 1, 2, 3};
	
	geom_index = (int)GEOMETRY_BUFFER_ID::DEBUG_LINE;
	meshes[geom_index].vertices = line_vertices;
	meshes[geom_index].vertex_indices = line_indices;
	bindVBOandIBO(GEOMETRY_BUFFER_ID::DEBUG_LINE, line_vertices, line_indices);

	///////////////////////////////////////////////////////
	// Initialize screen triangle (yes, triangle, not quad; its more efficient).
	std::vector<vec3> screen_vertices(3);
	screen_vertices[0] = { -1, -6, 0.f };
	screen_vertices[1] = { 6, -1, 0.f };
	screen_vertices[2] = { -1, 6, 0.f };

	// Counterclockwise as it's the default opengl front winding direction.
	const std::vector<uint16_t> screen_indices = { 0, 1, 2 };
	bindVBOandIBO(GEOMETRY_BUFFER_ID::SCREEN_TRIANGLE, screen_vertices, screen_indices);
}

void RenderSystem::initializeParticleSystem()
{
	const std::array<vec2, 4> quad_vertices = {
		vec2{ 0.0f, 0.0f }, // Bottom Left
		vec2{ 1.0f, 0.0f }, // Bottom Right
		vec2{ 0.0f, 1.0f }, // Top Left
		vec2{ 1.0f, 1.0f }  // Top Right
	};

	glGenVertexArrays(1, &particle_vao);
	glBindVertexArray(particle_vao);

	glGenBuffers(1, &particle_quad_vbo);
	glBindBuffer(GL_ARRAY_BUFFER, particle_quad_vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad_vertices), quad_vertices.data(), GL_STATIC_DRAW);
	glEnableVertexAttribArray(0);
	glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(vec2), (void*)0);
	glVertexAttribDivisor(0, 0);

	glGenBuffers(1, &particle_instance_vbo);
	glBindBuffer(GL_ARRAY_BUFFER, particle_instance_vbo);
	glBufferData(
		GL_ARRAY_BUFFER,
		Emitter::MAX_PARTICLES_PER_EMITTER * sizeof(vec2),
		nullptr,
		GL_DYNAMIC_DRAW
	);
	glEnableVertexAttribArray(1);
	glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(vec2), (void*)0);
	glVertexAttribDivisor(1, 1);

	glBindBuffer(GL_ARRAY_BUFFER, 0);
	glBindVertexArray(dummy_vao);
	gl_has_errors();
}

RenderSystem::~RenderSystem()
{
	stop_texture_decoding();

	// Don't need to free gl resources since they last for as long as the program,
	// but it's polite to clean after yourself.
	glDeleteBuffers((GLsizei)vertex_buffers.size(), vertex_buffers.data());
	glDeleteBuffers((GLsizei)index_buffers.size(), index_buffers.data());
	if (particle_quad_vbo != 0)
		glDeleteBuffers(1, &particle_quad_vbo);
	if (particle_instance_vbo != 0)
		glDeleteBuffers(1, &particle_instance_vbo);
	if (particle_vao != 0)
		glDeleteVertexArrays(1, &particle_vao);
	glDeleteTextures((GLsizei)texture_gl_handles.size(), texture_gl_handles.data());
	glDeleteTextures(1, &off_screen_render_buffer_color);
	glDeleteRenderbuffers(1, &off_screen_render_buffer_depth);
	gl_has_errors();

	for(uint i = 0; i < effect_count; i++) {
		glDeleteProgram(effects[i]);
	}
	// delete allocated resources
	glDeleteFramebuffers(1, &frame_buffer);
	gl_has_errors();

	// remove all entities created by the render system
	while (registry.renderRequests.entities.size() > 0)
	    registry.remove_all_components_of(registry.renderRequests.entities.back());
	while (registry.particleEmitters.entities.size() > 0)
		registry.remove_all_components_of(registry.particleEmitters.entities.back());
}

void RenderSystem::debug_fps(const mat3& /*projection*/)
{
	if (debugging.show_game_fps)
	{
		for (Entity entity : registry.fpsCounters.entities)
		{
			auto& fps_component = registry.fpsCounters.get(entity);
			std::string display_text = std::to_string(fps_component.current_fps);

			auto& color_component = registry.colors.get(entity);

			auto& motion = registry.motions.get(entity);

			renderText(display_text, motion.position.x, motion.position.y, fps_component.scale, color_component, glm::mat4(1.f));
		}

	}
}

void RenderSystem::display_score()
{
	for (Entity entity : registry.scoreCounters.entities)
	{
		auto& score_component = registry.scoreCounters.get(entity);
		std::string display_text = "Score: " + std::to_string(score_component.current_score);

		auto& color_component = registry.colors.get(entity);

		auto& motion = registry.motions.get(entity);
		if (score_component.show) {
			renderText(display_text, motion.position.x, motion.position.y, score_component.scale, color_component, glm::mat4(1.f));
		}
	}
}

void RenderSystem::display_text()
{
	for (Entity entity : registry.cutScenes.entities)
	{
		auto& cutscene = registry.cutScenes.get(entity);
		for (int i = 0; i < 4; i++) {
			if (cutscene.text_position[i].x != 0) {
				std::string cutscene_text(cutscene.text[i]);
				// std::cout << cutscene_text << std::endl;
				renderText(cutscene_text, cutscene.text_position[i].x, cutscene.text_position[i].y, cutscene.text_scale[i], cutscene.text_color[i], glm::mat4(1.f));
			}
		}
		// 		renderText("Press 'C' to  skip", 1520, window_height_px - 50, 0.8, vec3(0.4f, 0.f, 0.3f), glm::mat4(1.f));
	}

}

// Initialize the screen texture from a standard sprite
bool RenderSystem::initScreenTexture()
{
	registry.screenStates.emplace(screen_state_entity);

	int framebuffer_width, framebuffer_height;
	glfwGetFramebufferSize(const_cast<GLFWwindow*>(window), &framebuffer_width, &framebuffer_height);  // Note, this will be 2x the resolution given to glfwCreateWindow on retina displays

	glGenTextures(1, &off_screen_render_buffer_color);
	glBindTexture(GL_TEXTURE_2D, off_screen_render_buffer_color);
	glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, framebuffer_width, framebuffer_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, 0);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	gl_has_errors();

	glGenRenderbuffers(1, &off_screen_render_buffer_depth);
	glBindRenderbuffer(GL_RENDERBUFFER, off_screen_render_buffer_depth);
	glFramebufferTexture(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, off_screen_render_buffer_color, 0);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT, framebuffer_width, framebuffer_height);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, off_screen_render_buffer_depth);
	gl_has_errors();

	assert(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);

	return true;
}

bool gl_compile_shader(GLuint shader)
{
	glCompileShader(shader);
	gl_has_errors();
	GLint success = 0;
	glGetShaderiv(shader, GL_COMPILE_STATUS, &success);
	if (success == GL_FALSE)
	{
		GLint log_len;
		glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &log_len);
		std::vector<char> log(log_len);
		glGetShaderInfoLog(shader, log_len, &log_len, log.data());
		glDeleteShader(shader);

		gl_has_errors();

		fprintf(stderr, "GLSL: %s", log.data());
		return false;
	}

	return true;
}

bool loadEffectFromFile(
	const std::string& vs_path, const std::string& fs_path, GLuint& out_program)
{
	// Opening files
	std::ifstream vs_is(vs_path);
	std::ifstream fs_is(fs_path);
	if (!vs_is.good() || !fs_is.good())
	{
		fprintf(stderr, "Failed to load shader files %s, %s", vs_path.c_str(), fs_path.c_str());
		assert(false);
		return false;
	}

	// Reading sources
	std::stringstream vs_ss, fs_ss;
	vs_ss << vs_is.rdbuf();
	fs_ss << fs_is.rdbuf();
	std::string vs_str = vs_ss.str();
	std::string fs_str = fs_ss.str();
	const char* vs_src = vs_str.c_str();
	const char* fs_src = fs_str.c_str();
	GLsizei vs_len = (GLsizei)vs_str.size();
	GLsizei fs_len = (GLsizei)fs_str.size();

	GLuint vertex = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(vertex, 1, &vs_src, &vs_len);
	GLuint fragment = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(fragment, 1, &fs_src, &fs_len);
	gl_has_errors();

	// Compiling
	if (!gl_compile_shader(vertex))
	{
		fprintf(stderr, "Vertex compilation failed");
		assert(false);
		return false;
	}
	if (!gl_compile_shader(fragment))
	{
		fprintf(stderr, "Vertex compilation failed");
		assert(false);
		return false;
	}

	// Linking
	out_program = glCreateProgram();
	glAttachShader(out_program, vertex);
	glAttachShader(out_program, fragment);
	glLinkProgram(out_program);
	gl_has_errors();

	{
		GLint is_linked = GL_FALSE;
		glGetProgramiv(out_program, GL_LINK_STATUS, &is_linked);
		if (is_linked == GL_FALSE)
		{
			GLint log_len;
			glGetProgramiv(out_program, GL_INFO_LOG_LENGTH, &log_len);
			std::vector<char> log(log_len);
			glGetProgramInfoLog(out_program, log_len, &log_len, log.data());
			gl_has_errors();

			fprintf(stderr, "Link error: %s", log.data());
			assert(false);
			return false;
		}
	}

	// No need to carry this around. Keeping these objects is only useful if we recycle
	// the same shaders over and over, which we don't, so no need and this is simpler.
	glDetachShader(out_program, vertex);
	glDetachShader(out_program, fragment);
	glDeleteShader(vertex);
	glDeleteShader(fragment);
	gl_has_errors();

	return true;
}

