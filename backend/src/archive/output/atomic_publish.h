#ifndef PS_PUBLISH_H
#define PS_PUBLISH_H
#include <windows.h>

struct ps_output {
    WCHAR *name;
    HANDLE file;
};

int ps_open_output(const WCHAR *destination, struct ps_output *output);
int ps_publish_output(struct ps_output *output, const WCHAR *destination);
void ps_discard_output(struct ps_output *output);
#endif
