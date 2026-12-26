/*
 * NUE patch for bgfx: what the Vulkan renderer remembers from one draw to the next, so that a draw only pays for what is different (docs/GFX.md of NUE, "Vulkan draw cost").
 * Included by renderer_vk.cpp after renderer_vk.h, inside bgfx::vk. Everything here belongs to the render thread.
 */
#ifndef BGFX_NUE_VK_DRAW_H_HEADER_GUARD
#define BGFX_NUE_VK_DRAW_H_HEADER_GUARD

	/// Constants of one shader stage, where the GPU reads them. Valid within `frame` only: the memory is handed out again after that.
	struct NueUniformBlock
	{
		::VkBuffer buffer;
		uint32_t   offset;
		uint32_t   size;
		uint32_t   frame;
		uint64_t   version;
	};

	/// What a shader's constants are made of, found once when the shader is created.
	struct NueShader
	{
		NueUniformBlock block;       //!< the last block written for this shader (not used when uniforms.direct)
		NueUniforms     uniforms;
		bool            vertexIndex; //!< reads gl_VertexIndex: the first vertex has to stay in the buffer binding
	};

	/// Identity of a descriptor set within a frame.
	struct NueSetKey
	{
		uint64_t program;    //!< NueProgramSet::signature
		uint64_t buffer[2];  //!< of the vertex and the fragment constants
		uint32_t size[2];
		uint32_t bind;       //!< index of the frame's RenderBind
		uint32_t depthLayout;

		uint64_t hash() const
		{
			uint64_t h = (program ^ buffer[0] * 3) * UINT64_C(0x9e3779b97f4a7c15);
			h = (h ^ h >> 32 ^ buffer[1] ^ uint64_t(bind) << 32) * UINT64_C(0xd6e8feb86659fd93);
			h = (h ^ h >> 32 ^ uint64_t(size[0]) << 32 ^ size[1] ^ uint64_t(depthLayout) << 24) * UINT64_C(0x9e3779b97f4a7c15);
			return h ^ h >> 32;
		}
	};
	static_assert(40 == sizeof(NueSetKey), "compared with memCmp: no hidden padding");

	/// Identity of a pipeline, for draws with one vertex stream. Good until nueForgetPipelines().
	struct NuePipelineKey
	{
		uint64_t layout;
		uint64_t state;
		uint64_t stencil;
		uint32_t rgba;
		uint32_t sampleMask;
		uint32_t renderPass; //!< hash of what the frame buffer is made of
		uint32_t bits;       //!< makeBits()
		uint32_t program;
		uint32_t pad;

		/// `_depthBias`: with or without; the values are set while drawing.
		static uint32_t makeBits(uint32_t _numInstanceData, bool _depthClamp, bool _depthBias, uint32_t _rotation)
		{
			return _numInstanceData | uint32_t(_depthClamp) << 8 | uint32_t(_depthBias) << 9 | _rotation << 10;
		}

		uint64_t hash() const
		{
			uint64_t h = (layout ^ state) * UINT64_C(0x9e3779b97f4a7c15);
			h = (h ^ h >> 32 ^ stencil ^ uint64_t(program) << 32 ^ uint64_t(bits) << 48 ^ rgba) * UINT64_C(0xd6e8feb86659fd93);
			h = (h ^ h >> 32 ^ sampleMask ^ uint64_t(renderPass) << 32) * UINT64_C(0x9e3779b97f4a7c15);
			return h ^ h >> 32;
		}
	};
	static_assert(48 == sizeof(NuePipelineKey), "compared with memCmp: no hidden padding");

	static bool nueHasDepthBias(int32_t _constant, float _slope, float _clamp)
	{
		return 0 != _constant || 0.0f != _slope || 0.0f != _clamp;
	}

	/// The dynamic depth bias of the command buffer. Known only since the last pipeline bind.
	struct NueDepthBias
	{
		int32_t constant;
		float   slope;
		float   clamp;
		bool    known;

		bool change(int32_t _constant, float _slope, float _clamp)
		{
			if (known
			&&  constant == _constant
			&&  slope    == _slope
			&&  clamp    == _clamp)
			{
				return false;
			}

			constant = _constant;
			slope    = _slope;
			clamp    = _clamp;
			known    = true;
			return true;
		}
	};

	/// Values by key, for one frame or longer: a new number empties it. Frames are alike, so every value remembers which one was asked for after it the last time: that one is
	/// looked at first, and it is on its way from memory before it is asked for.
	template<typename KeyT, typename ValueT>
	class NueFrameTable
	{
	public:
		void begin(uint32_t _frame)
		{
			m_frame = _frame;
			m_num   = 0;
			m_last  = 0;

			if (m_slots.empty() )
			{
				m_slots.resize(1024);
			}
		}

		const ValueT* find(const KeyT& _key)
		{
			const uint32_t expected = m_slots[m_last].next;

			if (is(m_slots[expected], _key) )
			{
				return found(expected);
			}

			for (size_t mask = m_slots.size() - 1, ii = size_t(_key.hash() ) & mask;; ii = (ii + 1) & mask)
			{
				const Slot& slot = m_slots[ii];

				if (slot.frame != m_frame)
				{
					return NULL;
				}

				if (0 == bx::memCmp(&slot.key, &_key, sizeof(KeyT) ) )
				{
					m_slots[m_last].next = uint32_t(ii);
					return found(uint32_t(ii) );
				}
			}
		}

		size_t capacity() const
		{
			return m_slots.size();
		}

		size_t size() const
		{
			return m_num;
		}

		/// `_key` is not in the table.
		void add(const KeyT& _key, const ValueT& _value)
		{
			if (++m_num * 2 > m_slots.size() )
			{
				m_last = 0;
				std::vector<Slot> old(m_slots.size() * 2);
				old.swap(m_slots);

				for (const Slot& slot : old)
				{
					if (slot.frame == m_frame)
					{
						place(slot.key, slot.value);
					}
				}
			}

			const uint32_t slot = place(_key, _value);
			m_slots[m_last].next = slot;
			m_last = slot;
		}

	private:
		struct Slot
		{
			KeyT     key   = {};
			ValueT   value = {};
			uint32_t frame = 0;
			uint32_t next  = 0; //!< any index: only a guess
		};

		bool is(const Slot& _slot, const KeyT& _key) const
		{
			return _slot.frame == m_frame
				&& 0 == bx::memCmp(&_slot.key, &_key, sizeof(KeyT) )
				;
		}

		const ValueT* found(uint32_t _slot)
		{
			m_last = _slot;
			nuePrefetch(&m_slots[m_slots[_slot].next], sizeof(Slot) );
			return &m_slots[_slot].value;
		}

		uint32_t place(const KeyT& _key, const ValueT& _value)
		{
			const size_t mask = m_slots.size() - 1;
			size_t ii = size_t(_key.hash() ) & mask;

			while (m_slots[ii].frame == m_frame)
			{
				ii = (ii + 1) & mask;
			}

			m_slots[ii].key   = _key;
			m_slots[ii].value = _value;
			m_slots[ii].frame = m_frame;
			m_slots[ii].next  = 0;
			return uint32_t(ii);
		}

		std::vector<Slot> m_slots; //!< a power of two of them, at most half in use
		uint32_t m_frame = 0;
		uint32_t m_last  = 0;      //!< the slot found last
		size_t   m_num   = 0;
	};

#include "nue_vk_sets.h"

	/// What the command buffer has bound for graphics, as far as the draw loop knows. invalidate() after anything else recorded into it.
	struct NueBound
	{
		NueSetKey          key;    //!< of `keySet`, the set of the draw before; stays good for the whole frame
		::VkDescriptorSet  keySet;

		::VkDescriptorSet  set;
		::VkPipelineLayout setLayout;
		uint32_t           setOffsets[2];
		uint32_t           numSetOffsets;

		::VkBuffer         vertexBuffer[BGFX_CONFIG_MAX_VERTEX_STREAMS + 1];
		VkDeviceSize       vertexOffset[BGFX_CONFIG_MAX_VERTEX_STREAMS + 1];
		uint32_t           numVertexBuffers;

		const ShaderVK*    scratch[2]; //!< whose constants m_vsScratch / m_fsScratch hold ...
		uint64_t           scratchVersion[2];

		void invalidate()
		{
			set              = VK_NULL_HANDLE;
			numVertexBuffers = 0;
			scratch[0]       = NULL;
			scratch[1]       = NULL;
		}
	};

	/// The view a texture was sampled through last: nearly every texture has only one.
	struct NueView
	{
		uint64_t      key; //!< 0: none
		::VkImageView view;

		static uint64_t makeKey(uint32_t _mip, uint32_t _numMips, VkImageViewType _type, bool _stencil, uint32_t _firstLayer, uint32_t _numLayers, bool _srgb, bool _msaa)
		{
			return UINT64_C(1) << 63
				| uint64_t(_mip        & 0xff)
				| uint64_t(_numMips    & 0xff)   << 8
				| uint64_t(_firstLayer & 0xffff) << 16
				| uint64_t(_numLayers  & 0xffff) << 32
				| uint64_t(_type)                << 48
				| uint64_t(_stencil)             << 56
				| uint64_t(_srgb)                << 57
				| uint64_t(_msaa)                << 58
				;
		}
	};

	/// Samplers without a border colour, by what they are made from.
	struct NueSampler
	{
		uint64_t    key; //!< 0: none
		::VkSampler sampler;
	};

	static uint32_t        s_nueFrame = 1;                              // of the frame tables and the uniform blocks; 0 is never current
	static NueShader       s_nueShader[BGFX_CONFIG_MAX_SHADERS];
	static uint16_t        s_nueProgram[BGFX_CONFIG_MAX_PROGRAMS][2];   // shader handles of a program: vertex (or compute), fragment
	static NueUniformBlock s_nueUniformBlock[BGFX_CONFIG_MAX_UNIFORMS]; // the last block written straight from each uniform
	static NueFrameTable<NueSetKey, ::VkDescriptorSet> s_nueSets;
	static NueFrameTable<NuePipelineKey, ::VkPipeline> s_nuePipelines;
	static NueBound        s_nueBound;
	static NueDepthBias    s_nueDepthBias;
	static nue::DrawStats  s_nueCount;
	static NueView         s_nueView[BGFX_CONFIG_MAX_TEXTURES];
	static NueSampler      s_nueSampler[256];

	/// Views and samplers are about to be destroyed.
	static void nueForgetObjects()
	{
		bx::memSet(s_nueView,    0, sizeof(s_nueView) );
		bx::memSet(s_nueSampler, 0, sizeof(s_nueSampler) );
		s_nueKeptSets.forget(s_nueFrame);
	}

	/// A program, a vertex layout or the pipelines themselves are not what they were.
	static void nueForgetPipelines()
	{
		static uint32_t s_number = 0;
		s_number = bx::max<uint32_t>(1, s_number + 1);
		s_nuePipelines.begin(s_number);
	}

	template<typename ContextT>
	static void nueFrameBegin(ContextT* _ctx)
	{
		s_nueFrame = bx::max<uint32_t>(1, s_nueFrame + 1);
		s_nueKeptSets.frame(_ctx->m_device, _ctx->m_allocatorCb, s_nueFrame);
		s_nueSets.begin(s_nueFrame);

		if (0 == s_nuePipelines.capacity()
		||  8192 < s_nuePipelines.size() )
		{
			nueForgetPipelines();
		}

		s_nueBound.keySet = VK_NULL_HANDLE;
		s_nueBound.invalidate();
	}

	/// Where the constants of a draw are, by stage (vertex, fragment). A stage without constants has size 0.
	struct NueConstants
	{
		::VkBuffer buffer[2];
		uint32_t   size[2];
		uint32_t   offset[2]; //!< dynamic offsets, without a gap for a stage that has none
		uint32_t   numOffsets;
	};

	/// Constants of a draw: a block written earlier in the frame is used again while the uniforms behind it are the same, so a draw that changes only the vertex
	/// constants pays for those alone, and one that sets nothing still has valid buffers bound. `_setPredefined` puts bgfx's own uniforms (matrices, view ...) of
	/// the program into the context's scratch memory.
	template<typename ContextT, typename PredefinedT>
	static NueConstants nueConstants(ContextT* _ctx, const ProgramVK& _program, uint16_t _programIdx, const PredefinedT& _setPredefined)
	{
		const ShaderVK*  shader[2]  = { _program.m_vsh, _program.m_fsh };
		NueUniformBlock* block[2]   = {};
		uint64_t         version[2] = {};
		bool             write[2]   = {};

		for (uint32_t stage = 0; stage < 2; ++stage)
		{
			if (NULL == shader[stage]
			||  0 == shader[stage]->m_size)
			{
				continue;
			}

			NueShader& info = s_nueShader[s_nueProgram[_programIdx][stage]];
			block[stage] = info.uniforms.direct
				? &s_nueUniformBlock[info.uniforms.uniform[0]]
				: &info.block
				;

			// Every change of a uniform makes its version larger, so an equal sum means that none of them changed.
			for (uint32_t ii = 0; ii < info.uniforms.num; ++ii)
			{
				version[stage] += _ctx->m_nueUniformVersion[info.uniforms.uniform[ii] ];
			}

			write[stage] = false
				|| !info.uniforms.tracked
				|| 0 != shader[stage]->m_numPredefined
				|| block[stage]->frame   != s_nueFrame
				|| block[stage]->version != version[stage]
				|| block[stage]->size    <  shader[stage]->m_size
				;

			if (write[stage]
			&&  !info.uniforms.direct
			&&  (!info.uniforms.tracked || s_nueBound.scratch[stage] != shader[stage] || s_nueBound.scratchVersion[stage] != version[stage]) )
			{
				if (NULL != shader[stage]->m_constantBuffer)
				{
					_ctx->commit(*shader[stage]->m_constantBuffer);
				}

				s_nueBound.scratch[stage]        = shader[stage];
				s_nueBound.scratchVersion[stage] = version[stage];
			}
		}

		if (0 < _program.m_numPredefined)
		{
			_setPredefined();
		}

		NueConstants out;
		out.numOffsets = 0;

		for (uint32_t stage = 0; stage < 2; ++stage)
		{
			out.buffer[stage] = VK_NULL_HANDLE;
			out.size[stage]   = 0;
			out.offset[stage] = 0;

			if (NULL == block[stage])
			{
				continue;
			}

			if (write[stage])
			{
				const NueShader& info = s_nueShader[s_nueProgram[_programIdx][stage]];
				const uint32_t   size = shader[stage]->m_size;
				auto&            scratch = _ctx->m_uniformScratchBuffer;
				const auto       mem     = scratch.alloc(bx::strideAlign(size, scratch.m_align) );
				const auto&      chunk   = scratch.m_chunks[mem.chunkIdx];

				bx::memCopy(&chunk.data[mem.offset]
					, info.uniforms.direct ? _ctx->m_uniforms[info.uniforms.uniform[0] ] : 0 == stage ? _ctx->m_vsScratch : _ctx->m_fsScratch
					, size
					);

				*block[stage] = { chunk.buffer.vk, mem.offset, size, s_nueFrame, version[stage] };

				++s_nueCount.uniformBlocks;
				s_nueCount.uniformBytes += size;
			}
			else
			{
				++s_nueCount.uniformBlocksReused;
			}

			out.buffer[stage]            = block[stage]->buffer;
			out.size[stage]              = shader[stage]->m_size;
			out.offset[out.numOffsets++] = block[stage]->offset;
		}

		return out;
	}

	/// The descriptor set of a draw: one of an earlier frame when it holds the same, or a new one.
	template<typename ContextT>
	static ::VkDescriptorSet nueGetSet(ContextT* _ctx, const ProgramVK& _program, uint16_t _programIdx, const RenderBind& _renderBind, const NueConstants& _constants, const float _palette[][4])
	{
		NueContents contents;
		const bool keep = nueSetContents(_ctx, _programIdx, _renderBind, _constants.buffer, _constants.size, contents);

		if (keep)
		{
			const ::VkDescriptorSet* found = s_nueKeptSets.find(contents);

			if (NULL != found)
			{
				return *found;
			}
		}

		::VkDescriptorSet set = keep
			? s_nueKeptSets.alloc(_ctx->m_device, _ctx->m_allocatorCb, _program.m_descriptorSetLayout)
			: VK_NULL_HANDLE
			;
		const bool     kept       = VK_NULL_HANDLE != set;
		const uint32_t generation = s_nueKeptSets.generation();

		set = _ctx->getDescriptorSet(_program, _renderBind, _constants.buffer[0], _palette, _constants.buffer[1], set).vk;
		++s_nueCount.setsCreated;

		if (kept
		&&  s_nueKeptSets.generation() == generation) // a new view may have pushed an old one out
		{
			s_nueKeptSets.add(contents, set);
		}

		return set;
	}

	/// Binds the vertex buffers of a draw unless they are bound already.
	static void nueBindVertexBuffers(::VkCommandBuffer _commandBuffer, uint32_t _num, const VkBuffer* _buffers, const VkDeviceSize* _offsets)
	{
		bool same = _num == s_nueBound.numVertexBuffers;

		for (uint32_t ii = 0; ii < _num && same; ++ii)
		{
			same = _buffers[ii].vk == s_nueBound.vertexBuffer[ii]
				&& _offsets[ii]    == s_nueBound.vertexOffset[ii]
				;
		}

		if (same
		||  0 == _num)
		{
			return;
		}

		for (uint32_t ii = 0; ii < _num; ++ii)
		{
			s_nueBound.vertexBuffer[ii] = _buffers[ii].vk;
			s_nueBound.vertexOffset[ii] = _offsets[ii];
		}

		s_nueBound.numVertexBuffers = _num;
		vkCmdBindVertexBuffers(_commandBuffer, 0, _num, s_nueBound.vertexBuffer, _offsets);
		++s_nueCount.vertexBinds;
	}

	/// Binds the descriptor set of a draw unless it is bound already.
	static void nueBindSet(::VkCommandBuffer _commandBuffer, ::VkPipelineLayout _layout, ::VkDescriptorSet _set, const NueConstants& _constants)
	{
		if (s_nueBound.set           == _set
		&&  s_nueBound.setLayout     == _layout
		&&  s_nueBound.numSetOffsets == _constants.numOffsets
		&&  (_constants.numOffsets < 1 || s_nueBound.setOffsets[0] == _constants.offset[0])
		&&  (_constants.numOffsets < 2 || s_nueBound.setOffsets[1] == _constants.offset[1]) )
		{
			return;
		}

		s_nueBound.set           = _set;
		s_nueBound.setLayout     = _layout;
		s_nueBound.numSetOffsets = _constants.numOffsets;
		s_nueBound.setOffsets[0] = _constants.offset[0];
		s_nueBound.setOffsets[1] = _constants.offset[1];

		vkCmdBindDescriptorSets(_commandBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, _layout, 0, 1, &_set, _constants.numOffsets, _constants.offset);
		++s_nueCount.setBinds;
	}

#endif // BGFX_NUE_VK_DRAW_H_HEADER_GUARD
