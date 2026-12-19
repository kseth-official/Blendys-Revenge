#version 330 core

layout (location = 0) in vec2 vertex_position;
layout (location = 1) in vec2 particle_center;

uniform mat3 M_p;
uniform float particleSize;

void main()
{
	vec2 world_position = particle_center + particleSize * (vertex_position - vec2(0.5));
	vec3 clip_position = M_p * vec3(world_position, 1.0);
	gl_Position = vec4(clip_position.xy, 0.0, 1.0);
}
