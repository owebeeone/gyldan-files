#include <gyldan/files/files.h>

bool second_translation_unit() {
    return gyldan::files::MemoryFile::holding({}).length().is_zero();
}
