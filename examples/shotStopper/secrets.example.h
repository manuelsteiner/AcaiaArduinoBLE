// Copy to secrets.h (git-ignored) and fill in. Without secrets.h, or with an empty host, the
// firmware builds and runs normally but never checks for updates (0xFF19 state stays 0).
//
// Host name only, no scheme or path: the firmware fetches
// https://<host>/shotstopper/manifest.json (plain HTTP as fallback, see FORK.md).
#define UPDATE_HOST ""
