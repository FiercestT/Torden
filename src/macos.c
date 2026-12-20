#include "torden.h"
#include <CoreText/CoreText.h>
#include <limits.h>

void system_fonts(Fonts *fonts)
{
    CTFontCollectionRef collection = CTFontCollectionCreateFromAvailableFonts(NULL);
    if (!collection) return;
    CFArrayRef list = CTFontCollectionCreateMatchingFontDescriptors(collection);
    CFRelease(collection);
    if (!list) return;
    for (CFIndex i=0; i<CFArrayGetCount(list); ++i) {
        CTFontDescriptorRef desc = CFArrayGetValueAtIndex(list,i);
        CFStringRef family = CTFontDescriptorCopyAttribute(desc,kCTFontFamilyNameAttribute);
        if (!family) continue;
        char name[FONT_NAME];
        bool valid = CFStringGetCString(family,name,sizeof(name),kCFStringEncodingUTF8);
        CFRelease(family);
        if (!valid || name[0] == '.') continue;
        CFDictionaryRef traits = CTFontDescriptorCopyAttribute(desc,kCTFontTraitsAttribute);
        int flags = 0;
        if (traits) {
            CFNumberRef bits = CFDictionaryGetValue(traits,kCTFontSymbolicTrait);
            if (bits) CFNumberGetValue(bits,kCFNumberIntType,&flags);
            CFRelease(traits);
        }
        font_add(fonts,name,(flags & kCTFontTraitMonoSpace) != 0);
    }
    CFRelease(list);
}

// A collection such as Menlo.ttc holds several styles in the same file.
// Resolve the particular face selected by Core Text for FreeType.
static int collection_index(CTFontRef font, CFURLRef url)
{
    CFArrayRef faces = CTFontManagerCreateFontDescriptorsFromURL(url);
    if (!faces) return -1;
    CFStringRef wanted = CTFontCopyPostScriptName(font);
    int index = -1;
    for (CFIndex i=0; i<CFArrayGetCount(faces); ++i) {
        CTFontDescriptorRef desc = CFArrayGetValueAtIndex(faces,i);
        CFStringRef name = CTFontDescriptorCopyAttribute(desc,kCTFontNameAttribute);
        if (!name) continue;
        bool match = CFEqual(name,wanted);
        CFRelease(name);
        if (match) { index = (int)i; break; }
    }
    CFRelease(wanted);
    CFRelease(faces);
    return index;
}

Face system_face(const char *name, float size, int style, bool ligatures)
{
    Face face = {0};
    CFStringRef family = CFStringCreateWithCString(NULL,name,kCFStringEncodingUTF8);
    if (!family) return face;
    CTFontRef font = CTFontCreateWithName(family,size,NULL);
    CFRelease(family);
    if (!font) return face;
    if (style) {
        CTFontSymbolicTraits traits = (style & 1 ? kCTFontTraitBold : 0) |
                                     (style & 2 ? kCTFontTraitItalic : 0);
        CTFontRef variant = CTFontCreateCopyWithSymbolicTraits(font,size,NULL,traits,
                                         kCTFontTraitBold | kCTFontTraitItalic);
        CFRelease(font);
        if (!variant) return face; // font_select can synthesize the missing style.
        font = variant;
    }
    CFURLRef url = CTFontCopyAttribute(font,kCTFontURLAttribute);
    if (url) {
        char path[PATH_MAX];
        if (CFURLGetFileSystemRepresentation(url,true,(UInt8 *)path,sizeof(path))) {
            const char *ext = strrchr(path,'.');
            bool collection = ext && (!SDL_strcasecmp(ext,".ttc") || !SDL_strcasecmp(ext,".otc"));
            int index = collection ? collection_index(font,url) : 0;
            if (index >= 0) face = font_file(path,size,index,ligatures);
        }
        CFRelease(url);
    }
    CFRelease(font);
    return face;
}
