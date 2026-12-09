#ifndef VERSION_H
#define VERSION_H
// This file defines the application version.
// Major release, Minor release, Patch number, Days since January 1st.
// The patch number resets to 1 whenever the major or minor version is updated.
// Please refer to build-script/update_version.py

// Packaging may override this at compile time (-DAPP_VERSION=...), so the
// binary reports the same version as the package it is shipped in. The literal
// below is the fallback for plain `cmake ..` developer builds.
#ifndef APP_VERSION
#define APP_VERSION "0.5.34.336"
#endif
#define STABLE_APP_VERSION "0.3.19"

#endif // VERSION_H
