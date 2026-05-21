#include "fake_configuration.h"
#include <log.h>
#include <cstring>
#include <cstdlib>

void FakeConfiguration::initHybrisHooks(std::unordered_map<std::string, void*> &syms) {
    syms["AConfiguration_new"] = (void *) +[]() -> FakeConfiguration* {
        Log::trace("Config", "AConfiguration_new");
        return new FakeConfiguration();
    };
    syms["AConfiguration_delete"] = (void *) +[](FakeConfiguration *config) {
        Log::trace("Config", "AConfiguration_delete");
        delete config;
    };
    syms["AConfiguration_fromAssetManager"] = (void *) +[](FakeConfiguration *config, void *assetManager) {
        Log::trace("Config", "AConfiguration_fromAssetManager");
        // Nothing to do - we already have sensible defaults
    };
    syms["AConfiguration_getLanguage"] = (void *) +[](FakeConfiguration *config, char *outLanguage) {
        if (config && outLanguage) {
            outLanguage[0] = config->language[0];
            outLanguage[1] = config->language[1];
        }
    };
    syms["AConfiguration_getCountry"] = (void *) +[](FakeConfiguration *config, char *outCountry) {
        if (config && outCountry) {
            outCountry[0] = config->country[0];
            outCountry[1] = config->country[1];
        }
    };
    syms["AConfiguration_getOrientation"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->orientation : 1;
    };
    syms["AConfiguration_getScreenSize"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->screenSize : 4;
    };
    syms["AConfiguration_getDensity"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->density : 320;
    };
    syms["AConfiguration_getScreenWidthDp"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->screenWidthDp : 1920;
    };
    syms["AConfiguration_getScreenHeightDp"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->screenHeightDp : 1080;
    };
    syms["AConfiguration_getSdkVersion"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->sdkVersion : 33;
    };
    syms["AConfiguration_getUiModeType"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->uiModeType : 1;
    };
    syms["AConfiguration_getUiModeNight"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->uiModeNight : 1;
    };
    syms["AConfiguration_getSmallestScreenWidthDp"] = (void *) +[](FakeConfiguration *config) -> int {
        return config ? config->smallestScreenWidthDp : 1080;
    };
}
