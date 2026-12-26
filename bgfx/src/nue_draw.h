/*
 * NUE patch for bgfx: the uniforms behind the constants of a shader. Shared by the renderers that write constants only when one of them changed
 * (docs/GFX.md "Vulkan draw cost", "Direct3D 11 draw cost").
 */
#ifndef BGFX_NUE_DRAW_H_HEADER_GUARD
#define BGFX_NUE_DRAW_H_HEADER_GUARD

#include "bgfx_p.h"

#if BX_COMPILER_MSVC
#	include <intrin.h>
#endif // BX_COMPILER_MSVC

namespace bgfx
{
	/// Asks for the memory from `_ptr` to be brought near; a wrong address costs nothing.
	inline void nuePrefetch(const void* _ptr, uint32_t _size)
	{
		for (uint32_t pos = 0; pos < _size; pos += 64)
		{
			const char* ptr = (const char*)_ptr + pos;
#if BX_COMPILER_MSVC && BX_CPU_ARM
			__prefetch(ptr);
#elif BX_COMPILER_MSVC
			_mm_prefetch(ptr, _MM_HINT_T0);
#else
			__builtin_prefetch(ptr);
#endif // BX_COMPILER_MSVC
		}
	}

	/// Found once, when the shader is created.
	struct NueUniforms
	{
		static constexpr uint32_t kMaxUniforms = 16;

		uint16_t uniform[kMaxUniforms];
		uint8_t  num;
		bool     tracked; //!< `uniform` names everything the constants depend on (predefined uniforms apart)
		bool     direct;  //!< the constants are the begin of one Vec4 / Mat4 uniform: copied from it without building them first, and shared by all shaders like it

		/// `_constants`: what the renderer has to set for this shader (may be NULL); `_size`: bytes of its constant buffer.
		void read(UniformBuffer* _constants, uint32_t _size, bool _predefined)
		{
			num     = 0;
			tracked = true;
			direct  = false;

			if (NULL == _constants)
			{
				return;
			}

			_constants->reset();

			for (;;)
			{
				const uint32_t opcode = _constants->read();

				if (UniformType::End == opcode)
				{
					break;
				}

				uint8_t  type;
				uint16_t loc;
				uint16_t count;
				uint16_t copy;
				UniformBuffer::decodeOpcode(opcode, type, loc, count, copy);

				if (0 != copy
				||  kMaxUniforms == num)
				{
					tracked = false;
					direct  = false;
					return;
				}

				UniformHandle handle;
				bx::memCopy(&handle, _constants->read(sizeof(UniformHandle) ), sizeof(UniformHandle) );

				const uint8_t base = type & uint8_t(~kUniformFragmentBit);
				direct = true
					&& 0 == num
					&& 0 == loc
					&& (UniformType::Vec4 == base || UniformType::Mat4 == base)
					&& uint32_t(count) * 16 >= _size
					&& !_predefined
					;
				uniform[num++] = handle.idx;
			}
		}
	};

} // namespace bgfx

#endif // BGFX_NUE_DRAW_H_HEADER_GUARD
