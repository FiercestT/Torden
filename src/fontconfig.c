#include "torden.h"
#include <fontconfig/fontconfig.h>

void system_fonts(Fonts *fonts)
{
    // The first font listing initializes Fontconfig's process-wide cache.
    atexit(FcFini);
    FcPattern *filter = FcPatternCreate();
    FcPatternAddBool(filter, FC_SCALABLE, FcTrue);
    FcObjectSet *fields = FcObjectSetBuild(FC_FAMILY, FC_SPACING, NULL);
    FcFontSet *list = FcFontList(NULL, filter, fields);
    for (int i = 0; list && i < list->nfont; ++i) {
        FcChar8 *name = NULL;
        int spacing = 0;
        FcPatternGetInteger(list->fonts[i], FC_SPACING, 0, &spacing);
        if (FcPatternGetString(list->fonts[i], FC_FAMILY, 0, &name) == FcResultMatch)
            font_add(fonts, (const char *)name, spacing >= FC_MONO);
    }
    if (list) FcFontSetDestroy(list);
    FcObjectSetDestroy(fields);
    FcPatternDestroy(filter);
}

Face system_face(const char *name, float size, int style, bool ligatures)
{
    FcPattern *pattern = FcPatternCreate();
    FcPatternAddString(pattern, FC_FAMILY, (const FcChar8 *)name);
    FcPatternAddInteger(pattern, FC_WEIGHT, style & 1 ? FC_WEIGHT_BOLD : FC_WEIGHT_REGULAR);
    FcPatternAddInteger(pattern, FC_SLANT, style & 2 ? FC_SLANT_ITALIC : FC_SLANT_ROMAN);
    FcConfigSubstitute(NULL, pattern, FcMatchPattern);
    FcDefaultSubstitute(pattern);
    FcResult result;
    FcPattern *match = FcFontMatch(NULL, pattern, &result);
    FcPatternDestroy(pattern);
    Face face = {0};
    if (match) {
        FcChar8 *path;
        int index = 0;
        FcPatternGetInteger(match, FC_INDEX, 0, &index);
        if (FcPatternGetString(match, FC_FILE, 0, &path) == FcResultMatch)
            face = font_file((const char *)path,size,index,ligatures);
        FcPatternDestroy(match);
    }
    return face;
}
