// internal
#include "physics_system.hpp"
#include "world_init.hpp"
#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <vector>

//vec2 normalize(const vec2&);
float duration = 0;
std::unordered_map<Direction, Mesh> PhysicsSystem::loaded_blendy_meshes;
std::unordered_map<Direction, Mesh> PhysicsSystem::loaded_minion_meshes;
std::unordered_map<Direction, Mesh> PhysicsSystem::loaded_boss_meshes;

bool checkMeshCollisionSAT(Mesh*, const Motion&, Mesh*, const Motion&, const Box);
std::vector<vec2> getRectangleEdge(const Motion&, std::vector<vec2>&);
Box calculate_overlap_area(const vec2&, const vec2&, const vec2&, const vec2&);
bool isPointInBox(const vec2&, const Box&);
Mesh* getMeshForEntity(const Entity& entity);

namespace {

// Broad-phase grid covering the window plus a margin for entities spawning
// off-screen; anything further out is clamped into the border cells.
constexpr float COLLISION_CELL_SIZE = 160.f;
constexpr float COLLISION_GRID_MARGIN = 400.f;

enum CollisionLayer : uint8_t {
	LAYER_PLAYER = 1 << 0,
	LAYER_MINION = 1 << 1,
	LAYER_BOSS = 1 << 2,
	LAYER_BULLET = 1 << 3,
	LAYER_ENEMY_BULLET = 1 << 4,
	LAYER_POWERUP = 1 << 5,
};

uint8_t get_collision_layers(const Entity& entity)
{
	uint8_t layers = 0;
	if (registry.players.has(entity)) layers |= LAYER_PLAYER;
	if (registry.minions.has(entity)) layers |= LAYER_MINION;
	if (registry.boss.has(entity)) layers |= LAYER_BOSS;
	if (registry.bullets.has(entity)) layers |= LAYER_BULLET;
	if (registry.enemyBullets.has(entity)) layers |= LAYER_ENEMY_BULLET;
	if (registry.powerUps.has(entity)) layers |= LAYER_POWERUP;
	return layers;
}

// Must accept every pair for which collides() can report a hit or apply
// minion separation.
bool layers_can_interact(uint8_t first, uint8_t second)
{
	auto is_pair = [first, second](uint8_t a, uint8_t b) {
		return ((first & a) && (second & b)) || ((first & b) && (second & a));
	};
	return is_pair(LAYER_MINION, LAYER_MINION)
		|| is_pair(LAYER_MINION, LAYER_BULLET)
		|| is_pair(LAYER_PLAYER, LAYER_ENEMY_BULLET)
		|| is_pair(LAYER_PLAYER, LAYER_MINION)
		|| is_pair(LAYER_PLAYER, LAYER_POWERUP)
		|| is_pair(LAYER_BOSS, LAYER_POWERUP);
}

// A mesh triangle reduced to the corners inside the overlap box, with the
// edge normals used as separating axes.
struct ClippedTriangle
{
	std::array<vec2, 3> points;
	std::array<vec2, 3> axes;
	vec2 min_corner;
	vec2 max_corner;
	int point_count = 0;
	int axis_count = 0;
};

// For two full triangles SAT is exact, so disjoint bounds already prove there
// is no overlap. Clipped points/segments keep their full SAT behaviour.
bool bounds_rule_out_overlap(const ClippedTriangle& first, const ClippedTriangle& second)
{
	if (first.axis_count < 3 || second.axis_count < 3) {
		return false;
	}
	return first.max_corner.x < second.min_corner.x || second.max_corner.x < first.min_corner.x
		|| first.max_corner.y < second.min_corner.y || second.max_corner.y < first.min_corner.y;
}

std::vector<vec2> sat_world_vertices;
std::vector<ClippedTriangle> sat_triangles_one;
std::vector<ClippedTriangle> sat_triangles_two;

void clip_mesh_to_box(const Mesh& mesh, const Motion& motion, const Box& overlap_box, std::vector<ClippedTriangle>& clipped_triangles)
{
	Transform transform;
	transform.translate(motion.position);
	transform.rotate(motion.angle);
	transform.scale(motion.scale);

	sat_world_vertices.resize(mesh.vertices.size());
	for (size_t i = 0; i < mesh.vertices.size(); i++) {
		const vec3 world_position = transform.mat * vec3(mesh.vertices[i].position.x, mesh.vertices[i].position.y, 1.0f);
		sat_world_vertices[i] = vec2(world_position.x, world_position.y);
	}

	clipped_triangles.clear();
	const std::vector<uint16_t>& indices = mesh.vertex_indices;
	for (size_t i = 0; i + 2 < indices.size(); i += 3) {
		ClippedTriangle triangle;
		for (size_t corner = 0; corner < 3; corner++) {
			const vec2& point = sat_world_vertices[indices[i + corner]];
			if (isPointInBox(point, overlap_box)) {
				triangle.points[triangle.point_count++] = point;
			}
		}
		if (triangle.point_count == 0) {
			continue;
		}
		triangle.min_corner = triangle.points[0];
		triangle.max_corner = triangle.points[0];
		for (int corner = 1; corner < triangle.point_count; corner++) {
			triangle.min_corner = min(triangle.min_corner, triangle.points[corner]);
			triangle.max_corner = max(triangle.max_corner, triangle.points[corner]);
		}

		for (int edge_start = 0; edge_start < triangle.point_count; edge_start++) {
			const vec2 edge = triangle.points[(edge_start + 1) % triangle.point_count] - triangle.points[edge_start];
			// A zero-length edge has no normal and can never separate the shapes.
			if (edge.x == 0.f && edge.y == 0.f) {
				continue;
			}
			const vec2 axis = normalize(vec2(-edge.y, edge.x));
			bool is_parallel = false;
			for (int k = 0; k < triangle.axis_count; k++) {
				const float cross_product = axis.x * triangle.axes[k].y - axis.y * triangle.axes[k].x;
				if (std::abs(cross_product) < 0.0000001f) {
					is_parallel = true;
					break;
				}
			}
			if (!is_parallel) {
				triangle.axes[triangle.axis_count++] = axis;
			}
		}
		clipped_triangles.push_back(triangle);
	}
}

//projection reference https://dyn4j.org/2010/01/sat/
void project_onto_axis(const ClippedTriangle& triangle, const vec2& axis, float& min_projection, float& max_projection)
{
	min_projection = dot(triangle.points[0], axis);
	max_projection = min_projection;
	for (int i = 1; i < triangle.point_count; i++) {
		const float projection = dot(triangle.points[i], axis);
		min_projection = std::min(min_projection, projection);
		max_projection = std::max(max_projection, projection);
	}
}

bool overlap_on_axes(const ClippedTriangle& first, const ClippedTriangle& second, const ClippedTriangle& axis_source)
{
	for (int i = 0; i < axis_source.axis_count; i++) {
		float first_min, first_max, second_min, second_max;
		project_onto_axis(first, axis_source.axes[i], first_min, first_max);
		project_onto_axis(second, axis_source.axes[i], second_min, second_max);
		if (first_max < second_min || second_max < first_min) {
			return false;
		}
	}
	return true;
}

}

// Returns the local bounding coordinates scaled by the current size of the entity
vec2 get_bounding_box(const Motion& motion)
{
	// abs is to avoid negative scale due to the facing direction.
	return { abs(motion.scale.x), abs(motion.scale.y) };
}

// This is a SUPER APPROXIMATE check that puts a circle around the bounding boxes and sees
// if the center point of either object is inside the other's bounding-box-circle. You can
// surely implement a more accurate detection

//bool collides(const Motion& motion1, const Motion& motion2)
//{
//	vec2 dp = motion1.position - motion2.position;
//	float dist_squared = dot(dp, dp);
//	const vec2 other_bonding_box = get_bounding_box(motion1) / 2.f;
//	const float other_r_squared = dot(other_bonding_box, other_bonding_box);
//	const vec2 my_bonding_box = get_bounding_box(motion2) / 2.f;
//	const float my_r_squared = dot(my_bonding_box, my_bonding_box);
//	const float r_squared = max(other_r_squared, my_r_squared);
//	if (dist_squared < r_squared)
//		return true;
//	return false;
//}

//void applyBoidsRuleSeparation(Entity entity, Motion& motion) {
//	float desiredSeparation = motion.scale.y; 
//	vec2 steer = { 0.0f, 0.0f };
//	int count = 0;
//
//	for (uint j = 0; j < registry.motions.size(); j++) {
//		Motion& other_motion = registry.motions.components[j];
//		Entity other_entity = registry.motions.entities[j];
//
//		// Don't compare to itself and ensure it's a minion
//		if (entity == other_entity || !registry.minions.has(other_entity)) continue;
//
//		float d = sqrt(dot(motion.position - other_motion.position, motion.position - other_motion.position));
//		// If the distance is greater than 0 and less than an arbitrary amount (0 indicates the same position)
//		if ((d > 0) && (d < desiredSeparation)) {
//			// Calculate vector pointing away from neighbor
//			vec2 diff = motion.position - other_motion.position;
//			diff = normalize(diff);
//			diff = diff / d; // Weight by distance
//			steer = steer + diff;
//			count++; // Keep track of how many
//		}
//	}
//
//	// Average -- divide by how many
//	if (count > 0) {
//		steer = steer / float(count);
//		// Implement Reynolds: Steering = Desired - Velocity
//		steer = normalize(steer) * registry.minions.get(entity).speed - motion.velocity;
//		// Adjust the velocity
//		motion.velocity = motion.velocity + steer;
//	}
//}

bool collides(const Entity& entity1, const Entity& entity2, Motion& motion1, Motion& motion2)
{
	if (!(registry.mesh_collision.has(entity1) && registry.mesh_collision.has(entity2))) {
		return false;
	}

	//!!!!!!!note from Andrew:minion/minion sperate is added here because I want to use your function
	//plase don't touch the code in the next if statement
	if (registry.minions.has(entity1) && registry.minions.has(entity2)) {
		if (registry.boss.has(entity1) || registry.boss.has(entity2)) {
			return true;
		}
		vec2 center_dis = motion1.position - motion2.position;
		// Calculate the distance between the two entities
		float distance = sqrt(dot(center_dis, center_dis));
		// Calculate the sum of the radii
		float sum_radii = (motion1.scale.y / 2) + (motion2.scale.y / 2);

		// Check if the distance between the centers is less than the sum of the radii (collision)
		if (distance < sum_radii) {
			// Calculate how much they are overlapping
			float overlap = sum_radii - distance;


			if (distance != 0) {
				vec2 direction = { center_dis.x / distance, center_dis.y / distance };

				// Determine the separation speed. This could be a fixed value or based on the overlap
				float separationSpeed = overlap / 6;

				// Adjust the velocities to separate the minions
				// Entity1 moves away in the direction, Entity2 in the opposite
				motion1.velocity.x += direction.x * separationSpeed;
				motion1.velocity.y += direction.y * separationSpeed;
				motion2.velocity.x -= direction.x * separationSpeed;
				motion2.velocity.y -= direction.y * separationSpeed;
			}

		}
	}

	if (
		(registry.minions.has(entity1) && registry.bullets.has(entity2))
		|| (registry.minions.has(entity2) && registry.bullets.has(entity1))
		|| (registry.players.has(entity1) && registry.enemyBullets.has(entity2))
		|| (registry.players.has(entity2) && registry.enemyBullets.has(entity1))
		|| (registry.players.has(entity2) && registry.minions.has(entity1))
		|| (registry.players.has(entity1) && registry.minions.has(entity2))
		|| (registry.players.has(entity1) && registry.powerUps.has(entity2))
		|| (registry.players.has(entity2) && registry.powerUps.has(entity1))
		|| (registry.boss.has(entity1) && registry.powerUps.has(entity2))
		|| (registry.boss.has(entity2) && registry.powerUps.has(entity1))
		)
	{
		// pass
	}
	else {
		return false;
	}

	const vec2 halfBB_one = get_bounding_box(motion1) / 2.f;
	const vec2 halfBB_two = get_bounding_box(motion2) / 2.f;
	vec2 center_dis = motion1.position - motion2.position;

	// check bounding box overlap first 
	if (abs(center_dis.x) < (halfBB_two.x + halfBB_one.x)
		&& abs(center_dis.y) < (halfBB_two.y + halfBB_one.y)) {

		if (registry.boss.has(entity1) || registry.boss.has(entity2)) {
			return true;
		}
		//return true;

		//if (it_one != registry.motions.components.end() && it_two != registry.motions.components.end()) {
		Box overlapBox = calculate_overlap_area(motion1.position, halfBB_one, motion2.position, halfBB_two);
		//if (registry.meshPtrs.has(entity1) && registry.meshPtrs.has(entity2)) {

		Mesh* mesh_one = NULL;
		Mesh* mesh_two = NULL;
		if (registry.Entity_Mesh_Entity.has(entity1)) {
			Entity& mesh_one_entity = registry.Entity_Mesh_Entity.get(entity1);
			if (registry.meshPtrs.has(mesh_one_entity)) {
				mesh_one = registry.meshPtrs.get(mesh_one_entity);
			}
		}
		if (registry.Entity_Mesh_Entity.has(entity2)) {
			Entity& mesh_two_entity = registry.Entity_Mesh_Entity.get(entity2);
			if (registry.meshPtrs.has(mesh_two_entity)) {
				mesh_two = registry.meshPtrs.get(mesh_two_entity);
			}
		}
		Mesh* mesh_one_temp = getMeshForEntity(entity1);
		Mesh* mesh_two_temp = getMeshForEntity(entity2);
		if (mesh_one_temp != nullptr) {
			mesh_one = mesh_one_temp;
		}
		if (mesh_two_temp != nullptr) {
			mesh_two = mesh_two_temp;
		}
		if (mesh_one != NULL && mesh_two != NULL) {
			return checkMeshCollisionSAT(mesh_one, motion1, mesh_two, motion2, overlapBox);
		}
		if (mesh_one == NULL || mesh_two == NULL) {
			//std::cout << "No mesh!!" << std::endl;
		}
	}
	return false;
}

Mesh* getMeshForEntity(const Entity& entity) {
	if (registry.players.has(entity)) {
		auto& player = registry.players.get(entity);
		return &PhysicsSystem::loaded_blendy_meshes.at(player.up ? Direction::UP :
			player.down ? Direction::DOWN :
			player.left ? Direction::LEFT :
			player.right ? Direction::RIGHT :
			Direction::UP);
	}
	else if (registry.minions.has(entity)) {
		if (registry.boss.has(entity)) {
			auto& boss = registry.minions.get(entity);

			return &PhysicsSystem::loaded_boss_meshes.at(boss.up ? Direction::UP :
				boss.down ? Direction::DOWN :
				boss.left ? Direction::LEFT :
				boss.right ? Direction::RIGHT :
				Direction::DOWN);
		}
		else {
			auto& minion = registry.minions.get(entity);
			return &PhysicsSystem::loaded_minion_meshes.at(minion.up ? Direction::UP :
				minion.down ? Direction::DOWN :
				minion.left ? Direction::LEFT :
				minion.right ? Direction::RIGHT :
				Direction::DOWN);
		}
	}
	return nullptr;
}


float lerp(float start, float end, float t) {

	return start * (1 - t) + end * t;
}

void PhysicsSystem::step(float elapsed_ms)
{
	// Move bug based on how much time has passed, this is to (partially) avoid
	// having entities move at different speed based on the machine.
	auto& motion_registry = registry.motions;
	static float accumulatedTime = 0.0f;
	accumulatedTime += elapsed_ms;
	for (uint i = 0; i < motion_registry.size(); i++)
	{
		Motion& motion = motion_registry.components[i];
		Entity entity = motion_registry.entities[i];
		float step_seconds = elapsed_ms / 1000.f;

		if (registry.players.has(entity)) {
			// blendy animation
			Player& blendy = registry.players.get(entity);
			if (!registry.is_dead) {
				const float cycleDuration = 4000.0f;
				float cycleTime = fmod(accumulatedTime, cycleDuration) / cycleDuration;


				float normalizedTime;
				if (cycleTime < 0.5f) {
					normalizedTime = cycleTime / 0.5f;
				}
				else {
					normalizedTime = (1.0f - cycleTime) / 0.5f;
				}

				const float maxScale = 1.1f;

				motion.scale.x = lerp(BLENDY_BB_WIDTH, maxScale * BLENDY_BB_WIDTH, normalizedTime);
				motion.scale.y = lerp(BLENDY_BB_HEIGHT, maxScale * BLENDY_BB_HEIGHT, normalizedTime);
			}

			float new_x = motion.velocity.x * step_seconds + motion.position.x;
			float new_y = motion.velocity.y * step_seconds + motion.position.y + motion.y_animate;
			
			vec2 bounding_box = { abs(motion.scale.x), abs(motion.scale.y) };
			float half_width = bounding_box.x / 2.f;
			float half_height = bounding_box.y / 2.f;
			if (new_x - half_width > 0 && new_x + half_width < window_width_px && blendy.frame_stage != 0 && !registry.deathTimers.has(entity)) {
				motion.position.x = new_x;
			}
			else {
				if (new_x - half_width < 0 && new_x > motion.position.x) {
					motion.position.x = new_x;
				}else if (new_x + half_width > window_width_px && new_x < motion.position.x) {
					motion.position.x = new_x;
				}
			}
		
			if (new_y - half_height > 10 && new_y + half_height < window_height_px) {
				motion.position.y = new_y;
			}
			else {
				if (new_y - half_height < 10 && new_y > motion.position.y) {
					motion.position.y = new_y;
				}
				else if (new_y + half_height > window_height_px && new_y < motion.position.y) {
					motion.position.y = new_y;
				}
			}

		}

		else if(registry.minions.has(entity)){
			/*applyBoidsRuleSeparation(entity, motion);*/
			float new_x = motion.velocity.x * step_seconds + motion.position.x;
			float new_y = motion.velocity.y * step_seconds + motion.position.y + motion.y_animate;
			vec2 bounding_box = { abs(motion.scale.x), abs(motion.scale.y) };
			float half_width = bounding_box.x / 2.f;
			float half_height = bounding_box.y / 2.f;
			
			if (new_x - half_width <= 0) {
				if (registry.roamers.has(entity) && motion.velocity.x < 0) {
					motion.velocity.x *= -1;
				}
				else if (!registry.roamers.has(entity) || motion.velocity.x > 0) {
					motion.position.x = std::max(new_x, half_width);
				}
			}
			else if (new_x + half_width >= window_width_px) {
				if (registry.roamers.has(entity) && motion.velocity.x > 0) {
					motion.velocity.x *= -1;
				}
				else if (!registry.roamers.has(entity) || motion.velocity.x < 0) {
					motion.position.x = std::min(new_x, window_width_px - half_width);
				}
			}
			else {
				motion.position.x = new_x;
			}

			// Check for Y-axis boundaries and adjust the position or velocity accordingly
			if (new_y - half_height <= 70) {
				if (registry.roamers.has(entity) && motion.velocity.y < 0) {
					motion.velocity.y *= -1;
				}
				else if (!registry.roamers.has(entity) || motion.velocity.y > 0) {
					motion.position.y = std::max(new_y, 70 + half_height);
				}
			}
			else if (new_y + half_height >= window_height_px) {
				if (registry.roamers.has(entity) && motion.velocity.y > 0) {
					motion.velocity.y *= -1;
				}
				else if (!registry.roamers.has(entity) || motion.velocity.y < 0) {
					motion.position.y = std::min(new_y, window_height_px - half_height);
				}
			}
			else {
				motion.position.y = new_y;
			}
			

			//Entity& mesh_entity = registry.Entity_Mesh_Entity.get(entity);
			//Motion& mesh_motion = motion;
			//if (registry.motions.has(mesh_entity)) {
			//	mesh_motion = registry.motions.get(mesh_entity);
			//	//mesh_motion = motion;
			//	mesh_motion.position = motion.position;
			//}

			Minion& minion = registry.minions.get(entity);
			

			minion.up = false;
			minion.down = false;
			minion.left = false;
			minion.right = false;
			if (motion.velocity.x < 0 && abs(motion.velocity.y) <= abs(motion.velocity.x)) {
				// going right
				minion.right = true;
			}
			else if (motion.velocity.x > 0 && abs(motion.velocity.y) <= abs(motion.velocity.x)) {
				// going left
				minion.left = true;
			}
			else if (motion.velocity.y > 0 && abs(motion.velocity.x) <= abs(motion.velocity.y)) {
				// going down
				minion.down = true;
			}
			else if (motion.velocity.y < 0 && abs(motion.velocity.x) <= abs(motion.velocity.y)) {
				// going up
				minion.up = true;
			}
			minion.counter_ms -= elapsed_ms;
			if (minion.counter_ms < 0.f) {
				minion.counter_ms = 120;

				minion.frame_stage += 1;
				if (minion.frame_stage > 2) {
					minion.frame_stage = 0;
				}
			}

		}
		// Power ups move around the map
		/*
		else if (registry.powerUps.has(entity)) {
			float new_x = motion.velocity.x * step_seconds + motion.position.x;
			float new_y = motion.velocity.y * step_seconds + motion.position.y;
			vec2 bounding_box = { abs(motion.scale.x), abs(motion.scale.y) };
			float half_width = bounding_box.x / 2.f;
			float half_height = bounding_box.y / 2.f;
			if (new_x - half_width <= 0 || new_x + half_width >= window_width_px) {
				if (registry.powerUps.has(entity)) {
					motion.velocity.x *= -1; // Invert X velocity upon boundary collision
					new_x = motion.velocity.x * step_seconds + motion.position.x; // Recalculate new_x after velocity inversion
				}
			}
			else {
				motion.position.x = new_x; // Update position if within bounds
			}

			if (new_y <= 180 || new_y + half_height - 20 >= window_height_px) {
				if (registry.powerUps.has(entity)) {
					motion.velocity.y *= -1; // Invert Y velocity upon boundary collision
					new_y = motion.velocity.y * step_seconds + motion.position.y; // Recalculate new_y after velocity inversion
				}
			}
			else {
				motion.position.y = new_y; // Update position if within bounds
			}
		}
		*/

		else {
			if (motion.position.x < 0.f || motion.position.x > window_width_px
				|| motion.position.y < 0 || motion.position.y > window_height_px) {

				registry.remove_all_components_of(motion_registry.entities[i]);
				continue;
			}

			
			motion.position.x += motion.velocity.x * step_seconds;
			motion.position.y += motion.velocity.y * step_seconds;
		}

	}


	// Vicky TODO M1: more blood loss, the screen will trun into black, until dead
	//float bloodLossPercentage = 0.0f;
	//bloodLossPercentage = std::max(0.0f, std::min(1.0f, bloodLossPercentage)) * 100.0f;
	//float alphaFactor = 1.0f - bloodLossPercentage / 100.0f;
	//render_Screen(alphaFactor);

	detect_collisions();
}

// Uniform-grid broad phase. Only pairs that share a cell and whose layers can
// interact reach collides(); they are evaluated in the same (i, j) order as a
// full all-pairs scan of registry.mesh_collision so event order is unchanged.
void PhysicsSystem::detect_collisions()
{
	const int grid_columns = static_cast<int>(std::ceil((window_width_px + 2.f * COLLISION_GRID_MARGIN) / COLLISION_CELL_SIZE));
	const int grid_rows = static_cast<int>(std::ceil((window_height_px + 2.f * COLLISION_GRID_MARGIN) / COLLISION_CELL_SIZE));
	collision_cells.resize(static_cast<size_t>(grid_columns) * grid_rows);
	for (std::vector<uint32_t>& cell : collision_cells) {
		cell.clear();
	}
	collision_proxies.clear();
	candidate_pairs.clear();

	auto to_cell = [](float coordinate, int cell_count) {
		const float cell = std::floor((coordinate + COLLISION_GRID_MARGIN) / COLLISION_CELL_SIZE);
		return static_cast<int>(glm::clamp(cell, 0.f, static_cast<float>(cell_count - 1)));
	};

	for (const Entity& entity : registry.mesh_collision.entities) {
		if (!registry.motions.has(entity)) {
			continue;
		}
		const uint8_t layers = get_collision_layers(entity);
		if (layers == 0) {
			continue;
		}
		Motion& motion = registry.motions.get(entity);
		// A square covering both the scaled bounding box and the scale.y
		// radius used by minion separation.
		const float half_extent = std::max(std::abs(motion.scale.x), std::abs(motion.scale.y)) / 2.f;
		if (std::isnan(motion.position.x) || std::isnan(motion.position.y) || std::isnan(half_extent)) {
			continue;
		}

		const CollisionProxy proxy{
			entity,
			&motion,
			layers,
			to_cell(motion.position.x - half_extent, grid_columns),
			to_cell(motion.position.y - half_extent, grid_rows),
			to_cell(motion.position.x + half_extent, grid_columns),
			to_cell(motion.position.y + half_extent, grid_rows),
		};
		const uint32_t proxy_index = static_cast<uint32_t>(collision_proxies.size());
		collision_proxies.push_back(proxy);
		for (int cell_y = proxy.min_cell_y; cell_y <= proxy.max_cell_y; cell_y++) {
			for (int cell_x = proxy.min_cell_x; cell_x <= proxy.max_cell_x; cell_x++) {
				collision_cells[static_cast<size_t>(cell_y) * grid_columns + cell_x].push_back(proxy_index);
			}
		}
	}

	for (int cell_y = 0; cell_y < grid_rows; cell_y++) {
		for (int cell_x = 0; cell_x < grid_columns; cell_x++) {
			const std::vector<uint32_t>& cell = collision_cells[static_cast<size_t>(cell_y) * grid_columns + cell_x];
			for (size_t a = 0; a < cell.size(); a++) {
				const CollisionProxy& first = collision_proxies[cell[a]];
				for (size_t b = a + 1; b < cell.size(); b++) {
					const CollisionProxy& second = collision_proxies[cell[b]];
					// Pairs sharing several cells are only emitted from the
					// cell holding the top-left corner of their overlap.
					if (std::max(first.min_cell_x, second.min_cell_x) != cell_x
						|| std::max(first.min_cell_y, second.min_cell_y) != cell_y) {
						continue;
					}
					if (!layers_can_interact(first.layers, second.layers)) {
						continue;
					}
					candidate_pairs.push_back((static_cast<uint64_t>(cell[a]) << 32) | cell[b]);
				}
			}
		}
	}

	std::sort(candidate_pairs.begin(), candidate_pairs.end());
	for (const uint64_t pair : candidate_pairs) {
		CollisionProxy& first = collision_proxies[static_cast<size_t>(pair >> 32)];
		CollisionProxy& second = collision_proxies[static_cast<size_t>(pair & 0xFFFFFFFFu)];
		if (collides(first.entity, second.entity, *first.motion, *second.motion))
		{
			// Create a collisions event
			// We are abusing the ECS system a bit in that we potentially insert muliple collisions for the same entity
			registry.collisions.emplace_with_duplicates(first.entity, second.entity);
			registry.collisions.emplace_with_duplicates(second.entity, first.entity);
		}
	}
}







// Triangle-vs-triangle SAT restricted to the corners inside the overlap box.
// Each mesh is transformed once per call, and every triangle pair is tested
// only against its own edge normals.
bool checkMeshCollisionSAT(Mesh* mesh, const Motion& motion_one, Mesh* otherMesh, const Motion& motion_two, const Box overlapBox) {
	clip_mesh_to_box(*mesh, motion_one, overlapBox, sat_triangles_one);
	if (sat_triangles_one.empty()) {
		return false;
	}
	clip_mesh_to_box(*otherMesh, motion_two, overlapBox, sat_triangles_two);

	for (const ClippedTriangle& triangle_one : sat_triangles_one) {
		for (const ClippedTriangle& triangle_two : sat_triangles_two) {
			if (bounds_rule_out_overlap(triangle_one, triangle_two)) {
				continue;
			}
			if (overlap_on_axes(triangle_one, triangle_two, triangle_one)
				&& overlap_on_axes(triangle_one, triangle_two, triangle_two)) {
				return true;
			}
		}
	}
	return false;
}


vec2 normalize(const vec2& v) {
	float length = std::sqrt(v.x * v.x + v.y * v.y);
	return { v.x / length, v.y / length };
}

std::vector<vec2> getRectangleEdge(const Motion& motion, std::vector<vec2>& shape) {
	std::vector<vec2> rectangle(4);
	float halfWidth = abs(motion.scale.x) / 2.0f;
	float halfHeight = abs(motion.scale.y) / 2.0f;
	vec2 topLeft = { motion.position.x - halfWidth, motion.position.y + halfHeight };
	vec2 topRight = { motion.position.x + halfWidth, motion.position.y + halfHeight };
	vec2 bottomLeft = { motion.position.x - halfWidth, motion.position.y - halfHeight };
	vec2 bottomRight = { motion.position.x + halfWidth, motion.position.y - halfHeight };
	shape.push_back(topLeft);
	shape.push_back(topRight);
	shape.push_back(bottomLeft);
	shape.push_back(bottomRight);

	rectangle[0] = normalize(topRight - topLeft); // Top edge
	rectangle[1] = normalize(bottomRight - topRight); // Right edge
	rectangle[2] = normalize(bottomLeft - bottomRight); // Bottom edge
	rectangle[3] = normalize(topLeft - bottomLeft); // Left edge
	return rectangle;
}

Box calculate_overlap_area(const vec2& center1, const vec2& halfBB1, const vec2& center2, const vec2& halfBB2) {
	vec2 overlapLeftTop = { std::max(center1.x - halfBB1.x, center2.x - halfBB2.x), std::max(center1.y - halfBB1.y, center2.y - halfBB2.y) };
	vec2 overlapRightBottom = { std::min(center1.x + halfBB1.x, center2.x + halfBB2.x), std::min(center1.y + halfBB1.y, center2.y + halfBB2.y) };

	vec2 overlapCenter = (overlapLeftTop + overlapRightBottom) / 2.0f;
	vec2 overlapScale = overlapRightBottom - overlapLeftTop;
	if (overlapScale.x < 0 || overlapScale.y < 0) {
		return { {0, 0}, {0, 0} };
	}

	return { overlapCenter, overlapScale };
}

bool isPointInBox(const vec2& point, const Box& bbox) {
	float left = bbox.center.x - bbox.scale.x;
	float right = bbox.center.x + bbox.scale.x;
	float bottom = bbox.center.y - bbox.scale.y;
	float top = bbox.center.y + bbox.scale.y;

	return point.x >= left && point.x <= right && point.y >= bottom && point.y <= top;
}