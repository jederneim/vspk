// SPDX-License-Identifier: BSL-1.0
//
// Loads the driver bundle the way coreaudiod does and reads the plug-in object's properties, so
// that a broken bundle is found before it is installed.

#include <CoreAudio/AudioServerPlugIn.h>
#include <stdio.h>
#include <string.h>

#define CHECK(condition)                                              \
    do {                                                              \
        if (!(condition)) {                                           \
            fprintf(stderr, "line %d: %s\n", __LINE__, #condition);   \
            return 1;                                                 \
        }                                                             \
    } while (0)

int main(int argc, char **argv) {
    CHECK(argc == 2);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)argv[1],
                                                           (CFIndex)strlen(argv[1]), true);
    CHECK(url);
    CFPlugInRef plugin = CFPlugInCreate(NULL, url);
    CHECK(plugin);
    CFURLRef icon = CFBundleCopyResourceURL(CFPlugInGetBundle(plugin), CFSTR("VirtualSpeakers"),
                                            CFSTR("icns"), NULL);
    CHECK(icon && CFURLResourceIsReachable(icon, NULL));
    CFRelease(icon);
    CFArrayRef factories =
        CFPlugInFindFactoriesForPlugInTypeInPlugIn(kAudioServerPlugInTypeUUID, plugin);
    CHECK(factories && CFArrayGetCount(factories) == 1);
    IUnknownVTbl **unknown = CFPlugInInstanceCreate(
        NULL, (CFUUIDRef)CFArrayGetValueAtIndex(factories, 0), kAudioServerPlugInTypeUUID);
    CHECK(unknown);

    AudioServerPlugInDriverRef driver = NULL;
    CHECK((*unknown)->QueryInterface(
              unknown, CFUUIDGetUUIDBytes(kAudioServerPlugInDriverInterfaceUUID),
              (LPVOID *)&driver) == S_OK);
    CHECK(driver);
    (*unknown)->Release(unknown);

    AudioObjectPropertyAddress address = {kAudioObjectPropertyClass,
                                          kAudioObjectPropertyScopeGlobal,
                                          kAudioObjectPropertyElementMain};
    AudioClassID class_id = 0;
    UInt32 size = 0;
    CHECK((*driver)->HasProperty(driver, kAudioObjectPlugInObject, 0, &address));
    CHECK((*driver)->GetPropertyData(driver, kAudioObjectPlugInObject, 0, &address, 0, NULL,
                                     sizeof class_id, &size, &class_id) == 0);
    CHECK(size == sizeof class_id && class_id == kAudioPlugInClassID);

    address.mSelector = kAudioPlugInPropertyDeviceList;
    CHECK((*driver)->GetPropertyDataSize(driver, kAudioObjectPlugInObject, 0, &address, 0, NULL,
                                         &size) == 0);
    CHECK(size % sizeof(AudioObjectID) == 0);

    address.mSelector = 'none';
    CHECK(!(*driver)->HasProperty(driver, kAudioObjectPlugInObject, 0, &address));
    (*driver)->Release(driver);
    puts("ok");
    return 0;
}
