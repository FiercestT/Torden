#pragma once

#include <stddef.h>

typedef struct {
    const unsigned char *data;
    size_t length;
} Asset;

// Generated in the compiler cache from assets/ by tools/embed.py.
extern const Asset torden_icon, jetbrains[4], noto_symbols, nerd_icons, noto_emoji;
