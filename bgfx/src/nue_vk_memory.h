/*
 * NUE patch for bgfx: memory that the Vulkan renderer held for the worst case takes the size that is really used (docs/GFX.md "Memory of the Vulkan renderer").
 * Included by renderer_vk.h, inside bgfx::vk; render thread only.
 */
#ifndef BGFX_NUE_VK_MEMORY_H_HEADER_GUARD
#define BGFX_NUE_VK_MEMORY_H_HEADER_GUARD

	/// Size of the memory that the uploads of one frame in flight go through. What does not fit gets a buffer of its own for that once, as in bgfx.
	class NueUploadSize
	{
	public:
		static constexpr uint32_t kMin = 4<<20;
		static constexpr uint32_t kMax = BGFX_CONFIG_MAX_SCRATCH_STAGING_BUFFER_PER_FRAME_SIZE;

		/// An upload, whether it fitted or not.
		void add(uint32_t _size)
		{
			m_wanted += _size;
		}

		/// At the end of a frame: the size that the memory should have from now on.
		uint32_t next()
		{
			constexpr uint32_t kFrames = 128; // without needing it, before memory is given back

			const uint32_t size = sizeFor(m_wanted);
			m_peak   = bx::max(m_peak, size);
			m_wanted = 0;

			if (size > m_size)
			{
				m_size = size;
			}
			else if (++m_frames < kFrames)
			{
				return m_size;
			}
			else
			{
				m_size = m_peak;
			}

			m_peak   = 0;
			m_frames = 0;
			return m_size;
		}

		uint32_t size() const
		{
			return m_size;
		}

	private:
		static uint32_t sizeFor(uint64_t _wanted)
		{
			uint32_t size = kMin;

			while (size < _wanted
			&&     size < kMax)
			{
				size *= 2;
			}

			return bx::min(size, kMax);
		}

		uint64_t m_wanted = 0;
		uint32_t m_size   = bx::min(kMin, kMax);
		uint32_t m_peak   = 0;
		uint32_t m_frames = 0;
	};

#endif // BGFX_NUE_VK_MEMORY_H_HEADER_GUARD
