// SPDX-License-Identifier: Apache-2.0

#pragma once

// Whether the process ends after the build it makes: set by a command line that makes one export and
// then calls _Exit, before the build. What such a build would free at its end, the kernel takes back.

namespace RayoMd::Process {

inline bool endsAfterBuild = false;

} // namespace RayoMd::Process
