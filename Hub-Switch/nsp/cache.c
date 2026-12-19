#include <switch.h>
#include <switch/crypto/sha256.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "payload.h"

static unsigned char buffer[65536];

static int make_dir(const char *path) {
    struct stat st;
    if (mkdir(path, 0777) == 0) return 1;
    return errno == EEXIST && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int matches_or_copy(const char *path, const HubAsset *asset, int output) {
    int input = open(path, O_RDONLY);
    if (input < 0) return 0;
    Sha256Context context;
    sha256ContextCreate(&context);
    size_t bytes = 0;
    ssize_t size;
    while ((size = read(input, buffer, sizeof(buffer))) > 0) {
        bytes += (size_t)size;
        if (bytes > asset->size) break;
        sha256ContextUpdate(&context, buffer, (size_t)size);
        if (output < 0) continue;
        for (ssize_t done = 0; done < size;) {
            ssize_t written = write(output, buffer + done, (size_t)(size - done));
            if (written <= 0) { close(input); return 0; }
            done += written;
        }
    }
    close(input);
    unsigned char digest[SHA256_HASH_SIZE];
    sha256ContextGetHash(&context, digest);
    return size == 0 && bytes == asset->size && memcmp(digest, asset->digest, sizeof(digest)) == 0;
}

static int ensure_asset(const HubAsset *asset) {
    char input[192], output[192], partial[200];
    if (snprintf(input, sizeof(input), "romfs:/bundle/%s", asset->name) >= (int)sizeof(input) ||
        snprintf(output, sizeof(output), HUB_RUNTIME "/%s", asset->name) >= (int)sizeof(output) ||
        snprintf(partial, sizeof(partial), "%s.partial", output) >= (int)sizeof(partial)) return 0;

    struct stat st;
    if (asset->editable && stat(output, &st) == 0) return S_ISREG(st.st_mode);
    if (matches_or_copy(output, asset, -1)) return 1;

    int fd = open(partial, O_WRONLY | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) return 0;
    int ok = matches_or_copy(input, asset, fd);
    if (ok && fsync(fd) != 0) ok = 0;
    if (close(fd) != 0) ok = 0;
    if (ok && unlink(output) != 0 && errno != ENOENT) ok = 0;
    if (ok && rename(partial, output) != 0) ok = 0;
    if (!ok) unlink(partial);
    return ok;
}

int prepare_hub(void) {
    if (R_FAILED(fsdevMountSdmc())) return 0;
    int ok = make_dir("sdmc:/config") && make_dir(HUB_ROOT) && make_dir(HUB_RUNTIME)
        && make_dir(HUB_RUNTIME "/langs") && make_dir(HUB_RUNTIME "/mpv");
    if (ok && R_SUCCEEDED(romfsInit())) {
        for (size_t i = 0; ok && i < sizeof(HUB_ASSETS) / sizeof(HUB_ASSETS[0]); ++i)
            ok = ensure_asset(&HUB_ASSETS[i]);
        romfsExit();
    } else {
        ok = 0;
    }
    fsdevUnmountDevice("sdmc");
    return ok;
}
