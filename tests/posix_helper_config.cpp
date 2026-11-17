#include <sys/resource.h>
#include "native_helper_config.h"

void configure_native_helper() {
    const rlimit limit{0, 0};
    ::setrlimit(RLIMIT_CORE, &limit);
}
