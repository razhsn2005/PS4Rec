#include "audio_encoder.h"

#include <orbis/libkernel.h>
#include <orbis/Sysmodule.h>
#include <string.h>

int aac_unbind(AacApi *api) {
    if (!api->loaded_here) return 0;
    api->loaded_here = false;
    return sceSysmoduleUnloadModule(ORBIS_SYSMODULE_M4AAC_ENC);
}

const char *aac_bind(AacApi *api) {
    /* Only the inspected build has a known binary call layout. */
    static const uint8_t fingerprint[] = {
        0xec, 0x1e, 0x8e, 0xa8, 0x7b, 0x44, 0x64, 0xd0,
        0xf6, 0x14, 0x24, 0x36, 0x0f, 0xe5, 0xc7, 0x53
    };
    if (sceSysmoduleIsLoaded(ORBIS_SYSMODULE_M4AAC_ENC) != 0) {
        if (sceSysmoduleLoadModule(ORBIS_SYSMODULE_M4AAC_ENC) != 0)
            return "Sony M4aacEnc module load failed";
        api->loaded_here = true;
    }

    OrbisKernelModule modules[256];
    size_t count = 0;
    if (sceKernelGetModuleList(modules, 256, &count) != 0 || count > 256)
        return "Cannot enumerate loaded modules for M4aacEnc";
    bool found = false;
    for (size_t i = 0; i < count; ++i) {
        OrbisKernelModuleInfo info = { .size = sizeof(info) };
        if (sceKernelGetModuleInfo(modules[i], &info) != 0) continue;
        if (!strncmp(info.name, "libSceM4aacEnc", 14)) found = true;
        if (memcmp(info.fingerprint, fingerprint, sizeof(fingerprint)) != 0) continue;
        void *create = NULL, *encode = NULL, *flush = NULL, *destroy = NULL;
        if (sceKernelDlsym(modules[i], "sceM4aacEncCreateEncoder", &create) ||
            sceKernelDlsym(modules[i], "sceM4aacEncEncode", &encode) ||
            sceKernelDlsym(modules[i], "sceM4aacEncFlush", &flush) ||
            sceKernelDlsym(modules[i], "sceM4aacEncDeleteEncoder", &destroy) ||
            !create || !encode || !flush || !destroy)
            return "Missing required M4aacEnc exports";
        api->create = create;
        api->encode = encode;
        api->flush = flush;
        api->destroy = destroy;
        return NULL;
    }
    return found ? "Sony M4aacEnc fingerprint unverified" : "Sony M4aacEnc missing from module list";
}
