#pragma once

#include <algorithm>
#include <array>
#include <memory>
#include <vector>
#include <unordered_map>
#include <set>
#include <functional>
#include <typeindex>
#include <assert.h>

// Unique identifyer for all entities
class Entity
{
	unsigned int id;
	static unsigned int id_count; // starts from 1, entit 0 is the default initialization
public:
	Entity()
	{
		id = id_count++;
		// Note, indices of already deleted entities arent re-used in this simple implementation.
	}
	operator unsigned int() { return id; } // this enables automatic casting to int
};

// Common interface to refer to all containers in the ECS registry
struct ContainerInterface
{
	virtual void clear() = 0;
	virtual size_t size() = 0;
	virtual void remove(Entity e) = 0;
	virtual bool has(Entity entity) = 0;
};

// A container that stores components of type 'Component' and associated entities.
// Lookups go through a sparse set: entity id -> position in the dense arrays.
template <typename Component> // A component can be any class
class ComponentContainer : public ContainerInterface
{
private:
	// Entity ids are never reused, so the sparse array is split into pages that
	// are allocated when a container first holds an id in that range and freed
	// once it holds none; memory follows the live entities, not every id ever made.
	static constexpr unsigned int PAGE_BITS = 10;
	static constexpr unsigned int PAGE_SIZE = 1u << PAGE_BITS;
	struct Page
	{
		std::array<unsigned int, PAGE_SIZE> slots = {}; // dense index + 1, 0 = absent
		unsigned int used = 0;
	};
	std::vector<std::unique_ptr<Page>> pages;
	// One emptied page is kept for reuse, so containers that are cleared every
	// frame (collisions) do not allocate and free a page each frame.
	std::unique_ptr<Page> spare_page;

	unsigned int* find_slot(unsigned int id)
	{
		const unsigned int page = id >> PAGE_BITS;
		if (page >= pages.size() || !pages[page])
			return nullptr;
		return &pages[page]->slots[id & (PAGE_SIZE - 1)];
	}

	void set_index(unsigned int id, unsigned int index)
	{
		const unsigned int page = id >> PAGE_BITS;
		if (page >= pages.size())
			pages.resize(page + 1);
		if (!pages[page])
		{
			if (spare_page)
				pages[page] = std::move(spare_page);
			else
				pages[page].reset(new Page());
		}
		unsigned int& slot = pages[page]->slots[id & (PAGE_SIZE - 1)];
		if (slot == 0)
			pages[page]->used++;
		slot = index + 1;
	}

	void clear_index(unsigned int id)
	{
		unsigned int* slot = find_slot(id);
		if (slot == nullptr || *slot == 0)
			return;
		*slot = 0;
		const unsigned int page = id >> PAGE_BITS;
		if (--pages[page]->used == 0)
		{
			if (!spare_page)
				spare_page = std::move(pages[page]);
			else
				pages[page].reset();
		}
	}

public:
	// Container of all components of type 'Component'
	std::vector<Component> components;

	// The corresponding entities
	std::vector<Entity> entities;

	// Constructor that registers the type
	ComponentContainer()
	{
	}

	// Inserting a component c associated to entity e
	inline Component& insert(Entity e, Component c, bool check_for_duplicates = true)
	{
		// Usually, every entity should only have one instance of each component type
		assert(!(check_for_duplicates && has(e)) && "Entity already contained in ECS registry");

		set_index(e, (unsigned int)components.size());
		components.push_back(std::move(c)); // the move enforces move instead of copy constructor
		entities.push_back(e);
		return components.back();
	};

	// Replaces the entity's component if it has one and inserts it otherwise,
	// keeping the entity's position in the container.
	inline Component& insert_or_assign(Entity e, Component c)
	{
		unsigned int* slot = find_slot(e);
		if (slot != nullptr && *slot != 0)
		{
			Component& existing = components[*slot - 1];
			existing = std::move(c);
			return existing;
		}
		return insert(e, std::move(c));
	}

	// The emplace function takes the the provided arguments Args, creates a new object of type Component, and inserts it into the ECS system
	template<typename... Args>
	Component& emplace(Entity e, Args &&... args) {
		return insert(e, Component(std::forward<Args>(args)...));
	};
	template<typename... Args>
	Component& emplace_with_duplicates(Entity e, Args &&... args) {
		return insert(e, Component(std::forward<Args>(args)...), false);
	};

	// A wrapper to return the component of an entity
	Component& get(Entity e) {
		unsigned int* slot = find_slot(e);
		assert(slot != nullptr && *slot != 0 && "Entity not contained in ECS registry");
		return components[*slot - 1];
	}

	// Check if entity has a component of type 'Component'
	bool has(Entity entity) {
		unsigned int* slot = find_slot(entity);
		return slot != nullptr && *slot != 0;
	}

	// Remove an component and pack the container to re-use the empty space
	void remove(Entity e)
	{
		unsigned int* slot = find_slot(e);
		if (slot != nullptr && *slot != 0)
		{
			// Get the current position
			const unsigned int cID = *slot - 1;

			// Move the last element to position cID using the move operator
			// Note, components[cID] = components.back() would trigger the copy instead of move operator
			components[cID] = std::move(components.back());
			entities[cID] = entities.back(); // the entity is only a single index, copy it.
			set_index(entities.back(), cID);

			// Erase the old component and free its memory
			clear_index(e);
			components.pop_back();
			entities.pop_back();
			// Note, one could mark the id for re-use
		}
	};

	// Remove all components of type 'Component'
	void clear()
	{
		for (Entity e : entities)
			clear_index(e);
		components.clear();
		entities.clear();
	}

	// Report the number of components of type 'Component'
	size_t size()
	{
		return components.size();
	}

	// Sort the components and associated entity assignment structures by the comparisonFunction, see std::sort
	template <class Compare>
	void sort(Compare comparisonFunction)
	{
		// First sort the entity list as desired
		std::sort(entities.begin(), entities.end(), comparisonFunction);
		// Now re-arrange the components (Note, creates a new vector, which may be slow! Not sure if in-place could be faster: https://stackoverflow.com/questions/63703637/how-to-efficiently-permute-an-array-in-place-using-stdswap)
		std::vector<Component> components_new; components_new.reserve(components.size());
		std::transform(entities.begin(), entities.end(), std::back_inserter(components_new), [&](Entity e) { return std::move(get(e)); }); // note, the get still uses the old sparse set (on purpose!)
		components = std::move(components_new); // note, we use move operations to not create unneccesary copies of objects, but memory is still allocated for the new vector
		// Refill the sparse set
		for (unsigned int i = 0; i < entities.size(); i++)
			set_index(entities[i], i);
	}
};
