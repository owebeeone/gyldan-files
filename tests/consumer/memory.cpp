#include <gyldan/files/files.h>
bool second_translation_unit();

int main() {
    auto file = gyldan::files::MemoryFile::holding({1, 2, 3});
    file.sync();
    return file.durable_bytes().size() == 3 && second_translation_unit() ? 0 : 1;
}
