#pragma once

#include <unordered_map>
#include <string>

struct FakeConfiguration {
    // Minimal AConfiguration fields
    char language[2] = {'e', 'n'};
    char country[2] = {'U', 'S'};
    int orientation = 1;   // ACONFIGURATION_ORIENTATION_PORT
    int screenSize = 4;    // ACONFIGURATION_SCREENSIZE_XLARGE
    int density = 320;     // ACONFIGURATION_DENSITY_XHIGH
    int screenWidthDp = 1920;
    int screenHeightDp = 1080;
    int sdkVersion = 33;
    int uiModeType = 1;    // ACONFIGURATION_UI_MODE_TYPE_NORMAL
    int uiModeNight = 1;   // ACONFIGURATION_UI_MODE_NIGHT_NO
    int smallestScreenWidthDp = 1080;

    static void initHybrisHooks(std::unordered_map<std::string, void*> &syms);
};
