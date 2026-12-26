/*
 * NUE patch for bgfx: descriptor sets that stay from one frame to the next (docs/GFX.md "Vulkan draw cost"). Included by nue_vk_draw.h, inside bgfx::vk; render thread only.
 *
 * bgfx makes and writes every set again in every frame. A set holds only views, samplers and buffers, though: a game's materials ask for the same ones in frame after frame. Here a
 * set is found by what is in it. Nothing is ever written to a set twice, so frames in flight do not matter; what a texture was is part of the key (its serial number), so a set of a
 * destroyed texture is never found again.
 */
#ifndef BGFX_NUE_VK_SETS_H_HEADER_GUARD
#define BGFX_NUE_VK_SETS_H_HEADER_GUARD

	bool isReadOnlyDepthStencilLayout(VkImageLayout _layout); // further down in renderer_vk.cpp

	/// What is in a set, in 128 bits: enough to take two equal ones for the same set.
	struct NueContents
	{
		uint64_t a = UINT64_C(0x243f6a8885a308d3);
		uint64_t b = UINT64_C(0x13198a2e03707344);

		void add(uint64_t _value)
		{
			a = (a ^ _value) * UINT64_C(0x9e3779b97f4a7c15);
			a ^= a >> 32;
			b = (b + _value) * UINT64_C(0xd6e8feb86659fd93);
			b ^= b >> 29;
		}

		uint64_t hash() const
		{
			return a;
		}
	};

	/// What the descriptor set of a program is made of, found once when the program is created.
	struct NueProgramSet
	{
		uint64_t signature; //!< of the layout, the bindings and the kinds of view: equal for programs that can share their sets
		uint32_t stages;    //!< bit mask of the texture stages that the program reads

		void read(const ProgramVK& _program)
		{
			NueContents contents;
			contents.add(uint64_t(_program.m_descriptorSetLayout.vk) );
			contents.add(uint64_t(_program.m_vsh->m_uniformBinding) << 32 | (NULL != _program.m_fsh ? _program.m_fsh->m_uniformBinding : 0) );
			stages = 0;

			for (uint32_t stage = 0; stage < BGFX_CONFIG_MAX_TEXTURE_SAMPLERS; ++stage)
			{
				const BindInfo& info = _program.m_bindInfo[stage];

				if (!isValid(info.uniformHandle) )
				{
					continue;
				}

				stages |= UINT32_C(1) << stage;
				contents.add(uint64_t(stage) << 40 | uint64_t(info.type) << 32 | info.binding);
				contents.add(uint64_t(info.samplerBinding) << 32
					| (UINT32_MAX != info.index ? 1 | uint32_t(_program.m_textures[info.index].msaa) << 1 | uint32_t(_program.m_textures[info.index].type) << 2 : 0)
					);
			}

			signature = contents.a;
		}
	};

	/// The sets and the pools they come from.
	class NueSets
	{
	public:
		/// Finds the set with these contents.
		const ::VkDescriptorSet* find(const NueContents& _contents) const
		{
			return m_table.find(_contents);
		}

		/// A set to write. VK_NULL_HANDLE: there is no memory for it.
		::VkDescriptorSet alloc(::VkDevice _device, const VkAllocationCallbacks* _allocatorCb, ::VkDescriptorSetLayout _layout)
		{
			for (uint32_t tries = 0; tries < 2; ++tries)
			{
				if (!m_pools.empty() )
				{
					VkDescriptorSetAllocateInfo dsai = {};
					dsai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
					dsai.descriptorPool     = m_pools.back();
					dsai.descriptorSetCount = 1;
					dsai.pSetLayouts        = &_layout;

					::VkDescriptorSet set = VK_NULL_HANDLE;

					if (m_left > 0
					&&  VK_SUCCESS == vkAllocateDescriptorSets(_device, &dsai, &set) )
					{
						--m_left;
						return set;
					}
				}

				if (!addPool(_device, _allocatorCb) )
				{
					break;
				}
			}

			return VK_NULL_HANDLE;
		}

		void add(const NueContents& _contents, ::VkDescriptorSet _set)
		{
			m_table.add(_contents, _set);
		}

		/// Another number: the sets made before are not in the table any more.
		uint32_t generation() const
		{
			return m_generation;
		}

		/// None of the sets is found again. Their pools go when the frames in flight are over.
		void forget(uint32_t _frame)
		{
			for (::VkDescriptorPool pool : m_pools)
			{
				m_retired.push_back({ pool, _frame });
			}

			m_pools.clear();
			m_left       = 0;
			m_generation = bx::max<uint32_t>(1, m_generation + 1);
			m_table.begin(m_generation);
		}

		void frame(::VkDevice _device, const VkAllocationCallbacks* _allocatorCb, uint32_t _frame)
		{
			if (0 == m_generation
			||  kMaxSets < m_table.size() )
			{
				forget(_frame);
			}

			while (!m_retired.empty()
			&&     _frame - m_retired.front().frame > BGFX_CONFIG_MAX_FRAME_LATENCY + 1)
			{
				vkDestroyDescriptorPool(_device, m_retired.front().pool, _allocatorCb);
				m_retired.erase(m_retired.begin() );
			}
		}

		/// The device goes, and nothing runs on it.
		void destroy(::VkDevice _device, const VkAllocationCallbacks* _allocatorCb)
		{
			forget(0);

			for (const Retired& retired : m_retired)
			{
				vkDestroyDescriptorPool(_device, retired.pool, _allocatorCb);
			}

			m_retired.clear();
		}

	private:
		static constexpr uint32_t kSetsPerPool = 512;
		static constexpr uint32_t kMaxSets     = 16384; //!< then all are made again: sets of destroyed textures and of materials not seen for long are among them

		struct Retired
		{
			::VkDescriptorPool pool;
			uint32_t           frame;
		};

		bool addPool(::VkDevice _device, const VkAllocationCallbacks* _allocatorCb)
		{
			// Fewer textures than sets with all their stages in use would need: the pool is full when one of the numbers is.
			const VkDescriptorPoolSize sizes[] =
			{
				{ VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,          bx::max<uint32_t>(kSetsPerPool * 4, BGFX_CONFIG_MAX_TEXTURE_SAMPLERS) },
				{ VK_DESCRIPTOR_TYPE_SAMPLER,                bx::max<uint32_t>(kSetsPerPool * 4, BGFX_CONFIG_MAX_TEXTURE_SAMPLERS) },
				{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, kSetsPerPool * 2 },
			};

			VkDescriptorPoolCreateInfo dpci = {};
			dpci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
			dpci.maxSets       = kSetsPerPool;
			dpci.poolSizeCount = BX_COUNTOF(sizes);
			dpci.pPoolSizes    = sizes;

			::VkDescriptorPool pool = VK_NULL_HANDLE;

			if (VK_SUCCESS != vkCreateDescriptorPool(_device, &dpci, _allocatorCb, &pool) )
			{
				return false;
			}

			m_pools.push_back(pool);
			m_left = kSetsPerPool;
			return true;
		}

		NueFrameTable<NueContents, ::VkDescriptorSet> m_table;
		std::vector< ::VkDescriptorPool> m_pools;
		std::vector<Retired> m_retired; //!< oldest first
		uint32_t m_left       = 0;      //!< sets of the last pool
		uint32_t m_generation = 0;
	};

	static NueSets       s_nueKeptSets;
	static NueProgramSet s_nueProgramSet[BGFX_CONFIG_MAX_PROGRAMS];
	static uint32_t      s_nueTextureSerial[BGFX_CONFIG_MAX_TEXTURES]; // grows when a texture is destroyed

	/// The contents of the set of a draw. False: it holds something that is not kept (buffers, images, samplers with a colour of the palette). The textures are made
	/// ready for the shaders on the way, as getDescriptorSet does.
	template<typename ContextT>
	static bool nueSetContents(ContextT* _ctx, uint16_t _programIdx, const RenderBind& _renderBind, const ::VkBuffer _buffer[2], const uint32_t _size[2], NueContents& _contents)
	{
		const NueProgramSet& program = s_nueProgramSet[_programIdx];

		for (uint32_t stages = program.stages; 0 != stages; stages &= stages - 1)
		{
			const Binding& bind = _renderBind.m_bind[bx::countTrailingZeros(stages)];

			if (kInvalidHandle != bind.m_idx
			&&  (Binding::Texture != bind.m_type
			||   needBorderColor(0 == (BGFX_SAMPLER_INTERNAL_DEFAULT & bind.m_samplerFlags) ? bind.m_samplerFlags : uint32_t(_ctx->m_textures[bind.m_idx].m_flags) ) ) )
			{
				return false;
			}
		}

		_contents.add(program.signature);
		_contents.add(uint64_t(_buffer[0]) );
		_contents.add(uint64_t(_buffer[1]) );
		_contents.add(uint64_t(_size[0]) << 32 | _size[1]);

		for (uint32_t stages = program.stages; 0 != stages; stages &= stages - 1)
		{
			const uint32_t stage = bx::countTrailingZeros(stages);
			const Binding& bind  = _renderBind.m_bind[stage];

			if (kInvalidHandle == bind.m_idx)
			{
				_contents.add(UINT64_MAX);
				continue;
			}

			auto& texture = _ctx->m_textures[bind.m_idx];
			const VkImageLayout layout = isReadOnlyDepthStencilLayout(texture.m_currentImageLayout)
				? texture.m_currentImageLayout
				: texture.m_sampledLayout
				;
			texture.setState(_ctx->m_commandBuffer, layout);

			const uint32_t samplerFlags = 0 == (BGFX_SAMPLER_INTERNAL_DEFAULT & bind.m_samplerFlags)
				? bind.m_samplerFlags
				: uint32_t(texture.m_flags)
				;
			s_nueAnisoBinds += _ctx->m_maxAnisotropy > 1.0f && 0 != (samplerFlags & (BGFX_SAMPLER_MIN_ANISOTROPIC | BGFX_SAMPLER_MAG_ANISOTROPIC) ) ? 1 : 0;

			_contents.add(uint64_t(s_nueTextureSerial[bind.m_idx]) << 32 | uint64_t(bind.m_lod.min) << 24 | uint64_t(bind.m_lod.max) << 16 | bind.m_idx);
			_contents.add(uint64_t(layout) << 32 | samplerFlags);
			_contents.add(uint64_t(bind.m_firstLayer) << 32 | uint64_t(bind.m_numLayers) << 16 | uint64_t(bind.m_firstMip) << 8 | bind.m_numMips);
		}

		return true;
	}

#endif // BGFX_NUE_VK_SETS_H_HEADER_GUARD
