# Bringing in what is new in the originals

The four originals were joined with `git subtree add`, without `--squash`, so their history is part of this one and an update is an ordinary merge: Git knows what is
already here, and only what both sides changed can conflict.

Once in a clone:

```
git remote add upstream-cmake https://github.com/bkaradzic/bgfx.cmake
git remote add upstream-bgfx  https://github.com/bkaradzic/bgfx
git remote add upstream-bx    https://github.com/bkaradzic/bx
git remote add upstream-bimg  https://github.com/bkaradzic/bimg
```

An update:

```
git fetch --multiple --no-tags upstream-cmake upstream-bgfx upstream-bx upstream-bimg
git switch -c update main
git merge -Xsubtree=bx    upstream-bx/master
git merge -Xsubtree=bimg  upstream-bimg/master
git merge -Xsubtree=bgfx  upstream-bgfx/master
git merge upstream-cmake/master
```

* Update bx, bimg and bgfx together: bgfx follows the interfaces of the other two. bgfx.cmake names the versions it was made for in its `CMakeLists.txt` (`GIT_TAG`);
  they are not downloaded here, the folders are used.
* Never squash an update: the next one would conflict with everything again.
* Conflicts are to be expected in `bgfx/src/renderer_vk.cpp`, seldom in the other files that NUE changed. NUE's places carry `NUE-PATCH:<id>`. New files (`nue_*`) cannot
  conflict, but they use the internals of `renderer_vk.h`: build them.
* Build and test here (`nue/CMakeLists.txt`), with the validation layer (`VK_LAYER_PATH`) too. Then move NUE's submodule to the new commit on a branch of NUE and run its tests there.
  Only then merge `update` into `main`.

What NUE changed in the originals' files, at any time:

```
git diff upstream-bgfx/master:src main:bgfx/src        # after an update
git log --first-parent main
```
