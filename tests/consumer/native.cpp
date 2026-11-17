#include <gyldan/files/files.h>

int main() {
    return gyldan::files::SystemUuidSource{}.next().is_nil() ? 1 : 0;
}
