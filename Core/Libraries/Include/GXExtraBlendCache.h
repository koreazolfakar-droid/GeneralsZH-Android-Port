#pragma once

// GeneralsX @performance Android port 25/12/2026 Finished vertices of the terrain tiles that blend
// three textures. HeightMapRenderObjClass::renderExtraBlendTiles used to rebuild every visible one
// each frame, relighting four corners per tile, although nothing about a tile changes unless the
// terrain or its lighting does. A tile is filled the first time it is visible and copied after that.
//
// The caller lists everything the vertices depend on in a key. Any difference empties the cache, so
// a stale tile cannot outlive the state it was computed from.

#include <cstddef>
#include <cstring>
#include <vector>

template <class Vertex>
class GXExtraBlendCache
{
public:
	/// Values compared bit for bit, so NaN equals itself and there is no struct padding to miss.
	class Key
	{
	public:
		void clear() { m_bits.clear(); }
		void add(unsigned int value) { m_bits.push_back(value); }
		void add(int value) { m_bits.push_back((unsigned int)value); }
		void add(float value)
		{
			unsigned int bits;
			static_assert(sizeof(bits) == sizeof(value), "float must be 32 bits");
			memcpy(&bits, &value, sizeof(bits));
			m_bits.push_back(bits);
		}
		bool operator==(const Key &other) const { return m_bits == other.m_bits; }

	private:
		std::vector<unsigned int> m_bits;
	};

	struct Tile
	{
		Vertex vertices[4];
		bool flip = false;
		bool present = false; ///< the map has a third blend layer here
		bool valid = false;
	};

	void prepare(const Key &key, size_t tileCount)
	{
		if (m_tiles.size() == tileCount && m_key == key)
			return;
		m_key = key;
		m_tiles.resize(tileCount);
		clear();
	}

	void clear()
	{
		for (Tile &tile : m_tiles)
			tile.valid = false;
	}

	Tile &operator[](size_t index) { return m_tiles[index]; }

private:
	Key m_key;
	std::vector<Tile> m_tiles;
};
