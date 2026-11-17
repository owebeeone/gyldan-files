#include <windows.h>
#include "native_helper_config.h"

namespace {
LONG WINAPI fault_status(EXCEPTION_POINTERS *info) {
    if (info->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        ::ExitProcess(EXCEPTION_ACCESS_VIOLATION);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
} // namespace

void configure_native_helper() {
    ::SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    ::SetUnhandledExceptionFilter(fault_status);
}
