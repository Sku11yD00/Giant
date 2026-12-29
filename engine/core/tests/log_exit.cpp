// Logs one line and returns 1 at once, as a program that cannot start does: the console's writer (log.cpp) is
// still starting up as main returns. tools/repeat_run.py runs it 400 times (as many as 90 s allow), each to end with 1.
#include "giant/core/log.h"

#if defined(_WIN32)
#include <crtdbg.h>
#include <cstdlib>
#endif

int main() {
#if defined(_WIN32)
    // (No window for the debug runtime's own complaints: it ends, and is counted.)
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    _CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
    _CrtSetReportMode(_CRT_ERROR, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(_CRT_ERROR, _CRTDBG_FILE_STDERR);
#endif
    giant::log_error("test", "one line, and the end");
    return 1;
}
