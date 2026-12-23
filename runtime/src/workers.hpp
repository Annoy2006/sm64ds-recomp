// Worker threads for the renderers: the 3D frame and the high-resolution picture are drawn in bands of
// lines at the same time. The game itself stays on one thread; only drawing is spread out.
#pragma once

#include <functional>

namespace ds {

// Threads that draw (the workers and the calling thread): the cores less one for the game, 1 on a
// single-core machine; RECOMP_RENDER_THREADS=N in the environment sets it.
int worker_threads();

// fn(0) ... fn(n - 1) on the workers and the calling thread; returns when all are done. One caller at a
// time: a second one waits until the first is finished. fn must not call parallel_for itself.
void parallel_for(int n, const std::function<void(int)>& fn);

}  // namespace ds
