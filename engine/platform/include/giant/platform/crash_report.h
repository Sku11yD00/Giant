// When the program dies of a fault it did not handle (an access violation,
// a stack overflow), one line to stderr first: the fault, and the module
// and offset it happened at. A run with no debugger (CI, a player's
// machine) then says more than "it closed". Windows; elsewhere the system
// already says (a signal's name), and this does nothing.
#pragma once

namespace giant::platform {

// Once, early in main.
void report_crashes();

} // namespace giant::platform
