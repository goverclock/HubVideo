#include <stdio.h>
#include <io.h>
#include <direct.h>
#include <fcntl.h>
#include <sys/stat.h>
#include "sha256.h"
typedef SHA256_CTX Sha256Context;
#define SHA256_HASH_SIZE 32
#define sha256ContextCreate sha256_init
#define sha256ContextUpdate sha256_update
#define sha256ContextGetHash sha256_final
#define R_FAILED(x) ((x) != 0)
#define mkdir(path,mode) _mkdir(path)
#define fsync _commit
static inline int fsdevMountSdmc(void) {return 0;}
static inline int romfsInit(void) {return 0;}
static inline void fsdevUnmountDevice(const char *mount) {(void)mount;}
static inline void romfsExit(void) {}
