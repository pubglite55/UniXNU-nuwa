// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (c) 2026 pubglite55
#pragma once

// iOS libGFXShared (gfxInitializeLibrary) reads these from each IOAcceleratorES
// before registering an OpenGL ES renderer. Pointing both keys at the system
// AppleMetalGLRenderer routes EAGLContext and CVOpenGLESTextureCache through
// our existing NativeAdrenoMetal MTLDevice without claiming any Apple AGX ABI.
template<class Accelerator>
static bool nuwaPublishGlesRenderer(Accelerator *accelerator) {
    return accelerator != nullptr &&
           accelerator->setProperty("IOGLESBundleName", "AppleMetalGLRenderer") &&
           accelerator->setProperty("IOGLESMetalBundleName", "AppleMetalGLRenderer") &&
           accelerator->setProperty("IOGLESDefaultUseMetal", true);
}
