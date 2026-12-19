#include "particle_system.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>

constexpr float THREE_SIXTY_DEGREES = 360.f;

void Emitter::seed_random_number_generator()
{
	static uint64_t emitter_counter = 0;
	const auto now_ticks = static_cast<uint64_t>(
		std::chrono::high_resolution_clock::now().time_since_epoch().count()
	);
	std::random_device rd;
	const uint64_t entropy =
		(static_cast<uint64_t>(rd()) << 32) ^
		static_cast<uint64_t>(rd()) ^
		now_ticks ^
		(++emitter_counter * 0x9E3779B97F4A7C15ULL);

	std::seed_seq seq{
		static_cast<uint32_t>(entropy & 0xFFFFFFFFULL),
		static_cast<uint32_t>((entropy >> 32) & 0xFFFFFFFFULL)
	};
	rng.seed(seq);
}

void Emitter::init(
	const vec2& emitter_position,
	float base_lifetime,
	float centre_offset,
	float outward_velocity_magnitude)
{
	positions.clear();
	velocities.clear();
	initial_lifetime = 0.f;
	remaining_lifetime = 0.f;

	if (!std::isfinite(base_lifetime) || base_lifetime <= 0.f ||
		!std::isfinite(emitter_position.x) || !std::isfinite(emitter_position.y) ||
		!std::isfinite(centre_offset) || !std::isfinite(outward_velocity_magnitude))
	{
		return;
	}

	seed_random_number_generator();

	initial_lifetime = base_lifetime;
	remaining_lifetime = base_lifetime;

	positions.resize(MAX_PARTICLES_PER_EMITTER);
	velocities.resize(MAX_PARTICLES_PER_EMITTER);

	for (size_t i = 0; i < MAX_PARTICLES_PER_EMITTER; ++i)
	{
		const float random_angle_deg = uniform_dist(rng) * THREE_SIXTY_DEGREES;
		const float random_angle_rad = glm::radians(random_angle_deg);
		const float random_position_x = emitter_position.x + (uniform_dist(rng) - 0.5f) * centre_offset;
		const float random_position_y = emitter_position.y + (uniform_dist(rng) - 0.5f) * centre_offset;

		positions[i] = vec2(random_position_x, random_position_y);
		velocities[i] = vec2(
			outward_velocity_magnitude * std::cos(random_angle_rad),
			outward_velocity_magnitude * std::sin(random_angle_rad)
		);
	}
}

void Emitter::update(float dt)
{
	if (!is_alive() || !std::isfinite(dt) || dt <= 0.f)
	{
		return;
	}

	remaining_lifetime -= dt;

	for (size_t i = 0; i < positions.size(); ++i)
	{
		positions[i] += dt * velocities[i];
	}
}

bool Emitter::is_alive() const
{
	return std::isfinite(initial_lifetime) &&
		initial_lifetime > 0.f &&
		std::isfinite(remaining_lifetime) &&
		remaining_lifetime > 0.f &&
		!positions.empty();
}

bool Emitter::is_expired() const
{
	return !is_alive();
}

float Emitter::get_base_lifetime() const
{
	return initial_lifetime;
}

float Emitter::get_remaining_lifetime() const
{
	return remaining_lifetime;
}

float Emitter::get_lifetime_progress() const
{
	if (!std::isfinite(initial_lifetime) || initial_lifetime <= 0.f)
	{
		return 1.f;
	}

	const float progress = (initial_lifetime - remaining_lifetime) / initial_lifetime;
	if (!std::isfinite(progress))
	{
		return 1.f;
	}

	return glm::clamp(progress, 0.f, 1.f);
}

const std::vector<vec2>& Emitter::get_positions() const
{
	return positions;
}
