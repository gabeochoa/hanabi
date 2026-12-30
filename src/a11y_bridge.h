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

// One node of a readable document: a transcript, as headings and text
// rather than as the labels that happen to paint it. Controls keep the
// shape above because a control is an entity with a name; a document
// is a tree the entity collection can't express, so it arrives as its
// own nodes, parents by index and identity by a stable key. Duplicate
// words are ordinary in prose, which is why nothing here is keyed by
// name the way the controls are.
//
// Frames are top-left, the coordinate system the app lays out in. A
// root is in window coordinates and every other node is in its
// parent's space, so scrolling a transcript moves the document alone
// and leaves its paragraphs where they belong inside it.
typedef struct {
    const char* key;
    const char* role;   // document, heading, text, list, table, row, cell,
                        // group, link, image, scrollarea
    const char* label;  // a heading's words, a group's name; may be empty
    const char* text;   // readable text, with character ranges; may be empty
    const char* url;    // a link's address; empty for everything else
    int parent;         // index into the same array, -1 for a root
    int heading_level;  // 1-6 for a heading, 0 otherwise
    float x;
    float y;
    float width;
    float height;
} NativeA11yDocumentNode;

// Replace the window's documents. Elements live as long as their key
// stays published, so a scroll or a streamed token updates the words
// and frames of the elements VoiceOver may already be standing on
// instead of handing it a new tree.
void native_a11y_publish_documents(const NativeA11yDocumentNode* nodes,
                                   size_t count);

// The documents as published, one node a line in reading order:
// "role level label | text". Headless tests read this; the windowed
// proof reads the tree back through the accessibility server instead.
void native_a11y_documents(char* out, size_t cap);

// A link a screen reader pressed, or empty. The app opens it, because
// the app is who knows whether a browser should appear at all.
void native_a11y_take_link(char* out, size_t cap);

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
