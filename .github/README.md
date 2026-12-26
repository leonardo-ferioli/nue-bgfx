# nue-bgfx

The bgfx of [NUE Engine](https://github.com/leonardo-ferioli/NUE-Engine): bgfx, bx, bimg and bgfx.cmake in one repository, with the history of the four
originals, and NUE's changes on top as ordinary commits.

| Folder | What it is | Original |
|---|---|---|
| `bgfx/` | the renderer, with NUE's changes | https://github.com/bkaradzic/bgfx |
| `bx/`, `bimg/` | unchanged | https://github.com/bkaradzic/bx, https://github.com/bkaradzic/bimg |
| `cmake/`, `CMakeLists.txt` and the other files of the root | unchanged | https://github.com/bkaradzic/bgfx.cmake |
| `nue/` | NUE's guide, tests and a build of this repository on its own | |

What NUE added: [`nue/docs/GUIDE.md`](../nue/docs/GUIDE.md). How to bring in what is new in the originals: [`nue/docs/UPDATING.md`](../nue/docs/UPDATING.md).

NUE uses this repository as the submodule `third_party/nue_bgfx`, pinned to a commit that was tested with it.
