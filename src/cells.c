#include "torden.h"

// Box Drawing and Block Elements are pieces of a continuous grid. A font's
// line gap, bearings or fallback size must never change their endpoints.
static void block(App *a, Uint32 cp, SDL_Rect r, uint32_t fg, uint32_t bg)
{
    int w = r.w, h = r.h;
    if (cp >= 0x2596) {
        // Quadrants, in reading order: top left, top right, bottom left, bottom right.
        static const unsigned masks[] = {4,8,1,13,9,7,11,2,6,14};
        int xs[] = {r.x,r.x+w/2,r.x+w};
        int ys[] = {r.y,r.y+h/2,r.y+h};
        for (int i=0; i<4; ++i) if (masks[cp-0x2596] & (1u<<i)) {
            int x = i%2, y = i/2;
            fill(a,(SDL_Rect){xs[x],ys[y],xs[x+1]-xs[x],ys[y+1]-ys[y]},fg);
        }
        return;
    }
    if (cp == 0x2580) r.h = h/2;
    else if (cp <= 0x2588) {
        r.h = (h*(int)(cp-0x2580)+4)/8;
        r.y += h-r.h;
    } else if (cp <= 0x258f) {
        r.w = SDL_max(1,(w*(int)(0x2590-cp)+4)/8);
    } else if (cp == 0x2590 || cp == 0x2595) {
        // Right half and right eighth (Herdr's scrollbar), aligned to the right edge.
        r.w = cp == 0x2590 ? w-(w+1)/2 : SDL_max(1,(w+4)/8);
        r.x += w-r.w;
    } else if (cp == 0x2594) {
        r.h = SDL_max(1,(h+4)/8);
    } else {
        fg = blend(bg,fg,25*(cp-0x2590));
    }
    fill(a,r,fg);
}

// Left, right, up, down. 0 absent, 1 light, 2 heavy, 3 double.
// The table follows Unicode order; dashed strokes and curves are handled separately.
static const char arms[128][5] = {
    /* 2500 */ "1100","2200","0011","0022",
    [0x0c] = "0101","0201","0102","0202", "1001","2001","1002","2002",
    /* 2514 */ "0110","0210","0120","0220", "1010","2010","1020","2020",
    /* 251c */ "0111","0211","0121","0112","0122","0221","0212","0222",
    /* 2524 */ "1011","2011","1021","1012","1022","2021","2012","2022",
    /* 252c */ "1101","2101","1201","2201","1102","2102","1202","2202",
    /* 2534 */ "1110","2110","1210","2210","1120","2120","1220","2220",
    /* 253c */ "1111","2111","1211","2211","1121","1112","1122","2121",
    /* 2544 */ "1221","2112","1212","2221","2212","2122","1222","2222",
    [0x50] = "3300","0033", "0301","0103","0303", "3001","1003","3003",
    /* 2558 */ "0310","0130","0330", "3010","1030","3030",
    /* 255e */ "0311","0133","0333", "3011","1033","3033",
    /* 2564 */ "3301","1103","3303", "3310","1130","3330", "3311","1133","3333",
    [0x74] = "1000","0010","0100","0001", "2000","0020","0200","0002",
    /* 257c */ "1200","0012","2100","0021",
};

static void junction(App *a, SDL_Rect r, const char *s, int light, int heavy, uint32_t fg)
{
    for (int dir=0; dir<4; ++dir) {
        if (s[dir] == '0') continue;
        bool vertical = dir >= 2, positive = dir % 2;
        int length = vertical ? r.h : r.w, across = vertical ? r.w : r.h;
        int thickness = s[dir] == '2' ? heavy : light;
        int offset = s[dir] == '3' ? light : 0;
        int perpendicular = vertical ? 0 : 2;
        char cross = SDL_max(s[perpendicular],s[perpendicular+1]);
        int join = cross == '2' ? heavy : light;
        for (int lane=-offset; lane<=offset; lane+=2*light) {
            int center = (length-join+1)/2;
            if (cross == '3') {
                // Meet the near or far rail at double-line corners.
                bool far = lane && s[perpendicular+(lane>0)] == '0' && s[dir^1] == '0';
                if (far || !lane || s[perpendicular+(lane>0)] == '3')
                    center += (positive != far) ? light : -light;
            }
            int start = positive ? center : 0;
            int end = positive ? length : center+join;
            int side = (across-thickness+1)/2 + lane;
            SDL_Rect arm = vertical ? (SDL_Rect){r.x+side,r.y+start,thickness,end-start}
                                    : (SDL_Rect){r.x+start,r.y+side,end-start,thickness};
            fill(a,arm,fg);
        }
    }
}

static void curve(App *a, Uint32 cp, SDL_Rect r, int stroke, uint32_t fg)
{
    int sx = (cp == 0x256d || cp == 0x2570) ? 1 : -1;
    int sy = cp <= 0x256e ? 1 : -1;
    int cx = r.x+(r.w-stroke+1)/2, cy = r.y+(r.h-stroke+1)/2;
    int radius = SDL_max(1,(SDL_min(r.w,r.h)-stroke)/2);
    int x = cx + sx*radius, y = cy + sy*radius;
    int left = sx > 0 ? x : r.x, top = sy > 0 ? y : r.y;
    fill(a,(SDL_Rect){left,cy,(sx > 0 ? r.x+r.w : x+stroke)-left,stroke},fg);
    fill(a,(SDL_Rect){cx,top,stroke,(sy > 0 ? r.y+r.h : y+stroke)-top},fg);
    for (int i=0; i<=radius; ++i) {
        int d = (int)SDL_roundf(SDL_sqrtf((float)(radius*radius-i*i)));
        fill(a,(SDL_Rect){x-sx*i,y-sy*d,stroke,stroke},fg);
        fill(a,(SDL_Rect){x-sx*d,y-sy*i,stroke,stroke},fg);
    }
}

void draw_cell_graphic(App *a, Uint32 cp, SDL_Rect r, uint32_t fg, uint32_t bg)
{
    if (cp >= 0x2800) {
        // Stable dot positions across all 256 Braille patterns.
        static const unsigned bits[] = {1,8,2,16,4,32,64,128};
        int dot = SDL_max(1,SDL_min((r.w+2)/4,(r.h+2)/8));
        for (int k=0; k<8; ++k) if (cp & bits[k]) {
            int x = r.x + ((2*(k%2)+1)*r.w-2*dot+2)/4;
            int y = r.y + ((2*(k/2)+1)*r.h-4*dot+4)/8;
            fill(a,(SDL_Rect){x,y,dot,dot},fg);
        }
    } else if (cp >= 0x2580) {
        block(a,cp,r,fg,bg);
    } else {
        int light = SDL_clamp((r.h+12)/24,1,r.w/3);
        int heavy = SDL_clamp((r.h+4)/8,light+1,r.w);
        if (cp >= 0x256d && cp <= 0x2570) {
            curve(a,cp,r,light,fg);
        } else if (cp >= 0x2571 && cp <= 0x2573) {
            if (cp != 0x2572) line(a,r.x,r.y+r.h-1,r.x+r.w-1,r.y,fg);
            if (cp != 0x2571) line(a,r.x,r.y,r.x+r.w-1,r.y+r.h-1,fg);
        } else if ((cp >= 0x2504 && cp <= 0x250b) || (cp >= 0x254c && cp <= 0x254f)) {
            int parts = cp >= 0x254c ? 2 : cp >= 0x2508 ? 4 : 3;
            int stroke = (cp & 1) ? heavy : light;
            bool vertical = (cp & 2) != 0;
            int length = vertical ? r.h : r.w;
            for (int i=0; i<parts; ++i) {
                int start = i*length/parts;
                int len = SDL_max(1,(i+1)*length/parts-start-light);
                fill(a,vertical ? (SDL_Rect){r.x+(r.w-stroke+1)/2,r.y+start,stroke,len}
                                : (SDL_Rect){r.x+start,r.y+(r.h-stroke+1)/2,len,stroke},fg);
            }
        } else {
            junction(a,r,arms[cp-0x2500],light,heavy,fg);
        }
    }
}
