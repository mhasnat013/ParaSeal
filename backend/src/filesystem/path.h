#ifndef PS_PATH_H
#define PS_PATH_H
#include <windows.h>
#include "paraseal/engine.h"

WCHAR *ps_wide_path(const char *path);
char *ps_utf8_name(const WCHAR *name);
int ps_windows_status(DWORD error);

#endif
