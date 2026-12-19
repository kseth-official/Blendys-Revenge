#pragma once

#include <random>
#include <vector>
#include "common.hpp"

class Emitter
{
public:
	static constexpr size_t MAX_PARTICLES_PER_EMITTER = 100;

	Emitter() = default;

	void init(
		const vec2& emitter_position,
		float base_lifetime,
		float centre_offset,
		float outward_velocity_magnitude
	);

	void update(float dt);

	bool is_alive() const;
	bool is_expired() const;
	float get_base_lifetime() const;
	float get_remaining_lifetime() const;
	float get_lifetime_progress() const;
	const std::vector<vec2>& get_positions() const;

private:
	std::vector<vec2> positions;
	std::vector<vec2> velocities;

	float initial_lifetime = 0.f;
	float remaining_lifetime = 0.f;

	std::mt19937 rng;
	std::uniform_real_distribution<float> uniform_dist{ 0.f, 1.f };

	void seed_random_number_generator();
};
