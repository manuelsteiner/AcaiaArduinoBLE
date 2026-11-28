// Copy to secrets.h (git-ignored) and fill in. Without secrets.h, or with an empty host, the
// firmware builds and runs normally but never checks for updates (0xFF19 state stays 0).
//
// "host[:port]": the firmware fetches https://<host>/shotstopper/manifest.json (plain HTTP as
// fallback). "http://host[:port]": plain HTTP only, for a server on the LAN. No path. See FORK.md.
#define UPDATE_HOST ""
