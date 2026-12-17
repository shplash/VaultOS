#ifndef FALLOUT_PLATFORM_IOS_PATHS_H_
#define FALLOUT_PLATFORM_IOS_PATHS_H_

// Returns the host-provided installation/Documents directory for the
// running game. The returned string is borrowed: it is owned by the host,
// must not be freed or modified by the caller, and callers must check it
// for NULL before use.
const char* iOSGetDocumentsPath();

#endif /* FALLOUT_PLATFORM_IOS_PATHS_H_ */
