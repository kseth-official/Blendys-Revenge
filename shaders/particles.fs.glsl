#version 330 core

uniform vec3 startColor;
uniform vec3 endColor;
uniform float lifetimeProgress;

out vec4 fragColor;

void main()
{
	float progress = clamp(lifetimeProgress, 0.0, 1.0);
	fragColor = mix(vec4(startColor, 1.0), vec4(endColor, 0.0), progress);
}
