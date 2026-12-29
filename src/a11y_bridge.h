#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char* name;
    const char* role;
    const char* parent;
    unsigned long long entity;
    float x;
    float y;
    float width;
    float height;
    int enabled;
    int selected;
    int has_submenu;
    int expanded;
    int focused;
} NativeA11yNode;

void native_a11y_publish(const NativeA11yNode* nodes, size_t count);

size_t native_a11y_published_count(void);

void native_a11y_describe(const char* name, char* out, size_t cap);

size_t native_a11y_child_count(const char* name);

void native_a11y_parent_of(const char* name, char* out, size_t cap);

void native_a11y_role_of(const char* name, char* out, size_t cap);

unsigned long long native_a11y_take_pressed(void);

int native_a11y_perform_press(const char* name);

// One polite announcement for a screen reader, kept afterwards as a row
// of the window's Thread activity element so it can be heard again.
void native_a11y_announce(const char* text);

// The announcements this process has made, oldest first, one a line.
void native_a11y_announcements(char* out, size_t cap);

// The descriptive window title, or null to put the window's own title
// back. The title is hidden on screen; the Window menu, a window list
// and a screen reader are who read it.
void native_a11y_set_window_title(const char* title);

// What the window is called now, asked of the window itself when there
// is one.
void native_a11y_window_title(char* out, size_t cap);

// This process's accessibility tree as the accessibility server serves
// it, written to a file: the window, then every element under it with
// its role, title, label and value. Returns the element count, or a
// negative accessibility error. A process may always read its own tree,
// which is what makes this a check rather than a claim.
int native_a11y_ax_dump(const char* path);

#ifdef __cplusplus
}
#endif
