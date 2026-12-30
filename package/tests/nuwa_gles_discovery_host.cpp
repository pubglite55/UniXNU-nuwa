// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#include "NuwaGlesDiscovery.h"
#include <cassert>
#include <cstdio>
#include <map>
#include <string>
#include <variant>

using Property = std::variant<std::string, bool>;

struct FakeAccelerator {
    std::map<std::string, Property> properties;
    unsigned calls = 0;
    unsigned failAt = 0;

    bool setProperty(const char *key, const char *value) {
        if (++calls == failAt) return false;
        properties[key] = std::string(value);
        return true;
    }

    bool setProperty(const char *key, bool value) {
        if (++calls == failAt) return false;
        properties[key] = value;
        return true;
    }
};

// Mirrors iOS libGFXShared gfxInitializeLibrary property selection:
// if both IOGLESBundleName and IOGLESMetalBundleName are absent the accelerator
// is skipped (causing [[EAGLContext alloc] initWithAPI:] to return nil).
static std::string selectGlesBundle(const FakeAccelerator &a, int userMetal = -1) {
    auto getStr = [&](const char *key) -> std::string {
        auto it = a.properties.find(key);
        return it == a.properties.end() ? std::string() : std::get<std::string>(it->second);
    };
    const std::string native = getStr("IOGLESBundleName");
    const std::string metal = getStr("IOGLESMetalBundleName");
    if (metal.empty()) return native;
    if (native.empty()) return metal;
    const bool useMetal = userMetal >= 0
        ? (userMetal != 0)
        : std::get<bool>(a.properties.at("IOGLESDefaultUseMetal"));
    return useMetal ? metal : native;
}

int main() {
    FakeAccelerator before;
    before.setProperty("MetalPluginName", "NativeAdrenoMetal");
    assert(selectGlesBundle(before).empty());

    assert(!nuwaPublishGlesRenderer(static_cast<FakeAccelerator *>(nullptr)));

    FakeAccelerator fixed = before;
    assert(nuwaPublishGlesRenderer(&fixed));
    for (int pref : {-1, 0, 1}) {
        assert(selectGlesBundle(fixed, pref) == "AppleMetalGLRenderer");
    }
    assert(std::get<std::string>(fixed.properties.at("MetalPluginName")) == "NativeAdrenoMetal");
    assert(std::holds_alternative<bool>(fixed.properties.at("IOGLESDefaultUseMetal")));
    assert(std::get<bool>(fixed.properties.at("IOGLESDefaultUseMetal")));

    for (unsigned at = 1; at <= 3; ++at) {
        FakeAccelerator failing;
        failing.failAt = at;
        assert(!nuwaPublishGlesRenderer(&failing));
        assert(failing.calls == at);
    }

    std::printf("PASS (missing-provider, prefs -1/0/1, MetalPluginName, bool type, null & 3 alloc failures)\n");
    return 0;
}
