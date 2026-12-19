// Letting go of big blocks without paying for it on the thread that lets go.
//
// Freeing a few hundred megabytes (a detailed mesh's vertices, its streaming bytes) hands
// pages back to the system: milliseconds each, and a frame that drops two dozen meshes at
// once stood still for a tenth of a second. free_later() takes the reference instead and one
// deferred thread (defer_this_thread) lets go of it; where others still hold the object,
// nothing more happens than a count going down there.
//
// Only for plain data: what is freed must not, in its destructor, touch anything that could
// be gone or busy by then (a device, a job system, the caller's own state).
#pragma once

#include <memory>

namespace giant {

// Null: nothing. Never waits for the thread that frees.
void free_later(std::shared_ptr<const void> held);

// Returns once everything handed over before the call has been let go of (tests, and code
// that counts memory right after).
void wait_for_freed();

} // namespace giant
