#pragma once

// LOCAL ADDITION (not in upstream): the version of this firmware, v1.19.X.Y.
//   1.19  the MeshCore version
//   X     the build number of the upstream observer firmware this is based on
//         (github.com/agessaman/MeshCore, whose own versions read v1.19.0.X)
//   Y     the number of this firmware on top of it
// Count Y up with every change and give it a section in CHANGELOG_OBSERVER.md (the checks before an
// upload compare the two). After a merge from upstream set X to its build number; Y counts on.
// The date is that of the version, the same day as in the changelog.
// The GitHub build reads the version from this file and appends "-observer-<commit>".
#ifndef FIRMWARE_VERSION
  #define FIRMWARE_VERSION   "v1.19.3.23"
#endif
#ifndef FIRMWARE_BUILD_DATE
  #define FIRMWARE_BUILD_DATE   "1 Jan 2027"
#endif
