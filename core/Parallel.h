#pragma once
#include <functional>

namespace david {

// Runs fn(i) for every i in [0, count) on a few threads; each thread takes the next index when it is done,
// so uneven jobs (an empty layer next to a full one) still spread well. An exception thrown by a job is
// thrown again here once every thread has stopped.
void parallelFor(int count, const std::function<void(int index)>& fn);

}
