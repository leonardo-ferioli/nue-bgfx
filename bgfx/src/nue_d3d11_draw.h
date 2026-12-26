/*
 * NUE patch for bgfx: what the Direct3D 11 renderer remembers from one draw to the next, so that a draw only pays for what is different (docs/GFX.md "Direct3D 11 draw cost").
 * Included by renderer_d3d11.cpp before the renderer's context, inside bgfx::d3d11. Everything here belongs to the render thread.
 */
#ifndef BGFX_NUE_D3D11_DRAW_H_HEADER_GUARD
#define BGFX_NUE_D3D11_DRAW_H_HEADER_GUARD

	/// Does the shader read textures or buffers? From the declarations in its byte code (chunk SHDR / SHEX); true when they cannot be read.
	static bool nueReadsResources(const void* _code, uint32_t _size)
	{
		const uint8_t* code = (const uint8_t*)_code;
		const auto word = [&](uint32_t _offset)
		{
			return _offset + 4 <= _size ? bx::loadUnaligned<uint32_t>(code + _offset) : 0;
		};

		for (uint32_t ii = 0, num = word(28); ii < num && 32 + ii*4 < _size; ++ii)
		{
			const uint32_t chunk = word(32 + ii*4);
			const uint32_t magic = word(chunk);

			if (BX_MAKEFOURCC('S', 'H', 'D', 'R') != magic
			&&  BX_MAKEFOURCC('S', 'H', 'E', 'X') != magic)
			{
				continue;
			}

			const uint32_t begin = chunk + 8;
			const uint32_t end   = bx::min(begin + word(begin + 4)*4, _size);

			for (uint32_t pos = begin + 8; pos < end;)
			{
				const uint32_t token  = word(pos);
				const uint32_t opcode = token & 0x7ff;
				const uint32_t length = 53 == opcode ? word(pos + 4) : (token >> 24) & 0x7f; // 53: custom data

				if (88 == opcode                    // dcl_resource
				||  161 == opcode || 162 == opcode) // dcl_resource_raw, dcl_resource_structured
				{
					return true;
				}

				if (0 == length)
				{
					return true;
				}

				pos += length*4;
			}

			return false;
		}

		return true;
	}

	/// A part of a constant buffer, in vec4.
	struct NueConstants
	{
		ID3D11Buffer* buffer;
		uint32_t      first;
		uint32_t      num;
	};

	/// Constants that may be used again while the uniforms behind them stay the same.
	struct NueUniformBlock
	{
		NueConstants constants;
		uint32_t     size;    //!< bytes written; less than what is bound, which is a multiple of 256
		uint32_t     content; //!< NueConstantRing::content() when they were written
		uint64_t     version;
	};

	/// Where the constants of the draws are written: one dynamic buffer, bound with an offset (Direct3D 11.1). When it is full the driver gives it new memory
	/// (WRITE_DISCARD), so it takes no more than what the GPU has not read yet.
	class NueConstantRing
	{
	public:
		static constexpr uint32_t kSize  = 512<<10;
		static constexpr uint32_t kAlign = 256; //!< of what is bound: 16 vec4

		/// `_deviceCtx1` (may be NULL): the context, when the system has Direct3D 11.1.
		void create(ID3D11Device* _device, ID3D11DeviceContext1* _deviceCtx1)
		{
			D3D11_FEATURE_DATA_D3D11_OPTIONS options = {};

			if (NULL != _deviceCtx1
			&&  SUCCEEDED(_device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options) ) )
			&&  options.ConstantBufferOffsetting
			&&  options.MapNoOverwriteOnDynamicConstantBuffer)
			{
				D3D11_BUFFER_DESC desc = {};
				desc.ByteWidth      = kSize;
				desc.Usage          = D3D11_USAGE_DYNAMIC;
				desc.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
				desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

				if (FAILED(_device->CreateBuffer(&desc, NULL, &m_buffer) ) )
				{
					m_buffer = NULL;
				}
			}

			renew();
		}

		void destroy()
		{
			DX_RELEASE(m_buffer, 0);
		}

		bool isSupported() const
		{
			return NULL != m_buffer;
		}

		ID3D11Buffer* buffer() const
		{
			return m_buffer;
		}

		/// Another number: nothing written before is there any more. Never 0.
		uint32_t content() const
		{
			return m_content;
		}

		/// Call it with the size of all that a draw may write before deciding what it writes.
		void reserve(uint32_t _size)
		{
			if (m_offset + _size > kSize)
			{
				renew();
			}
		}

		bool hasRoom(uint32_t _size) const
		{
			return m_offset + _size <= kSize;
		}

		/// Memory for `_size` bytes (a multiple of kAlign), which begin at `_offset` of buffer(). NULL: there is none. unmap() before the next call to the context.
		/// Without unmap(), more() gives what comes after.
		uint8_t* map(ID3D11DeviceContext* _deviceCtx, uint32_t _size, uint32_t& _offset)
		{
			D3D11_MAPPED_SUBRESOURCE mapped;

			if (FAILED(_deviceCtx->Map(m_buffer, 0, 0 == m_offset ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &mapped) ) )
			{
				return NULL;
			}

			_offset   = m_offset;
			m_offset += _size;
			return (uint8_t*)mapped.pData + _offset;
		}

		uint32_t more(uint32_t _size)
		{
			const uint32_t offset = m_offset;
			m_offset += _size;
			return offset;
		}

		void unmap(ID3D11DeviceContext* _deviceCtx)
		{
			_deviceCtx->Unmap(m_buffer, 0);
		}

	private:
		void renew()
		{
			m_offset  = 0;
			m_content = bx::max<uint32_t>(1, m_content + 1);
		}

		ID3D11Buffer* m_buffer  = NULL;
		uint32_t      m_offset  = 0;
		uint32_t      m_content = 0;
	};

	/// What the context has bound for graphics, as far as the draw loop knows. invalidate() after anything else that sets state: between two views, after compute.
	struct NueBound
	{
		static constexpr uint32_t kNumSlots = BGFX_CONFIG_MAX_TEXTURE_SAMPLERS;

		struct Stage
		{
			ID3D11ShaderResourceView* srv[kNumSlots];
			ID3D11SamplerState*       sampler[kNumSlots];
			NueConstants              constants;
			bool                      known;           //!< srv, sampler
		};

		struct Rasterizer
		{
			uint64_t state;
			float    slope;
			float    clamp;
			int32_t  constant;
			bool     scissor;
			bool     depthClamp;
		};

		Stage      stage[2];                           //!< vertex, fragment
		uint8_t    dimension[kNumSlots];               //!< the kind of texture the program wanted there when the binding was looked up

		ID3D11Buffer* vertexBuffer[BGFX_CONFIG_MAX_VERTEX_STREAMS + 1];
		uint32_t      vertexStride[BGFX_CONFIG_MAX_VERTEX_STREAMS + 1];
		uint32_t      vertexOffset[BGFX_CONFIG_MAX_VERTEX_STREAMS + 1];
		uint32_t      numVertexBuffers;                //!< UINT32_MAX: not known
		uint32_t      firstVertex;

		uint32_t   layout[2];                          //!< hashes of the vertex shader and the vertex layout
		bool       layoutKnown;

		Rasterizer rasterizer;
		bool       rasterizerKnown;

		D3D11_RECT scissor;
		bool       scissorKnown;

		uint32_t   bind;                               //!< RenderBind of the draw before
		bool       uav;                                //!< unordered access views are bound

		/// Where the shaders of the program before are; not known: NULL and `shaderKnown` false.
		ID3D11DeviceChild* shader[2];
		bool               shaderKnown;

		void invalidate()
		{
			shaderKnown        = false;
			uav                = true;
			stage[0].known     = false;
			stage[1].known     = false;
			stage[0].constants = {};
			stage[1].constants = {};
			numVertexBuffers   = UINT32_MAX;
			firstVertex        = 0;
			layoutKnown        = false;
			rasterizerKnown    = false;
			scissorKnown       = false;
			bind               = UINT32_MAX;
		}
	};

	/// Objects found without a hash of everything they are made from: samplers without a border colour, input layouts for one vertex buffer.
	template<typename Ty>
	struct NueObject
	{
		uint64_t key; //!< 0: none
		Ty*      object;
	};

	/// The constants of the next draws, written with one Map for all of them: mapping costs as much as everything else about them.
	struct NueAhead
	{
		static constexpr uint32_t kMaxDraws = 64;

		NueConstants constants[kMaxDraws][2]; //!< by stage; no buffer: the stage has none
		uint32_t     first = 0;               //!< index of the first in the sorted order of the frame
		uint32_t     num   = 0;
		bool         markers = false;         //!< the app names its draws for a graphics debugger: one draw at a time, or the names would come too early

		const NueConstants* find(uint32_t _item) const
		{
			const uint32_t index = _item - first;
			return index < num ? constants[index] : NULL;
		}
	};

	static NueAhead s_nueAhead;

	static NueUniformBlock s_nueUniformBlock[BGFX_CONFIG_MAX_UNIFORMS]; // the last block written straight from each uniform
	static NueUniformBlock s_nueShaderBlock[2];                         // of the shader before, by stage, when it has several uniforms
	static const void*     s_nueShaderBlockOf[2];
	static NueConstantRing s_nueRing;
	static NueBound        s_nueBound;
	static NueObject<ID3D11SamplerState> s_nueSampler[256];
	static NueObject<ID3D11InputLayout>  s_nueLayout[1024];

	static void nueForgetSamplers()
	{
		bx::memSet(s_nueSampler, 0, sizeof(s_nueSampler) );
	}

	static void nueForgetLayouts()
	{
		bx::memSet(s_nueLayout, 0, sizeof(s_nueLayout) );
	}

	static uint32_t nueSlot(uint64_t _key, uint32_t _num)
	{
		return uint32_t( (_key * UINT64_C(0x9e3779b97f4a7c15) ) >> 40) & (_num - 1);
	}

	static void nueFrameBegin()
	{
		s_nueShaderBlockOf[0] = NULL; // a new shader may be where another one was
		s_nueShaderBlockOf[1] = NULL;
		s_nueBound.invalidate();
		s_nueAhead.num = 0;
	}

	static void nueSetConstants(ID3D11DeviceContext1* _deviceCtx, uint32_t _stage, const NueConstants& _constants)
	{
		NueConstants& bound = s_nueBound.stage[_stage].constants;

		if (bound.buffer == _constants.buffer
		&&  bound.first  == _constants.first
		&&  bound.num    == _constants.num)
		{
			return;
		}

		bound = _constants;

		if (0 == _stage)
		{
			_deviceCtx->VSSetConstantBuffers1(0, 1, &_constants.buffer, &_constants.first, &_constants.num);
		}
		else
		{
			_deviceCtx->PSSetConstantBuffers1(0, 1, &_constants.buffer, &_constants.first, &_constants.num);
		}
	}

	/// Those of both stages, as nueConstantsAhead gives them.
	static void nueSetConstants(ID3D11DeviceContext1* _deviceCtx, const NueConstants* _constants)
	{
		for (uint32_t stage = 0; stage < 2; ++stage)
		{
			if (NULL != _constants[stage].buffer)
			{
				nueSetConstants(_deviceCtx, stage, _constants[stage]);
			}
		}
	}

	/// Constants of a draw: each stage on its own, and only when a uniform behind them changed since they were written. `_setPredefined` puts bgfx's own uniforms
	/// (matrices, view ...) of the program into the context's scratch memory.
	template<typename ContextT, typename PredefinedT>
	static void nueCommitConstants(ContextT* _ctx, const ProgramD3D11& _program, const PredefinedT& _setPredefined)
	{
		const ShaderD3D11* shader[2]  = { _program.m_vsh, _program.m_fsh };
		NueUniformBlock*   block[2]   = {};
		uint64_t           version[2] = {};
		bool               predefined = false;

		const uint32_t size[2] =
		{
			NULL != shader[0] ? bx::alignUp(shader[0]->m_nueSize, NueConstantRing::kAlign) : 0,
			NULL != shader[1] ? bx::alignUp(shader[1]->m_nueSize, NueConstantRing::kAlign) : 0,
		};

		s_nueRing.reserve(size[0] + size[1]);

		for (uint32_t stage = 0; stage < 2; ++stage)
		{
			if (NULL == shader[stage]
			||  0 == shader[stage]->m_nueSize)
			{
				continue;
			}

			const NueUniforms& uniforms = shader[stage]->m_nueUniforms;
			NueUniformBlock& last = uniforms.direct
				? s_nueUniformBlock[uniforms.uniform[0] ]
				: s_nueShaderBlock[stage]
				;

			// Every change of a uniform makes its version larger, so an equal sum means that none of them changed.
			for (uint32_t ii = 0; ii < uniforms.num; ++ii)
			{
				version[stage] += _ctx->m_nueUniformVersion[uniforms.uniform[ii] ];
			}

			if (uniforms.tracked
			&&  0 == shader[stage]->m_numPredefined
			&&  last.content == s_nueRing.content()
			&&  last.version == version[stage]
			&&  last.size    >= shader[stage]->m_nueSize
			&& (uniforms.direct || s_nueShaderBlockOf[stage] == shader[stage]) )
			{
				nueSetConstants(_ctx->m_deviceCtx1, stage, last.constants);
				continue;
			}

			block[stage] = &last;

			if (!uniforms.direct)
			{
				if (NULL != shader[stage]->m_constantBuffer)
				{
					_ctx->commit(*shader[stage]->m_constantBuffer);
				}

				predefined |= 0 != shader[stage]->m_numPredefined;
			}
		}

		if (predefined)
		{
			_setPredefined();
		}

		// Mapping costs more than copying, so both stages are written in one go.
		const uint32_t written[2] = { NULL != block[0] ? size[0] : 0, NULL != block[1] ? size[1] : 0 };

		uint32_t offset = 0;
		uint8_t* data   = 0 != written[0] + written[1]
			? s_nueRing.map(_ctx->m_deviceCtx, written[0] + written[1], offset)
			: NULL
			;

		if (NULL != data)
		{
			for (uint32_t stage = 0, pos = 0; stage < 2; pos += written[stage++])
			{
				if (NULL != block[stage])
				{
					const NueUniforms& uniforms = shader[stage]->m_nueUniforms;

					bx::memCopy(data + pos
						, uniforms.direct ? _ctx->m_uniforms[uniforms.uniform[0] ]
						: 0 == stage      ? (const void*)_ctx->m_vsScratch
						:                   (const void*)_ctx->m_fsScratch
						, shader[stage]->m_nueSize
						);
				}
			}

			s_nueRing.unmap(_ctx->m_deviceCtx);

			for (uint32_t stage = 0, pos = 0; stage < 2; pos += written[stage++])
			{
				if (NULL != block[stage])
				{
					const NueConstants constants = { s_nueRing.buffer(), (offset + pos) / 16, written[stage] / 16 };
					*block[stage] = { constants, shader[stage]->m_nueSize, s_nueRing.content(), version[stage] };

					if (!shader[stage]->m_nueUniforms.direct)
					{
						s_nueShaderBlockOf[stage] = shader[stage];
					}

					nueSetConstants(_ctx->m_deviceCtx1, stage, constants);
				}
			}
		}

		_ctx->m_vsChanges = 0;
		_ctx->m_fsChanges = 0;
	}

	/// The constants of the draw at `_item` of the sorted order (NULL: rendererUpdateUniforms and nueCommitConstants have to do it). When they are not known yet, those of the
	/// draws that follow are written too, up to one that needs more than a copy of a uniform, or another view. Their uniforms are applied: do not do it again.
	template<typename ContextT>
	static const NueConstants* nueConstantsAhead(ContextT* _ctx, Frame* _render, uint32_t _item, const Rect& _scissor)
	{
		if (const NueConstants* known = s_nueAhead.find(_item) )
		{
			return known;
		}

		s_nueAhead.first = _item;
		s_nueAhead.num   = 0;

		const uint64_t view = _render->m_sortKeys[_item] & kSortKeyViewMask;
		const uint32_t end  = bx::min<uint32_t>(_render->m_numRenderItems, _item + (s_nueAhead.markers ? 1 : NueAhead::kMaxDraws) );
		uint8_t* data = NULL;
		uint32_t base = 0;

		for (uint32_t item = _item; item < end; ++item)
		{
			const uint64_t encoded = _render->m_sortKeys[item];
			SortKey key;

			if (view != (encoded & kSortKeyViewMask)
			||  key.decode(encoded, _render->m_viewRemap)
			||  !isValid(key.m_program) )
			{
				break;
			}

			const RenderDraw& draw = _render->m_renderItem[_render->m_sortValues[item] ].draw;

			// Draws that may be left out do not apply their uniforms.
			if (isValid(draw.m_occlusionQuery)
			||  _render->m_frameCache.isZeroArea(_scissor, draw.m_scissor) )
			{
				break;
			}

			const ProgramD3D11& program   = _ctx->m_program[key.m_program.idx];
			const ShaderD3D11*  shader[2] = { program.m_vsh, program.m_fsh };
			uint32_t            size[2]   = {};
			bool                simple    = true;

			for (uint32_t stage = 0; stage < 2; ++stage)
			{
				if (NULL != shader[stage]
				&&  0 != shader[stage]->m_nueSize)
				{
					simple &= shader[stage]->m_nueUniforms.direct && 0 == shader[stage]->m_numPredefined;
					size[stage] = bx::alignUp(shader[stage]->m_nueSize, NueConstantRing::kAlign);
				}
			}

			if (!simple)
			{
				break;
			}

			if (!s_nueRing.hasRoom(size[0] + size[1]) )
			{
				if (item != _item)
				{
					break;
				}

				s_nueRing.reserve(size[0] + size[1]);
			}

			rendererUpdateUniforms(_ctx, _render->m_uniformBuffer[draw.m_uniformIdx], draw.m_uniformBegin, draw.m_uniformEnd);

			NueConstants* constants = s_nueAhead.constants[item - _item];

			for (uint32_t stage = 0; stage < 2; ++stage)
			{
				if (0 == size[stage])
				{
					constants[stage].buffer = NULL;
					continue;
				}

				const uint16_t   uniform = shader[stage]->m_nueUniforms.uniform[0];
				const uint64_t   version = _ctx->m_nueUniformVersion[uniform];
				NueUniformBlock& last    = s_nueUniformBlock[uniform];

				if (last.content != s_nueRing.content()
				||  last.version != version
				||  last.size    <  shader[stage]->m_nueSize)
				{
					uint32_t offset;

					if (NULL == data)
					{
						data = s_nueRing.map(_ctx->m_deviceCtx, size[stage], offset);

						if (NULL == data)
						{
							return NULL;
						}

						base = offset;
					}
					else
					{
						offset = s_nueRing.more(size[stage]);
					}

					bx::memCopy(data + offset - base, _ctx->m_uniforms[uniform], shader[stage]->m_nueSize);
					last = { { s_nueRing.buffer(), offset / 16, size[stage] / 16 }, shader[stage]->m_nueSize, s_nueRing.content(), version };
				}

				constants[stage] = last.constants;
			}

			++s_nueAhead.num;
		}

		if (NULL != data)
		{
			s_nueRing.unmap(_ctx->m_deviceCtx);
		}

		return s_nueAhead.find(_item);
	}

	/// The views and samplers of `_stage` where they differ from what is bound.
	template<typename Ty, typename SetT>
	static void nueSetRange(Ty** _bound, Ty* const* _wanted, uint32_t _num, bool _known, const SetT& _set)
	{
		uint32_t first = _known ? _num : 0;
		uint32_t last  = _known ? 0 : _num - 1;

		for (uint32_t ii = 0; ii < _num; ++ii)
		{
			if (_bound[ii] != _wanted[ii])
			{
				first = bx::min(first, ii);
				last  = bx::max(last, ii);
				_bound[ii] = _wanted[ii];
			}
		}

		if (first <= last)
		{
			_set(first, last - first + 1, &_wanted[first]);
		}
	}

	/// Has the binding of a slot to be looked up again? `_program` wants a kind of view for it, so another program may need another view of the same texture.
	static bool nueBindingChanged(const Binding& _current, const Binding& _bind, const ProgramD3D11* _program, uint8_t _slot, bool _programChanged)
	{
		static_assert(0 == sizeof(Binding) % 4, "compared by words");
		static constexpr uint32_t kNumWords = sizeof(Binding) / 4;

		uint32_t current[kNumWords];
		uint32_t bind[kNumWords];
		bx::memCopy(current, &_current, sizeof(Binding) );
		bx::memCopy(bind, &_bind, sizeof(Binding) );

		uint32_t different = UINT32_MAX == s_nueBound.bind;

		for (uint32_t ii = 0; ii < kNumWords; ++ii)
		{
			different |= current[ii] ^ bind[ii];
		}

		if (kInvalidHandle == _bind.m_idx)
		{
			return 0 != different;
		}

		if (Binding::Texture != _bind.m_type)
		{
			return 0 != different || _programChanged;
		}

		const uint8_t dimension = uint8_t(NULL != _program ? _program->getTextureDimension(_slot) : TextureDimension::Count);
		const bool    same      = dimension == s_nueBound.dimension[_slot];
		s_nueBound.dimension[_slot] = dimension;
		return 0 != different || !same;
	}

	/// The views and samplers of a draw, for the stages that read them. `_unordered`: the device takes unordered access views in every stage (feature level 11.1).
	static void nueCommitTextures(ID3D11DeviceContext* _deviceCtx, const TextureStage& _textures, uint32_t _num, bool _vertex, bool _unordered)
	{
		NueBound::Stage& ps = s_nueBound.stage[1];

		if (_unordered)
		{
			const void* any = NULL;

			for (uint32_t ii = 0; ii < _num && NULL == any; ++ii)
			{
				any = _textures.m_uav[ii];
			}

			if (NULL != any
			||  s_nueBound.uav)
			{
				s_nueBound.uav = NULL != any;
				_deviceCtx->OMSetRenderTargetsAndUnorderedAccessViews(D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL, NULL, NULL, 16, _num, _textures.m_uav, NULL);
			}
		}

		nueSetRange(ps.srv, _textures.m_srv, _num, ps.known, [&](uint32_t _first, uint32_t _count, ID3D11ShaderResourceView* const* _srv)
		{
			_deviceCtx->PSSetShaderResources(_first, _count, _srv);
		});
		nueSetRange(ps.sampler, _textures.m_sampler, _num, ps.known, [&](uint32_t _first, uint32_t _count, ID3D11SamplerState* const* _sampler)
		{
			_deviceCtx->PSSetSamplers(_first, _count, _sampler);
		});
		ps.known = true;

		if (_vertex)
		{
			NueBound::Stage& vs = s_nueBound.stage[0];
			nueSetRange(vs.srv, _textures.m_srv, _num, vs.known, [&](uint32_t _first, uint32_t _count, ID3D11ShaderResourceView* const* _srv)
			{
				_deviceCtx->VSSetShaderResources(_first, _count, _srv);
			});
			nueSetRange(vs.sampler, _textures.m_sampler, _num, vs.known, [&](uint32_t _first, uint32_t _count, ID3D11SamplerState* const* _sampler)
			{
				_deviceCtx->VSSetSamplers(_first, _count, _sampler);
			});
			vs.known = true;
		}
	}

	static void nueSetVertexBuffers(ID3D11DeviceContext* _deviceCtx, uint32_t _num, ID3D11Buffer* const* _buffers, const uint32_t* _strides, const uint32_t* _offsets)
	{
		NueBound& bound = s_nueBound;

		bool same = bound.numVertexBuffers == _num;

		for (uint32_t ii = 0; ii < _num && same; ++ii)
		{
			same = bound.vertexBuffer[ii] == _buffers[ii]
				&& bound.vertexStride[ii] == _strides[ii]
				&& bound.vertexOffset[ii] == _offsets[ii]
				;
		}

		if (same)
		{
			return;
		}

		ID3D11Buffer* buffers[BX_COUNTOF(bound.vertexBuffer)] = {};
		uint32_t      strides[BX_COUNTOF(bound.vertexBuffer)] = {};
		uint32_t      offsets[BX_COUNTOF(bound.vertexBuffer)] = {};
		bx::memCopy(buffers, _buffers, _num*sizeof(ID3D11Buffer*) );
		bx::memCopy(strides, _strides, _num*sizeof(uint32_t) );
		bx::memCopy(offsets, _offsets, _num*sizeof(uint32_t) );

		// what the draw before had more than this one is unbound
		const uint32_t before = UINT32_MAX == bound.numVertexBuffers ? uint32_t(BX_COUNTOF(buffers) ) : bound.numVertexBuffers;
		_deviceCtx->IASetVertexBuffers(0, bx::max(_num, before), buffers, strides, offsets);

		bx::memCopy(bound.vertexBuffer, buffers, sizeof(buffers) );
		bx::memCopy(bound.vertexStride, strides, sizeof(strides) );
		bx::memCopy(bound.vertexOffset, offsets, sizeof(offsets) );
		bound.numVertexBuffers = _num;
	}

	static void nueSetScissor(ID3D11DeviceContext* _deviceCtx, const Rect& _rect)
	{
		NueBound& bound = s_nueBound;
		const D3D11_RECT rect = { _rect.m_x, _rect.m_y, _rect.m_x + _rect.m_width, _rect.m_y + _rect.m_height };

		if (!bound.scissorKnown
		||  0 != bx::memCmp(&rect, &bound.scissor, sizeof(rect) ) )
		{
			bound.scissor      = rect;
			bound.scissorKnown = true;
			_deviceCtx->RSSetScissorRects(1, &rect);
		}
	}

	template<typename ContextT>
	static void nueSetRasterizer(ContextT* _ctx, uint64_t _state, bool _wireframe, bool _scissor, const DepthControl& _depth)
	{
		NueBound::Rasterizer& bound = s_nueBound.rasterizer;
		const uint64_t state = _state & (0
			| BGFX_STATE_CULL_MASK
			| BGFX_STATE_FRONT_CCW
			| BGFX_STATE_MSAA
			| BGFX_STATE_LINEAA
			| BGFX_STATE_CONSERVATIVE_RASTER
			);

		if (s_nueBound.rasterizerKnown
		&&  bound.state      == state
		&&  bound.scissor    == _scissor
		&&  bound.constant   == _depth.m_constant
		&&  bound.slope      == _depth.m_slopeScale
		&&  bound.clamp      == _depth.m_clamp
		&&  bound.depthClamp == _depth.m_depthClamp)
		{
			return;
		}

		bound = { state, _depth.m_slopeScale, _depth.m_clamp, _depth.m_constant, _scissor, _depth.m_depthClamp };
		s_nueBound.rasterizerKnown = true;
		_ctx->setRasterizerState(_state, _wireframe, _scissor, _depth.m_constant, _depth.m_slopeScale, _depth.m_clamp, _depth.m_depthClamp);
	}

	/// For draws with one vertex buffer and no instance data.
	template<typename ContextT>
	static void nueSetInputLayout(ContextT* _ctx, const VertexLayout& _layout, const ProgramD3D11& _program)
	{
		NueBound& bound = s_nueBound;
		const uint32_t shader = _program.m_vsh->m_hash;

		if (bound.layoutKnown
		&&  bound.layout[0] == shader
		&&  bound.layout[1] == _layout.m_hash)
		{
			return;
		}

		bound.layout[0]   = shader;
		bound.layout[1]   = _layout.m_hash;
		bound.layoutKnown = true;

		const uint64_t key = uint64_t(shader) << 32 | _layout.m_hash;
		NueObject<ID3D11InputLayout>& known = s_nueLayout[nueSlot(key, BX_COUNTOF(s_nueLayout) )];

		if (known.key == key
		&&  NULL != known.object)
		{
			_ctx->m_deviceCtx->IASetInputLayout(known.object);
			return;
		}

		const VertexLayout* layouts[1] = { &_layout };
		known = { key, _ctx->setInputLayout(1, layouts, _program, 0) };
	}

	/// Vertex buffers and input layout of a draw. `_instances` (may be NULL) come after the streams. With one stream and a draw call that takes a first vertex (not
	/// `_indirect`) the start of the mesh goes there and not into the binding, so that meshes that share a buffer and a stride bind it once.
	template<typename ContextT>
	static void nueSetStreams(ContextT* _ctx, const ProgramD3D11& _program, uint8_t _num, ID3D11Buffer** _buffers, uint32_t* _strides, uint32_t* _offsets, const VertexLayout** _layouts, ID3D11Buffer* _instances, uint32_t _instanceStride, uint32_t _instanceOffset, bool _indirect)
	{
		NueBound& bound = s_nueBound;
		uint32_t  num   = _num;

		bound.firstVertex = 0;

		if (NULL != _instances)
		{
			_buffers[num] = _instances;
			_strides[num] = _instanceStride;
			_offsets[num] = _instanceOffset;
			++num;
		}
		else if (1 == num
		     &&  !_indirect
		     &&  0 != _strides[0])
		{
			bound.firstVertex = _offsets[0] / _strides[0];
			_offsets[0]       = 0;
		}

		nueSetVertexBuffers(_ctx->m_deviceCtx, num, _buffers, _strides, _offsets);

		if (0 == num)
		{
			_ctx->m_deviceCtx->IASetInputLayout(NULL);
			bound.layoutKnown = false;
		}
		else if (1 == _num
		     &&  NULL == _instances)
		{
			nueSetInputLayout(_ctx, *_layouts[0], _program);
		}
		else
		{
			_ctx->setInputLayout(_num, _layouts, _program, uint16_t(NULL != _instances ? _instanceStride/16 : 0) );
			bound.layoutKnown = false;
		}
	}

	/// The shaders of a program; NULL: none.
	static void nueSetProgram(ID3D11DeviceContext* _deviceCtx, const ProgramD3D11* _program)
	{
		NueBound& bound = s_nueBound;
		ID3D11VertexShader* vsh = NULL != _program                             ? _program->m_vsh->m_vertexShader : NULL;
		ID3D11PixelShader*  fsh = NULL != _program && NULL != _program->m_fsh ? _program->m_fsh->m_pixelShader  : NULL;

		if (!bound.shaderKnown
		||  bound.shader[0] != vsh)
		{
			bound.shader[0] = vsh;
			_deviceCtx->VSSetShader(vsh, NULL, 0);
		}

		if (!bound.shaderKnown
		||  bound.shader[1] != fsh)
		{
			bound.shader[1] = fsh;
			_deviceCtx->PSSetShader(fsh, NULL, 0);
		}

		bound.shaderKnown = true;
	}

#endif // BGFX_NUE_D3D11_DRAW_H_HEADER_GUARD
