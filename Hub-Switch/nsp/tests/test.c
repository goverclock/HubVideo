#include <fcntl.h>
#include <stdlib.h>
int prepare_off_game(void);
int main(void) {
    _set_fmode(_O_BINARY);
    return prepare_off_game() ? 0 : 1;
}
