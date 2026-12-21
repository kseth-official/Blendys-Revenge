#include "components.hpp"
#include "render_system.hpp" // for gl_has_errors

#define STB_IMAGE_IMPLEMENTATION
#include "../ext/stb_image/stb_image.h"

// stlib
#include <iostream>
#include <sstream>
#include <unordered_map>

Debug debugging;
float death_timer_counter_ms = 2000;

// Very, VERY simple OBJ loader from https://github.com/opengl-tutorials/ogl tutorial 7
// (modified to also read vertex color and omit uv and normals)
static bool parse_obj_file(const std::string& obj_path, std::vector<ColoredVertex>& out_vertices, std::vector<uint16_t>& out_vertex_indices, vec2& out_size)
{
	// disable warnings about fscanf and fopen on Windows
#ifdef _MSC_VER
#pragma warning(disable:4996)
#endif

	printf("Loading OBJ file %s...\n", obj_path.c_str());
	// UVs and normals are not used: "vt"/"vn" lines are skipped and face
	// uv/normal indices are read with %*d and discarded.

	FILE* file = fopen(obj_path.c_str(), "r");
	if (file == NULL) {
		printf("Impossible to open the file ! Are you in the right path ? See Tutorial 1 for details\n");
		getchar();
		return false;
	}

	while (1) {
		char lineHeader[128];
		// read the first word of the line
		int res = fscanf(file, "%s", lineHeader);
		if (res == EOF)
			break; // EOF = End Of File. Quit the loop.

		if (strcmp(lineHeader, "v") == 0) {
			ColoredVertex vertex;
			int matches = fscanf(file, "%f %f %f %f %f %f\n", &vertex.position.x, &vertex.position.y, &vertex.position.z,
				&vertex.color.x, &vertex.color.y, &vertex.color.z);
			if (matches == 3)
				vertex.color = { 1,1,1 };
			out_vertices.push_back(vertex);
		}
		else if (strcmp(lineHeader, "f") == 0) {
			unsigned int vertexIndex[3];

			int matches = fscanf(file, "%d %d %d\n", &vertexIndex[0], &vertexIndex[1], &vertexIndex[2]);
			if (matches == 1) // try again
			{
				// Note first vertex index is already consumed by the first fscanf call (match ==1) since it aborts on the first error
				matches = fscanf(file, "//%*d %d//%*d %d//%*d\n", &vertexIndex[1], &vertexIndex[2]);
				if (matches != 2) // try again
				{
					matches = fscanf(file, "%*d/%*d %d/%*d/%*d %d/%*d/%*d\n", &vertexIndex[1], &vertexIndex[2]);
					if (matches != 2)
					{
						printf("File can't be read by our simple parser :-( Try exporting with other options\n");
						fclose(file);
						return false;
					}
				}
			}

			// -1 since .obj starts counting at 1 and OpenGL starts at 0
			out_vertex_indices.push_back((uint16_t)vertexIndex[0] - 1);
			out_vertex_indices.push_back((uint16_t)vertexIndex[1] - 1);
			out_vertex_indices.push_back((uint16_t)vertexIndex[2] - 1);
		}
		else {
			// Probably a comment, eat up the rest of the line
			char stupidBuffer[1000];
			fgets(stupidBuffer, 1000, file);
		}
	}
	fclose(file);

	// Compute bounds of the mesh
	vec3 max_position = { -99999,-99999,-99999 };
	vec3 min_position = { 99999,99999,99999 };
	for (ColoredVertex& pos : out_vertices)
	{
		max_position = glm::max(max_position, pos.position);
		min_position = glm::min(min_position, pos.position);
	}
	if(abs(max_position.z - min_position.z)<0.001)
		max_position.z = min_position.z+1; // don't scale z direction when everythin is on one plane

	vec3 size3d = max_position - min_position;
	out_size = size3d;

	// Normalize mesh to range -0.5 ... 0.5
	for (ColoredVertex& pos : out_vertices)
		pos.position = ((pos.position - min_position) / size3d) - vec3(0.5f, 0.5f, 0.5f);

	return true;
}

namespace {
struct ParsedObjFile
{
	std::vector<ColoredVertex> vertices;
	std::vector<uint16_t> vertex_indices;
	vec2 size;
};
}

// The physics and render systems request several of the same files, so each
// file is parsed once and later requests are served from memory.
bool Mesh::loadFromOBJFile(std::string obj_path, std::vector<ColoredVertex>& out_vertices, std::vector<uint16_t>& out_vertex_indices, vec2& out_size)
{
	static std::unordered_map<std::string, ParsedObjFile> parsed_files;
	auto parsed = parsed_files.find(obj_path);
	if (parsed == parsed_files.end()) {
		ParsedObjFile file;
		if (!parse_obj_file(obj_path, file.vertices, file.vertex_indices, file.size)) {
			return false;
		}
		parsed = parsed_files.emplace(obj_path, std::move(file)).first;
	}

	out_vertices.insert(out_vertices.end(), parsed->second.vertices.begin(), parsed->second.vertices.end());
	out_vertex_indices.insert(out_vertex_indices.end(), parsed->second.vertex_indices.begin(), parsed->second.vertex_indices.end());
	out_size = parsed->second.size;
	return true;
}

