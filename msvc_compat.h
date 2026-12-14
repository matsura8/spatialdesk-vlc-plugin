/* Lets MSVC compile against the VLC 3.0 SDK headers, which are written for
 * MinGW/GCC (VLC's own toolchain). */
#ifndef SPATIALDESK_VLC_MSVC_COMPAT_H
#define SPATIALDESK_VLC_MSVC_COMPAT_H

#ifdef _MSC_VER
#include <BaseTsd.h>
typedef SSIZE_T ssize_t;
#ifndef __cplusplus
#ifndef inline
#define inline __inline
#endif
#endif
#endif

#ifndef MODULE_STRING
#define MODULE_STRING "spatialdesk"
#endif
#ifndef __PLUGIN__
#define __PLUGIN__
#endif

#endif
